#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "torrent_fixtures.hpp"

#include "torrent_swarm.hpp"

#include "torrent/core/bencode.h"
#include "torrent/core/magnet.h"
#include "torrent/core/metadata_fetch.h"
#include "torrent/core/sha1.h"
#include "torrent/core/torrent.h"
#include "torrent/core/metainfo.h"
#include "torrent/core/mse.h"
#include "torrent/core/piece.h"
#include "torrent/core/storage.h"
#include "torrent/core/tracker.h"
#include "torrent/core/util.h"
#include "utp.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>

namespace fx = torrent_fixtures;
namespace fs = std::filesystem;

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

TEST_CASE("pieces: no more in flight than the cap, whatever the peers have") {
    const std::vector<uint8_t> data = fx::payload(6 * kPiece);
    Parsed parsed(fx::torrent(data, "game.iso", kPiece));
    REQUIRE(parsed.ok);
    const std::filesystem::path dir = fx::freshDir("equinox-torrent-cap");
    storage_t* store = storage_open(&parsed.mi, dir.generic_string().c_str());
    REQUIRE(store);
    piece_mgr_t* pm = piece_mgr_create(&parsed.mi, store);
    REQUIRE(pm);
    piece_mgr_set_buf_limit(pm, 2);
    // One peer has the first two pieces, another the next two, a seed all six.
    const uint8_t first[] = {0xC0}, second[] = {0x30}, seed[] = {0xFC};
    const auto open = [&](const uint8_t* has) {
        const uint32_t piece = piece_mgr_pick(pm, has, 1);
        if (piece != UINT32_MAX) piece_mgr_mark_pending(pm, piece);
        return piece;
    };
    const auto ask = [&](uint32_t piece) {
        for (uint32_t block = 0; block < 2; block++) piece_mgr_mark_block_requested(pm, piece, block);
    };
    CHECK(open(first) == 0);
    ask(0);
    CHECK(open(first) == 1);
    ask(1);
    CHECK(pm->inflight_pieces == 2);
    // Every block of the two is asked for: a peer with other pieces waits, and so does the seed.
    CHECK(open(second) == UINT32_MAX);
    CHECK(open(seed) == UINT32_MAX);
    CHECK(pm->inflight_pieces == 2);

    // A piece that is being sent, or that a peer still has, keeps its place.
    const auto nobody = [](void*, uint32_t) { return 0; };
    const auto somebody = [](void*, uint32_t) { return 1; };
    CHECK(piece_mgr_release_stranded(pm, nobody, nullptr) == 0);
    for (uint32_t block = 0; block < 2; block++) piece_mgr_clear_block_requested(pm, 0, block);
    CHECK(piece_mgr_release_stranded(pm, somebody, nullptr) == 0);
    // Half of piece 0 came, then its peers left: it gives its place, and its buffer.
    REQUIRE(piece_mgr_got_block(pm, 0, 0, data.data(), BLOCK_SIZE) == 1);
    CHECK(pm->slots[0].buf != nullptr);
    CHECK(piece_mgr_release_stranded(pm, nobody, nullptr) == 1);
    CHECK(pm->slots[0].state == PS_EMPTY);
    CHECK(pm->slots[0].buf == nullptr);
    CHECK(pm->inflight_pieces == 1);
    CHECK(open(second) == 2);
    CHECK(pm->inflight_pieces == 2);
    // A block of piece 0 that comes late does not open a third.
    CHECK(piece_mgr_got_block(pm, 0, 0, data.data(), BLOCK_SIZE) == 3);
    CHECK(pm->inflight_pieces == 2);

    // A piece that fails its hash leaves no buffer behind.
    std::vector<uint8_t> corrupt = data;
    corrupt[2 * kPiece + 7] ^= 0xFF;
    feedPiece(pm, corrupt, 2);
    piece_mgr_hash_flush(pm);
    CHECK(pm->slots[2].state == PS_EMPTY);
    CHECK(pm->slots[2].buf == nullptr);
    CHECK(pm->inflight_pieces == 1);

    // And the download still ends.
    for (uint32_t piece = 0; piece < 6; piece++) {
        if (pm->slots[piece].state == PS_EMPTY) piece_mgr_mark_pending(pm, piece);
        CHECK(pm->inflight_pieces <= 2);
        feedPiece(pm, data, piece);
        piece_mgr_hash_flush(pm);
    }
    CHECK(pm->num_done == 6);
    CHECK(pm->inflight_pieces == 0);
    CHECK(piece_mgr_verify_all(pm) == 1);
    piece_mgr_destroy(pm);
    storage_close(store);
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

TEST_CASE("resume: a saved bit is not trusted over bytes that are gone") {
    const std::vector<uint8_t> data = fx::payload(kSize);
    Parsed parsed(fx::torrent(data, "game.iso", kPiece));
    REQUIRE(parsed.ok);
    const std::filesystem::path dir = fx::freshDir("equinox-torrent-resume-gone");
    const std::string outdir = dir.generic_string();
    const uint8_t saved[1] = {0xF0};  // claims every piece

    SUBCASE("the file was deleted: nothing is trusted, all of it downloads again") {
        storage_t* store = storage_open(&parsed.mi, outdir.c_str());
        piece_mgr_t* pm = piece_mgr_create(&parsed.mi, store);
        REQUIRE(pm);
        piece_mgr_preset_have(pm, saved, sizeof(saved));
        CHECK(pm->num_done == 0);
        CHECK(pm->have_bf[0] == 0x00);
        for (uint32_t i = 0; i < 4; i++)
            feedPiece(pm, data, i);
        piece_mgr_hash_flush(pm);
        CHECK(pm->num_done == 4);
        CHECK(storage_sync(store) == 1);
        piece_mgr_destroy(pm);
        storage_close(store);
        CHECK(fx::readFile(dir / "game.iso") == data);
    }

    SUBCASE("the file was cut short: only the pieces it still holds are trusted") {
        fx::writeFile(dir / "game.iso", data.data(), 2 * kPiece + 100);
        storage_t* store = storage_open(&parsed.mi, outdir.c_str());
        piece_mgr_t* pm = piece_mgr_create(&parsed.mi, store);
        REQUIRE(pm);
        piece_mgr_preset_have(pm, saved, sizeof(saved));
        CHECK(pm->num_done == 2);
        CHECK(pm->have_bf[0] == 0xC0);
        piece_mgr_destroy(pm);
        storage_close(store);
    }

    SUBCASE("piece 0 holds other bytes: the final pass resets it and it downloads again") {
        std::vector<uint8_t> disk = data;
        std::fill(disk.begin(), disk.begin() + kPiece, 0);
        fx::writeFile(dir / "game.iso", disk.data(), disk.size());
        storage_t* store = storage_open(&parsed.mi, outdir.c_str());
        piece_mgr_t* pm = piece_mgr_create(&parsed.mi, store);
        REQUIRE(pm);
        piece_mgr_preset_have(pm, saved, sizeof(saved));
        CHECK(pm->num_done == 4);
        CHECK(piece_mgr_verify_piece(pm, 0) == 0);
        CHECK_FALSE(bf_has(pm->have_bf, 0));
        CHECK(pm->num_done == 3);
        feedPiece(pm, data, 0);
        piece_mgr_hash_flush(pm);
        CHECK(piece_mgr_verify_all(pm) == 1);
        piece_mgr_destroy(pm);
        storage_close(store);
        CHECK(fx::readFile(dir / "game.iso") == data);
    }
    std::filesystem::remove_all(dir);
}

// MARK: - Magnet links

namespace {

const char* kHex = "0123456789abcdef0123456789ABCDEF01234567";

std::string hexOf(const uint8_t hash[20]) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 20; i++) {
        out += digits[hash[i] >> 4];
        out += digits[hash[i] & 15];
    }
    return out;
}

}  // namespace

TEST_CASE("magnet: the hash in hex or base32, the name, trackers and direct peers") {
    magnet_t m;
    REQUIRE(magnet_parse((std::string("magnet:?xt=urn:btih:") + kHex +
                          "&dn=Jogo%20Livre+v1&tr=http%3A%2F%2Fpc.lan%3A6969%2Fannounce"
                          "&tr=udp://tracker.example:1337&tr.2=https://t.example/a"
                          "&tr=http%3A%2F%2Fpc.lan%3A6969%2Fannounce"  // again: once
                          "&tr=wss://not.taken&x.pe=192.168.1.20:51413&x.pe=pc.lan:6881"
                          "&x.pe=10.0.0.2%3A6881&ws=http://ignored&unknown")
                             .c_str(),
                         &m));
    CHECK(hexOf(m.info_hash) == "0123456789abcdef0123456789abcdef01234567");
    CHECK(std::string(m.name) == "Jogo Livre+v1");
    REQUIRE(m.num_trackers == 3);
    CHECK(std::string(m.trackers[0]) == "http://pc.lan:6969/announce");
    CHECK(std::string(m.trackers[1]) == "udp://tracker.example:1337");
    CHECK(std::string(m.trackers[2]) == "https://t.example/a");
    REQUIRE(m.num_peers == 2);  // the host name is left out
    const uint8_t first[6] = {192, 168, 1, 20, 0xC8, 0xD5}, second[6] = {10, 0, 0, 2, 0x1A, 0xE1};
    CHECK(memcmp(m.peers, first, 6) == 0);
    CHECK(memcmp(m.peers + 6, second, 6) == 0);

    // Base32: the same 20 bytes as "ABCDEFGHIJKLMNOPQRST".
    REQUIRE(magnet_parse("magnet:?xt=urn:btih:IFBEGRCFIZDUQSKKJNGE2TSPKBIVEU2U", &m));
    CHECK(memcmp(m.info_hash, "ABCDEFGHIJKLMNOPQRST", 20) == 0);
    CHECK(m.num_trackers == 0);
    CHECK(m.num_peers == 0);
    CHECK(m.name[0] == 0);
    REQUIRE(magnet_parse("magnet:?dn=x&xt=urn:btih:ifbegrcfizduqskkjnge2tspkbiveu2u", &m));
    CHECK(memcmp(m.info_hash, "ABCDEFGHIJKLMNOPQRST", 20) == 0);
}

TEST_CASE("magnet: what is not a v1 magnet link is refused") {
    magnet_t m;
    CHECK(!magnet_parse(nullptr, &m));
    CHECK(!magnet_parse("", &m));
    CHECK(!magnet_parse("http://example.com/a.torrent", &m));
    CHECK(!magnet_parse("magnet:?dn=only-a-name", &m));
    CHECK(!magnet_parse("magnet:?xt=urn:btih:0123", &m));
    CHECK(!magnet_parse("magnet:?xt=urn:btih:zz23456789abcdef0123456789abcdef01234567", &m));
    CHECK(!magnet_parse("magnet:?xt=urn:btih:IFBEGRCFIZDUQSKKJNGE2TSPKBIVEU1U", &m));  // 1 is not base32
    CHECK(!magnet_parse("magnet:?xt=urn:btmh:1220caf1e1c30e81cb361b9ee167c4aa64228a7fa4fa9f6105232b28ad099f3a302e",
                        &m));
    CHECK(!magnet_parse((std::string("magnet:?xt=urn:btih:") + kHex + "&dn=" +
                         std::string(MAGNET_MAX_URI, 'a'))
                            .c_str(),
                        &m));
    // A name with a control character is dropped; the link stays good.
    REQUIRE(magnet_parse((std::string("magnet:?xt=urn:btih:") + kHex + "&dn=a%00b").c_str(), &m));
    CHECK(m.name[0] == 0);
    uint8_t peer[6];
    CHECK(!magnet_parse_peer("1.2.3.4", peer));
    CHECK(!magnet_parse_peer("1.2.3.4:0", peer));
    CHECK(!magnet_parse_peer("1.2.3.4:70000", peer));
    CHECK(!magnet_parse_peer("256.2.3.4:80", peer));
    CHECK(!magnet_parse_peer("1.2.3.4:80x", peer));
}

// MARK: - Metadata from peers (BEP 9, BEP 10)

namespace {

struct Fetched {
    metadata_result_t result;
    metadata_stats_t stats{};
    std::string torrent;
};

Fetched fetch(const std::string& link, uint32_t timeoutMs, std::atomic<bool>* cancel = nullptr, uint32_t slots = 0) {
    magnet_t m;
    REQUIRE(magnet_parse(link.c_str(), &m));
    uint8_t peerId[20];
    memset(peerId, 'E', sizeof(peerId));
    uint8_t* out = nullptr;
    size_t size = 0;
    Fetched f;
    f.result = metadata_fetch(
        &m, peerId, timeoutMs, slots,
        [](void* user) -> int { return user && *static_cast<std::atomic<bool>*>(user); }, cancel, &out,
        &size, &f.stats);
    if (out) f.torrent.assign(reinterpret_cast<const char*>(out), size);
    free(out);
    return f;
}

std::string linkOf(const std::string& info) {
    uint8_t hash[20];
    sha1(info.data(), info.size(), hash);
    return "magnet:?xt=urn:btih:" + hexOf(hash);
}

// Peers that take the connection and never answer.
struct MutePeers {
    explicit MutePeers(int count) {
        for (int i = 0; i < count; i++) {
            uint16_t port = 0;
            fds.push_back(fx::Swarm::listener(port));
            ports.push_back(port);
        }
    }
    ~MutePeers() {
        for (socket_t fd : fds) net_close(fd);
    }
    std::string links() const {
        std::string out;
        for (uint16_t port : ports) out += "&x.pe=127.0.0.1:" + std::to_string(port);
        return out;
    }
    std::vector<socket_t> fds;
    std::vector<uint16_t> ports;
};

}  // namespace

TEST_CASE("metadata: fetched from a peer, checked against the hash, made a .torrent") {
    torrent_debug_loopback_peers(1);
    // Over 16 KiB of piece hashes: the dictionary comes in three blocks.
    const std::vector<uint8_t> data = fx::payload(2000 * 1024);
    const std::string info = fx::infoDict(data, "meta.bin", 1024);
    REQUIRE(info.size() > 2 * 16384);
    fx::Swarm swarm(data, 1024);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);

    SUBCASE("through the tracker of the link") {
        const Fetched f = fetch(linkOf(info) + "&tr=" + swarm.announceUrl(), 10000);
        REQUIRE(f.result == METADATA_OK);
        CHECK(f.stats.peers_found == 1);
        CHECK(f.stats.peers_connected == 1);
        Parsed parsed(f.torrent);
        REQUIRE(parsed.ok);
        uint8_t hash[20];
        sha1(info.data(), info.size(), hash);
        CHECK(memcmp(parsed.mi.info_hash, hash, 20) == 0);
        CHECK(std::string(parsed.mi.name) == "meta.bin");
        CHECK(parsed.mi.total_length == static_cast<int64_t>(data.size()));
        REQUIRE(parsed.mi.num_trackers == 1);
        CHECK(std::string(parsed.mi.trackers[0]) == swarm.announceUrl());
        CHECK(swarm.announced("/announce?"));
    }
    SUBCASE("from a direct peer, without any tracker") {
        const Fetched f = fetch(linkOf(info) + "&x.pe=" + swarm.seedAddress(), 10000);
        REQUIRE(f.result == METADATA_OK);
        Parsed parsed(f.torrent);
        REQUIRE(parsed.ok);
        CHECK(parsed.mi.num_trackers == 0);
        CHECK(swarm.announces().empty());
    }
    torrent_debug_loopback_peers(0);
}

TEST_CASE("metadata: a dictionary of another hash is thrown away") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(64 * 1024);
    const std::string info = fx::infoDict(data, "right.bin", 16384);
    fx::Swarm swarm(data, 16384);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, fx::infoDict(data, "wrong.bin", 16384));
    const Fetched f = fetch(linkOf(info) + "&x.pe=" + swarm.seedAddress(), 2500);
    CHECK(f.result == METADATA_NO_ANSWER);
    CHECK(f.stats.hash_mismatches == 1);  // not asked twice
    CHECK(f.torrent.empty());
    torrent_debug_loopback_peers(0);
}

TEST_CASE("metadata: peers that cannot give it, and the deadline") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(64 * 1024);
    const std::string info = fx::infoDict(data, "x.bin", 16384);
    fx::Swarm swarm(data, 16384);

    SUBCASE("a peer without the extension protocol") {
        const Fetched f = fetch(linkOf(info) + "&x.pe=" + swarm.seedAddress(), 2000);
        CHECK(f.result == METADATA_NO_ANSWER);
        CHECK(f.stats.peers_connected == 1);
        CHECK(f.stats.peers_no_metadata == 1);
        CHECK(swarm.metadataRequests() == 0);
    }
    SUBCASE("a peer that offers it and never sends it: the deadline ends the wait") {
        swarm.setMetadata(fx::Swarm::Metadata::Mute, info);
        const uint64_t before = now_ms();
        const Fetched f = fetch(linkOf(info) + "&x.pe=" + swarm.seedAddress(), 1500);
        const uint64_t took = now_ms() - before;
        CHECK(f.result == METADATA_NO_ANSWER);
        CHECK(took >= 1400);
        CHECK(took < 3000);
    }
    SUBCASE("nobody to ask") {
        // A tracker that answers with a peer on a closed port is still a peer;
        // a link whose only peer is refused by the engine has none.
        torrent_debug_loopback_peers(0);
        const Fetched f = fetch(linkOf(info) + "&x.pe=" + swarm.seedAddress(), 800);
        CHECK(f.result == METADATA_NO_PEERS);
        CHECK(f.stats.peers_found == 0);
    }
    SUBCASE("cancelled") {
        swarm.setMetadata(fx::Swarm::Metadata::Mute, info);
        std::atomic<bool> cancel{false};
        std::thread later([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            cancel = true;
        });
        const uint64_t before = now_ms();
        const Fetched f = fetch(linkOf(info) + "&x.pe=" + swarm.seedAddress(), 20000, &cancel);
        later.join();
        CHECK(f.result == METADATA_CANCELLED);
        CHECK(now_ms() - before < 1500);
    }
    torrent_debug_loopback_peers(0);
}

TEST_CASE("metadata: peers are asked at once, the first good one wins") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(64 * 1024);
    const std::string info = fx::infoDict(data, "x.bin", 16384);
    fx::Swarm swarm(data, 16384);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    const MutePeers mute(6);
    // The seed last: asked one by one, it would wait for six mute ones.
    const std::string link = linkOf(info) + mute.links() + "&x.pe=" + swarm.seedAddress();

    SUBCASE("eight at once: the seed's answer comes before the mute ones time out") {
        const uint64_t before = now_ms();
        const Fetched f = fetch(link, 20000);
        const uint64_t took = now_ms() - before;
        REQUIRE(f.result == METADATA_OK);
        CHECK(took < 5000);
        CHECK(f.stats.peers_found == 7);
        CHECK(f.stats.peers_tried == 7);
        CHECK(f.stats.peers_connected == 1);
        CHECK(f.stats.peers_ut_metadata == 1);
        CHECK(f.stats.first_block_ms > 0);
        CHECK(f.stats.first_block_ms <= f.stats.took_ms);
    }
    SUBCASE("four at once: the seed waits for a free slot") {
        const uint64_t before = now_ms();
        const Fetched f = fetch(link, 20000, nullptr, 4);
        const uint64_t took = now_ms() - before;
        REQUIRE(f.result == METADATA_OK);
        CHECK(took >= 2900);  // a mute one's handshake time, then the seed's turn
        CHECK(took < 9000);
    }
    SUBCASE("cancelled with every slot open") {
        swarm.setMetadata(fx::Swarm::Metadata::Mute, info);
        std::atomic<bool> cancel{false};
        std::thread later([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            cancel = true;
        });
        const uint64_t before = now_ms();
        const Fetched f = fetch(link, 20000, &cancel);
        const uint64_t took = now_ms() - before;
        later.join();
        CHECK(f.result == METADATA_CANCELLED);
        CHECK(f.stats.peers_tried == 7);
        CHECK(took < 1400);  // within a second of the cancel
    }
    torrent_debug_loopback_peers(0);
}

TEST_CASE("metadata: the announce again after the pause, with no peer twice") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(64 * 1024);
    const std::string info = fx::infoDict(data, "x.bin", 16384);
    fx::Swarm swarm(data, 16384);  // no extension protocol: it fails at once
    // The tracker gives the seed each time, and the link has it too.
    const Fetched f = fetch(linkOf(info) + "&x.pe=" + swarm.seedAddress() + "&tr=" + swarm.announceUrl(), 4500);
    CHECK(f.result == METADATA_NO_ANSWER);
    CHECK(swarm.announces().size() == 2);
    CHECK(f.stats.peers_found == 1);
    CHECK(f.stats.tracker_peers == 0);
    CHECK(f.stats.peers_tried == 1);
    CHECK(f.stats.peers_no_metadata == 1);
    const std::vector<int64_t> connections = swarm.seedConnections();
    REQUIRE(connections.size() == 2);  // once each round, twice at most
    CHECK(connections[1] - connections[0] >= 2900);
    torrent_debug_loopback_peers(0);
}

TEST_CASE("tracker: an announce says the interval the tracker asked for") {
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::Swarm swarm(data, kPiece);
    Parsed parsed(fx::torrent(data, "game.iso", kPiece, swarm.announceUrl()));
    REQUIRE(parsed.ok);
    uint8_t peerId[20] = {};
    uint8_t compact[200 * 6];
    tracker_scrape_t said{};
    const uint32_t n = tracker_announce_stats(&parsed.mi, peerId, 6881, 0, kSize, 0, compact,
                                              200, TRACKER_EVENT_STARTED, nullptr, nullptr,
                                              &said);
    CHECK(n == 1);
    CHECK(said.answered);
    CHECK(said.interval == 1800);  // what the fake tracker asks for
}

TEST_CASE("scrape: one request for many torrents, over HTTP and over UDP") {
    uint8_t hashes[3][20];
    for (int i = 0; i < 3; i++) memset(hashes[i], 0x20 + i * 0x31, 20);  // '%' among them, and bytes past ASCII
    tracker_scrape_t out[3];

    SUBCASE("HTTP: /announce made /scrape, every info_hash in it") {
        fx::Swarm swarm(fx::payload(1024), 1024);
        REQUIRE(tracker_scrape(swarm.announceUrl().c_str(), hashes, 3, out, 5000, nullptr, nullptr));
        for (int i = 0; i < 3; i++) {
            CHECK(out[i].found);
            CHECK(out[i].seeders == 1);
            CHECK(out[i].leechers == 2);
            CHECK(out[i].downloads == 5);
        }
        const auto lines = swarm.announces();
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].rfind("GET /scrape?info_hash=", 0) == 0);
    }
    SUBCASE("HTTP without a scrape address: nothing is sent") {
        fx::Swarm swarm(fx::payload(1024), 1024);
        std::string url = swarm.announceUrl();
        url.replace(url.find("/announce"), 9, "/a");
        CHECK(!tracker_scrape(url.c_str(), hashes, 3, out, 5000, nullptr, nullptr));
        CHECK(swarm.announces().empty());
    }
    SUBCASE("UDP: connect, then action 2 with the hashes; rows in their order") {
        net_init();
        const socket_t fd = static_cast<socket_t>(socket(AF_INET, SOCK_DGRAM, 0));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE(bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        const uint16_t port = net_local_port(fd);
        size_t askedFor = 0;
        bool connIdBack = false;
        std::thread tracker([&] {
            const auto rd32 = [](const uint8_t* p) {
                return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
            };
            const auto wr32 = [](uint8_t* p, uint32_t v) {
                for (int i = 0; i < 4; i++) p[i] = uint8_t(v >> (24 - 8 * i));
            };
            for (int step = 0; step < 2; step++) {
                uint8_t in[1500], reply[1500];
                sockaddr_in from{};
                socklen_t len = sizeof(from);
                const int n = static_cast<int>(recvfrom(fd, reinterpret_cast<char*>(in), sizeof(in), 0,
                                                        reinterpret_cast<sockaddr*>(&from), &len));
                if (n < 16) return;
                size_t size = 8;
                wr32(reply, rd32(in + 8));
                memcpy(reply + 4, in + 12, 4);  // the transaction
                if (step == 0) {
                    memset(reply + 8, 0x77, 8);  // the connection id
                    size = 16;
                } else {
                    connIdBack = in[0] == 0x77 && in[7] == 0x77;
                    askedFor = (n - 16) / 20;
                    for (size_t i = 0; i < askedFor; i++, size += 12) {
                        wr32(reply + size, 10 + i);     // seeders
                        wr32(reply + size + 4, 100);    // completed
                        wr32(reply + size + 8, 20 + i); // leechers
                    }
                }
                sendto(fd, reinterpret_cast<const char*>(reply), static_cast<int>(size), 0,
                       reinterpret_cast<sockaddr*>(&from), len);
            }
        });
        const std::string url = "udp://127.0.0.1:" + std::to_string(port) + "/announce";
        const bool answered = tracker_scrape(url.c_str(), hashes, 3, out, 5000, nullptr, nullptr);
        tracker.join();
        net_close(fd);
        REQUIRE(answered);
        CHECK(askedFor == 3);
        CHECK(connIdBack);
        for (int i = 0; i < 3; i++) {
            CHECK(out[i].seeders == 10 + i);
            CHECK(out[i].leechers == 20 + i);
            CHECK(out[i].downloads == 100);
        }
    }
    SUBCASE("UDP nobody answers: gives up in its time") {
        const uint64_t before = now_ms();
        CHECK(!tracker_scrape("udp://127.0.0.1:9/announce", hashes, 3, out, 800, nullptr, nullptr));
        CHECK(now_ms() - before < 2000);
        CHECK(!out[0].found);
    }
}

// --- the swarm side: MSE, PEX, accept, upload ---

namespace {

// An engine for `data` in <dir>/<name>: a seed of what is on disk, or a
// download. The test owns the thread that ticks it.
struct Engine {
    Parsed parsed;
    std::string outdir;
    torrent_t* t = nullptr;
    // `seed`: every piece is on disk, it only uploads. `port`: the one to
    // listen on, any when 0.
    Engine(const std::string& torrent, const fs::path& dir, torrent_options_t options = {},
           bool seed = false, uint16_t port = 0)
        : parsed(torrent), outdir(dir.generic_string()) {
        REQUIRE(parsed.ok);
        const std::vector<uint8_t> all((parsed.mi.num_pieces + 7) / 8, 0xFF);
        if (seed) {
            options.have_bitfield = all.data();
            options.have_bitfield_len = static_cast<uint32_t>(all.size());
        }
        t = torrent_create_ex(&parsed.mi, port, outdir.c_str(), &options);
        REQUIRE(t);
        if (seed) {
            torrent_set_upload_enabled(t, 1);
            torrent_enter_upload_only(t);
        }
    }
    ~Engine() {
        if (t) torrent_destroy(t);
    }
    Engine(const Engine&) = delete;
    const uint8_t* hash() const { return parsed.mi.info_hash; }
    uint16_t port() const { return torrent_listen_port(t); }
    // Ticks until `done` or `ms`; the last tick's result.
    int run(int ms, const std::function<bool(int)>& done = [](int r) { return r != 1; }) {
        const uint64_t deadline = now_ms() + static_cast<uint64_t>(ms);
        int r = 1;
        while (now_ms() < deadline) {
            r = torrent_tick(t);
            if (done(r)) break;
        }
        return r;
    }
    torrent_stat_t stat() const {
        torrent_stat_t s{};
        torrent_stat(t, &s);
        return s;
    }
};

// Ticks the engine on a thread of its own while the test talks to it; its
// stats once stopped.
struct Ticking {
    Engine& engine;
    std::atomic<bool> stop{false};
    std::thread thread;
    explicit Ticking(Engine& e) : engine(e), thread([this] {
        while (!stop) torrent_tick(engine.t);
    }) {}
    ~Ticking() { finish(); }
    torrent_stat_t finish() {
        stop = true;
        if (thread.joinable()) thread.join();
        return engine.stat();
    }
};

// Handshake, interest, unchoke, then one block: what a leecher does.
void leech(fx::Wire& wire, const uint8_t* hash, const std::vector<uint8_t>& data, uint32_t piece,
           bool mse) {
    const std::string hello = fx::Wire::handshake(hash, true);
    if (mse) {
        REQUIRE(wire.dialMse(hash, hello));
    } else {
        REQUIRE(wire.send(hello));
    }
    std::string theirs;
    REQUIRE(wire.read(68, theirs));
    CHECK(memcmp(theirs.data() + 28, hash, 20) == 0);
    std::string message;
    REQUIRE(wire.next(5, message));  // the bitfield: every piece
    CHECK(static_cast<uint8_t>(message[1]) == 0xF0);
    REQUIRE(wire.sendMessage("\x02"));  // interested
    REQUIRE(wire.next(1, message));     // unchoke
    REQUIRE(wire.request(piece, 0, 16384));
    REQUIRE(wire.next(7, message));
    REQUIRE(message.size() == 9 + 16384);
    CHECK(fx::Wire::rd32(message, 1) == piece);
    CHECK(fx::Wire::rd32(message, 5) == 0);
    CHECK(memcmp(message.data() + 9, data.data() + piece * kPiece, 16384) == 0);
}

const std::string kNoTracker = "http://127.0.0.1:9/announce";

}  // namespace

TEST_CASE("mse: RC4 and the key exchange give the known answers") {
    rc4_t rc4;
    rc4_init(&rc4, reinterpret_cast<const uint8_t*>("Key"), 3);
    uint8_t text[9];
    memcpy(text, "Plaintext", 9);
    rc4_crypt(&rc4, text, text, 9);
    const uint8_t expected[9] = {0xBB, 0xF3, 0x16, 0xE8, 0xD9, 0x40, 0xAF, 0x0A, 0xD3};
    CHECK(memcmp(text, expected, 9) == 0);

    // 2^1 mod P is 2, and both sides reach one secret.
    uint8_t one[MSE_DH_LEN] = {}, pub[MSE_DH_LEN];
    one[MSE_DH_LEN - 1] = 1;
    mse_dh_public(one, pub);
    uint8_t two[MSE_DH_LEN] = {};
    two[MSE_DH_LEN - 1] = 2;
    CHECK(memcmp(pub, two, MSE_DH_LEN) == 0);
    uint8_t a[MSE_DH_LEN], b[MSE_DH_LEN], pubA[MSE_DH_LEN], pubB[MSE_DH_LEN], sa[MSE_DH_LEN], sb[MSE_DH_LEN];
    mse_dh_private(a);
    mse_dh_private(b);
    mse_dh_public(a, pubA);
    mse_dh_public(b, pubB);
    mse_dh_secret(a, pubB, sa);
    mse_dh_secret(b, pubA, sb);
    CHECK(memcmp(sa, sb, MSE_DH_LEN) == 0);
    CHECK(memcmp(pubA, pubB, MSE_DH_LEN) != 0);
}

TEST_CASE("mse: the engine dials in RC4, and again in the clear to a peer without it") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::Swarm swarm(data, kPiece);
    const std::string torrent = fx::torrent(data, "game.iso", kPiece, swarm.announceUrl());
    const fs::path dir = fx::freshDir("equinox-torrent-mse-out");
    Engine engine(torrent, dir);

    SUBCASE("a seed that requires MSE") {
        swarm.setEncryption(fx::Swarm::Encryption::Require, engine.hash());
        CHECK(engine.run(10000) == 0);
        CHECK(swarm.mseSessions() >= 1);
        CHECK(swarm.seedConnections().size() == 1);
    }
    SUBCASE("a seed that takes either: MSE") {
        swarm.setEncryption(fx::Swarm::Encryption::Accept, engine.hash());
        CHECK(engine.run(10000) == 0);
        CHECK(swarm.mseSessions() == 1);
    }
    SUBCASE("a seed without MSE: closed, then dialed in the clear at once") {
        CHECK(engine.run(10000) == 0);
        CHECK(swarm.mseSessions() == 0);
        const std::vector<int64_t> connections = swarm.seedConnections();
        REQUIRE(connections.size() == 2);
        CHECK(connections[1] - connections[0] < 1000);  // not blocked for it
    }
    CHECK(fx::readFile(dir / "game.iso") == data);
    torrent_debug_loopback_peers(0);
}

TEST_CASE("accept: a peer that dials in RC4 or in the clear downloads from the seed's disk") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-accept");
    fx::writeFile(dir / "game.iso", data.data(), data.size());
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir, {}, true);
    REQUIRE(engine.port() != 0);
    for (const bool mse : {true, false}) {
        CAPTURE(mse);
        Ticking ticking(engine);
        fx::Wire wire(fx::Wire::dial(engine.port()));
        REQUIRE(wire.open());
        leech(wire, engine.hash(), data, 2, mse);
        CHECK(wire.encrypted() == mse);
        const torrent_stat_t s = ticking.finish();
        CHECK(s.uploaded >= 16384);
        CHECK(s.available_pieces == 4);
    }
    torrent_debug_loopback_peers(0);
}

TEST_CASE("upload: four peers unchoked at a time; a slot that frees goes to the next") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-slots");
    fx::writeFile(dir / "game.iso", data.data(), data.size());
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir, {}, true);
    Ticking ticking(engine);
    std::vector<std::unique_ptr<fx::Wire>> wires;
    for (int i = 0; i < 5; i++) {
        wires.push_back(std::make_unique<fx::Wire>(fx::Wire::dial(engine.port())));
        REQUIRE(wires.back()->open());
        REQUIRE(wires.back()->send(fx::Wire::handshake(engine.hash(), false, static_cast<char>('a' + i))));
        std::string message;
        REQUIRE(wires.back()->read(68, message));  // its handshake, then the bitfield
        REQUIRE(wires.back()->next(5, message));
        REQUIRE(wires.back()->sendMessage("\x02"));
        // One at a time: the first four come first.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::vector<bool> unchoked(5, false);
    for (int i = 0; i < 5; i++) {
        std::string message;
        unchoked[i] = wires[i]->next(1, message, 1500);
    }
    CHECK(std::count(unchoked.begin(), unchoked.end(), true) == 4);
    const auto waiting = std::find(unchoked.begin(), unchoked.end(), false) - unchoked.begin();
    REQUIRE(waiting < 5);
    // One of the four loses interest: the one that waited gets its slot.
    const size_t leaving = waiting == 0 ? 1 : 0;
    REQUIRE(wires[leaving]->sendMessage("\x03"));
    std::string message;
    CHECK(wires[waiting]->next(1, message, 3000));
    ticking.finish();
    torrent_debug_loopback_peers(0);
}

TEST_CASE("upload: a verified piece that never reaches the card is served from RAM") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::Swarm swarm(data, kPiece);
    const fs::path dir = fx::freshDir("equinox-torrent-seed-cache");
    storage_file_config_t sink{};
    sink.mode = STORAGE_FILE_SINK;
    sink.sink = [](void*, uint32_t, int64_t, const uint8_t*, size_t) { return 1; };
    torrent_options_t options{};
    options.files = &sink;
    Engine engine(fx::torrent(data, "game.iso", kPiece, swarm.announceUrl()), dir, options);
    torrent_set_upload_enabled(engine.t, 1);
    torrent_set_seed_cache_limit(engine.t, 8 * kPiece);
    REQUIRE(engine.run(10000) == 0);
    CHECK_FALSE(fs::exists(dir / "game.iso"));
    CHECK(engine.stat().seed_cache_bytes == 4 * kPiece);

    torrent_enter_upload_only(engine.t);
    Ticking ticking(engine);
    fx::Wire wire(fx::Wire::dial(engine.port()));
    REQUIRE(wire.open());
    leech(wire, engine.hash(), data, 1, false);
    const torrent_stat_t s = ticking.finish();
    CHECK(s.uploaded >= 16384);
    CHECK(s.available_pieces == 4);
    torrent_debug_loopback_peers(0);
}

TEST_CASE("pex: the peers a peer names are dialed, and it is told of the others") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::Swarm swarm(data, kPiece);  // its tracker is not in the torrent
    const fs::path dir = fx::freshDir("equinox-torrent-pex");
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir);
    uint16_t port = 0;
    const socket_t listener = fx::Swarm::listener(port);
    REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
    {
        Ticking ticking(engine);
        fx::Wire wire(fx::Wire::accept(listener, 3000));
        REQUIRE(wire.open());
        REQUIRE(wire.answer(engine.hash()));
        CHECK(wire.encrypted());  // the engine dials in MSE first
        std::string theirs;
        REQUIRE(wire.read(68, theirs));
        CHECK((theirs[25] & 0x10) != 0);
        REQUIRE(wire.send(fx::Wire::handshake(engine.hash(), true)));
        std::string message;
        REQUIRE(wire.next(20, message));  // its extension handshake
        CHECK(message.find("6:ut_pexi1e") != std::string::npos);
        REQUIRE(wire.sendExtended(0, "d1:md6:ut_pexi7eee"));
        const std::string seed = std::string("\x7f\x00\x00\x01", 4) +
                                 static_cast<char>(swarm.seedPort() >> 8) +
                                 static_cast<char>(swarm.seedPort() & 0xFF);
        REQUIRE(wire.sendExtended(1, "d5:added6:" + seed + "7:added.f1:\x02" "e"));
        // The seed it heard of is dialed, and this peer hears of it: only of it.
        REQUIRE(wire.next(20, message, 10000));
        CHECK(static_cast<uint8_t>(message[1]) == 7);
        CHECK(message.substr(2) == "d5:added6:" + seed + "7:added.f1:" + std::string(1, '\0') + "e");
        CHECK(swarm.seedConnections().size() >= 1);
        ticking.finish();
    }
    net_close(listener);
    torrent_debug_loopback_peers(0);
}

TEST_CASE("retry: a peer that failed is dialed again once unblocked, three times at most") {
    torrent_debug_loopback_peers(1);
    torrent_debug_blocklist_ms(200);
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-retry");
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir);
    uint16_t port = 0;
    const socket_t listener = fx::Swarm::listener(port);
    REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
    int connections = 0;
    {
        Ticking ticking(engine);
        // Each one is closed at once: in MSE, then in the clear, then blocked.
        const uint64_t until = now_ms() + 6500;
        while (now_ms() < until) {
            fx::Wire wire(fx::Wire::accept(listener, 100));
            if (!wire.open()) continue;
            connections++;
            std::string first;
            CHECK(wire.read(1, first, 1000));  // MSE's pubA or the handshake
        }
        ticking.finish();
    }
    CHECK(connections == 2 * (1 + 3));
    net_close(listener);
    torrent_debug_blocklist_ms(0);
    torrent_debug_loopback_peers(0);
}

TEST_CASE("accept: peers that dial in count against the cap") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-cap");
    fx::writeFile(dir / "game.iso", data.data(), data.size());
    torrent_options_t options{};
    options.max_peers = 2;
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir, options, true);
    Ticking ticking(engine);
    std::vector<std::unique_ptr<fx::Wire>> wires;
    std::vector<bool> answered;
    for (int i = 0; i < 3; i++) {
        wires.push_back(std::make_unique<fx::Wire>(fx::Wire::dial(engine.port())));
        REQUIRE(wires.back()->open());
        REQUIRE(wires.back()->send(fx::Wire::handshake(engine.hash(), false, static_cast<char>('a' + i))));
        std::string theirs;
        answered.push_back(wires.back()->read(68, theirs, 1500));
    }
    CHECK(answered == std::vector<bool>{true, true, false});
    ticking.finish();
    torrent_debug_loopback_peers(0);
}

TEST_CASE("upload: asking for a piece that left the seed cache is refused, not punished") {
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::Swarm swarm(data, kPiece);
    const fs::path dir = fx::freshDir("equinox-torrent-evicted");
    storage_file_config_t sink{};
    sink.mode = STORAGE_FILE_SINK;
    sink.sink = [](void*, uint32_t, int64_t, const uint8_t*, size_t) { return 1; };
    torrent_options_t options{};
    options.files = &sink;
    Engine engine(fx::torrent(data, "game.iso", kPiece, swarm.announceUrl()), dir, options);
    torrent_set_upload_enabled(engine.t, 1);
    torrent_set_seed_cache_limit(engine.t, kPiece);  // one piece: the others were evicted
    REQUIRE(engine.run(10000) == 0);
    torrent_enter_upload_only(engine.t);
    CHECK(engine.stat().available_pieces == 1);
    Ticking ticking(engine);
    fx::Wire wire(fx::Wire::dial(engine.port()));
    REQUIRE(wire.open());
    REQUIRE(wire.send(fx::Wire::handshake(engine.hash(), false)));
    std::string message;
    REQUIRE(wire.read(68, message));
    REQUIRE(wire.next(5, message));
    REQUIRE(wire.sendMessage("\x02"));
    REQUIRE(wire.next(1, message));
    // Five times each piece, twenty times past the cache; then the one kept.
    for (int round = 0; round < 5; round++)
        for (uint32_t piece = 0; piece < 4; piece++) REQUIRE(wire.request(piece, 0, 4096));
    REQUIRE(wire.next(7, message));
    CHECK(memcmp(message.data() + 9, data.data() + fx::Wire::rd32(message, 1) * kPiece, 4096) == 0);
    ticking.finish();
    torrent_debug_loopback_peers(0);
}

// --- uTP ---

namespace {

// What the engines log, for the tests that look at how a peer connected.
std::mutex g_logMutex;
std::vector<std::string> g_log;

void captureLog(const char* line) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_log.emplace_back(line);
}

bool logged(const std::string& text) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    return std::any_of(g_log.begin(), g_log.end(),
                       [&](const std::string& line) { return line.find(text) != std::string::npos; });
}

// All that was logged, for the report of a failed check.
std::string logText() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    std::string all;
    for (const std::string& line : g_log) all += line;
    return all;
}

// Set for one test, undone even when a REQUIRE ends it early.
struct LoopbackPeers {
    LoopbackPeers() { torrent_debug_loopback_peers(1); }
    ~LoopbackPeers() { torrent_debug_loopback_peers(0); }
};
struct CapturedLog {
    CapturedLog() {
        {
            std::lock_guard<std::mutex> lock(g_logMutex);
            g_log.clear();
        }
        log_set_sink(captureLog);
    }
    ~CapturedLog() { log_set_sink(nullptr); }
};

bool udpFree(uint16_t port) {
    const socket_t fd = net_udp_socket(port);
    if (fd == INVALID_SOCK) return false;
    net_close(fd);
    return true;
}

// A TCP port that is bound and does not listen: an engine cannot listen on
// it, and a dial to it is refused. UDP is free on the same number, which a
// free TCP port does not promise (Windows CI runners hold some).
socket_t reserveTcpPort(uint16_t& port) {
    for (int attempt = 0; attempt < 64; attempt++) {
        const socket_t fd = static_cast<socket_t>(socket(AF_INET, SOCK_STREAM, 0));
#ifdef _WIN32
        // Else the engine's SO_REUSEADDR binds the port anyway.
        const int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            net_close(fd);
            return INVALID_SOCK;
        }
        port = net_local_port(fd);
        if (udpFree(port)) return fd;
        net_close(fd);
    }
    return INVALID_SOCK;
}

// A port free for both TCP and UDP, for an engine to take.
uint16_t freePort() {
    uint16_t port = 0;
    const socket_t fd = reserveTcpPort(port);
    if (fd == INVALID_SOCK) return 0;
    net_close(fd);
    return port;
}

// One remote peer over uTP, in the clear: a libutp context and a UDP socket
// of its own. It dials, or takes the connections made to its port. The test
// pumps it, and the engine with it on the same thread.
class UtpPeer {
  public:
    struct Listen {};
    // Dials 127.0.0.1:port.
    explicit UtpPeer(uint16_t port) {
        open(0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        socket_ = utp_create_socket(ctx_);
        REQUIRE(socket_);
        utp_connect(socket_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    }
    // Takes the connections to UDP `port`, the last one replacing the others.
    UtpPeer(Listen, uint16_t port) {
        open(port);
        utp_set_callback(ctx_, UTP_ON_ACCEPT, [](utp_callback_arguments* a) -> uint64 {
            auto* self = static_cast<UtpPeer*>(utp_context_get_userdata(a->context));
            self->socket_ = a->socket;
            self->accepted_++;
            self->in_.clear();
            return 0;
        });
    }
    UtpPeer(const UtpPeer&) = delete;
    UtpPeer& operator=(const UtpPeer&) = delete;
    ~UtpPeer() {
        close();
        utp_destroy(ctx_);
        net_close(fd_);
    }

    bool connected() const { return connected_; }
    int accepted() const { return accepted_; }
    const std::string& received() const { return in_; }
    bool send(std::string bytes) {
        return socket_ && utp_write(socket_, &bytes[0], bytes.size()) == static_cast<ssize_t>(bytes.size());
    }
    void close() {
        if (socket_) utp_close(socket_);
        socket_ = nullptr;
    }

    // Runs both sides until `done`; false after `ms`.
    bool pump(int ms, const std::function<bool()>& done, torrent_t* engine) {
        const uint64_t deadline = now_ms() + static_cast<uint64_t>(ms);
        while (!done()) {
            if (now_ms() >= deadline) return false;
            torrent_tick(engine);
            uint8_t buf[2048];
            sockaddr_in from{};
            socklen_t size = sizeof(from);
            int n;
            while ((n = static_cast<int>(recvfrom(fd_, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                                  reinterpret_cast<sockaddr*>(&from), &size))) > 0) {
                utp_process_udp(ctx_, buf, static_cast<size_t>(n), reinterpret_cast<sockaddr*>(&from), size);
                size = sizeof(from);
            }
            utp_issue_deferred_acks(ctx_);
            utp_check_timeouts(ctx_);
        }
        return true;
    }

  private:
    void open(uint16_t port) {
        fd_ = net_udp_socket(port);
        REQUIRE(fd_ != INVALID_SOCK);
        ctx_ = utp_init(2);
        REQUIRE(ctx_);
        utp_context_set_userdata(ctx_, this);
        utp_set_callback(ctx_, UTP_SENDTO, [](utp_callback_arguments* a) -> uint64 {
            auto* self = static_cast<UtpPeer*>(utp_context_get_userdata(a->context));
            sendto(self->fd_, reinterpret_cast<const char*>(a->buf), static_cast<int>(a->len), 0, a->address,
                   a->address_len);
            return 0;
        });
        utp_set_callback(ctx_, UTP_ON_READ, [](utp_callback_arguments* a) -> uint64 {
            auto* self = static_cast<UtpPeer*>(utp_context_get_userdata(a->context));
            if (a->socket == self->socket_) self->in_.append(reinterpret_cast<const char*>(a->buf), a->len);
            utp_read_drained(a->socket);
            return 0;
        });
        utp_set_callback(ctx_, UTP_ON_STATE_CHANGE, [](utp_callback_arguments* a) -> uint64 {
            auto* self = static_cast<UtpPeer*>(utp_context_get_userdata(a->context));
            if (a->socket != self->socket_) return 0;
            if (a->state == UTP_STATE_CONNECT) self->connected_ = true;
            if (a->state == UTP_STATE_DESTROYING) self->socket_ = nullptr;
            return 0;
        });
    }

    socket_t fd_ = INVALID_SOCK;
    utp_context* ctx_ = nullptr;
    utp_socket* socket_ = nullptr;
    bool connected_ = false;
    int accepted_ = 0;
    std::string in_;
};

bool isHandshake(const std::string& bytes) {
    return bytes.size() >= 20 && bytes.compare(0, 20, "\x13" "BitTorrent protocol") == 0;
}

}  // namespace

TEST_CASE("utp: a seed TCP cannot reach is dialed over uTP, in MSE both ways") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string torrent = fx::torrent(data, "game.iso", kPiece, kNoTracker);
    const fs::path seedDir = fx::freshDir("equinox-torrent-utp-seed");
    fx::writeFile(seedDir / "game.iso", data.data(), data.size());
    const fs::path dir = fx::freshDir("equinox-torrent-utp-out");
    uint16_t port = 0;
    const socket_t taken = reserveTcpPort(port);
    REQUIRE(taken != INVALID_SOCK);
    {
        CapturedLog log;
        // The seed cannot listen on TCP: only its UDP socket has the port.
        Engine seed(torrent, seedDir, {}, true, port);
        CHECK(seed.port() == 0);
        Engine engine(torrent, dir);
        REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
        // One thread for both, as libutp is used in the engine.
        const uint64_t deadline = now_ms() + 20000;
        int r = 1;
        while (r == 1 && now_ms() < deadline) {
            torrent_tick(seed.t);
            r = torrent_tick(engine.t);
        }
        INFO(logText());
        CHECK(r == 0);
        CHECK(logged("via=utp-mse incoming=0"));  // the downloader dialed
        CHECK(logged("via=utp-mse incoming=1"));  // the seed took it
    }
    CHECK(fx::readFile(dir / "game.iso") == data);
    net_close(taken);
}

TEST_CASE("utp: a peer that drops MSE is dialed again in the clear, over uTP") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-utp-plain");
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir);
    uint16_t port = 0;
    const socket_t taken = reserveTcpPort(port);
    REQUIRE(taken != INVALID_SOCK);
    {
        UtpPeer remote(UtpPeer::Listen{}, port);
        REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
        // TCP is refused; over uTP the engine starts MSE, which this peer drops.
        REQUIRE(remote.pump(10000, [&] { return remote.accepted() == 1 && remote.received().size() >= 20; },
                            engine.t));
        CHECK_FALSE(isHandshake(remote.received()));
        remote.close();
        // At once, over uTP again: a plain handshake.
        REQUIRE(remote.pump(5000, [&] { return remote.accepted() == 2 && remote.received().size() >= 20; },
                            engine.t));
        CHECK(isHandshake(remote.received()));
    }
    net_close(taken);
}

TEST_CASE("utp: peers that dial in over uTP count against the same cap as TCP") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-utp-cap");
    fx::writeFile(dir / "game.iso", data.data(), data.size());
    torrent_options_t options{};
    options.max_peers = 1;
    CapturedLog log;
    const uint16_t port = freePort();
    REQUIRE(port != 0);
    // TCP and UDP on the same port: a uTP peer dials the port TCP listens on.
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir, options, true, port);
    REQUIRE(engine.port() == port);
    INFO(logText());
    auto tcp = std::make_unique<fx::Wire>(fx::Wire::dial(engine.port()));
    REQUIRE(tcp->open());
    {
        Ticking ticking(engine);
        REQUIRE(tcp->send(fx::Wire::handshake(engine.hash(), false, 't')));
        std::string theirs;
        REQUIRE(tcp->read(68, theirs));
        ticking.finish();
    }
    {
        // The one slot is the TCP peer's: no answer over uTP.
        UtpPeer refused(engine.port());
        CHECK_FALSE(refused.pump(2000, [&] { return refused.connected(); }, engine.t));
    }
    // It leaves: a peer over uTP gets the slot and the seed's handshake.
    tcp.reset();
    engine.run(300, [](int) { return false; });
    UtpPeer dialer(engine.port());
    REQUIRE(dialer.pump(5000, [&] { return dialer.connected(); }, engine.t));
    REQUIRE(dialer.send(fx::Wire::handshake(engine.hash(), false, 'u')));
    REQUIRE(dialer.pump(3000, [&] { return dialer.received().size() >= 68; }, engine.t));
    CHECK(memcmp(dialer.received().data() + 28, engine.hash(), 20) == 0);
}

// --- After a console sleep ---

namespace {

// A peer gets in to the seed on `port`, over TCP and over uTP.
void peersGetIn(Engine& engine, uint16_t port) {
    REQUIRE(engine.port() == port);
    auto tcp = std::make_unique<fx::Wire>(fx::Wire::dial(port));
    REQUIRE(tcp->open());
    {
        Ticking ticking(engine);
        REQUIRE(tcp->send(fx::Wire::handshake(engine.hash(), false, 't')));
        std::string theirs;
        REQUIRE(tcp->read(68, theirs));
        CHECK(memcmp(theirs.data() + 28, engine.hash(), 20) == 0);
        ticking.finish();
    }
    UtpPeer dialer(port);
    CHECK(dialer.pump(5000, [&] { return dialer.connected(); }, engine.t));
}

}  // namespace

TEST_CASE("sleep: a tick gap opens the sockets again on the same port, and peers get in") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-sleep-gap");
    fx::writeFile(dir / "game.iso", data.data(), data.size());
    CapturedLog log;
    const uint16_t port = freePort();
    REQUIRE(port != 0);
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir, {}, true, port);
    engine.run(50, [](int) { return false; });
    torrent_debug_tick_gap(engine.t, 20000);
    engine.run(50, [](int) { return false; });
    INFO(logText());
    CHECK(logged("no tick for 20 s"));
    const std::string ports = "uTP UDP " + std::to_string(port) + " ok, TCP " + std::to_string(port) + " ok";
    CHECK(logged("sockets opened again: " + ports));
    peersGetIn(engine, port);
}

TEST_CASE("sleep: sockets that died under the engine are opened again, with no busy loop") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-sleep-dead");
    fx::writeFile(dir / "game.iso", data.data(), data.size());
    CapturedLog log;
    const uint16_t port = freePort();
    REQUIRE(port != 0);
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir, {}, true, port);
    engine.run(50, [](int) { return false; });
    torrent_debug_break_sockets(engine.t);
    // Each tick waits up to 10 ms in poll; on a dead socket poll returns at
    // once, and a loop that does not drop it turns thousands of times.
    int ticks = 0;
    engine.run(300, [&](int) {
        ticks++;
        return false;
    });
    INFO(logText());
    CHECK(ticks < 200);
    CHECK(logged("sockets opened again: uTP UDP " + std::to_string(port) + " ok"));
    peersGetIn(engine, port);
}

TEST_CASE("sleep: uTP dials that hang do not keep a TCP seed waiting") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string torrent = fx::torrent(data, "game.iso", kPiece, kNoTracker);
    const fs::path seedDir = fx::freshDir("equinox-torrent-sleep-seed");
    fx::writeFile(seedDir / "game.iso", data.data(), data.size());
    const fs::path dir = fx::freshDir("equinox-torrent-sleep-out");
    CapturedLog log;
    std::vector<socket_t> held;
    {
        Engine seed(torrent, seedDir, {}, true);
        REQUIRE(seed.port() != 0);
        Engine engine(torrent, dir);
        // Twelve peers that refuse TCP and take uTP SYNs without an answer:
        // each turns into a uTP dial that hangs for 9.5 s, as after the sleep.
        for (int i = 0; i < 12; i++) {
            uint16_t port = 0;
            const socket_t tcp = reserveTcpPort(port);
            REQUIRE(tcp != INVALID_SOCK);
            held.push_back(tcp);
            const socket_t udp = net_udp_socket(port);
            REQUIRE(udp != INVALID_SOCK);
            held.push_back(udp);
            REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
        }
        engine.run(2500, [](int) { return false; });
        REQUIRE(logged("next=utp"));
        REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(seed.port())) == 1);
        // Well inside the 9.5 s the uTP dials hang.
        const uint64_t deadline = now_ms() + 5000;
        int r = 1;
        while (r == 1 && now_ms() < deadline) {
            torrent_tick(seed.t);
            r = torrent_tick(engine.t);
        }
        INFO(logText());
        CHECK(r == 0);
    }
    for (socket_t fd : held) net_close(fd);
    CHECK(fx::readFile(dir / "game.iso") == data);
}

namespace {

// The engine's dials to `listener`: each is taken, and closed at once when
// `close`; the count goes up by one each.
struct Dialed {
    socket_t listener;
    bool close;
    int count = 0;
    std::vector<socket_t> held;
    Dialed(uint16_t port, bool closeThem) : listener(net_tcp_listen(port, 8)), close(closeThem) {}
    ~Dialed() {
        for (socket_t fd : held) net_close(fd);
        if (listener != INVALID_SOCK) net_close(listener);
    }
    bool take() {
        sockaddr_in from{};
        const socket_t fd = net_accept(listener, &from);
        if (fd == INVALID_SOCK) return false;
        count++;
        if (close)
            net_close(fd);
        else
            held.push_back(fd);
        return true;
    }
};

struct NoPeersResetMs {
    explicit NoPeersResetMs(uint32_t ms) { torrent_debug_no_peers_reset_ms(ms); }
    ~NoPeersResetMs() { torrent_debug_no_peers_reset_ms(0); }
};

}  // namespace

TEST_CASE("sleep: after a tick gap, a peer blocked around the sleep is dialed again") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-sleep-unblock");
    CapturedLog log;
    const uint16_t port = freePort();
    REQUIRE(port != 0);
    Dialed peer(port, true);
    REQUIRE(peer.listener != INVALID_SOCK);
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir);
    REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
    // Closed at once: the encrypted dial fails, then the one in the clear,
    // and the peer is blocked, as when the network went down.
    engine.run(5000, [&](int) {
        peer.take();
        return logged("next=blocked");
    });
    REQUIRE(logged("next=blocked"));
    engine.run(500, [&](int) {
        peer.take();
        return false;
    });
    const int before = peer.count;
    CHECK(before >= 1);
    torrent_debug_tick_gap(engine.t, 20000);
    engine.run(3000, [&](int) {
        peer.take();
        return peer.count > before;
    });
    INFO(logText());
    CHECK(logged("no tick for 20 s"));
    CHECK(logged("[net] resume reset (tick gap)"));
    CHECK(logged("1 unblocked"));
    CHECK(peer.count > before);
}

TEST_CASE("sleep: the resume closes the peers and the dead sockets, and dials the peers again") {
    LoopbackPeers loopback;
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-sleep-resume");
    CapturedLog log;
    const uint16_t port = freePort();
    REQUIRE(port != 0);
    Dialed peer(port, false);
    REQUIRE(peer.listener != INVALID_SOCK);
    Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir);
    const uint16_t listen = engine.port();
    REQUIRE(listen != 0);
    REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
    // Taken and left without an answer: the dial waits on its handshake.
    engine.run(3000, [&](int) {
        peer.take();
        return peer.count >= 1;
    });
    REQUIRE(peer.count == 1);
    REQUIRE(engine.stat().num_peers == 1);
    torrent_debug_break_sockets(engine.t);
    torrent_network_reset(engine.t);
    engine.run(3000, [&](int) {
        peer.take();
        return peer.count >= 2 && logged("sockets opened again");
    });
    INFO(logText());
    CHECK(logged("[net] resume reset (resume): 1 peers closed"));
    CHECK(peer.count >= 2);
    CHECK(logged("sockets opened again: uTP UDP " + std::to_string(listen) + " ok, TCP " +
                 std::to_string(listen) + " ok"));
    CHECK(engine.port() == listen);
    CHECK(logged("next=reset"));
    CHECK_FALSE(logged("next=blocked"));
    CHECK_FALSE(logged("next=plain"));  // queued again as it was, with MSE
}

TEST_CASE("sleep: peers queued and none connected for a while lift the recent blocks") {
    LoopbackPeers loopback;
    NoPeersResetMs soon(1000);
    const std::vector<uint8_t> data = fx::payload(kSize);
    const fs::path dir = fx::freshDir("equinox-torrent-sleep-watchdog");
    CapturedLog log;
    std::vector<socket_t> held;
    {
        Engine engine(fx::torrent(data, "game.iso", kPiece, kNoTracker), dir);
        // Twelve peers that refuse TCP and take uTP SYNs without an answer:
        // four uTP dials hang, the others wait in the queue.
        for (int i = 0; i < 12; i++) {
            uint16_t port = 0;
            const socket_t tcp = reserveTcpPort(port);
            REQUIRE(tcp != INVALID_SOCK);
            held.push_back(tcp);
            const socket_t udp = net_udp_socket(port);
            REQUIRE(udp != INVALID_SOCK);
            held.push_back(udp);
            REQUIRE(torrent_add_peer(engine.t, htonl(INADDR_LOOPBACK), htons(port)) == 1);
        }
        engine.run(4000, [](int) { return logged("[net] resume reset (no peers)"); });
        INFO(logText());
        CHECK(logged("queued and none connected for"));
        CHECK(logged("[net] resume reset (no peers): 0 peers closed"));
        // Not the network's fault for sure: dials, sockets and tracker stay.
        CHECK_FALSE(logged("next=reset"));
        CHECK_FALSE(logged("sockets opened again"));
    }
    for (socket_t fd : held) net_close(fd);
}
