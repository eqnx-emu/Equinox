// The shared DHT engine (app/src/torrent/core/dht.c over jech's dht.c),
// against one fake DHT node on this machine: it answers ping and get_peers
// (with the peers a test gives it) and records the announces. jech ignores
// nodes on 127.0.0.0/8, so the node listens on the machine's own address;
// without one (no network at all) the tests that need it say so and pass.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "torrent_fixtures.hpp"
#include "torrent_swarm.hpp"

extern "C" {
#include "torrent/core/net.h"
}
#include "torrent/core/dht.h"
#include "torrent/core/magnet.h"
#include "torrent/core/metadata_fetch.h"
#include "torrent/core/metainfo.h"
#include "torrent/core/sha1.h"
#include "torrent/core/torrent.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fx = torrent_fixtures;

namespace {

using Clock = std::chrono::steady_clock;

bool waitFor(const std::function<bool()>& done, int ms) {
    const auto until = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < until) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

std::string hexOf(const uint8_t hash[20]) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 20; i++) {
        out += digits[hash[i] >> 4];
        out += digits[hash[i] & 15];
    }
    return out;
}

std::string compact(uint32_t hostIp, uint16_t port) {
    const uint32_t ip = htonl(hostIp);
    const uint16_t p = htons(port);
    std::string out(6, '\0');
    memcpy(&out[0], &ip, 4);
    memcpy(&out[4], &p, 2);
    return out;
}

// This machine's IPv4 address toward the rest of the network, host order; 0
// when there is none. A UDP connect sends nothing: it only picks the route.
uint32_t localAddress() {
    net_init();
    const socket_t fd = static_cast<socket_t>(socket(AF_INET, SOCK_DGRAM, 0));
    if (fd == INVALID_SOCK) return 0;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    to.sin_addr.s_addr = htonl(0xC0000201);  // 192.0.2.1, TEST-NET-1
    uint32_t ip = 0;
    if (connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0) {
        sockaddr_in me{};
        socklen_t len = sizeof(me);
        if (getsockname(fd, reinterpret_cast<sockaddr*>(&me), &len) == 0) ip = ntohl(me.sin_addr.s_addr);
    }
    net_close(fd);
    const uint32_t first = ip >> 24;
    return first == 0 || first == 127 || first >= 224 ? 0 : ip;
}

// One DHT node: KRPC over UDP, the few messages jech sends a node.
class FakeNode {
  public:
    explicit FakeNode(uint32_t hostIp) {
        fd_ = static_cast<socket_t>(socket(AF_INET, SOCK_DGRAM, 0));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(hostIp);
        REQUIRE(bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        address_ = addr;
        address_.sin_port = htons(net_local_port(fd_));
        for (int i = 0; i < 20; i++) id_[i] = static_cast<char>(0xA0 + i);
        thread_ = std::thread([this] { run(); });
    }
    ~FakeNode() {
        stop_ = true;
        thread_.join();
        net_close(fd_);
    }
    const sockaddr_in& address() const { return address_; }
    // The peers get_peers answers with, compact.
    void setPeers(std::vector<std::string> peers) {
        std::lock_guard<std::mutex> lock(mutex_);
        peers_ = std::move(peers);
    }
    int pings() const { return pings_; }
    int getPeers() const { return getPeers_; }
    std::vector<std::string> askedHashes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return asked_;
    }
    std::vector<int> announcedPorts() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return announced_;
    }
    int datagrams() const { return datagrams_; }

  private:
    // The bencoded string after `key` (itself bencoded, "1:t"), or empty.
    static std::string field(const std::string& in, const std::string& key) {
        const size_t at = in.find(key);
        if (at == std::string::npos) return {};
        size_t i = at + key.size();
        size_t len = 0;
        while (i < in.size() && in[i] >= '0' && in[i] <= '9') len = len * 10 + static_cast<size_t>(in[i++] - '0');
        if (i >= in.size() || in[i] != ':' || i + 1 + len > in.size()) return {};
        return in.substr(i + 1, len);
    }

    std::string reply(const std::string& tid, const std::string& body) const {
        return "d1:rd2:id" + fx::str(std::string(id_, 20)) + body + "e1:t" + fx::str(tid) + "1:y1:re";
    }

    void run() {
        char buf[2048];
        while (!stop_) {
            pollfd p{static_cast<decltype(pollfd::fd)>(fd_), POLLIN, 0};
            if (poll(&p, 1, 50) <= 0) continue;
            sockaddr_in from{};
            socklen_t fromLen = sizeof(from);
            const int n = static_cast<int>(
                recvfrom(fd_, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen));
            if (n <= 0) continue;
            datagrams_++;
            const std::string in(buf, static_cast<size_t>(n));
            const std::string tid = field(in, "1:t");
            const std::string query = field(in, "1:q");
            std::string out;
            if (query == "ping") {
                pings_++;
                out = reply(tid, "");
            } else if (query == "find_node") {
                out = reply(tid, "5:nodes0:");
            } else if (query == "get_peers") {
                getPeers_++;
                std::string values;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    asked_.push_back(field(in, "9:info_hash"));
                    for (const std::string& peer : peers_) values += fx::str(peer);
                }
                out = reply(tid, "5:token" + fx::str("tokn") + (values.empty() ? "" : "6:valuesl" + values + "e"));
            } else if (query == "announce_peer") {
                const size_t at = in.find("4:porti");
                int port = -1;
                if (at != std::string::npos) port = std::atoi(in.c_str() + at + 7);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    announced_.push_back(port);
                }
                out = reply(tid, "");
            }
            if (!out.empty())
                sendto(fd_, out.data(), static_cast<int>(out.size()), 0, reinterpret_cast<sockaddr*>(&from), fromLen);
        }
    }

    socket_t fd_ = INVALID_SOCK;
    sockaddr_in address_{};
    char id_[20];
    std::thread thread_;
    std::atomic<bool> stop_{false};
    mutable std::mutex mutex_;
    std::vector<std::string> peers_, asked_;
    std::vector<int> announced_;
    std::atomic<int> pings_{0}, getPeers_{0}, datagrams_{0};
};

// The engine with the fake node as its only router; off again at the end.
struct Engine {
    explicit Engine(const FakeNode& node) {
        dht_engine_set_enabled(1);
        dht_engine_set_idle_grace_ms(0);
        dht_engine_set_cache_path(nullptr);
        dht_engine_set_bootstrap(&node.address(), 1);
    }
    ~Engine() {
        CHECK(dht_engine_shutdown() == 1);
        dht_engine_set_bootstrap(nullptr, 0);
        dht_engine_set_cache_path(nullptr);
        dht_engine_set_enabled(0);
    }
};

std::vector<std::string> drain(dht_session_t* s) {
    std::vector<std::string> out;
    uint8_t found[32][6];
    const int n = dht_session_poll(s, found, 32);
    for (int i = 0; i < n; i++) out.emplace_back(reinterpret_cast<const char*>(found[i]), 6);
    return out;
}

bool portFree(uint16_t port) {
    const socket_t fd = net_udp_socket(port);
    if (fd == INVALID_SOCK) return false;
    net_close(fd);
    return true;
}

// The last detach stops the engine from a helper thread: soon, not inline.
bool stopsSoon() {
    return waitFor([] { return dht_shared_running() == 0; }, 1500);
}

dht_engine_debug_stats_t stats() {
    dht_engine_debug_stats_t out{};
    dht_engine_debug_stats(&out);
    return out;
}

int goodNodes() {
    int good = 0, dubious = 0;
    dht_shared_nodes(&good, &dubious);
    return good;
}

#define NEED_NETWORK(ip)                                                         \
    const uint32_t ip = localAddress();                                          \
    if (ip == 0) {                                                               \
        MESSAGE("no IPv4 address other than loopback: the DHT node test is skipped"); \
        return;                                                                  \
    }

}  // namespace

TEST_CASE("dht: off in the test build until a test turns it on") {
    uint8_t hash[20] = {1};
    CHECK(dht_attach(hash, 6881) == nullptr);
    CHECK(dht_shared_running() == 0);
}

TEST_CASE("dht: the node cache file, there and back") {
    const std::filesystem::path dir = fx::freshDir("eqnx_dht_cache");
    const std::string path = (dir / "dht.cache").string();
    uint8_t id[20], nodes[3][6];
    for (int i = 0; i < 20; i++) id[i] = static_cast<uint8_t>(i);
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 6; k++) nodes[i][k] = static_cast<uint8_t>(10 * i + k);

    REQUIRE(dht_cache_write(path.c_str(), id, nodes, 3) == 1);
    uint8_t readId[20], readNodes[DHT_CACHE_MAX_NODES][6];
    CHECK(dht_cache_read(path.c_str(), readId, readNodes, DHT_CACHE_MAX_NODES) == 3);
    CHECK(memcmp(readId, id, 20) == 0);
    CHECK(memcmp(readNodes, nodes, sizeof(nodes)) == 0);
    CHECK(dht_cache_read(path.c_str(), readId, readNodes, 2) == 2);  // clamped

    CHECK(dht_cache_write(path.c_str(), id, nodes, 0) == 0);
    CHECK(dht_cache_write(path.c_str(), id, nodes, DHT_CACHE_MAX_NODES + 1) == 0);
    CHECK(dht_cache_read((dir / "none").string().c_str(), readId, readNodes, 8) == -1);

    fx::writeFile(dir / "bad", "PXD0", 4);
    CHECK(dht_cache_read((dir / "bad").string().c_str(), readId, readNodes, 8) == -1);
    std::string tooMany = std::string(DHT_CACHE_MAGIC) + std::string(20, 'i') + "\xff\x7f";
    fx::writeFile(dir / "many", tooMany.data(), tooMany.size());
    CHECK(dht_cache_read((dir / "many").string().c_str(), readId, readNodes, 8) == -1);
    std::string cut = std::string(DHT_CACHE_MAGIC) + std::string(20, 'i') + std::string("\x02\x00", 2) + "123456";
    fx::writeFile(dir / "cut", cut.data(), cut.size());
    CHECK(dht_cache_read((dir / "cut").string().c_str(), readId, readNodes, 8) == -1);
    std::filesystem::remove_all(dir);
}

TEST_CASE("dht: peers of a hash come from a node, and the port is announced") {
    NEED_NETWORK(ip);
    FakeNode node(ip);
    const std::vector<std::string> peers = {compact(0x0A000001, 6881), compact(0x0A000002, 51413)};
    node.setPeers(peers);
    const std::filesystem::path dir = fx::freshDir("eqnx_dht_found");
    const std::string cache = (dir / "dht.cache").string();
    {
        Engine engine(node);
        dht_engine_set_cache_path(cache.c_str());
        uint8_t hash[20];
        for (int i = 0; i < 20; i++) hash[i] = static_cast<uint8_t>(0x30 + i);

        dht_session_t* s = dht_attach(hash, 6881);
        REQUIRE(s != nullptr);
        CHECK(dht_shared_running() == 1);
        std::vector<std::string> found;
        CHECK(waitFor([&] {
            for (const std::string& peer : drain(s)) found.push_back(peer);
            return found.size() >= 2;
        }, 10000));
        REQUIRE(found.size() >= 2);
        found.resize(2);  // a second answer may repeat them
        CHECK(found == peers);
        CHECK(node.pings() >= 1);
        const std::vector<std::string> asked = node.askedHashes();
        REQUIRE(!asked.empty());
        CHECK(asked.front() == std::string(reinterpret_cast<const char*>(hash), 20));
        int good = 0, dubious = 0;
        dht_shared_nodes(&good, &dubious);
        CHECK(good == 1);
        // jech announces once the node gave its token, at the search's next
        // step: up to DHT_SEARCH_RETRANSMIT / 2 + 1 = 6 s after the answer.
        CHECK(waitFor([&] { return !node.announcedPorts().empty(); }, 20000));
        const std::vector<int> ports = node.announcedPorts();
        CHECK((!ports.empty() && ports.front() == 6881));

        dht_detach(s);
        CHECK(stopsSoon());  // no idle grace
        CHECK(portFree(DHT_SHARED_PORT));
    }
    // The node it knew is kept for a warm start.
    uint8_t id[20], nodes[DHT_CACHE_MAX_NODES][6];
    REQUIRE(dht_cache_read(cache.c_str(), id, nodes, DHT_CACHE_MAX_NODES) == 1);
    CHECK(memcmp(nodes[0], &node.address().sin_addr, 4) == 0);
    CHECK(memcmp(nodes[0] + 4, &node.address().sin_port, 2) == 0);
    std::filesystem::remove_all(dir);
}

TEST_CASE("dht: a hold stops everything at once, the release finds the peers again") {
    NEED_NETWORK(ip);
    FakeNode node(ip);
    node.setPeers({compact(0x0A000003, 7000)});
    Engine engine(node);
    dht_engine_set_idle_grace_ms(60000);  // a hold does not wait for it
    uint8_t hash[20];
    for (int i = 0; i < 20; i++) hash[i] = static_cast<uint8_t>(0x50 + i);

    dht_session_t* s = dht_attach(hash, 0);
    REQUIRE(s != nullptr);
    CHECK(waitFor([&] { return !drain(s).empty(); }, 10000));

    dht_engine_hold(1);
    CHECK(dht_shared_running() == 0);
    CHECK(portFree(DHT_SHARED_PORT));  // the socket is closed
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // what was on its way
    const int before = node.datagrams();
    // Held: an attach is kept but starts nothing.
    uint8_t other[20];
    for (int i = 0; i < 20; i++) other[i] = static_cast<uint8_t>(0x70 + i);
    dht_session_t* later = dht_attach(other, 0);
    REQUIRE(later != nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    CHECK(dht_shared_running() == 0);
    CHECK(node.datagrams() == before);
    // Nested: the inner release keeps it held.
    dht_engine_hold(1);
    dht_engine_hold(0);
    CHECK(dht_shared_running() == 0);

    dht_engine_hold(0);
    CHECK(dht_shared_running() == 1);
    CHECK(waitFor([&] { return !drain(later).empty(); }, 10000));
    CHECK(waitFor([&] { return !drain(s).empty(); }, 10000));

    CHECK(dht_engine_shutdown() == 0);  // sessions still attached: refused
    dht_engine_set_idle_grace_ms(0);
    dht_detach(later);
    dht_detach(s);
    CHECK(stopsSoon());
}

TEST_CASE("dht: a magnet link's file list from a seed only the DHT knows") {
    NEED_NETWORK(ip);
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(64 * 1024);
    const std::string info = fx::infoDict(data, "dht.bin", 16384);
    fx::Swarm swarm(data, 16384);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    FakeNode node(ip);
    node.setPeers({compact(INADDR_LOOPBACK, swarm.seedPort())});
    Engine engine(node);

    uint8_t hash[20];
    sha1(info.data(), info.size(), hash);
    magnet_t m;
    REQUIRE(magnet_parse(("magnet:?xt=urn:btih:" + hexOf(hash)).c_str(), &m));
    uint8_t peerId[20];
    memset(peerId, 'E', sizeof(peerId));
    uint8_t* out = nullptr;
    size_t size = 0;
    metadata_stats_t stats{};
    const metadata_result_t result =
        metadata_fetch(&m, peerId, 20000, 0, nullptr, nullptr, &out, &size, &stats);
    CHECK(result == METADATA_OK);
    CHECK(stats.dht_peers == 1);
    CHECK(stats.tracker_peers == 0);
    CHECK(swarm.announces().empty());
    free(out);
    CHECK(stopsSoon());  // detached at the end of the fetch
    torrent_debug_loopback_peers(0);
}

TEST_CASE("dht: a torrent downloads from a seed only the DHT knows") {
    NEED_NETWORK(ip);
    torrent_debug_loopback_peers(1);
    const std::vector<uint8_t> data = fx::payload(96 * 1024);
    fx::Swarm swarm(data, 16384);
    FakeNode node(ip);
    node.setPeers({compact(INADDR_LOOPBACK, swarm.seedPort())});
    Engine engine(node);

    const std::string file = fx::torrent(data, "dht.bin", 16384, "");  // no tracker
    metainfo_t mi{};
    REQUIRE(metainfo_parse(reinterpret_cast<const uint8_t*>(file.data()), file.size(), &mi));
    const std::filesystem::path dir = fx::freshDir("eqnx_dht_torrent");
    const std::string outDir = dir.string();
    torrent_t* t = torrent_create_ex(&mi, 0, outDir.c_str(), nullptr);
    REQUIRE(t != nullptr);
    int state = 1;
    const auto until = Clock::now() + std::chrono::seconds(30);
    while (state == 1 && Clock::now() < until) state = torrent_tick(t);
    CHECK(state == 0);
    torrent_destroy(t);
    CHECK(stopsSoon());
    CHECK(fx::readFile(dir / "dht.bin") == data);
    CHECK(swarm.bytesSent() >= data.size());
    metainfo_free(&mi);
    std::filesystem::remove_all(dir);
    torrent_debug_loopback_peers(0);
}

namespace {

// A torrent ticking on its own thread, for a peer the test drives. The
// destructor stops and joins it, even when a REQUIRE ends the test early.
struct Ticking {
    metainfo_t mi{};
    torrent_t* t = nullptr;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::filesystem::path dir;

    ~Ticking() {
        stop = true;
        if (thread.joinable()) thread.join();
        if (t) torrent_destroy(t);
        metainfo_free(&mi);
        if (!dir.empty()) std::filesystem::remove_all(dir);
    }
    // Its listening port.
    uint16_t start(const std::string& file, const char* dirName) {
        REQUIRE(metainfo_parse(reinterpret_cast<const uint8_t*>(file.data()), file.size(), &mi));
        dir = fx::freshDir(dirName);
        const std::string outDir = dir.string();
        t = torrent_create_ex(&mi, 0, outDir.c_str(), nullptr);
        REQUIRE(t != nullptr);
        const uint16_t port = torrent_listen_port(t);
        REQUIRE(port != 0);
        thread = std::thread([this] {
            while (!stop && torrent_tick(t) == 1) {
            }
        });
        return port;
    }
};

struct LoopbackPeers {
    LoopbackPeers() { torrent_debug_loopback_peers(1); }
    ~LoopbackPeers() { torrent_debug_loopback_peers(0); }
};

// Sends a handshake with the DHT bit; true when the torrent's has it too.
bool hello(fx::Wire& wire, const uint8_t hash[20]) {
    std::string mine = fx::Wire::handshake(hash, false);
    mine[27] = 0x01;  // a DHT node
    REQUIRE(wire.send(mine));
    std::string theirs;
    REQUIRE(wire.read(68, theirs));
    return (static_cast<uint8_t>(theirs[27]) & 0x01) != 0;
}

}  // namespace

// A peer that dials the torrent from this machine's address, so the node its
// PORT names is one the DHT pings (jech ignores 127.0.0.0/8).
TEST_CASE("dht: the handshake's DHT bit and PORT, both ways") {
    NEED_NETWORK(ip);
    FakeNode router(ip), announced(ip);
    Engine engine(router);
    {
        Ticking torrent;
        const uint16_t listenPort =
            torrent.start(fx::torrent(fx::payload(64 * 1024), "port.bin", 16384, ""), "eqnx_dht_port");
        const socket_t fd = static_cast<socket_t>(socket(AF_INET, SOCK_STREAM, 0));
        fx::Wire wire(fd);
        sockaddr_in from{}, to{};
        from.sin_family = to.sin_family = AF_INET;
        from.sin_addr.s_addr = to.sin_addr.s_addr = htonl(ip);
        to.sin_port = htons(listenPort);
        REQUIRE(bind(fd, reinterpret_cast<sockaddr*>(&from), sizeof(from)) == 0);
        REQUIRE(connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0);
        CHECK(hello(wire, torrent.mi.info_hash));
        std::string message;
        REQUIRE(wire.next(9, message));  // PORT: our node
        REQUIRE(message.size() == 3);
        CHECK(((static_cast<uint8_t>(message[1]) << 8) | static_cast<uint8_t>(message[2])) == DHT_SHARED_PORT);

        const int before = announced.pings();
        const uint16_t nodePort = ntohs(announced.address().sin_port);
        REQUIRE(wire.sendMessage(std::string("\x09") + static_cast<char>(nodePort >> 8) +
                                 static_cast<char>(nodePort & 0xFF)));
        CHECK(waitFor([&] { return announced.pings() > before; }, 5000));
    }
    CHECK(stopsSoon());
}

TEST_CASE("dht: off, the handshake has no DHT bit and sends no PORT") {
    LoopbackPeers loopback;
    Ticking torrent;
    const uint16_t listenPort =
        torrent.start(fx::torrent(fx::payload(64 * 1024), "nodht.bin", 16384, ""), "eqnx_dht_off");
    fx::Wire wire(fx::Wire::dial(listenPort));
    REQUIRE(wire.open());
    CHECK_FALSE(hello(wire, torrent.mi.info_hash));
    std::string message;
    CHECK_FALSE(wire.next(9, message, 1500));
}

TEST_CASE("dht: a private torrent, with the DHT on, has no DHT bit and sends no PORT") {
    NEED_NETWORK(ip);
    FakeNode router(ip);
    Engine engine(router);
    LoopbackPeers loopback;
    std::string info = fx::infoDict(fx::payload(64 * 1024), "private.bin", 16384);
    info.insert(info.size() - 1, "7:privatei1e");  // after "pieces", in key order
    Ticking torrent;
    const uint16_t listenPort = torrent.start("d4:info" + info + "e", "eqnx_dht_private");
    REQUIRE(torrent.mi.is_private);
    CHECK(dht_shared_running() == 0);  // never attached
    fx::Wire wire(fx::Wire::dial(listenPort));
    REQUIRE(wire.open());
    CHECK_FALSE(hello(wire, torrent.mi.info_hash));
    std::string message;
    CHECK_FALSE(wire.next(9, message, 1500));
}

// The 20261207g test: after a console sleep the engine's socket only gave
// EPIPE, and the engine went round its loop with no wait for 15 minutes.
TEST_CASE("dht: a socket that dies under the engine is made again, with no busy loop") {
    NEED_NETWORK(ip);
    FakeNode node(ip);
    Engine engine(node);
    uint8_t hash[20];
    for (int i = 0; i < 20; i++) hash[i] = static_cast<uint8_t>(0x90 + i);
    dht_session_t* s = dht_attach(hash, 0);
    REQUIRE(s != nullptr);
    REQUIRE(waitFor([] { return goodNodes() == 1; }, 10000));

    const dht_engine_debug_stats_t before = stats();
    const int pingsBefore = node.pings();
    const auto broken = Clock::now();
    dht_engine_debug_break_socket();
    CHECK(waitFor([&] { return stats().recreated > before.recreated; }, 5000));
    const dht_engine_debug_stats_t after = stats();
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - broken).count();
    MESSAGE("recreated after " << took << " ms and " << (after.loops - before.loops) << " loop turns");
    // 250 ms polls and 50 ms naps through the backoff: a few dozen turns.
    CHECK(after.loops - before.loops < 200);
    // The new socket pings the node the old one knew, and it answers.
    CHECK(waitFor([&] { return node.pings() > pingsBefore; }, 5000));
    CHECK(waitFor([] { return goodNodes() == 1; }, 10000));
    // Settled again: no more turns than the poll timeout gives.
    const unsigned loops = stats().loops;
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    CHECK(stats().loops - loops < 40);
    CHECK(stats().recreated == after.recreated);

    dht_detach(s);
    CHECK(stopsSoon());
    CHECK(portFree(DHT_SHARED_PORT));
}

namespace {

std::atomic<bool> g_dnsRelease{false};
std::atomic<int> g_dnsCalls{0};

// A DNS that answers nothing until the test lets it go (or 20 s).
int stuckDns(const char*, uint16_t, sockaddr_in*) {
    g_dnsCalls++;
    const auto until = Clock::now() + std::chrono::seconds(20);
    while (!g_dnsRelease && Clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return 0;
}

// The public routers' names, through stuckDns.
struct StuckDns {
    explicit StuckDns(int limitMs) {
        g_dnsRelease = false;
        g_dnsCalls = 0;
        dht_engine_set_enabled(1);
        dht_engine_set_idle_grace_ms(0);
        dht_engine_set_cache_path(nullptr);
        dht_engine_set_bootstrap(nullptr, 0);
        dht_engine_set_resolver(stuckDns, limitMs);
    }
    ~StuckDns() {
        g_dnsRelease = true;
        CHECK(waitFor([] { return stats().resolvers == 0; }, 5000));
        dht_engine_set_resolver(nullptr, 0);
        CHECK(dht_engine_shutdown() == 1);
        dht_engine_set_enabled(0);
    }
};

}  // namespace

TEST_CASE("dht: a DNS that never answers holds neither the detach nor the stop") {
    StuckDns dns(5000);
    uint8_t hash[20];
    for (int i = 0; i < 20; i++) hash[i] = static_cast<uint8_t>(0xB0 + i);
    dht_session_t* s = dht_attach(hash, 0);
    REQUIRE(s != nullptr);
    REQUIRE(waitFor([] { return g_dnsCalls.load() >= 1; }, 3000));  // the engine waits on it

    const auto start = Clock::now();
    dht_detach(s);
    const auto detachMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    CHECK(detachMs < 100);
    CHECK(stopsSoon());  // well before the 5 s limit
    const auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    MESSAGE("detach " << detachMs << " ms, stopped after " << stopMs << " ms");
    CHECK(stopMs < 1500);
    CHECK(portFree(DHT_SHARED_PORT));
}

TEST_CASE("dht: the engine gives the bootstrap DNS up at its limit and keeps going") {
    StuckDns dns(800);
    uint8_t hash[20];
    for (int i = 0; i < 20; i++) hash[i] = static_cast<uint8_t>(0xC0 + i);
    const unsigned timeouts = stats().resolve_timeouts;
    dht_session_t* s = dht_attach(hash, 0);
    REQUIRE(s != nullptr);
    CHECK(waitFor([&] { return stats().resolve_timeouts > timeouts; }, 3000));
    CHECK(stats().resolvers == 1);  // still stuck, on its own thread
    const unsigned loops = stats().loops;
    CHECK(waitFor([&] { return stats().loops > loops + 2; }, 2000));  // the loop turns
    CHECK(dht_shared_running() == 1);

    dht_detach(s);
    CHECK(stopsSoon());
}

TEST_CASE("dht: a network reset makes a new socket at once and keeps the nodes") {
    NEED_NETWORK(ip);
    FakeNode node(ip);
    Engine engine(node);
    uint8_t hash[20];
    for (int i = 0; i < 20; i++) hash[i] = static_cast<uint8_t>(0xD0 + i);
    dht_session_t* s = dht_attach(hash, 0);
    REQUIRE(s != nullptr);
    REQUIRE(waitFor([] { return goodNodes() == 1; }, 10000));

    const dht_engine_debug_stats_t before = stats();
    const int pingsBefore = node.pings();
    const auto start = Clock::now();
    dht_engine_network_reset();
    const auto callMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    CHECK(callMs < 50);  // never waits for the engine
    CHECK(waitFor([&] { return stats().recreated > before.recreated; }, 1000));  // no backoff
    // The known node, pinged from the new socket, and the bootstrap router.
    CHECK(waitFor([&] { return node.pings() > pingsBefore; }, 3000));
    CHECK(waitFor([] { return goodNodes() == 1; }, 10000));

    dht_detach(s);
    CHECK(stopsSoon());
    dht_engine_network_reset();  // stopped: nothing to do
    CHECK(dht_shared_running() == 0);
    CHECK(portFree(DHT_SHARED_PORT));
}

// What the service does on a wake (resetOnResume): the torrent's network
// reset reaches the shared DHT, which talks again from a new socket.
TEST_CASE("dht: a torrent's network reset makes the DHT socket again, not while held") {
    NEED_NETWORK(ip);
    FakeNode node(ip);
    Engine engine(node);
    const std::vector<uint8_t> data = fx::payload(32 * 1024);
    Ticking torrent;
    torrent.start(fx::torrent(data, "reset.bin", 16384, ""), "eqnx_dht_reset");
    REQUIRE(waitFor([] { return goodNodes() == 1; }, 10000));

    const dht_engine_debug_stats_t before = stats();
    const int pingsBefore = node.pings();
    torrent_network_reset(torrent.t);
    CHECK(waitFor([&] { return stats().recreated > before.recreated; }, 2000));  // no backoff
    // The new table starts with no good node: one again means the node's
    // answer came back to the new socket.
    CHECK(waitFor([&] { return node.pings() > pingsBefore; }, 3000));
    CHECK(waitFor([] { return goodNodes() == 1; }, 10000));

    // Held (a stream, a runner): the reset is asked, opens nothing, and the
    // release's fresh start drops it.
    dht_engine_hold(1);
    CHECK(dht_shared_running() == 0);
    const unsigned recreated = stats().recreated;
    torrent_network_reset(torrent.t);
    CHECK(waitFor([] { return stats().reset_pending == 1; }, 3000));
    CHECK(dht_shared_running() == 0);
    CHECK(portFree(DHT_SHARED_PORT));
    dht_engine_hold(0);
    CHECK(waitFor([] { return dht_shared_running() == 1; }, 2000));
    CHECK(waitFor([] { return stats().reset_pending == 0; }, 1000));
    CHECK(waitFor([] { return goodNodes() == 1; }, 10000));
    CHECK(stats().recreated == recreated);  // a fresh start, not a reopen
}

TEST_CASE("dht: after a console sleep the engine makes a new socket on its own") {
    NEED_NETWORK(ip);
    FakeNode node(ip);
    Engine engine(node);
    uint8_t hash[20];
    for (int i = 0; i < 20; i++) hash[i] = static_cast<uint8_t>(0xE0 + i);
    dht_session_t* s = dht_attach(hash, 0);
    REQUIRE(s != nullptr);
    REQUIRE(waitFor([] { return goodNodes() == 1; }, 10000));

    const dht_engine_debug_stats_t before = stats();
    const int pingsBefore = node.pings();
    dht_engine_debug_sleep_gap();
    CHECK(waitFor([&] { return stats().recreated > before.recreated; }, 1000));  // no backoff
    CHECK(waitFor([&] { return node.pings() > pingsBefore; }, 3000));
    CHECK(waitFor([] { return goodNodes() == 1; }, 10000));

    dht_detach(s);
    CHECK(stopsSoon());
}
