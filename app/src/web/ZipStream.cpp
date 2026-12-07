//
//  ZipStream.cpp
//  Equinox
//

#include "ZipStream.hpp"

#include "emu/PathUtf8.hpp"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sys/stat.h>

namespace fs = std::filesystem;

namespace web {

namespace {

constexpr uint16_t kFlags = 0x0800;  // UTF-8 names
constexpr uint32_t kMax32 = 0xFFFFFFFFu;

void le16(std::string& s, uint16_t v) {
    s += (char)(v & 0xFF);
    s += (char)(v >> 8);
}
void le32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; i++)
        s += (char)((v >> (8 * i)) & 0xFF);
}

void dosTime(int64_t mtime, uint16_t& time, uint16_t& date) {
    time = 0;
    date = (0 << 9) | (1 << 5) | 1;  // 1980-01-01
    if (mtime <= 315532800)  // before 1980: what a save's file system says
        return;
    const std::time_t t = (std::time_t)mtime;
    const std::tm* tm = std::gmtime(&t);
    if (!tm)
        return;
    time = (uint16_t)((tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2));
    date = (uint16_t)(((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday);
}

// Paths are UTF-8; Windows opens them as UTF-16.
FILE* openRead(const std::string& path) {
#ifdef _WIN32
    return _wfopen(emu::fromUtf8(path).c_str(), L"rb");
#else
    return std::fopen(path.c_str(), "rb");
#endif
}

int64_t modified(const std::string& path) {
#ifdef _WIN32
    struct _stat64 st {};
    return _wstat64(emu::fromUtf8(path).c_str(), &st) == 0 ? (int64_t)st.st_mtime : 0;
#else
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 ? (int64_t)st.st_mtime : 0;
#endif
}

}  // namespace

ZipStream::ZipStream(std::vector<Root> roots) : roots_(std::move(roots)), block_(new char[kBlock]) {}

ZipStream::~ZipStream() {
    if (file_)
        std::fclose(file_);
    if (rootOpen_ && roots_[root_].close)
        roots_[root_].close();
}

bool ZipStream::fail(const std::string& why) {
    if (error_.empty())
        error_ = why;
    failed_ = true;
    return false;
}

void ZipStream::put(const void* data, size_t size) {
    out_.append((const char*)data, size);
    written_ += size;
}

long ZipStream::read(char* buffer, size_t size) {
    while (outPos_ == out_.size()) {
        if (failed_)
            return -1;
        if (finished_)
            return 0;
        out_.clear();
        outPos_ = 0;
        if (!fill())
            return -1;
    }
    const size_t n = std::min(size, out_.size() - outPos_);
    std::memcpy(buffer, out_.data() + outPos_, n);
    outPos_ += n;
    return (long)n;
}

bool ZipStream::nextRoot() {
    const Root& root = roots_[root_];
    rootOpen_ = true;
    items_.clear();
    item_ = 0;
    if (!root.prefix.empty())
        items_.push_back({"", root.prefix, true, 0, false, ""});
    // A save the console will not open (its game holds it): a note instead.
    const auto note = [this, &root](const std::string& why) {
        Item item;
        item.name = root.prefix + "ERROR.txt";
        item.note = true;
        item.text = "This save could not be read (" + why + "). The other saves are in the archive.\n";
        item.mtime = (int64_t)std::time(nullptr);
        items_.push_back(std::move(item));
        notes_++;
    };
    std::string dir, why;
    if (root.open && !root.open(dir, why)) {
        note(why.empty() ? "open" : why);
        return true;
    }
    std::error_code ec;
    fs::recursive_directory_iterator it(emu::fromUtf8(dir), ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const fs::path path = it->path();
        std::string relative = emu::toUtf8(path.lexically_relative(emu::fromUtf8(dir)));
        std::replace(relative.begin(), relative.end(), '\\', '/');
        Item item;
        item.path = emu::toUtf8(path);
        item.dir = it->is_directory(ec);
        item.name = root.prefix + relative + (item.dir ? "/" : "");
        item.mtime = modified(item.path);
        items_.push_back(std::move(item));
    }
    std::sort(items_.begin() + (root.prefix.empty() ? 0 : 1), items_.end(),
              [](const Item& a, const Item& b) { return a.name < b.name; });
    if (ec)
        note("list");
    return true;
}

void ZipStream::header(uint32_t crc, uint32_t size) {
    current_.crc = crc;
    current_.size = size;
    std::string head;
    le32(head, 0x04034b50);
    le16(head, 20);
    le16(head, kFlags);
    le16(head, 0);  // stored
    le16(head, current_.time);
    le16(head, current_.date);
    le32(head, crc);
    le32(head, size);
    le32(head, size);
    le16(head, (uint16_t)current_.name.size());
    le16(head, 0);
    head += current_.name;
    put(head.data(), head.size());
}

bool ZipStream::fill() {
    for (;;) {
        if (file_) {
            const size_t n = std::fread(block_.get(), 1, kBlock, file_);
            if (n > 0) {
                if ((uint64_t)sent_ + n > current_.size)
                    return fail("changed");
                sent_ += n;
                put(block_.get(), n);
                return true;
            }
            const bool bad = std::ferror(file_) != 0;
            std::fclose(file_);
            file_ = nullptr;
            if (bad)
                return fail("read");
            if (sent_ != current_.size)
                return fail("changed");
            entries_.push_back(current_);
            item_++;
            return true;
        }
        if (rootOpen_ && item_ < items_.size()) {
            const Item& item = items_[item_];
            if (entries_.size() >= 0xFFFF)
                return fail("too_many_files");
            if (written_ > kMax32)
                return fail("too_large");
            current_ = Entry();
            current_.name = item.name;
            current_.offset = (uint32_t)written_;
            dosTime(item.mtime, current_.time, current_.date);
            if (item.dir || item.note) {
                const uint32_t crc = (uint32_t)crc32(0, (const Bytef*)item.text.data(), (uInt)item.text.size());
                header(crc, (uint32_t)item.text.size());
                put(item.text.data(), item.text.size());
                entries_.push_back(current_);
                item_++;
                return true;
            }
            file_ = openRead(item.path);
            if (!file_)
                return fail("open_file");
            // First the CRC and the size, then the bytes.
            uLong crc = crc32(0, nullptr, 0);
            uint64_t size = 0;
            size_t n;
            while ((n = std::fread(block_.get(), 1, kBlock, file_)) > 0) {
                crc = crc32(crc, (const Bytef*)block_.get(), (uInt)n);
                size += n;
                if (size > kMax32)
                    return fail("file_too_large");
            }
            if (std::ferror(file_) || std::fseek(file_, 0, SEEK_SET) != 0)
                return fail("read");
            header((uint32_t)crc, (uint32_t)size);
            sent_ = 0;
            return true;
        }
        if (rootOpen_) {
            if (roots_[root_].close)
                roots_[root_].close();
            rootOpen_ = false;
            root_++;
            continue;
        }
        if (root_ < roots_.size()) {
            if (!nextRoot())
                return false;
            continue;
        }
        finish();
        return true;
    }
}

void ZipStream::finish() {
    if (written_ > kMax32) {
        fail("too_large");
        return;
    }
    const uint32_t start = (uint32_t)written_;
    std::string dir;
    for (const Entry& e : entries_) {
        le32(dir, 0x02014b50);
        le16(dir, 20);
        le16(dir, 20);
        le16(dir, kFlags);
        le16(dir, 0);
        le16(dir, e.time);
        le16(dir, e.date);
        le32(dir, e.crc);
        le32(dir, e.size);
        le32(dir, e.size);
        le16(dir, (uint16_t)e.name.size());
        le16(dir, 0);
        le16(dir, 0);
        le16(dir, 0);
        le16(dir, 0);
        le32(dir, (!e.name.empty() && e.name.back() == '/') ? 0x10 : 0);
        le32(dir, e.offset);
        dir += e.name;
    }
    if ((uint64_t)start + dir.size() > kMax32) {
        fail("too_large");
        return;
    }
    const uint32_t size = (uint32_t)dir.size();
    le32(dir, 0x06054b50);
    le16(dir, 0);
    le16(dir, 0);
    le16(dir, (uint16_t)entries_.size());
    le16(dir, (uint16_t)entries_.size());
    le32(dir, size);
    le32(dir, start);
    le16(dir, 0);
    put(dir.data(), dir.size());
    finished_ = true;
}

}  // namespace web
