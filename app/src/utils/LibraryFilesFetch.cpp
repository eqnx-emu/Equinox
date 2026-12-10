//
//  LibraryFilesFetch.cpp
//  Equinox
//

#include "LibraryFilesFetch.hpp"

#include "HttpDownload.hpp"
#include "LibraryFiles.hpp"
#include "emu/PathUtf8.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;

namespace library::files {

namespace {

constexpr long kIndexTimeoutSec = 30;

fs::path cachePath(const std::string& folder, const std::string& url) {
    return emu::fromUtf8(folder + "/cache/files/" + cacheName(url) + ".json");
}

}  // namespace

bool fetchIndex(const std::string& url, std::string& json, std::string& error, const std::atomic<bool>* cancel) {
    std::string body, unused;
    long status = 0;
    // Stops at the size cap, so a huge answer is not kept; or when cancelled.
    const Progress limit = [cancel](uint64_t done, uint64_t total) {
        if (cancel && cancel->load())
            return false;
        return done <= kMaxIndexBytes && (total == 0 || total <= kMaxIndexBytes);
    };
    if (!httpGetToString(url, body, kIndexTimeoutSec, limit, unused, status)) {
        if (cancel && cancel->load())
            error = "cancelled";
        else if (status == 0)
            error = "no answer from the server";
        else
            error = "the server answered " + std::to_string(status);
        return false;
    }
    if (body.size() > kMaxIndexBytes) {
        error = "the index is too big";
        return false;
    }
    json = std::move(body);
    return true;
}

bool readIndexCache(const std::string& folder, const std::string& url, std::string& json) {
    std::ifstream in(cachePath(folder, url), std::ios::binary);
    if (!in)
        return false;
    json.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool writeIndexCache(const std::string& folder, const std::string& url, const std::string& json) {
    const fs::path path = cachePath(folder, url);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec)
        return false;
    fs::path temp = path;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out.write(json.data(), (std::streamsize)json.size());
        if (!out.good())
            return false;
    }
    fs::rename(temp, path, ec);
    if (ec) {
        fs::remove(temp, ec);
        return false;
    }
    return true;
}

bool loadIndex(const std::string& folder, const std::string& url, bool fetch, const std::atomic<bool>* stop,
               std::string& json, bool* fresh) {
    if (fresh)
        *fresh = false;
    if (fetch) {
        std::string error;
        if (fetchIndex(url, json, error, stop)) {
            if (fresh)
                *fresh = true;
            // The answer is shown even when the copy cannot be written (full card): the old
            // copy is not read back over it.
            writeIndexCache(folder, url, json);
            return true;
        }
    }
    return readIndexCache(folder, url, json);
}

}  // namespace library::files
