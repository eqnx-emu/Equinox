#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "SeedingPrefs.hpp"
#include "web/HttpServer.hpp"
#include "web/Multipart.hpp"
#include "web/WebApi.hpp"
#include "web/WebAuth.hpp"
#include "web/WebConfig.hpp"
#include "web/WebText.hpp"
#include "web/ZipStream.hpp"
#include "emu/PathUtf8.hpp"
#include "install/parted_file.hpp"
#include "LibraryFiles.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
static void closeSock(Socket s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
static void closeSock(Socket s) { close(s); }
#endif

namespace fs = std::filesystem;
using namespace web;

// MARK: - Helpers

static fs::path freshDir(const std::string& name) {
    const fs::path dir = fs::temp_directory_path() / ("eqx_web_" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

static void writeFile(const fs::path& path, const std::string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << data;
}

static std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// Every entry of a zip, read by libarchive: name -> contents.
static std::map<std::string, std::string> unzip(const std::string& zip) {
    std::map<std::string, std::string> files;
    archive* a = archive_read_new();
    archive_read_support_format_zip(a);
    REQUIRE(archive_read_open_memory(a, zip.data(), zip.size()) == ARCHIVE_OK);
    archive_entry* entry;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        std::string data;
        char buffer[8192];
        la_ssize_t n;
        while ((n = archive_read_data(a, buffer, sizeof buffer)) > 0)
            data.append(buffer, n);
        REQUIRE(n == 0);
        files[archive_entry_pathname(entry)] = data;
    }
    archive_read_free(a);
    return files;
}

static std::string drain(ZipStream& zip, size_t piece = 1000) {
    std::string out;
    std::vector<char> buffer(piece);
    long n;
    while ((n = zip.read(buffer.data(), buffer.size())) > 0)
        out.append(buffer.data(), n);
    REQUIRE(n == 0);
    return out;
}

// MARK: - Addresses

TEST_CASE("addresses: private networks, Tailscale and the console itself") {
    CHECK(allowedPeer(parseIpv4("192.168.5.106")));
    CHECK(allowedPeer(parseIpv4("10.1.2.3")));
    CHECK(allowedPeer(parseIpv4("172.16.0.1")));
    CHECK(allowedPeer(parseIpv4("172.31.255.255")));
    CHECK(allowedPeer(parseIpv4("100.64.0.1")));
    CHECK(allowedPeer(parseIpv4("100.127.255.254")));
    CHECK(allowedPeer(parseIpv4("127.0.0.1")));
    CHECK_FALSE(allowedPeer(parseIpv4("172.32.0.1")));
    CHECK_FALSE(allowedPeer(parseIpv4("100.128.0.1")));
    CHECK_FALSE(allowedPeer(parseIpv4("100.63.255.255")));
    CHECK_FALSE(allowedPeer(parseIpv4("8.8.8.8")));
    CHECK_FALSE(allowedPeer(parseIpv4("192.169.0.1")));
    CHECK_FALSE(allowedPeer(parseIpv4("169.254.1.1")));
}

TEST_CASE("addresses: parsing") {
    CHECK(parseIpv4("1.2.3.4") == 0x01020304u);
    CHECK(parseIpv4("255.255.255.255") == 0xFFFFFFFFu);
    CHECK(parseIpv4("256.1.1.1") == 0);
    CHECK(parseIpv4("1.2.3") == 0);
    CHECK(parseIpv4("1.2.3.4.5") == 0);
    CHECK(parseIpv4("1.2.3.04x") == 0);
    CHECK(parseIpv4("") == 0);
}

TEST_CASE("Host header: an address, not a name") {
    CHECK(allowedHost("192.168.5.106"));
    CHECK(allowedHost("192.168.5.106:8080"));
    CHECK(allowedHost("localhost:80"));
    CHECK_FALSE(allowedHost("evil.example"));
    CHECK_FALSE(allowedHost("evil.example:80"));
    CHECK_FALSE(allowedHost("192.168.5.106:"));
    CHECK_FALSE(allowedHost("192.168.5.106:80a"));
    CHECK_FALSE(allowedHost(""));
}

// MARK: - PIN and sessions

struct FakeTime {
    int64_t now = 1'000'000;
    std::mt19937_64 random{42};
    WebAuth make() {
        return WebAuth([this] { return random(); }, [this] { return now; });
    }
};

TEST_CASE("PIN: six digits, a session for the right one") {
    FakeTime t;
    WebAuth auth = t.make();
    const std::string pin = auth.pin();
    CHECK(pin.size() == 6);
    CHECK(std::all_of(pin.begin(), pin.end(), [](char c) { return c >= '0' && c <= '9'; }));
    std::string token;
    int64_t wait = 0;
    CHECK(auth.login(pin, token, wait) == WebAuth::Login::Ok);
    CHECK(token.size() == 32);
    CHECK(auth.check(token));
    CHECK_FALSE(auth.check(""));
    CHECK_FALSE(auth.check("0123456789abcdef0123456789abcdef"));
    CHECK(auth.sessions() == 1);
    auth.logout(token);
    CHECK_FALSE(auth.check(token));
}

TEST_CASE("PIN: wrong ones lock, longer each time, then the PIN changes") {
    FakeTime t;
    WebAuth auth = t.make();
    const std::string pin = auth.pin();
    const std::string wrong = pin == "000000" ? "111111" : "000000";
    std::string token;
    int64_t wait = 0;
    for (int i = 0; i < WebAuth::kTriesBeforeLock - 1; i++) {
        CHECK(auth.login(wrong, token, wait) == WebAuth::Login::Wrong);
        CHECK(wait == 0);
    }
    CHECK(auth.login(wrong, token, wait) == WebAuth::Login::Wrong);
    CHECK(wait == WebAuth::kFirstLockMs);
    // Locked: even the right PIN waits.
    CHECK(auth.login(pin, token, wait) == WebAuth::Login::Locked);
    CHECK(wait == WebAuth::kFirstLockMs);
    t.now += WebAuth::kFirstLockMs;
    for (int i = 0; i < WebAuth::kTriesBeforeLock; i++)
        auth.login(wrong, token, wait);
    CHECK(wait == 2 * WebAuth::kFirstLockMs);
    t.now += wait;
    // The right PIN clears the count.
    CHECK(auth.login(pin, token, wait) == WebAuth::Login::Ok);

    // 20 wrong in a row: a new PIN.
    for (int i = 0; i < WebAuth::kTriesBeforeNewPin; i++) {
        t.now += WebAuth::kLongestLockMs;
        auth.login(wrong == auth.pin() ? pin : wrong, token, wait);
    }
    CHECK(auth.pin() != pin);
}

TEST_CASE("PIN: the longest lock has a ceiling") {
    FakeTime t;
    WebAuth auth = t.make();
    const std::string wrong = auth.pin() == "000000" ? "111111" : "000000";
    std::string token;
    int64_t wait = 0, longest = 0;
    for (int round = 0; round < 12; round++) {
        for (int i = 0; i < WebAuth::kTriesBeforeLock; i++)
            auth.login(auth.pin() == wrong ? "222222" : wrong, token, wait);
        longest = std::max(longest, wait);
        t.now += wait;
    }
    CHECK(longest == WebAuth::kLongestLockMs);
}

TEST_CASE("sessions: idle and age expire, the console revokes them all") {
    FakeTime t;
    WebAuth auth = t.make();
    std::string a, b;
    int64_t wait;
    REQUIRE(auth.login(auth.pin(), a, wait) == WebAuth::Login::Ok);
    t.now += WebAuth::kSessionIdleMs + 1;
    CHECK_FALSE(auth.check(a));

    REQUIRE(auth.login(auth.pin(), a, wait) == WebAuth::Login::Ok);
    // Used now and then, it still ends at the maximum age.
    for (int64_t spent = 0; spent < WebAuth::kSessionMaxMs; spent += WebAuth::kSessionIdleMs / 2) {
        CHECK(auth.check(a));
        t.now += WebAuth::kSessionIdleMs / 2;
    }
    t.now += 1;
    CHECK_FALSE(auth.check(a));

    REQUIRE(auth.login(auth.pin(), a, wait) == WebAuth::Login::Ok);
    REQUIRE(auth.login(auth.pin(), b, wait) == WebAuth::Login::Ok);
    const unsigned before = auth.changes();
    auth.revokeAll();
    CHECK(auth.changes() != before);
    CHECK_FALSE(auth.check(a));
    CHECK_FALSE(auth.check(b));
    CHECK(auth.sessions() == 0);
}

TEST_CASE("sessions: at most kMaxSessions, the least used goes") {
    FakeTime t;
    WebAuth auth = t.make();
    std::vector<std::string> tokens(WebAuth::kMaxSessions + 1);
    int64_t wait;
    for (auto& token : tokens) {
        t.now += 10;
        REQUIRE(auth.login(auth.pin(), token, wait) == WebAuth::Login::Ok);
    }
    CHECK(auth.sessions() == WebAuth::kMaxSessions);
    CHECK_FALSE(auth.check(tokens[0]));
    CHECK(auth.check(tokens.back()));
}

TEST_CASE("cookie header") {
    CHECK(WebAuth::tokenOf("eqx=abc") == "abc");
    CHECK(WebAuth::tokenOf("a=1; eqx=abc; b=2") == "abc");
    CHECK(WebAuth::tokenOf("xeqx=abc") == "");
    CHECK(WebAuth::tokenOf("") == "");
}

// MARK: - Settings

TEST_CASE("settings: values are checked by kind and range") {
    config::Limits limits;
    limits.layouts = 3;
    config::Values out;
    std::string error;
    CHECK(config::validate(R"({"fps":60,"resolution":-1,"bitrate":20000,"swap":true,"layout":2,"ss_user":"me"})", {},
                           limits, out, error));
    CHECK(out.size() == 6);
    CHECK(out["fps"].number == 60);
    CHECK(out["swap"].on);
    CHECK(out["ss_user"].text == "me");

    const std::pair<const char*, const char*> bad[] = {
        {R"({"fps":59})", "fps: not_a_choice"},
        {R"({"fps":"60"})", "fps: not_integer"},
        {R"({"bitrate":499})", "bitrate: out_of_range"},
        {R"({"bitrate":150001})", "bitrate: out_of_range"},
        {R"({"swap":1})", "swap: not_bool"},
        {R"({"layout":3})", "layout: not_a_choice"},
        {R"({"nope":1})", "nope: unknown"},
        {R"({"ss_user":"a\nb"})", "ss_user: control_character"},
        {R"({"decoder_clock":true})", "decoder_clock: unknown"},  // not on a PC
        {R"([1,2])", "json"},
        {R"({"fps":60)", "json"},
    };
    for (const auto& [json, why] : bad) {
        CAPTURE(json);
        CHECK_FALSE(config::validate(json, {}, limits, out, error));
        CHECK(error == why);
        CHECK(out.empty());
    }
    CHECK_FALSE(config::validate("{\"ss_user\":\"" + std::string(65, 'a') + "\"}", {}, limits, out, error));
    CHECK(error == "ss_user: too_long");
}

TEST_CASE("settings: all or nothing") {
    config::Values out;
    std::string error;
    CHECK_FALSE(config::validate(R"({"fps":60,"resolution":999,"swap":true})", {}, {}, out, error));
    CHECK(error == "resolution: not_a_choice");
    CHECK(out.empty());
}

TEST_CASE("settings: the console's own checks") {
    config::Limits limits;
    limits.console = true;
    limits.maxKbps = 100000;
    config::Values out, current;
    std::string error;
    CHECK_FALSE(config::validate(R"({"bitrate":100001})", current, limits, out, error));
    CHECK(config::validate(R"({"decoder_clock":true})", current, limits, out, error));
    // The guide and the overlay cannot take the same system button.
    current["guide_system"] = {config::Kind::Choice, false, 1, ""};
    current["overlay_system"] = {config::Kind::Choice, false, 0, ""};
    CHECK_FALSE(config::validate(R"({"overlay_system":1})", current, limits, out, error));
    CHECK(error == "overlay_system: same_button");
    CHECK(config::validate(R"({"overlay_system":2})", current, limits, out, error));
    CHECK(config::validate(R"({"overlay_system":1,"guide_system":2})", current, limits, out, error));
    CHECK(config::validate(R"({"guide_system":0,"overlay_system":0})", current, limits, out, error));
    // The key loses its spaces, as on the console.
    CHECK(config::validate(R"({"sgdb":" ab cd\t"})", current, limits, out, error));
    CHECK(out["sgdb"].text == "abcd");
}

TEST_CASE("settings: every field has a group and a sane range") {
    config::Limits limits;
    limits.console = true;
    for (const auto& f : config::fields(limits)) {
        CAPTURE(f.key);
        CHECK(!f.group.empty());
        if (f.kind == config::Kind::Choice)
            CHECK(!f.choices.empty());
        if (f.kind == config::Kind::Int)
            CHECK(f.min < f.max);
    }
}

TEST_CASE("settings: seeding port and cache") {
    config::Limits limits;
    config::Values current, out;
    std::string error;
    const auto all = config::fields(limits);
    REQUIRE(config::find(all, "live_seeding"));
    REQUIRE(config::find(all, "listen_port"));
    REQUIRE(config::find(all, "seed_cache"));
    CHECK(config::find(all, "seeding_notice_ack") == nullptr);  // only the notice answers it

    CHECK(config::validate(R"({"live_seeding":false,"listen_port":0,"seed_cache":64})", current, limits, out,
                           error));
    CHECK(!out["live_seeding"].on);
    CHECK(out["listen_port"].number == 0);
    CHECK(out["seed_cache"].number == 64);
    CHECK(config::validate(R"({"listen_port":1024})", current, limits, out, error));
    CHECK(config::validate(R"({"listen_port":65535})", current, limits, out, error));
    CHECK(!config::validate(R"({"listen_port":80})", current, limits, out, error));
    CHECK(error == "listen_port: reserved_port");
    CHECK(out.empty());
    CHECK(!config::validate(R"({"listen_port":65536})", current, limits, out, error));
    CHECK(error == "listen_port: out_of_range");
    CHECK(!config::validate(R"({"listen_port":null})", current, limits, out, error));
    CHECK(error == "listen_port: not_integer");
    CHECK(!config::validate(R"({"seed_cache":100})", current, limits, out, error));
    CHECK(error == "seed_cache: not_a_choice");
    CHECK(!config::validate(R"({"seeding_notice_ack":true})", current, limits, out, error));
    CHECK(error == "seeding_notice_ack: unknown");
}

TEST_CASE("seeding: what settings.json may hold") {
    CHECK(seeding::validPort(0));
    CHECK(seeding::validPort(51413));
    CHECK(!seeding::validPort(1023));
    CHECK(!seeding::validPort(-1));
    CHECK(!seeding::validPort(65536));
    CHECK(seeding::cleanPort(443) == seeding::kDefaultPort);
    CHECK(seeding::cleanPort(0) == 0);
    CHECK(seeding::cleanCacheMb(128) == 128);
    CHECK(seeding::cleanCacheMb(100) == 0);  // not offered: Auto
    CHECK(seeding::cacheBytes(0) == 0);
    CHECK(seeding::cacheBytes(32) == 32ull * 1024 * 1024);
    CHECK(seeding::cacheIndex(256) == 4);
}

// MARK: - Zip

TEST_CASE("zip: folders of several roots, read back by libarchive") {
    const fs::path dir = freshDir("zip");
    writeFile(dir / "a" / "save.dat", std::string(100000, 'x') + "end");
    writeFile(dir / "a" / "sub" / "slot1.bin", "slot one");
    writeFile(dir / "a" / "empty.txt", "");
    writeFile(dir / "b" / "data.bin", std::string("\0\1\2\3", 4));
    fs::create_directories(dir / "b" / "nothing");

    std::vector<std::string> opened, closed;
    std::vector<ZipStream::Root> roots;
    for (const std::string& name : {"a", "b"})
        roots.push_back({"Game " + name + "/user/",
                         [&, name](std::string& path, std::string&) {
                             opened.push_back(name);
                             path = emu::toUtf8(dir / name);
                             return true;
                         },
                         [&, name] { closed.push_back(name); }});
    ZipStream zip(std::move(roots));
    const std::string bytes = drain(zip, 777);
    CHECK(opened == std::vector<std::string>{"a", "b"});
    CHECK(closed == std::vector<std::string>{"a", "b"});

    auto files = unzip(bytes);
    CHECK(files["Game a/user/save.dat"] == std::string(100000, 'x') + "end");
    CHECK(files["Game a/user/sub/slot1.bin"] == "slot one");
    CHECK(files["Game a/user/empty.txt"].empty());
    CHECK(files.count("Game a/user/sub/"));
    CHECK(files["Game b/user/data.bin"] == std::string("\0\1\2\3", 4));
    CHECK(files.count("Game b/user/nothing/"));
    CHECK(files.size() == 8);  // 4 files, 2 roots, 2 folders in them

    // Stored entries carry the right CRC: check one by hand from the central directory.
    const uint32_t crc = (uint32_t)crc32(0, (const Bytef*)"slot one", 8);
    CHECK(bytes.find(std::string((const char*)&crc, 4)) != std::string::npos);
}

TEST_CASE("zip: a root that cannot open leaves a note, the others go on") {
    const fs::path dir = freshDir("zip-note");
    writeFile(dir / "ok" / "save.dat", "fine");
    std::vector<ZipStream::Root> roots;
    roots.push_back({"x/", [](std::string&, std::string& why) {
                         why = "mount";
                         return false;
                     },
                     nullptr});
    roots.push_back({"y/", [&](std::string& path, std::string&) {
                         path = emu::toUtf8(dir / "ok");
                         return true;
                     },
                     nullptr});
    ZipStream zip(std::move(roots));
    auto files = unzip(drain(zip));
    CHECK(zip.unreadable() == 1);
    CHECK(files["x/ERROR.txt"].find("mount") != std::string::npos);
    CHECK(files["y/save.dat"] == "fine");
}

TEST_CASE("zip: sizes in every local header, no data descriptor") {
    const fs::path dir = freshDir("zip-local");
    writeFile(dir / "a.bin", "abc");
    std::vector<ZipStream::Root> roots;
    roots.push_back({"", [&](std::string& path, std::string&) {
                         path = emu::toUtf8(dir);
                         return true;
                     },
                     nullptr});
    ZipStream zip(std::move(roots));
    const std::string bytes = drain(zip);
    REQUIRE(bytes.size() > 30);
    uint16_t flags;
    uint32_t crc, compressed, size;
    std::memcpy(&flags, bytes.data() + 6, 2);
    std::memcpy(&crc, bytes.data() + 14, 4);
    std::memcpy(&compressed, bytes.data() + 18, 4);
    std::memcpy(&size, bytes.data() + 22, 4);
    CHECK((flags & 0x0008) == 0);
    CHECK(crc == (uint32_t)crc32(0, (const Bytef*)"abc", 3));
    CHECK(compressed == 3);
    CHECK(size == 3);
    CHECK(bytes.find(std::string("PK\x07\x08", 4)) == std::string::npos);
}

TEST_CASE("zip: nothing to put is still an archive") {
    ZipStream zip({});
    const std::string bytes = drain(zip);
    CHECK(bytes.size() == 22);
    CHECK(unzip(bytes).empty());
}

// MARK: - Multipart

static std::string form(const std::string& boundary, const std::vector<std::pair<std::string, std::string>>& files) {
    std::string body = "preamble\r\n";
    for (const auto& [name, data] : files)
        body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + name +
                "\"\r\nContent-Type: application/octet-stream\r\n\r\n" + data + "\r\n";
    return body + "--" + boundary + "--\r\n";
}

struct Collected {
    std::vector<std::string> names, data;
    void attach(Multipart& m) {
        m.onBegin = [this](const Multipart::Part& p) {
            names.push_back(p.filename);
            data.emplace_back();
            return true;
        };
        m.onData = [this](const char* d, size_t n) {
            data.back().append(d, n);
            return true;
        };
        m.onEnd = [] { return true; };
    }
};

TEST_CASE("multipart: boundary from the header") {
    CHECK(Multipart::boundaryOf("multipart/form-data; boundary=----abc") == "----abc");
    CHECK(Multipart::boundaryOf("multipart/form-data; boundary=\"q;x\"") == "q;x");
    CHECK(Multipart::boundaryOf("application/json").empty());
    CHECK(Multipart::boundaryOf("multipart/form-data").empty());
}

TEST_CASE("multipart: any split of the input gives the same parts") {
    const std::string boundary = "----WebKitFormBoundaryXyZ";
    // Data that looks like a boundary without being one.
    const std::string tricky = "a\r\n--" + boundary.substr(0, 10) + "b\r\n\r\n--\r\n";
    const std::string body = form(boundary, {{"one.nsp", tricky}, {"two.nsz", ""}, {"three.nsp", "3"}});
    for (size_t piece : {1, 2, 3, 7, 64, 4096}) {
        CAPTURE(piece);
        Multipart m(boundary);
        Collected got;
        got.attach(m);
        for (size_t at = 0; at < body.size(); at += piece)
            REQUIRE(m.feed(body.data() + at, std::min(piece, body.size() - at)));
        CHECK(m.done());
        CHECK(got.names == std::vector<std::string>{"one.nsp", "two.nsz", "three.nsp"});
        CHECK(got.data == std::vector<std::string>{tricky, "", "3"});
    }
}

TEST_CASE("multipart: broken input fails") {
    Multipart m("b");
    CHECK_FALSE(m.feed("--bXX", 5));
    Multipart big("b");
    const std::string headers = "--b\r\n" + std::string(Multipart::kMaxHeaders + 10, 'h');
    CHECK_FALSE(big.feed(headers.data(), headers.size()));
    CHECK(big.error() == "headers_too_large");
    Multipart refused("b");
    refused.onBegin = [](const Multipart::Part&) { return false; };
    const std::string body = form("b", {{"x.nsp", "1"}});
    CHECK_FALSE(refused.feed(body.data(), body.size()));
}

TEST_CASE("multipart: a 1 GiB file passes through, in pieces") {
    const std::string boundary = "----eqxBoundary7MA4YWxkTrZu0gW";
    const uint64_t size = 1ull << 30;
    Multipart m(boundary);
    uint64_t got = 0;
    uLong crcIn = crc32(0, nullptr, 0), crcOut = crc32(0, nullptr, 0);
    m.onBegin = [](const Multipart::Part& p) { return p.filename == "big.nsp"; };
    m.onData = [&](const char* d, size_t n) {
        got += n;
        crcOut = crc32(crcOut, (const Bytef*)d, (uInt)n);
        return true;
    };
    const std::string head = "--" + boundary +
                             "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"big.nsp\"\r\n\r\n";
    const std::string tail = "\r\n--" + boundary + "--\r\n";
    REQUIRE(m.feed(head.data(), head.size()));
    std::vector<char> block(64 * 1024 + 17);
    std::mt19937 random(7);
    for (char& c : block)
        c = (char)random();
    // Line breaks and dashes inside, to tempt the search.
    std::memcpy(block.data() + 100, "\r\n--", 4);
    const auto start = std::chrono::steady_clock::now();
    for (uint64_t sent = 0; sent < size;) {
        const size_t n = (size_t)std::min<uint64_t>(block.size(), size - sent);
        crcIn = crc32(crcIn, (const Bytef*)block.data(), (uInt)n);
        REQUIRE(m.feed(block.data(), n));
        sent += n;
    }
    REQUIRE(m.feed(tail.data(), tail.size()));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    MESSAGE("multipart parse: " << (size / 1048576.0) / seconds << " MB/s");
    CHECK(m.done());
    CHECK(got == size);
    CHECK(crcIn == crcOut);
}

// MARK: - Server and routes

struct Response {
    int status = 0;
    std::map<std::string, std::string> headers;
    std::string body;
};

class Client {
  public:
    explicit Client(uint16_t port) {
        s_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(port);
        to.sin_addr.s_addr = htonl(0x7F000001);
        REQUIRE(connect(s_, (sockaddr*)&to, sizeof to) == 0);
    }
    ~Client() { closeSock(s_); }

    void sendAll(const char* data, size_t n) {
        while (n) {
            const int sent = send(s_, data, (int)std::min<size_t>(n, 1 << 20), 0);
            REQUIRE(sent > 0);
            data += sent;
            n -= sent;
        }
    }
    void sendAll(const std::string& s) { sendAll(s.data(), s.size()); }
    Socket fd() const { return s_; }

    // One response; a body without length runs to the close.
    Response read() {
        std::string raw;
        char buffer[65536];
        size_t headEnd;
        while ((headEnd = (pending_ + raw).find("\r\n\r\n")) == std::string::npos) {
            const int n = recv(s_, buffer, sizeof buffer, 0);
            REQUIRE(n > 0);
            raw.append(buffer, n);
        }
        raw = pending_ + raw;
        pending_.clear();
        Response r;
        const std::string head = raw.substr(0, headEnd);
        r.status = std::stoi(head.substr(9, 3));
        size_t at = head.find("\r\n") + 2;
        while (at < head.size()) {
            const size_t end = std::min(head.find("\r\n", at), head.size());
            const std::string line = head.substr(at, end - at);
            const size_t colon = line.find(':');
            std::string name = line.substr(0, colon);
            for (char& c : name)
                c = (char)std::tolower((unsigned char)c);
            r.headers[name] = line.substr(colon + 2);
            at = end + 2;
        }
        std::string body = raw.substr(headEnd + 4);
        if (r.headers.count("content-length")) {
            const size_t length = std::stoul(r.headers["content-length"]);
            while (body.size() < length) {
                const int n = recv(s_, buffer, sizeof buffer, 0);
                REQUIRE(n > 0);
                body.append(buffer, n);
            }
            pending_ = body.substr(length);
            body.resize(length);
        } else {
            int n;
            while ((n = recv(s_, buffer, sizeof buffer, 0)) > 0)
                body.append(buffer, n);
        }
        r.body = body;
        return r;
    }

    Response ask(const std::string& method, const std::string& path, const std::string& body = "",
                 const std::string& extra = "") {
        std::string request = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" + extra;
        if (!body.empty() || method == "POST" || method == "PUT" || method == "DELETE")
            request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        sendAll(request + "\r\n" + body);
        return read();
    }

  private:
    Socket s_;
    std::string pending_;
};

class FakeBackend : public Backend {
  public:
    fs::path root = freshDir("backend");
    std::string applied;
    std::vector<std::string> installed, actions;
    std::string installedTarget;
    uint64_t removedGame = 0, removedContent = 0;
    uint64_t freeTemp = 100ull << 30;
    std::string failSettings;  // "busy", or what settings() throws

    std::string asset(const std::string& name) override {
        if (name == "index.html")
            return "<!doctype html><title>Equinox</title>";
        if (name == "fonts/big_shoulders_900.ttf" || name == "fonts/other.ttf")
            return "ttf";
        return "";
    }
    std::string strings() override { return R"({"title":"Equinox"})"; }
    std::string about() override { return R"({"version":"test"})"; }
    std::string settings() override {
        if (failSettings == "busy")
            throw Busy("no answer");
        if (!failSettings.empty())
            throw std::runtime_error(failSettings);
        return R"({"fields":[]})";
    }
    bool applySettings(const std::string& json, std::string& result, std::string& error) override {
        config::Values out;
        if (!config::validate(json, {}, {}, out, error))
            return false;
        applied = json;
        result = R"({"ok":true})";
        return true;
    }
    std::string games() override {
        return std::string(R"([{"id":"0100000000010000","title":"Lantern Harbor)") + gamesExtra + R"("}])";
    }
    std::string gamesExtra;  // after the title, for the glyph test
    std::string icon(uint64_t id) override { return id == 0x0100000000010000ull ? "\xFF\xD8jpeg" : ""; }
    std::string contents(uint64_t) override { return "[]"; }
    bool remove(uint64_t id, uint64_t content, std::string&) override {
        removedGame = id;
        removedContent = content;
        return true;
    }
    size_t saveCount(std::optional<uint64_t> id) override { return !id || *id == 0x0100000000010000ull ? 1 : 0; }
    std::function<long(char*, size_t)> saves(std::optional<uint64_t> id, std::string& name,
                                             std::string& error) override {
        if (id && *id != 0x0100000000010000ull) {
            error = "no_save";
            return nullptr;
        }
        writeFile(root / "save" / "progress.dat", "level 7");
        name = "saves.zip";
        const std::string dir = emu::toUtf8(root / "save");
        auto zip = std::make_shared<ZipStream>(std::vector<ZipStream::Root>{
            {"Lantern Harbor/Player/", [dir](std::string& path, std::string&) {
                 path = dir;
                 return true;
             }, nullptr}});
        return [zip](char* buffer, size_t size) { return zip->read(buffer, size); };
    }
    std::string uploadFolder() override { return emu::toUtf8(root / "uploads"); }
    bool freeSpace(const std::string& where, uint64_t& bytes) override {
        bytes = where == "temp" ? freeTemp : 100ull << 30;
        return true;
    }
    bool install(const std::string&, const std::string&, std::vector<std::string> paths, const std::string& target,
                 std::string&) override {
        installed = paths;
        installedTarget = target;
        return true;
    }
    void cancelInstall(const std::string&) override {}
    std::string installs() override { return "[]"; }
    std::string libraryUrl, statsUrl;  // as the console keeps them
    int hideFew = 3;
    int librarySaves = 0;
    bool libraryBusy = false;
    bool library(Library& now) override {
        if (libraryBusy)
            return false;
        now = {libraryUrl, statsUrl, hideFew};
        return true;
    }
    bool setLibrary(const LibraryChange& change, std::string& error) override {
        if (libraryBusy) {
            error = "busy";
            return false;
        }
        librarySaves++;
        if (change.url)
            libraryUrl = *change.url;
        if (change.statsUrl)
            statsUrl = *change.statsUrl;
        if (change.hideFew)
            hideFew = *change.hideFew;
        return true;
    }
    std::vector<FileSource> fileSourceList;  // as the console keeps them
    int fileSaves = 0;
    bool fileBusy = false;
    bool fileSources(std::vector<FileSource>& now) override {
        if (fileBusy)
            return false;
        now = fileSourceList;
        return true;
    }
    bool addFileSource(const std::string& url, std::string& error) override {
        if (fileBusy) {
            error = "busy";
            return false;
        }
        if (fileSourceList.size() >= library::files::kMaxSourceUrls) {
            error = "limit";
            return false;
        }
        for (const FileSource& source : fileSourceList)
            if (source.address == url) {
                error = "duplicate";
                return false;
            }
        fileSourceList.push_back({library::files::sourceIdOf(url), url});
        fileSaves++;
        return true;
    }
    bool removeFileSource(const std::string& id, std::string& error) override {
        if (fileBusy) {
            error = "busy";
            return false;
        }
        for (auto it = fileSourceList.begin(); it != fileSourceList.end(); ++it)
            if (it->id == id) {
                fileSourceList.erase(it);
                fileSaves++;
                return true;
            }
        error = "not_found";
        return false;
    }
    void did(const std::string& action) override { actions.push_back(action); }
};

struct Running {
    FakeTime time;
    WebAuth auth = time.make();
    FakeBackend backend;
    WebApi api{backend, auth};
    HttpServer server;
    std::atomic<bool> refuse{false};

    Running() {
        server.allow = [this](uint32_t peer) { return !refuse && allowedPeer(peer); };
        std::string error;
        REQUIRE(server.start(&api, {0}, 0x7F000001, error));
    }
    ~Running() { server.stop(); }

    std::string login(Client& c) {
        Response r = c.ask("POST", "/api/login", "{\"pin\":\"" + auth.pin() + "\"}", "X-Eqnx: 1\r\n");
        REQUIRE(r.status == 200);
        const std::string cookie = r.headers["set-cookie"];
        return "Cookie: " + cookie.substr(0, cookie.find(';')) + "\r\nX-Eqnx: 1\r\n";
    }
};

TEST_CASE("routes: the page needs no session, the API does") {
    Running run;
    Client c(run.server.port());
    Response page = c.ask("GET", "/");
    CHECK(page.status == 200);
    CHECK(page.headers["content-type"] == "text/html; charset=utf-8");
    CHECK(page.headers.count("content-security-policy"));
    CHECK(page.body.find("Equinox") != std::string::npos);
    CHECK(c.ask("GET", "/api/strings").status == 200);
    CHECK(c.ask("GET", "/api/hello").body.find("\"paired\":false") != std::string::npos);
    CHECK(c.ask("GET", "/api/games").status == 401);
    CHECK(c.ask("GET", "/nothing").status == 404);

    const std::string session = run.login(c);
    CHECK(c.ask("GET", "/api/hello", "", session).body.find("\"paired\":true") != std::string::npos);
    Response games = c.ask("GET", "/api/games", "", session);
    CHECK(games.status == 200);
    CHECK(games.body.find("Lantern Harbor") != std::string::npos);
    Response icon = c.ask("GET", "/api/games/0100000000010000/icon", "", session);
    CHECK(icon.status == 200);
    CHECK(icon.headers["content-type"] == "image/jpeg");
    CHECK(c.ask("GET", "/api/games/0100000000099999/icon", "", session).status == 404);
    CHECK(c.ask("GET", "/api/games/not-an-id/icon", "", session).status == 404);
    // Everything went over one connection.
    CHECK(run.server.connections() == 1);
    CHECK(run.backend.actions == std::vector<std::string>{"login"});
}

TEST_CASE("routes: the page's fonts, and no other file") {
    Running run;
    Client c(run.server.port());
    Response font = c.ask("GET", "/fonts/big_shoulders_900.ttf");
    CHECK(font.status == 200);
    CHECK(font.headers["content-type"] == "font/ttf");
    CHECK(font.headers["cache-control"] == "max-age=604800");
    CHECK(font.body == "ttf");
    // Listed, but the console does not have it.
    CHECK(c.ask("GET", "/fonts/hanken_grotesk_600.ttf").status == 404);
    // The backend has it, but the page does not list it.
    CHECK(c.ask("GET", "/fonts/other.ttf").status == 404);
    CHECK(c.ask("GET", "/fonts/../index.html").status == 404);
    CHECK(c.ask("GET", "/style.css").headers["cache-control"] == "no-store");
}

TEST_CASE("routes: a wrong PIN, then the lock") {
    Running run;
    Client c(run.server.port());
    const std::string wrong = run.auth.pin() == "000000" ? "111111" : "000000";
    Response r;
    for (int i = 0; i < WebAuth::kTriesBeforeLock; i++)
        r = c.ask("POST", "/api/login", "{\"pin\":\"" + wrong + "\"}", "X-Eqnx: 1\r\n");
    CHECK(r.status == 401);
    CHECK(r.body.find("\"wait\":30") != std::string::npos);
    r = c.ask("POST", "/api/login", "{\"pin\":\"" + run.auth.pin() + "\"}", "X-Eqnx: 1\r\n");
    CHECK(r.status == 429);
    CHECK(c.ask("POST", "/api/login", "not json", "X-Eqnx: 1\r\n").status == 400);
}

TEST_CASE("routes: what another page or a name cannot do") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    const std::string cookieOnly = session.substr(0, session.find("X-Eqnx"));
    // No header of our page: refused before anything runs.
    CHECK(c.ask("DELETE", "/api/games/0100000000010000", "{\"confirm\":true}", cookieOnly).status == 403);
    CHECK(c.ask("POST", "/api/login", "{\"pin\":\"1\"}").status == 403);
    // Another site.
    CHECK(c.ask("PUT", "/api/settings", "{}", session + "Origin: http://evil.example\r\n").status == 403);
    // A name that points at the console (DNS rebinding).
    Client d(run.server.port());
    d.sendAll("GET / HTTP/1.1\r\nHost: evil.example\r\n\r\n");
    CHECK(d.read().status == 403);
    CHECK(run.backend.removedGame == 0);
}

TEST_CASE("routes: an address outside the home network is refused at once") {
    Running run;
    run.refuse = true;
    Client c(run.server.port());
    // Answered on accept, before any request: a request sent first could be
    // left unread at the close, and Windows then drops the 403 (reset).
    Response r = c.read();
    CHECK(r.status == 403);
}

TEST_CASE("routes: settings need a confirmation and valid values") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    CHECK(c.ask("PUT", "/api/settings", R"({"values":{"fps":60}})", session).status == 409);
    Response bad = c.ask("PUT", "/api/settings", R"({"values":{"fps":61},"confirm":true})", session);
    CHECK(bad.status == 422);
    CHECK(bad.body.find("fps: not_a_choice") != std::string::npos);
    CHECK(run.backend.applied.empty());
    CHECK(c.ask("PUT", "/api/settings", R"({"values":{"fps":60},"confirm":true})", session).status == 200);
    CHECK(run.backend.applied == R"({"fps":60})");
    CHECK(c.ask("POST", "/api/settings", "{}", session).status == 405);
}

TEST_CASE("routes: the library's two addresses, read and saved as the console's keyboard takes them") {
    Running run;
    run.backend.libraryUrl = "http://192.168.1.20:8000/catalog.json";
    Client c(run.server.port());
    CHECK(c.ask("GET", "/api/library").status == 401);
    CHECK(c.ask("PUT", "/api/library", R"({"values":{"url":""},"confirm":true})").status == 403);
    const std::string session = run.login(c);

    Response now = c.ask("GET", "/api/library", "", session);
    CHECK(now.status == 200);
    CHECK(now.body ==
          R"({"url":"http://192.168.1.20:8000/catalog.json","stats_url":"","max":1024,"hide_few":3,"hide_few_max":1000})");

    // Valid: spaces around are dropped, as on the console; the other one stays.
    Response saved = c.ask("PUT", "/api/library",
                           R"({"values":{"stats_url":"  https://stats.example/s.json\n"},"confirm":true})", session);
    CHECK(saved.status == 200);
    CHECK(saved.body.find(R"("stats_url":"https://stats.example/s.json")") != std::string::npos);
    CHECK(run.backend.statsUrl == "https://stats.example/s.json");
    CHECK(run.backend.libraryUrl == "http://192.168.1.20:8000/catalog.json");
    CHECK(run.backend.actions.back() == "library");
    // Empty forgets it.
    CHECK(c.ask("PUT", "/api/library", R"({"values":{"url":""},"confirm":true})", session).status == 200);
    CHECK(run.backend.libraryUrl.empty());
    CHECK(run.backend.librarySaves == 2);

    // Invalid: nothing saved, the field named.
    const auto refused = [&](const std::string& body, const std::string& field) {
        Response r = c.ask("PUT", "/api/library", body, session);
        CHECK(r.status == 422);
        CHECK(r.body == "{\"error\":\"invalid\",\"field\":\"" + field + "\"}");
    };
    refused(R"({"values":{"url":"ftp://files.example/catalog.json"},"confirm":true})", "url");
    refused(R"({"values":{"url":"sdmc:/library.json"},"confirm":true})", "url");
    refused(R"({"values":{"url":"https://a.example/x y.json"},"confirm":true})", "url");
    refused(R"({"values":{"url":"https://a.example/a\u0001.json"},"confirm":true})", "url");
    refused(R"({"values":{"stats_url":"https://"},"confirm":true})", "stats_url");
    refused(R"({"values":{"stats_url":42},"confirm":true})", "stats_url");
    refused(R"({"values":{"url":"https://a.example/ok.json","stats_url":"nope"},"confirm":true})", "stats_url");
    refused(R"({"values":{"other":"https://a.example/"},"confirm":true})", "other");
    refused("{\"values\":{\"url\":\"https://a.example/" + std::string(1024, 'a') + "\"},\"confirm\":true}", "url");
    CHECK(run.backend.librarySaves == 2);
    CHECK(run.backend.libraryUrl.empty());

    CHECK(c.ask("PUT", "/api/library", R"({"values":{"url":"https://a.example/c.json"}})", session).status == 409);
    CHECK(c.ask("PUT", "/api/library", R"({"values":{},"confirm":true})", session).status == 400);
    CHECK(c.ask("PUT", "/api/library", "not json", session).status == 400);
    CHECK(c.ask("POST", "/api/library", "{}", session).status == 405);
    run.backend.libraryBusy = true;
    CHECK(c.ask("GET", "/api/library", "", session).status == 503);
    CHECK(c.ask("PUT", "/api/library", R"({"values":{"url":""},"confirm":true})", session).status == 503);
    CHECK(run.backend.librarySaves == 2);
}

TEST_CASE("routes: the file sources, shown without user and password, added and removed as the console checks them") {
    Running run;
    Client c(run.server.port());
    CHECK(c.ask("GET", "/api/library/files").status == 401);
    const std::string session = run.login(c);
    run.backend.fileSourceList = {
        {library::files::sourceIdOf("https://u:secret@h.example/a.json"), "https://u:secret@h.example/a.json"}};
    const std::string first = run.backend.fileSourceList[0].id;

    Response now = c.ask("GET", "/api/library/files", "", session);
    CHECK(now.status == 200);
    CHECK(now.body.find("secret") == std::string::npos);
    CHECK(now.body == "{\"sources\":[{\"id\":\"" + first + "\",\"address\":\"https://h.example/a.json\"}],\"max\":8}");

    // Refused: nothing saved; the field named, or the reason.
    CHECK(c.ask("POST", "/api/library/files", R"({"add":"https://a.example/b.json"})", session).status == 409);
    CHECK(c.ask("POST", "/api/library/files", R"({"add":"https://a.example/b.json","remove":"ab","confirm":true})", session).status == 400);
    CHECK(c.ask("POST", "/api/library/files", R"({"confirm":true})", session).status == 400);
    CHECK(c.ask("POST", "/api/library/files", "not json", session).status == 400);
    CHECK(c.ask("PUT", "/api/library/files", "{}", session).status == 405);
    Response bad = c.ask("POST", "/api/library/files", R"({"add":"ftp://files.example/a.json","confirm":true})", session);
    CHECK(bad.status == 422);
    CHECK(bad.body == R"({"error":"invalid","field":"add"})");
    CHECK(c.ask("POST", "/api/library/files", R"({"add":42,"confirm":true})", session).status == 422);
    CHECK(c.ask("POST", "/api/library/files", R"({"remove":"../x","confirm":true})", session).status == 400);
    CHECK(run.backend.fileSaves == 0);

    // Valid: added, and the list comes back with the address without its password.
    Response added = c.ask("POST", "/api/library/files",
                           R"({"add":"https://v:pw@b.example/b.json","confirm":true})", session);
    CHECK(added.status == 200);
    CHECK(added.body.find("pw") == std::string::npos);
    CHECK(added.body.find("\"address\":\"https://b.example/b.json\"") != std::string::npos);
    CHECK(run.backend.fileSaves == 1);
    CHECK(run.backend.actions.back() == "library");
    const std::string second = run.backend.fileSourceList[1].id;

    // Duplicate, as kept.
    Response dup = c.ask("POST", "/api/library/files",
                         R"({"add":"https://u:secret@h.example/a.json","confirm":true})", session);
    CHECK(dup.status == 422);
    CHECK(dup.body == R"({"error":"duplicate"})");

    // The limit: 8 in all, then one more is refused.
    for (int i = 0; i < 6; i++) {
        Response r = c.ask("POST", "/api/library/files",
                           "{\"add\":\"https://c" + std::to_string(i) + ".example/x.json\",\"confirm\":true}", session);
        CHECK(r.status == 200);
    }
    CHECK(run.backend.fileSourceList.size() == 8);
    Response full = c.ask("POST", "/api/library/files", R"({"add":"https://d.example/x.json","confirm":true})", session);
    CHECK(full.status == 422);
    CHECK(full.body == R"({"error":"limit"})");

    // Removed by id; an id not kept, or one that is not an id, is refused.
    CHECK(c.ask("POST", "/api/library/files", R"({"remove":"0123456789abcdef","confirm":true})", session).status == 404);
    CHECK(c.ask("POST", "/api/library/files", "{\"remove\":\"" + second + "\",\"confirm\":true}", session).status == 200);
    CHECK(run.backend.fileSourceList.size() == 7);
    CHECK(run.backend.fileSaves == 8);

    // The console busy: nothing answered.
    run.backend.fileBusy = true;
    CHECK(c.ask("GET", "/api/library/files", "", session).status == 503);
    CHECK(c.ask("POST", "/api/library/files", R"({"add":"https://e.example/x.json","confirm":true})", session).status == 503);
    CHECK(c.ask("POST", "/api/library/files", "{\"remove\":\"" + first + "\",\"confirm\":true}", session).status == 503);
    CHECK(run.backend.fileSaves == 8);
}

TEST_CASE("routes: the library's limit of sources, a whole number from 0 (off)") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    const auto put = [&](const std::string& values) {
        return c.ask("PUT", "/api/library", "{\"values\":" + values + ",\"confirm\":true}", session);
    };
    Response saved = put(R"({"hide_few":5})");
    CHECK(saved.status == 200);
    CHECK(saved.body.find(R"("hide_few":5)") != std::string::npos);
    CHECK(run.backend.hideFew == 5);
    CHECK(put(R"({"hide_few":0})").status == 200);
    CHECK(run.backend.hideFew == 0);
    // With an address: both or none.
    CHECK(put(R"({"hide_few":2,"url":"https://a.example/c.json"})").status == 200);
    CHECK(run.backend.hideFew == 2);
    CHECK(run.backend.libraryUrl == "https://a.example/c.json");
    const int saves = run.backend.librarySaves;
    for (const char* bad : {R"({"hide_few":-1})", R"({"hide_few":1001})", R"({"hide_few":2.5})", R"({"hide_few":"3"})",
                            R"({"hide_few":true})", R"({"hide_few":null})", R"({"hide_few":4,"url":"nope"})"}) {
        Response r = put(bad);
        CHECK(r.status == 422);
        CHECK(r.body.find("\"field\":") != std::string::npos);
    }
    CHECK(run.backend.librarySaves == saves);
    CHECK(run.backend.hideFew == 2);
    CHECK(put(R"({"hide_few":1000})").status == 200);
    CHECK(run.backend.hideFew == 1000);
}

TEST_CASE("routes: a route that fails answers 500 with the reason, the server goes on") {
    Running run;
    std::mutex lock;
    std::vector<std::string> lines;
    run.server.stop();
    run.server.log = [&](const std::string& line) {
        std::lock_guard<std::mutex> guard(lock);
        lines.push_back(line);
    };
    std::string error;
    REQUIRE(run.server.start(&run.api, {0}, 0x7F000001, error));
    Client c(run.server.port());
    const std::string session = run.login(c);
    run.backend.failSettings = "settings: no value for \"guide_system\"";
    Response r = c.ask("GET", "/api/settings", "", session);
    CHECK(r.status == 500);
    CHECK(r.body == R"({"error":"internal","detail":"settings: no value for \"guide_system\""})");
    // Same connection, still served.
    CHECK(c.ask("GET", "/api/games", "", session).status == 200);
    run.backend.failSettings = "busy";
    r = c.ask("GET", "/api/settings", "", session);
    CHECK(r.status == 503);
    CHECK(r.body == R"({"error":"busy"})");
    run.backend.failSettings.clear();
    CHECK(c.ask("GET", "/api/settings", "", session).status == 200);
    CHECK(run.server.connections() == 1);
    std::lock_guard<std::mutex> guard(lock);
    const auto has = [&](const std::string& text) {
        return std::find(lines.begin(), lines.end(), text) != lines.end();
    };
    CHECK(has("web: GET /api/settings"));
    CHECK(has("web: GET /api/settings failed: settings: no value for \"guide_system\""));
    CHECK(has("web: GET /api/settings -> 500"));
    CHECK(has("web: GET /api/settings -> 503"));
    CHECK(has("web: GET /api/games -> 200"));
}

TEST_CASE("settings: the console's list, built on other threads at once") {
    config::Limits limits;
    limits.console = true;
    const std::vector<config::Field> mine = config::fields(limits);
    std::atomic<int> same{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; i++)
        threads.emplace_back([&] {
            for (int n = 0; n < 50; n++) {
                const std::vector<config::Field> list = config::fields(limits);
                config::Values out;
                std::string error;
                if (list.size() == mine.size() &&
                    config::validate(R"({"guide_system":1,"decoder_clock":true})", {}, limits, out, error))
                    same++;
            }
        });
    for (auto& t : threads)
        t.join();
    CHECK(same == 200);
    CHECK(config::find(mine, "guide_system"));
    CHECK(config::find(mine, "overlay_system"));
    CHECK(config::find(mine, "decoder_clock"));
}

TEST_CASE("routes: removing needs a confirmation") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    CHECK(c.ask("DELETE", "/api/games/0100000000010000", "{}", session).status == 409);
    CHECK(run.backend.removedGame == 0);
    CHECK(c.ask("DELETE", "/api/games/0100000000010000", "{\"confirm\":true}", session).status == 200);
    CHECK(run.backend.removedGame == 0x0100000000010000ull);
    CHECK(c.ask("DELETE", "/api/games/0100000000010000/contents/0100000000010800", "{\"confirm\":true}", session)
              .status == 200);
    CHECK(run.backend.removedContent == 0x0100000000010800ull);
    // The base game is the whole game: not removed as a "content".
    CHECK(c.ask("DELETE", "/api/games/0100000000010000/contents/0100000000010000", "{\"confirm\":true}", session)
              .status == 404);
}

TEST_CASE("routes: a save backup streams a zip") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    Response r = c.ask("GET", "/api/games/0100000000010000/save.zip", "", session);
    CHECK(r.status == 200);
    CHECK(r.headers["content-type"] == "application/zip");
    CHECK(r.headers["connection"] == "close");
    auto files = unzip(r.body);
    CHECK(files["Lantern Harbor/Player/progress.dat"] == "level 7");
    Client e(run.server.port());
    CHECK(e.ask("GET", "/api/games/0100000000010000/saves", "", session).body == "{\"count\":1}");
    CHECK(e.ask("GET", "/api/games/0100000000099999/saves", "", session).body == "{\"count\":0}");
    CHECK(e.ask("GET", "/api/saves", "", session).body == "{\"count\":1}");
    Client d(run.server.port());
    CHECK(d.ask("GET", "/api/games/0100000000099999/save.zip", "", session).status == 404);
}

TEST_CASE("routes: idle connections give way to a new one") {
    Running run;
    std::vector<std::unique_ptr<Client>> idle;
    for (int i = 0; i < HttpServer::kMaxConnections; i++) {
        idle.push_back(std::make_unique<Client>(run.server.port()));
        CHECK(idle.back()->ask("GET", "/api/strings").status == 200);
    }
    Client fresh(run.server.port());
    CHECK(fresh.ask("GET", "/api/strings").status == 200);
    CHECK(run.server.connections() <= HttpServer::kMaxConnections);
}

static std::string uploadHead(const std::string& boundary, const std::string& name) {
    return "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + name +
           "\"\r\nContent-Type: application/octet-stream\r\n\r\n";
}

TEST_CASE("routes: upload, check of names and space, install in order") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);

    CHECK(c.ask("POST", "/api/uploads", R"({"files":[{"name":"../x.nsp","size":5}],"target":"sd"})", session)
              .status == 400);
    CHECK(c.ask("POST", "/api/uploads", R"({"files":[{"name":"game.xci","size":5}],"target":"sd"})", session)
              .status == 400);
    CHECK(c.ask("POST", "/api/uploads", R"({"files":[{"name":"game.nsp","size":5}],"target":"usb"})", session)
              .status == 400);
    run.backend.freeTemp = 1000;
    Response full =
        c.ask("POST", "/api/uploads", R"({"files":[{"name":"game.nsp","size":5}],"target":"sd"})", session);
    CHECK(full.status == 507);
    CHECK(full.body.find("no_space") != std::string::npos);
    run.backend.freeTemp = 100ull << 30;

    const uint64_t big = 200ull * 1024 * 1024;
    const std::string files = R"({"files":[{"name":"Game [0100000000010800][v65536].nsp","size":)" +
                              std::to_string(big) +
                              R"(},{"name":"Game [0100000000010000][v0].nsz","size":4}],"target":"nand"})";
    Response begun = c.ask("POST", "/api/uploads", files, session);
    REQUIRE(begun.status == 200);
    const std::string id = begun.body.substr(7, begun.body.size() - 9);
    REQUIRE(id.rfind("web-", 0) == 0);

    // Not announced: refused.
    const std::string boundary = "----eqxTestBoundary";
    {
        const std::string body = uploadHead(boundary, "other.nsp") + "abcd\r\n--" + boundary + "--\r\n";
        Client u(run.server.port());
        Response r = u.ask("POST", "/api/uploads/" + id + "/files", body,
                           session + "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n");
        CHECK(r.status == 400);
        CHECK(r.body.find("not_announced") != std::string::npos);
    }
    // Installing before every file is in: refused.
    CHECK(c.ask("POST", "/api/uploads/" + id + "/install", "{}", session).status == 409);

    // The big one, generated as it is sent.
    {
        const std::string head = uploadHead(boundary, "Game [0100000000010800][v65536].nsp");
        const std::string tail = "\r\n--" + boundary + "--\r\n";
        Client u(run.server.port());
        u.sendAll("POST /api/uploads/" + id + "/files HTTP/1.1\r\nHost: 127.0.0.1\r\n" + session +
                  "Content-Type: multipart/form-data; boundary=" + boundary +
                  "\r\nContent-Length: " + std::to_string(head.size() + big + tail.size()) + "\r\n\r\n" + head);
        std::vector<char> block(1 << 20);
        for (size_t i = 0; i < block.size(); i++)
            block[i] = (char)(i * 31 + 7);
        const auto start = std::chrono::steady_clock::now();
        for (uint64_t sent = 0; sent < big; sent += block.size())
            u.sendAll(block.data(), (size_t)std::min<uint64_t>(block.size(), big - sent));
        u.sendAll(tail);
        Response r = u.read();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        MESSAGE("upload over loopback to disk: " << (big / 1048576.0) / seconds << " MB/s");
        CHECK(r.status == 200);
        const fs::path stored = run.backend.root / "uploads" / id / "Game [0100000000010800][v65536].nsp";
        CHECK(fs::file_size(stored) == big);
        std::ifstream in(stored, std::ios::binary);
        std::vector<char> check(block.size());
        in.read(check.data(), check.size());
        CHECK(std::memcmp(check.data(), block.data(), block.size()) == 0);
    }
    // A file larger than announced: refused, nothing left behind.
    {
        const std::string body = uploadHead(boundary, "Game [0100000000010000][v0].nsz") + "toolong\r\n--" +
                                 boundary + "--\r\n";
        Client u(run.server.port());
        Response r = u.ask("POST", "/api/uploads/" + id + "/files", body,
                           session + "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n");
        CHECK(r.status == 400);
        CHECK_FALSE(fs::exists(run.backend.root / "uploads" / id / "Game [0100000000010000][v0].nsz.part"));
    }
    {
        const std::string body =
            uploadHead(boundary, "Game [0100000000010000][v0].nsz") + "base\r\n--" + boundary + "--\r\n";
        Client u(run.server.port());
        CHECK(u.ask("POST", "/api/uploads/" + id + "/files", body,
                    session + "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n")
                  .status == 200);
    }
    Response progress = c.ask("GET", "/api/uploads", "", session);
    CHECK(progress.body.find("\"received\":" + std::to_string(big)) != std::string::npos);

    CHECK(c.ask("POST", "/api/uploads/" + id + "/install", "{}", session).status == 200);
    REQUIRE(run.backend.installed.size() == 2);
    CHECK(run.backend.installedTarget == "nand");
    CHECK(c.ask("POST", "/api/uploads/" + id + "/install", "{}", session).status == 409);
    // A second batch dropped before it is submitted: its folder goes.
    Response other =
        c.ask("POST", "/api/uploads", R"({"files":[{"name":"x.nsp","size":5}],"target":"sd"})", session);
    const std::string otherId = other.body.substr(7, other.body.size() - 9);
    CHECK(fs::exists(run.backend.root / "uploads" / otherId));
    CHECK(c.ask("DELETE", "/api/uploads/" + otherId, "{}", session).status == 200);
    CHECK_FALSE(fs::exists(run.backend.root / "uploads" / otherId));
}

TEST_CASE("routes: an upload cut in the middle leaves nothing") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    Response begun =
        c.ask("POST", "/api/uploads", R"({"files":[{"name":"cut.nsp","size":1000000}],"target":"sd"})", session);
    const std::string id = begun.body.substr(7, begun.body.size() - 9);
    const std::string boundary = "b0und";
    {
        Client u(run.server.port());
        const std::string head = uploadHead(boundary, "cut.nsp");
        u.sendAll("POST /api/uploads/" + id + "/files HTTP/1.1\r\nHost: 127.0.0.1\r\n" + session +
                  "Content-Type: multipart/form-data; boundary=" + boundary +
                  "\r\nContent-Length: 2000000\r\n\r\n" + head + std::string(5000, 'z'));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }  // closed
    for (int i = 0; i < 40 && fs::exists(run.backend.root / "uploads" / id / "cut.nsp.part"); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_FALSE(fs::exists(run.backend.root / "uploads" / id / "cut.nsp.part"));
    CHECK_FALSE(fs::exists(run.backend.root / "uploads" / id / "cut.nsp"));
}

TEST_CASE("routes: a file over the FAT32 size is kept in parts the installer reads") {
    Running run;
    run.api.partSize = 1 << 20;  // 4 GiB on the console
    Client c(run.server.port());
    const std::string session = run.login(c);
    const std::string name = "Big Game [0100000000020000][v0].nsp";
    const size_t size = 3 * (1 << 20) + 12345;
    std::string data(size, '\0');
    for (size_t i = 0; i < size; i++)
        data[i] = (char)(i * 7 + i / 4096);
    Response begun = c.ask("POST", "/api/uploads",
                           R"({"files":[{"name":"Big Update [0100000000020800][v65536].nsp","size":3},{"name":")" +
                               name + R"(","size":)" + std::to_string(size) + R"(}],"target":"sd"})",
                           session);
    REQUIRE(begun.status == 200);
    const std::string id = begun.body.substr(7, begun.body.size() - 9);
    const std::string boundary = "partsBoundary";
    Client u(run.server.port());
    Response r = u.ask("POST", "/api/uploads/" + id + "/files",
                       uploadHead(boundary, name) + data + "\r\n--" + boundary + "--\r\n",
                       session + "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n");
    REQUIRE(r.status == 200);
    const fs::path stored = run.backend.root / "uploads" / id / name;
    REQUIRE(fs::is_directory(stored));
    CHECK(fs::file_size(stored / "00") == (1u << 20));
    CHECK(fs::file_size(stored / "03") == 12345);
    CHECK_FALSE(fs::exists(stored / "04"));
    pkg::PartedFile parted;
    REQUIRE(parted.open(stored));
    REQUIRE(parted.size() == size);
    std::string back(size, '\0');
    REQUIRE(parted.read(0, (uint8_t*)back.data(), size));
    CHECK(back == data);
    // Named after its base game, not the first file.
    CHECK(c.ask("GET", "/api/uploads", "", session).body.find("\"name\":\"Big Game [0100000000020000][v0]\"") !=
          std::string::npos);
}

TEST_CASE("routes: a refusal half way reaches the browser, the rest is read and dropped") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    Response begun =
        c.ask("POST", "/api/uploads", R"({"files":[{"name":"small.nsp","size":10}],"target":"sd"})", session);
    const std::string id = begun.body.substr(7, begun.body.size() - 9);
    // Announced 10 bytes, sends 4 MB: refused at the headers, the body keeps coming.
    Client u(run.server.port());
    const uint64_t length = 4ull << 20;
    u.sendAll("POST /api/uploads/" + id + "/files HTTP/1.1\r\nHost: 127.0.0.1\r\n" + session +
              "Content-Type: multipart/form-data; boundary=x\r\nContent-Length: " + std::to_string(length) +
              "\r\n\r\n");
    const std::string block(1 << 16, 'q');
    for (uint64_t sent = 0; sent < length; sent += block.size())
        u.sendAll(block);
    Response r = u.read();
    CHECK(r.status == 413);
}

TEST_CASE("routes: a batch cancelled while it uploads leaves nothing") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    const size_t size = 3 << 20;
    Response begun = c.ask("POST", "/api/uploads",
                           R"({"files":[{"name":"gone.nsp","size":)" + std::to_string(size) + R"(}],"target":"sd"})",
                           session);
    const std::string id = begun.body.substr(7, begun.body.size() - 9);
    const std::string boundary = "cancelB";
    const std::string head = uploadHead(boundary, "gone.nsp"), tail = "\r\n--" + boundary + "--\r\n";
    Client u(run.server.port());
    u.sendAll("POST /api/uploads/" + id + "/files HTTP/1.1\r\nHost: 127.0.0.1\r\n" + session +
              "Content-Type: multipart/form-data; boundary=" + boundary +
              "\r\nContent-Length: " + std::to_string(head.size() + size + tail.size()) + "\r\n\r\n" + head +
              std::string(1 << 20, 'a'));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(c.ask("DELETE", "/api/uploads/" + id, "{}", session).status == 200);
    u.sendAll(std::string(size - (1 << 20), 'b') + tail);
    Response r = u.read();
    CHECK(r.status == 400);
    CHECK(r.body.find("cancelled") != std::string::npos);
    for (int i = 0; i < 40 && fs::exists(run.backend.root / "uploads" / id); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_FALSE(fs::exists(run.backend.root / "uploads" / id));
}

TEST_CASE("server: HEAD gets the headers only; two different lengths are refused") {
    Running run;
    {
        Client c(run.server.port());
        c.sendAll("HEAD / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
        std::string raw;
        char buffer[4096];
        int n;
        while ((n = recv(c.fd(), buffer, sizeof buffer, 0)) > 0)
            raw.append(buffer, n);
        CHECK(raw.rfind("HTTP/1.1 200", 0) == 0);
        const size_t end = raw.find("\r\n\r\n");
        REQUIRE(end != std::string::npos);
        CHECK(raw.size() == end + 4);  // nothing after the headers
        CHECK(raw.find("Content-Length:") != std::string::npos);
    }
    {
        Client c(run.server.port());
        c.sendAll("POST /api/login HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Eqnx: 1\r\nContent-Length: 2\r\n"
                  "Content-Length: 3\r\n\r\n{}");
        CHECK(c.read().status == 400);
    }
}

TEST_CASE("server: malformed requests") {
    Running run;
    {
        Client c(run.server.port());
        c.sendAll("NOT A REQUEST\r\n\r\n");
        CHECK(c.read().status == 400);
    }
    {
        Client c(run.server.port());
        c.sendAll("POST /api/login HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n");
        CHECK(c.read().status == 411);
    }
    {
        Client c(run.server.port());
        c.sendAll("POST /api/login HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Eqnx: 1\r\nContent-Length: 1000000\r\n\r\n");
        CHECK(c.read().status == 413);
    }
    {
        Client c(run.server.port());
        // Exactly a full buffer and no end of the headers: nothing left unread.
        const std::string start = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Big: ";
        c.sendAll(start + std::string(HttpServer::kInBuffer - start.size(), 'a'));
        CHECK(c.read().status == 431);
    }
}

TEST_CASE("button glyphs: each known one by name, an unknown one as ?, other text intact") {
    const std::pair<char32_t, std::string> known[] = {
        {0xE0E0, "A"},  {0xE0E1, "B"},  {0xE0E2, "X"},  {0xE0E3, "Y"},   {0xE0E4, "L"},  {0xE0E5, "R"},
        {0xE0E6, "ZL"}, {0xE0E7, "ZR"}, {0xE0EB, "\u2191"}, {0xE0EC, "\u2193"}, {0xE0ED, "\u2190"},
        {0xE0EE, "\u2192"}, {0xE0EF, "+"}, {0xE0F0, "\u2212"}, {0xE104, "L3"}, {0xE105, "R3"}};
    const auto utf8 = [](char32_t cp) {
        std::string s;
        s += (char)(0xE0 | (cp >> 12));
        s += (char)(0x80 | ((cp >> 6) & 0x3F));
        s += (char)(0x80 | (cp & 0x3F));
        return s;
    };
    for (const auto& [glyph, name] : known) {
        CAPTURE((unsigned)glyph);
        CHECK(readableKeys("press " + utf8(glyph) + "!") == "press \u27e6" + name + "\u27e7!");
    }
    // The console's own line, as the page got it.
    CHECK(readableKeys("Trocar \uE0E2/\uE0E3 e \uE0E0/\uE0E1") ==
          "Trocar \u27e6X\u27e7/\u27e6Y\u27e7 e \u27e6A\u27e7/\u27e6B\u27e7");
    // Unknown, at both ends of the private use area.
    CHECK(readableKeys("\uE016 Natinusala") == "\u27e6?\u27e7 Natinusala");
    CHECK(readableKeys(utf8(0xE000) + utf8(0xF8FF)) == "\u27e6?\u27e7\u27e6?\u27e7");
    // Untouched: plain and accented text, other scripts, emoji, a cut sequence.
    for (const std::string text : {std::string("Configura\u00e7\u00f5es: v\u00eddeo"), std::string("\u65e5\u672c\u8a9e \uFF01"),
                                   std::string("\U0001F3AE"), std::string("\xEE\x80"), std::string()})
        CHECK(readableKeys(text) == text);
}

TEST_CASE("routes: what the console writes reaches the page without its glyphs") {
    Running run;
    Client c(run.server.port());
    const std::string session = run.login(c);
    run.backend.gamesExtra = " \uE0E0";
    Response games = c.ask("GET", "/api/games", "", session);
    CHECK(games.body.find("Lantern Harbor \u27e6A\u27e7") != std::string::npos);
    run.backend.failSettings = "no value for \uE0E0";
    Response r = c.ask("GET", "/api/settings", "", session);
    CHECK(r.status == 500);
    CHECK(r.body.find("no value for \u27e6A\u27e7") != std::string::npos);
    CHECK(r.body.find("\xEE") == std::string::npos);
    // The page's own files are left as they are.
    CHECK(c.ask("GET", "/").body.find("Equinox") != std::string::npos);
}

TEST_CASE("names an upload may have") {
    CHECK(WebApi::uploadName("Game [0100000000010000][v0].nsp"));
    CHECK(WebApi::uploadName("jogo.NSZ"));
    CHECK_FALSE(WebApi::uploadName("game.xci"));
    CHECK_FALSE(WebApi::uploadName("../game.nsp"));
    CHECK_FALSE(WebApi::uploadName("a\\game.nsp"));
    CHECK_FALSE(WebApi::uploadName(".nsp"));
    CHECK_FALSE(WebApi::uploadName(""));
    CHECK_FALSE(WebApi::uploadName(std::string(250, 'a') + ".nsp"));
}
