//
//  ZipStream.hpp
//  Equinox
//
//  A .zip written as it is read: files stored (not compressed), each read
//  twice (its CRC first, so every reader takes the sizes from its header),
//  nothing held but one block. For save backups: a save that cannot be read
//  becomes a note in its folder and the others go on. No ZIP64: more than
//  65535 entries or 4 GiB stops with an error.
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace web {

class ZipStream {
  public:
    // A folder of the archive: `open` makes `dir` readable (a save is
    // mounted) and `close` undoes it, after its files are in.
    struct Root {
        std::string prefix;  // in the archive, ends with '/'
        std::function<bool(std::string& dir, std::string& error)> open;
        std::function<void()> close;
    };

    static constexpr size_t kBlock = 32 * 1024;

    explicit ZipStream(std::vector<Root> roots);
    ~ZipStream();
    ZipStream(const ZipStream&) = delete;
    ZipStream& operator=(const ZipStream&) = delete;

    // Up to `size` bytes; 0 at the end, -1 on an error.
    long read(char* buffer, size_t size);
    const std::string& error() const { return error_; }
    size_t files() const { return entries_.size(); }
    size_t unreadable() const { return notes_; }

  private:
    struct Entry {
        std::string name;
        uint32_t crc = 0, size = 0, offset = 0;
        uint16_t time = 0, date = 0;
    };
    struct Item {
        std::string path, name;
        bool dir = false;
        int64_t mtime = 0;
        bool note = false;  // `text` is the file
        std::string text;
    };

    bool fill();  // makes `out_` non-empty, or ends
    bool nextRoot();
    void header(uint32_t crc, uint32_t size);
    bool fail(const std::string& why);
    void put(const void* data, size_t size);
    void finish();

    std::vector<Root> roots_;
    size_t root_ = 0;
    bool rootOpen_ = false;
    std::vector<Item> items_;
    size_t item_ = 0;
    FILE* file_ = nullptr;
    Entry current_;
    uint64_t sent_ = 0;   // of the current file
    size_t notes_ = 0;    // saves that could not be read
    std::vector<Entry> entries_;
    uint64_t written_ = 0;
    std::string out_;
    size_t outPos_ = 0;
    std::unique_ptr<char[]> block_;
    bool finished_ = false, failed_ = false;
    std::string error_;
};

}  // namespace web
