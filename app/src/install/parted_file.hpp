// A downloaded file as one run of bytes. Over 4 GiB the torrent storage keeps
// it as a folder of numbered parts ("00", "01", ...), the layout the FAT32
// card needs: the parts are read one after the other.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace pkg {

class PartedFile {
  public:
    // `path` as std::filesystem takes it (see emu::fromUtf8).
    bool open(const std::filesystem::path& path) {
        namespace fs = std::filesystem;
        parts_.clear();
        size_ = 0;
        std::error_code ec;
        if (fs::is_directory(path, ec)) {
            for (const fs::directory_entry& entry : fs::directory_iterator(path, ec)) {
                const std::string name = entry.path().filename().string();
                if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) {
                        return c >= '0' && c <= '9';
                    }))
                    return false;
                parts_.push_back({entry.path(), 0, static_cast<uint64_t>(entry.file_size(ec))});
                if (ec) return false;
            }
            // The storage pads the numbers, wider past 99 parts: by length, then by text.
            std::sort(parts_.begin(), parts_.end(), [](const Part& a, const Part& b) {
                const std::string x = a.path.filename().string(), y = b.path.filename().string();
                return x.size() != y.size() ? x.size() < y.size() : x < y;
            });
        } else if (fs::is_regular_file(path, ec)) {
            parts_.push_back({path, 0, static_cast<uint64_t>(fs::file_size(path, ec))});
        }
        if (ec || parts_.empty()) return false;
        for (Part& part : parts_) {
            part.start = size_;
            size_ += part.size;
        }
        return true;
    }

    uint64_t size() const { return size_; }

    // Exactly `count` bytes from `offset`, or false.
    bool read(uint64_t offset, uint8_t* data, size_t count) {
        while (count > 0) {
            if (offset >= size_) return false;
            size_t index = 0;
            while (offset >= parts_[index].start + parts_[index].size) index++;
            const Part& part = parts_[index];
            if (index != open_ || !file_.is_open()) {
                file_.close();
                file_.clear();
                file_.open(part.path, std::ios::binary);
                if (!file_) return false;
                open_ = index;
            }
            const uint64_t within = offset - part.start;
            const size_t take = static_cast<size_t>(std::min<uint64_t>(count, part.size - within));
            file_.seekg(static_cast<std::streamoff>(within));
            file_.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(take));
            if (static_cast<size_t>(file_.gcount()) != take) return false;
            offset += take;
            data += take;
            count -= take;
        }
        return true;
    }

  private:
    struct Part {
        std::filesystem::path path;
        uint64_t start;
        uint64_t size;
    };
    std::vector<Part> parts_;
    uint64_t size_ = 0;
    size_t open_ = 0;
    std::ifstream file_;
};

}  // namespace pkg
