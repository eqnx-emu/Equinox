// Torrents built in memory, for the torrent tests.
#pragma once

#include "torrent/core/sha1.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace torrent_fixtures {

inline std::vector<uint8_t> payload(size_t size) {
    std::vector<uint8_t> data(size);
    uint32_t x = 0x1234567u;
    for (uint8_t& byte : data) {
        x = x * 1664525u + 1013904223u;
        byte = static_cast<uint8_t>(x >> 24);
    }
    return data;
}

inline std::string str(const std::string& s) { return std::to_string(s.size()) + ":" + s; }

inline std::string infoDict(const std::vector<uint8_t>& data, const std::string& name,
                            size_t pieceLength) {
    std::string pieces;
    for (size_t off = 0; off < data.size(); off += pieceLength) {
        uint8_t digest[20];
        sha1(data.data() + off, std::min(pieceLength, data.size() - off), digest);
        pieces.append(reinterpret_cast<const char*>(digest), 20);
    }
    return "d6:lengthi" + std::to_string(data.size()) + "e4:name" + str(name) +
           "12:piece lengthi" + std::to_string(pieceLength) + "e6:pieces" + str(pieces) + "e";
}

inline std::string torrent(const std::vector<uint8_t>& data, const std::string& name,
                           size_t pieceLength,
                           const std::string& tracker = "http://127.0.0.1:9/announce") {
    std::string out = "d";
    if (!tracker.empty()) out += "8:announce" + str(tracker);
    return out + "4:info" + infoDict(data, name, pieceLength) + "e";
}

struct File {
    std::string path;  // "sub/b.bin": inside the torrent's folder
    size_t size;
};

// A torrent of several files: `data` is all of them, one after the other.
inline std::string multiTorrent(const std::vector<uint8_t>& data, const std::string& name,
                                const std::vector<File>& files, size_t pieceLength,
                                const std::string& tracker = "http://127.0.0.1:9/announce") {
    std::string pieces;
    for (size_t off = 0; off < data.size(); off += pieceLength) {
        uint8_t digest[20];
        sha1(data.data() + off, std::min(pieceLength, data.size() - off), digest);
        pieces.append(reinterpret_cast<const char*>(digest), 20);
    }
    std::string list;
    for (const File& file : files) {
        std::string path;
        size_t from = 0;
        for (;;) {
            const size_t slash = file.path.find('/', from);
            path += str(file.path.substr(from, slash - from));
            if (slash == std::string::npos) break;
            from = slash + 1;
        }
        list += "d6:lengthi" + std::to_string(file.size) + "e4:pathl" + path + "ee";
    }
    return "d8:announce" + str(tracker) + "4:infod5:filesl" + list + "e4:name" + str(name) +
           "12:piece lengthi" + std::to_string(pieceLength) + "e6:pieces" + str(pieces) + "ee";
}

inline void writeFile(const std::filesystem::path& path, const void* data, size_t size) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
}

inline std::vector<uint8_t> readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
}

inline std::filesystem::path freshDir(const std::string& name) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

}  // namespace torrent_fixtures
