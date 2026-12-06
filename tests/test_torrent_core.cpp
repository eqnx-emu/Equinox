#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "torrent_fixtures.hpp"

#include "torrent/core/bencode.h"
#include "torrent/core/metainfo.h"
#include "torrent/core/piece.h"
#include "torrent/core/storage.h"
#include "torrent/core/util.h"

#include <algorithm>
#include <cstring>

namespace fx = torrent_fixtures;

namespace {

constexpr size_t kPiece = 32 * 1024;  // two blocks
constexpr size_t kSize = 3 * kPiece + 5000;  // a short last piece

struct Parsed {
    metainfo_t mi{};
    bool ok = false;
    explicit Parsed(const std::string& torrent) {
        ok = metainfo_parse(reinterpret_cast<const uint8_t*>(torrent.data()), torrent.size(),
                            &mi) != 0;
    }
    ~Parsed() {
        if (ok) metainfo_free(&mi);
    }
};

// Every block of piece `idx`, taken from `data`.
void feedPiece(piece_mgr_t* pm, const std::vector<uint8_t>& data, uint32_t idx) {
    const size_t start = idx * kPiece;
    const size_t end = std::min(start + kPiece, data.size());
    for (size_t off = start; off < end; off += BLOCK_SIZE) {
        const size_t len = std::min<size_t>(BLOCK_SIZE, end - off);
        CHECK(piece_mgr_got_block(pm, idx, static_cast<uint32_t>(off - start),
                                  data.data() + off, static_cast<uint32_t>(len)) >= 1);
    }
}

}  // namespace

TEST_CASE("bencode: values, dictionary lookup and junk") {
    const std::string text = "d3:bar4:spam3:fooi-42e4:listl1:a1:bee";
    const char* p = text.data();
    be_node_t root;
    REQUIRE(be_decode(&p, text.data() + text.size(), &root));
    CHECK(root.type == BE_DICT);
    CHECK(root.raw_len == text.size());

    be_node_t value;
    REQUIRE(be_dict_get(root.buf, root.buf + root.raw_len, "foo", 3, &value));
    CHECK(value.type == BE_INT);
    CHECK(value.ival == -42);
    REQUIRE(be_dict_get(root.buf, root.buf + root.raw_len, "bar", 3, &value));
    CHECK(std::string(value.sval, value.slen) == "spam");
    REQUIRE(be_dict_get(root.buf, root.buf + root.raw_len, "list", 4, &value));
    CHECK(value.type == BE_LIST);
    CHECK_FALSE(be_dict_get(root.buf, root.buf + root.raw_len, "nope", 4, &value));

    for (const std::string bad : {"", "i12", "5:abc", "d3:foo", "l", "x"}) {
        const char* q = bad.data();
        be_node_t node;
        CHECK_FALSE(be_decode(&q, bad.data() + bad.size(), &node));
    }
}

TEST_CASE("metainfo: a single-file torrent") {
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string torrent = fx::torrent(data, "game.iso", kPiece, "udp://tracker.test:6969");
    Parsed parsed(torrent);
    REQUIRE(parsed.ok);
    const metainfo_t& mi = parsed.mi;
    CHECK(std::string(mi.name) == "game.iso");
    CHECK_FALSE(mi.is_multi);
    CHECK(mi.num_files == 1);
    CHECK(std::string(mi.files[0].path) == "game.iso");
    CHECK(mi.total_length == static_cast<int64_t>(kSize));
    CHECK(mi.piece_length == static_cast<int64_t>(kPiece));
    CHECK(mi.num_pieces == 4);
    REQUIRE(mi.num_trackers == 1);
    CHECK(std::string(mi.trackers[0]) == "udp://tracker.test:6969");

    const std::string info = fx::infoDict(data, "game.iso", kPiece);
    uint8_t digest[20];
    sha1(info.data(), info.size(), digest);
    CHECK(memcmp(mi.info_hash, digest, 20) == 0);
    sha1(data.data() + kPiece, kPiece, digest);
    CHECK(memcmp(mi.piece_hashes + 20, digest, 20) == 0);
}

TEST_CASE("metainfo: refuses what it cannot trust") {
    const std::vector<uint8_t> data = fx::payload(kSize);
    CHECK_FALSE(Parsed(fx::torrent(data, "../escape.iso", kPiece)).ok);
    CHECK_FALSE(Parsed(fx::torrent(data, "/abs.iso", kPiece)).ok);
    const std::string whole = fx::torrent(data, "game.iso", kPiece);
    CHECK_FALSE(Parsed(whole.substr(0, whole.size() / 2)).ok);
    CHECK_FALSE(Parsed("not a torrent").ok);
    // One hash too few for the length.
    std::string info = fx::infoDict(data, "game.iso", kPiece);
    const std::string pieces = "6:pieces80:";
    const size_t at = info.find(pieces);
    REQUIRE(at != std::string::npos);
    info.replace(at, pieces.size() + 80, "6:pieces60:" + info.substr(at + pieces.size(), 60));
    CHECK_FALSE(Parsed("d4:info" + info + "e").ok);
}

TEST_CASE("pieces: verified blocks reach the file, a bad piece does not") {
    const std::vector<uint8_t> data = fx::payload(kSize);
    Parsed parsed(fx::torrent(data, "game.iso", kPiece));
    REQUIRE(parsed.ok);
    const std::filesystem::path dir = fx::freshDir("equinox-torrent-pieces");
    const std::string outdir = dir.generic_string();

    storage_t* store = storage_open(&parsed.mi, outdir.c_str());
    REQUIRE(store);
    piece_mgr_t* pm = piece_mgr_create(&parsed.mi, store);
    REQUIRE(pm);

    std::vector<uint8_t> corrupt = data;
    corrupt[kPiece + 7] ^= 0xFF;
    feedPiece(pm, corrupt, 1);
    piece_mgr_hash_flush(pm);
    CHECK(pm->num_done == 0);
    CHECK_FALSE(bf_has(pm->have_bf, 1));

    for (uint32_t idx : {3u, 0u, 1u}) feedPiece(pm, data, idx);
    piece_mgr_hash_flush(pm);
    CHECK(pm->num_done == 3);
    CHECK(bf_has(pm->have_bf, 0));
    CHECK(bf_has(pm->have_bf, 1));
    CHECK_FALSE(bf_has(pm->have_bf, 2));
    CHECK(bf_has(pm->have_bf, 3));
    CHECK(pm->completed_bytes == 2 * kPiece + 5000);

    feedPiece(pm, data, 2);
    piece_mgr_hash_flush(pm);
    CHECK(pm->num_done == 4);
    CHECK(piece_mgr_verify_all(pm) == 1);
    piece_mgr_destroy(pm);
    storage_close(store);

    CHECK(fx::readFile(dir / "game.iso") == data);
    std::filesystem::remove_all(dir);
}

TEST_CASE("resume: a saved bitfield is trusted, the disk scan and the final pass are not fooled") {
    const std::vector<uint8_t> data = fx::payload(kSize);
    Parsed parsed(fx::torrent(data, "game.iso", kPiece));
    REQUIRE(parsed.ok);
    const std::filesystem::path dir = fx::freshDir("equinox-torrent-resume");
    const std::string outdir = dir.generic_string();

    // Pieces 0 and 3 are on disk, piece 1 is garbage, piece 2 is zeros.
    std::vector<uint8_t> disk(kSize, 0);
    std::copy(data.begin(), data.begin() + kPiece, disk.begin());
    std::copy(data.begin() + 3 * kPiece, data.end(), disk.begin() + 3 * kPiece);
    std::fill(disk.begin() + kPiece, disk.begin() + 2 * kPiece, 0x5A);
    fx::writeFile(dir / "game.iso", disk.data(), disk.size());

    SUBCASE("startup scan") {
        storage_t* store = storage_open(&parsed.mi, outdir.c_str());
        piece_mgr_t* pm = piece_mgr_create(&parsed.mi, store);
        REQUIRE(pm);
        CHECK(piece_mgr_check_existing(pm, 0) == 1);
        CHECK(piece_mgr_check_existing(pm, 1) == 0);
        CHECK(piece_mgr_check_existing(pm, 2) == 0);
        CHECK(piece_mgr_check_existing(pm, 3) == 1);
        CHECK(pm->num_done == 2);
        CHECK(pm->have_bf[0] == 0x90);
        piece_mgr_destroy(pm);
        storage_close(store);
    }

    SUBCASE("saved bitfield") {
        storage_t* store = storage_open(&parsed.mi, outdir.c_str());
        piece_mgr_t* pm = piece_mgr_create(&parsed.mi, store);
        REQUIRE(pm);
        const uint8_t saved[1] = {0xD0};  // claims 0, 1 and 3
        const uint8_t wrongSize[2] = {0xFF, 0xFF};
        piece_mgr_preset_have(pm, wrongSize, sizeof(wrongSize));
        CHECK(pm->num_done == 0);
        piece_mgr_preset_have(pm, saved, sizeof(saved));
        CHECK(pm->num_done == 3);
        // The pass before completion re-hashes: the lie about piece 1 ends here.
        CHECK(piece_mgr_verify_piece(pm, 0) == 1);
        CHECK(piece_mgr_verify_piece(pm, 1) == 0);
        CHECK(pm->num_done == 2);
        CHECK_FALSE(bf_has(pm->have_bf, 1));
        feedPiece(pm, data, 1);
        feedPiece(pm, data, 2);
        piece_mgr_hash_flush(pm);
        CHECK(pm->num_done == 4);
        piece_mgr_destroy(pm);
        storage_close(store);
        CHECK(fx::readFile(dir / "game.iso") == data);
    }
    std::filesystem::remove_all(dir);
}
