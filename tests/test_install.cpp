// The package installer on the host: the stream, the journal and the service,
// against the PC backend and packages built here. No real game is involved.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "install/install_backend.hpp"
#include "install/install_journal.hpp"
#include "install/package_stream.hpp"
#include "install/parted_file.hpp"
#include "install/stream_buffer.hpp"
#include "install_service.hpp"
#include "torrent/core/util.h"
#include "torrent_fixtures.hpp"

#include <borealis.hpp>
#include <mbedtls/aes.h>
#include <zstd.h>

#include <chrono>
#include <cstring>
#include <functional>
#include <atomic>
#include <random>
#include <thread>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using torrent_fixtures::freshDir;
using torrent_fixtures::readFile;

namespace {

void writeFile(const fs::path& path, const std::vector<uint8_t>& bytes) {
    torrent_fixtures::writeFile(path, bytes.data(), bytes.size());
}

constexpr size_t kNcaHeader = 0x4000;
const char* kBaseId = "0100AAAAAAAAA000";
const char* kUpdateId = "0100AAAAAAAAA800";
const char* kDlcId = "0100AAAAAAAAB001";

bool pump(const std::function<bool()>& done, int seconds = 30) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    for (;;) {
        brls::runSync();
        if (done()) return true;
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; i++) out.push_back(static_cast<uint8_t>(v >> (i * 8)));
}
void put64(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; i++) out.push_back(static_cast<uint8_t>(v >> (i * 8)));
}
void append(std::vector<uint8_t>& out, const std::vector<uint8_t>& more) {
    out.insert(out.end(), more.begin(), more.end());
}

// Bytes zstd shrinks to a little over half.
std::vector<uint8_t> compressible(size_t size, uint32_t seed) {
    std::vector<uint8_t> data(size);
    uint32_t x = seed;
    for (size_t i = 0; i < size; i += 2) {
        x = x * 1664525u + 1013904223u;
        data[i] = static_cast<uint8_t>(x >> 24);
    }
    return data;
}

std::vector<uint8_t> noise(size_t size, uint32_t seed) {
    std::vector<uint8_t> data(size);
    uint32_t x = seed;
    for (uint8_t& byte : data) {
        x = x * 1664525u + 1013904223u;
        byte = static_cast<uint8_t>(x >> 24);
    }
    return data;
}

struct Entry {
    std::string name;
    std::vector<uint8_t> data;
};

std::vector<uint8_t> pfs0(const std::vector<Entry>& entries) {
    std::vector<uint8_t> strings;
    std::vector<uint32_t> nameAt;
    for (const Entry& entry : entries) {
        nameAt.push_back(static_cast<uint32_t>(strings.size()));
        strings.insert(strings.end(), entry.name.begin(), entry.name.end());
        strings.push_back(0);
    }
    while (strings.size() % 16) strings.push_back(0);
    std::vector<uint8_t> out = {'P', 'F', 'S', '0'};
    put32(out, static_cast<uint32_t>(entries.size()));
    put32(out, static_cast<uint32_t>(strings.size()));
    put32(out, 0);
    uint64_t at = 0;
    for (size_t i = 0; i < entries.size(); i++) {
        put64(out, at);
        put64(out, entries[i].data.size());
        put32(out, nameAt[i]);
        put32(out, 0);
        at += entries[i].data.size();
    }
    append(out, strings);
    for (const Entry& entry : entries) append(out, entry.data);
    return out;
}

const uint8_t kKey[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
const uint8_t kCounter[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7};

// AES-128-CTR as an NCA section has it: the low half of the counter is the
// block number of the byte's place in the whole file.
void ctr(std::vector<uint8_t>& data, uint64_t fileOffset) {
    REQUIRE(fileOffset % 16 == 0);
    uint8_t counter[16], stream[16];
    memcpy(counter, kCounter, 8);
    const uint64_t block = fileOffset >> 4;
    for (int i = 0; i < 8; i++) counter[15 - i] = static_cast<uint8_t>(block >> (i * 8));
    size_t used = 0;
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    REQUIRE(mbedtls_aes_setkey_enc(&aes, kKey, 128) == 0);
    REQUIRE(mbedtls_aes_crypt_ctr(&aes, data.size(), &used, counter, stream, data.data(), data.data()) == 0);
    mbedtls_aes_free(&aes);
}

struct Ncz {
    std::vector<uint8_t> packed;  // the .ncz entry
    std::vector<uint8_t> nca;     // what must reach the console
};

// One encrypted section after the NCA header. `blockExponent` 0: one solid
// Zstandard stream; otherwise independent blocks of 2^exponent bytes.
Ncz ncz(size_t bodySize, int blockExponent, uint32_t seed, bool incompressible = false) {
    const std::vector<uint8_t> header = noise(kNcaHeader, seed);
    const std::vector<uint8_t> plain =
        incompressible ? noise(bodySize, seed + 1) : compressible(bodySize, seed + 1);
    Ncz out;
    out.nca = header;
    std::vector<uint8_t> body = plain;
    ctr(body, kNcaHeader);
    append(out.nca, body);

    out.packed = header;
    const char* magic = "NCZSECTN";
    out.packed.insert(out.packed.end(), magic, magic + 8);
    put64(out.packed, 1);
    put64(out.packed, kNcaHeader);
    put64(out.packed, bodySize);
    put64(out.packed, 3);  // AES-CTR
    put64(out.packed, 0);
    out.packed.insert(out.packed.end(), kKey, kKey + 16);
    out.packed.insert(out.packed.end(), kCounter, kCounter + 16);
    if (blockExponent == 0) {
        std::vector<uint8_t> packed(ZSTD_compressBound(plain.size()));
        const size_t size = ZSTD_compress(packed.data(), packed.size(), plain.data(), plain.size(), 3);
        REQUIRE(!ZSTD_isError(size));
        packed.resize(size);
        append(out.packed, packed);
        return out;
    }
    const size_t blockSize = size_t{1} << blockExponent;
    std::vector<std::vector<uint8_t>> blocks;
    for (size_t at = 0; at < plain.size(); at += blockSize) {
        const size_t count = std::min(blockSize, plain.size() - at);
        std::vector<uint8_t> packed(ZSTD_compressBound(count));
        const size_t size = ZSTD_compress(packed.data(), packed.size(), plain.data() + at, count, 3);
        REQUIRE(!ZSTD_isError(size));
        if (size >= count)
            packed.assign(plain.begin() + at, plain.begin() + at + count);  // stored
        else
            packed.resize(size);
        blocks.push_back(std::move(packed));
    }
    const char* blockMagic = "NCZBLOCK";
    out.packed.insert(out.packed.end(), blockMagic, blockMagic + 8);
    out.packed.push_back(2);
    out.packed.push_back(1);
    out.packed.push_back(0);
    out.packed.push_back(static_cast<uint8_t>(blockExponent));
    put32(out.packed, static_cast<uint32_t>(blocks.size()));
    put64(out.packed, bodySize);
    for (const auto& block : blocks) put32(out.packed, static_cast<uint32_t>(block.size()));
    for (const auto& block : blocks) append(out.packed, block);
    return out;
}

std::string contentName(char digit, const char* extension) { return std::string(32, digit) + extension; }

// A package and what each of its entries must become on the console.
struct Package {
    std::vector<uint8_t> bytes;
    std::vector<Entry> expected;
};

Package plainNsp(size_t ncaSize, uint32_t seed) {
    Package p;
    p.expected = {{contentName('a', ".nca"), noise(ncaSize, seed)},
                  {contentName('b', ".cnmt.nca"), noise(0x3000, seed + 2)},
                  {contentName('c', ".tik"), noise(0x2C0, seed + 3)},
                  {contentName('c', ".cert"), noise(0x700, seed + 4)}};
    p.bytes = pfs0(p.expected);
    return p;
}

Package nsz(size_t bodySize, int blockExponent, uint32_t seed) {
    const Ncz program = ncz(bodySize, blockExponent, seed);
    const std::vector<uint8_t> meta = noise(0x3000, seed + 2);
    Package p;
    p.expected = {{contentName('a', ".nca"), program.nca}, {contentName('b', ".cnmt.nca"), meta}};
    p.bytes = pfs0({{contentName('a', ".ncz"), program.packed}, {contentName('b', ".cnmt.nca"), meta}});
    return p;
}

std::string write(const fs::path& path, const std::vector<uint8_t>& bytes) {
    writeFile(path, bytes);
    return path.generic_string();
}

// The folder the PC backend left for a package: empty when there is none.
fs::path installedDir(const fs::path& state, const std::string& task) {
    std::error_code ec;
    for (const fs::directory_entry& entry : fs::directory_iterator(state / "install-sim", ec))
        if (entry.is_directory() && entry.path().filename().string().rfind(task + "-", 0) == 0)
            return entry.path();
    return {};
}

void checkInstalled(const fs::path& state, const std::string& task, const Package& package) {
    const fs::path dir = installedDir(state, task);
    REQUIRE(!dir.empty());
    for (const Entry& entry : package.expected) {
        CAPTURE(entry.name);
        CHECK(readFile(dir / entry.name) == entry.data);
    }
}

// Nothing of the installer's bookkeeping, and no half package.
bool leftovers(const fs::path& state, const std::string& task) {
    std::error_code ec;
    return !installedDir(state, task).empty() ||
           fs::exists(pkg::installJournalPath(state.generic_string(), task), ec) ||
           fs::exists(pkg::installLedgerPath(state.generic_string(), task), ec);
}

struct Started {
    InstallService& service = InstallService::instance();
    explicit Started(const fs::path& state) {
        service.debugBlockDelay(0);
        service.start(state.generic_string());
    }
    ~Started() {
        service.shutdown();
        brls::runSync();
    }
    InstallStatus status(const std::string& id) {
        InstallStatus found;
        found.state = InstallState::Failed;
        found.error = "not in the list";
        service.find(id, found);
        return found;
    }
    bool waitFor(const std::string& id, InstallState state) {
        return pump([&] { return status(id).state == state; });
    }
};

// A package fed to the stream and the PC backend directly, `chunk` at a time.
// `stopAt` > 0: suspends there, at the first safe point after it, and goes on
// with a new stream and a new backend from the saved journal.
void feed(const fs::path& state, const std::string& task, const std::string& name,
          const std::vector<uint8_t>& bytes, bool compressed, size_t chunk, size_t stopAt) {
    const std::string root = state.generic_string();
    const std::string journalPath = pkg::installJournalPath(root, task);
    auto backend = pkg::createInstallBackend(root);
    auto make = [&] {
        pkg::PackageCallbacks callbacks;
        callbacks.beginFile = [&](const std::string& n, uint64_t s) { return backend->beginFile(n, s); };
        callbacks.setFileSize = [&](uint64_t s) { return backend->setFileSize(s); };
        callbacks.writeFile = [&](const uint8_t* d, size_t s) { return backend->writeFile(d, s); };
        callbacks.endFile = [&] { return backend->endFile(); };
        return std::make_unique<pkg::PackageStream>(compressed, std::move(callbacks));
    };
    auto stream = make();
    REQUIRE(backend->beginPackage(task, name));
    size_t at = 0;
    bool stopped = stopAt == 0;
    while (at < bytes.size()) {
        const size_t count = std::min(chunk, bytes.size() - at);
        REQUIRE_MESSAGE(stream->write(bytes.data() + at, count), stream->error());
        at += count;
        pkg::InstallJournal journal;
        if (!stopped && at >= stopAt && at < bytes.size() && stream->checkpoint(journal.state) &&
            journal.state.consumed > 0) {
            journal.packageId = name;
            journal.packageSize = bytes.size();
            journal.compressed = compressed;
            journal.backendState = backend->checkpointPackage();
            REQUIRE(!journal.backendState.empty());
            REQUIRE(pkg::saveInstallJournal(journalPath, journal));
            backend->suspendPackage();
            stream.reset();
            backend = pkg::createInstallBackend(root);  // as after a restart

            pkg::InstallJournal loaded;
            REQUIRE(pkg::loadInstallJournal(journalPath, loaded));
            REQUIRE(loaded.state.consumed <= at);
            REQUIRE(backend->resumePackage(task, name, loaded.backendState));
            stream = make();
            REQUIRE(stream->restore(loaded.state));
            at = static_cast<size_t>(loaded.state.consumed);
            stopped = true;
        }
    }
    CHECK(stopped);
    REQUIRE_MESSAGE(stream->finish(), stream->error());
    bool already = true;
    REQUIRE(backend->commitPackage(already));
    CHECK(!already);
}

}  // namespace

// The engine's side of a stream, as the torrent drives it: pieces of
// `piece` bytes over the packages one after the other, verified in a shuffled
// order inside a window, each put only once the buffer wants it.
struct Engine {
    pkg::StreamBuffer& buffer;
    std::vector<std::vector<uint8_t>> packages;  // in install order, file i = package i
    size_t piece;
    std::atomic<bool> quit{false};
    std::atomic<bool> refused{false};
    std::thread thread;

    Engine(pkg::StreamBuffer& b, std::vector<std::vector<uint8_t>> p, size_t pieceSize)
        : buffer(b), packages(std::move(p)), piece(pieceSize) {}
    ~Engine() { stop(); }
    void start() {
        thread = std::thread([this] { run(); });
    }
    void stop() {
        quit = true;
        if (thread.joinable()) thread.join();
    }
    // All the bytes as one: what pieces cut.
    void run() {
        std::vector<std::pair<uint32_t, uint64_t>> at;  // every byte's (file, offset) is base + i
        uint64_t total = 0;
        for (const auto& package : packages) total += package.size();
        std::vector<uint64_t> bases;
        uint64_t base = 0;
        for (const auto& package : packages) {
            bases.push_back(base);
            base += package.size();
        }
        const auto put = [&](uint64_t from, uint64_t to) {  // one piece, across files
            for (size_t f = 0; f < packages.size() && from < to; f++) {
                const uint64_t end = bases[f] + packages[f].size();
                if (from >= end) continue;
                const uint64_t stop = std::min(end, to);
                if (!buffer.put(static_cast<uint32_t>(f), from - bases[f], packages[f].data() + (from - bases[f]),
                                static_cast<size_t>(stop - from)))
                    refused = true;
                from = stop;
            }
        };
        const auto fileAt = [&](uint64_t g, uint32_t& file, uint64_t& offset) {
            for (size_t f = 0; f < packages.size(); f++)
                if (g < bases[f] + packages[f].size()) {
                    file = static_cast<uint32_t>(f);
                    offset = g - bases[f];
                    return;
                }
        };
        std::mt19937 random(7);
        const uint64_t pieces = (total + piece - 1) / piece;
        std::vector<bool> done(pieces, false);
        while (!quit && !refused) {
            // The pieces it may ask for now, from the first not done: a window of 4.
            std::vector<uint64_t> window;
            const uint64_t read = bases[std::min(buffer.package(), bases.size() - 1)] + buffer.position();
            for (uint64_t i = 0; i < pieces && window.size() < 4; i++) {
                if (!done[i] && (i + 1) * piece <= read) done[i] = true;  // below ready_bytes: never asked
                if (done[i]) continue;
                uint32_t file = 0;
                uint64_t offset = 0;
                fileAt(i * piece, file, offset);
                if (!buffer.wants(file, offset)) break;
                window.push_back(i);
            }
            if (window.empty()) {
                bool all = true;
                for (bool d : done) all = all && d;
                if (all) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            const uint64_t i = window[random() % window.size()];
            put(i * piece, std::min<uint64_t>(total, (i + 1) * piece));
            done[i] = true;
        }
    }
    // After a restart of the download: what was held is asked again.
    void again() {
        stop();
        quit = false;
        buffer.dropHeld();
        start();
    }
};

std::shared_ptr<pkg::StreamBuffer> streamOf(const std::vector<const Package*>& packages, uint64_t limit) {
    std::vector<pkg::StreamBuffer::Package> list;
    for (size_t i = 0; i < packages.size(); i++)
        list.push_back({static_cast<uint32_t>(i), packages[i]->bytes.size()});
    return std::make_shared<pkg::StreamBuffer>(std::move(list), limit);
}

TEST_CASE("streamed: the pieces as they come, out of order, install byte for byte under the limit") {
    const fs::path dir = freshDir("install_streamed");
    const Package base = nsz(6 * 1024 * 1024 + 99, 16, 501), update = plainNsp(3 * 1024 * 1024 + 7, 511);
    const uint64_t limit = 2 * 1024 * 1024;
    const auto buffer = streamOf({&base, &update}, limit);
    Started app(dir / "state");
    REQUIRE(app.service.submitStream("s1", "Game",
                                     {"torrent:abc/Game [0100AAAAAAAAA000].nsz",
                                      "torrent:abc/Game [0100AAAAAAAAA800].nsp"},
                                     {base.bytes.size(), update.bytes.size()}, InstallTarget::SdCard, buffer));
    Engine engine(*buffer, {base.bytes, update.bytes}, 256 * 1024);
    engine.start();
    REQUIRE(app.waitFor("s1", InstallState::Done));
    CHECK(!engine.refused);
    CHECK(buffer->most() <= limit + 256 * 1024);  // a piece that starts inside the limit
    CHECK(app.status("s1").packagesDone == 2);
    checkInstalled(dir / "state", "s1-0", base);
    checkInstalled(dir / "state", "s1-1", update);
    // Nothing was read from the card: there is no such file.
    CHECK(!fs::exists(dir / "dl"));
}

TEST_CASE("streamed: it waits for a slow download and says so, without giving up") {
    const fs::path dir = freshDir("install_streamed_wait");
    const Package game = plainNsp(2 * 1024 * 1024, 521);
    const auto buffer = streamOf({&game}, 4 * 1024 * 1024);
    Started app(dir / "state");
    REQUIRE(app.service.submitStream("w", "Game", {"torrent:w/Game.nsp"}, {game.bytes.size()},
                                     InstallTarget::SdCard, buffer));
    // Half, then nothing for a while.
    REQUIRE(pump([&] { return buffer->begun(); }));
    const size_t half = game.bytes.size() / 2;
    REQUIRE(buffer->put(0, 0, game.bytes.data(), half));
    REQUIRE(pump([&] { return app.status("w").waiting; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(app.status("w").state == InstallState::Running);
    REQUIRE(buffer->put(0, half, game.bytes.data() + half, game.bytes.size() - half));
    REQUIRE(app.waitFor("w", InstallState::Done));
    CHECK(!app.status("w").waiting);
    checkInstalled(dir / "state", "w-0", game);
}

TEST_CASE("streamed: a bad package fails the install and refuses the download's next piece") {
    const fs::path dir = freshDir("install_streamed_bad");
    Package bad = plainNsp(1024 * 1024, 531);
    std::memset(bad.bytes.data(), 0x5a, 64);  // no PFS0 header
    const auto buffer = streamOf({&bad}, 8 * 1024 * 1024);
    Started app(dir / "state");
    REQUIRE(app.service.submitStream("b", "Bad", {"torrent:b/Bad.nsp"}, {bad.bytes.size()}, InstallTarget::SdCard,
                                     buffer));
    Engine engine(*buffer, {bad.bytes}, 64 * 1024);
    engine.start();
    REQUIRE(app.waitFor("b", InstallState::Failed));
    CHECK(!app.status("b").error.empty());
    CHECK(!buffer->error().empty());
    CHECK(!buffer->put(0, 0, bad.bytes.data(), 16));
    CHECK(installedDir(dir / "state", "b-0").empty());
}

TEST_CASE("streamed: removed while it waits, nothing stays and the download hears it") {
    const fs::path dir = freshDir("install_streamed_cancel");
    const Package game = nsz(4 * 1024 * 1024, 16, 541);
    const auto buffer = streamOf({&game}, 8 * 1024 * 1024);
    Started app(dir / "state");
    REQUIRE(app.service.submitStream("c", "Game", {"torrent:c/Game.nsz"}, {game.bytes.size()},
                                     InstallTarget::SdCard, buffer));
    REQUIRE(pump([&] { return buffer->begun(); }));
    REQUIRE(buffer->put(0, 0, game.bytes.data(), game.bytes.size() / 2));
    REQUIRE(pump([&] { return app.status("c").waiting; }));
    app.service.remove("c");
    REQUIRE(pump([&] { return !buffer->error().empty(); }));
    CHECK(buffer->error() == "cancelled");
    REQUIRE(pump([&] { return app.service.snapshot().empty(); }));
    CHECK(installedDir(dir / "state", "c-0").empty());
    CHECK(!fs::exists(pkg::installJournalPath((dir / "state").generic_string(), "c-0")));
}

TEST_CASE("streamed: a suspend parks it at its journal; the download goes on from there") {
    const fs::path dir = freshDir("install_streamed_suspend");
    const Package game = plainNsp(48 * 1024 * 1024, 551);
    const auto buffer = streamOf({&game}, 8 * 1024 * 1024);
    Started app(dir / "state");
    REQUIRE(app.service.submitStream("p", "Game", {"torrent:p/Game.nsz"}, {game.bytes.size()},
                                     InstallTarget::SdCard, buffer));
    Engine engine(*buffer, {game.bytes}, 512 * 1024);
    engine.start();
    REQUIRE(pump([&] { return app.status("p").bytesDone > 36 * 1024 * 1024; }));
    bool stopped = false;
    app.service.suspend([&stopped] { stopped = true; });
    REQUIRE(pump([&] { return stopped; }));
    engine.stop();
    CHECK(!buffer->begun());
    CHECK(app.status("p").state == InstallState::Queued);
    // As the torrent does when both go on: what was held is asked for again.
    app.service.resumeAll();
    REQUIRE(pump([&] { return buffer->begun(); }));
    CHECK(buffer->position() >= 32 * 1024 * 1024);  // from the journal, not from 0
    engine.again();
    REQUIRE(app.waitFor("p", InstallState::Done));
    checkInstalled(dir / "state", "p-0", game);
}

TEST_CASE("a plain NSP reaches the console byte for byte, ticket and certificate included") {
    const fs::path dir = freshDir("install_nsp");
    const Package package = plainNsp(3 * 1024 * 1024 + 123, 11);
    const std::string path = write(dir / "dl" / "Game.nsp", package.bytes);
    Started app(dir / "state");

    std::vector<InstallEvent> events;
    const int token = app.service.subscribe([&events](const InstallEvent& e) { events.push_back(e); });
    REQUIRE(app.service.submit("t1", "Game", {path}, InstallTarget::SdCard));
    CHECK(!app.service.submit("t1", "Game", {path}, InstallTarget::SdCard));  // already here
    REQUIRE(app.waitFor("t1", InstallState::Done));
    app.service.unsubscribe(token);

    const InstallStatus done = app.status("t1");
    CHECK(done.bytesDone == package.bytes.size());
    CHECK(done.bytesTotal == package.bytes.size());
    CHECK(done.packagesDone == 1);
    CHECK(!done.alreadyInstalled);
    checkInstalled(dir / "state", "t1-0", package);
    CHECK(!fs::exists(pkg::installJournalPath((dir / "state").generic_string(), "t1-0")));
    REQUIRE(!events.empty());
    CHECK(events.front().status.state == InstallState::Queued);
    CHECK(events.back().status.state == InstallState::Done);
    // Nothing left to resume after a restart.
    const std::vector<uint8_t> list = readFile(dir / "state" / "install.json");
    CHECK(std::string(list.begin(), list.end()).find("t1") == std::string::npos);
}

TEST_CASE("an NSZ is decompressed and its section encrypted again: blocks and solid") {
    const fs::path dir = freshDir("install_nsz");
    const Package blocks = nsz(5 * 1024 * 1024 + 777, 16, 21);
    const Package solid = nsz(2 * 1024 * 1024 + 5, 0, 31);
    // The compression did something, and the stored block path is covered too.
    CHECK(blocks.bytes.size() < blocks.expected[0].data.size());
    Started app(dir / "state");
    REQUIRE(app.service.submit("blk", "Blocks", {write(dir / "dl" / "Blocks.nsz", blocks.bytes)},
                               InstallTarget::SdCard));
    REQUIRE(app.service.submit("sol", "Solid", {write(dir / "dl" / "Solid.nsz", solid.bytes)},
                               InstallTarget::SdCard));
    REQUIRE(app.waitFor("blk", InstallState::Done));
    REQUIRE(app.waitFor("sol", InstallState::Done));
    checkInstalled(dir / "state", "blk-0", blocks);
    checkInstalled(dir / "state", "sol-0", solid);
}

TEST_CASE("a block that zstd could not shrink is stored and still comes out right") {
    const fs::path dir = freshDir("install_stored");
    // Noise does not compress: every block is stored as it is.
    const Ncz program = ncz(300 * 1024, 14, 41, true);
    CHECK(program.packed.size() > program.nca.size());
    Package package;
    package.expected = {{contentName('a', ".nca"), program.nca}};
    package.bytes = pfs0({{contentName('a', ".ncz"), program.packed}});
    feed(dir / "state", "s-0", "Stored.nsz", package.bytes, true, 4096, 0);
    checkInstalled(dir / "state", "s-0", package);
}

TEST_CASE("a truncated or corrupt package fails and leaves nothing behind") {
    const fs::path dir = freshDir("install_bad");
    const fs::path state = dir / "state";
    const Package good = nsz(2 * 1024 * 1024, 16, 51);
    Started app(state);

    SUBCASE("cut before its end") {
        std::vector<uint8_t> cut(good.bytes.begin(), good.bytes.begin() + good.bytes.size() * 2 / 3);
        REQUIRE(app.service.submit("cut", "Cut", {write(dir / "Cut.nsz", cut)}, InstallTarget::SdCard));
        REQUIRE(app.waitFor("cut", InstallState::Failed));
        CHECK(!app.status("cut").error.empty());
        CHECK(!leftovers(state, "cut-0"));
    }
    SUBCASE("a damaged compressed block") {
        std::vector<uint8_t> damaged = good.bytes;
        // The start of a Zstandard frame in the second half.
        const uint8_t magic[4] = {0x28, 0xB5, 0x2F, 0xFD};
        const auto frame = std::search(damaged.begin() + damaged.size() / 2, damaged.end(), magic, magic + 4);
        REQUIRE(frame != damaged.end());
        for (int i = 0; i < 16; i++) frame[i] ^= 0x5A;
        REQUIRE(app.service.submit("dmg", "Damaged", {write(dir / "Damaged.nsz", damaged)},
                                   InstallTarget::SdCard));
        REQUIRE(app.waitFor("dmg", InstallState::Failed));
        CHECK(!leftovers(state, "dmg-0"));
    }
    SUBCASE("not a package at all") {
        std::vector<uint8_t> zip = good.bytes;
        zip[0] = 'P';
        zip[1] = 'K';
        zip[2] = 3;
        zip[3] = 4;
        REQUIRE(app.service.submit("zip", "Zip", {write(dir / "Zip.nsp", zip)}, InstallTarget::SdCard));
        REQUIRE(app.waitFor("zip", InstallState::Failed));
        CHECK(app.status("zip").error.find("ZIP") != std::string::npos);
        CHECK(!leftovers(state, "zip-0"));
    }
    SUBCASE("a file that is gone") {
        REQUIRE(app.service.submit("gone", "Gone", {(dir / "Gone.nsp").generic_string()},
                                   InstallTarget::SdCard));
        REQUIRE(app.waitFor("gone", InstallState::Failed));
        CHECK(!leftovers(state, "gone-0"));
    }
    // A failed one can be asked again, and fails the same way without residue.
}

TEST_CASE("the journal: saved, loaded back the same, and refused when it is not ours") {
    const fs::path dir = freshDir("install_journal");
    fs::create_directories(dir);
    const std::string path = pkg::installJournalPath(dir.generic_string(), "j-0");

    pkg::InstallJournal journal;
    journal.packageId = "sdmc:/x/Game.nsz";
    journal.packageSize = 123456789;
    journal.compressed = true;
    journal.backendState = std::string("PCB1\0\x01\xFF state", 15);
    journal.state.consumed = 4242;
    journal.state.entries = {{0, 100, "a.ncz"}, {100, 200, "b.cnmt.nca"}};
    journal.state.headerSize = 96;
    journal.state.dataPosition = 60;
    journal.state.currentInputRemaining = 40;
    journal.state.entryIndex = 0;
    journal.state.fileOpen = true;
    journal.state.decoderPresent = true;
    journal.state.decoderHeaderReady = true;
    journal.state.blockMode = true;
    journal.state.outputSize = 0x4000 + 999;
    journal.state.outputPosition = 0x4000 + 16;
    journal.state.blockSize = 1 << 16;
    journal.state.nextBlock = 3;
    pkg::PackageStreamState::Section section;
    section.offset = 0x4000;
    section.size = 999;
    section.cryptoType = 3;
    memcpy(section.key.data(), kKey, 16);
    memcpy(section.counter.data(), kCounter, 16);
    journal.state.sections = {section};
    journal.state.blockSizes = {10, 20, 30, 40};
    REQUIRE(pkg::saveInstallJournal(path, journal));
    REQUIRE(pkg::saveInstallJournal(path, journal));  // over the one that is there

    pkg::InstallJournal loaded;
    REQUIRE(pkg::loadInstallJournal(path, loaded));
    CHECK(loaded.packageId == journal.packageId);
    CHECK(loaded.packageSize == journal.packageSize);
    CHECK(loaded.compressed);
    CHECK(loaded.backendState == journal.backendState);
    CHECK(loaded.state.consumed == 4242);
    REQUIRE(loaded.state.entries.size() == 2);
    CHECK(loaded.state.entries[1].name == "b.cnmt.nca");
    CHECK(loaded.state.entries[1].offset == 100);
    CHECK(loaded.state.currentInputRemaining == 40);
    CHECK(loaded.state.fileOpen);
    CHECK(loaded.state.blockMode);
    CHECK(loaded.state.outputPosition == 0x4000 + 16);
    CHECK(loaded.state.nextBlock == 3);
    REQUIRE(loaded.state.sections.size() == 1);
    CHECK(loaded.state.sections[0].key == section.key);
    CHECK(loaded.state.sections[0].counter == section.counter);
    CHECK(loaded.state.blockSizes == journal.state.blockSizes);
    CHECK(loaded.serialize() == journal.serialize());

    const std::string good = journal.serialize();
    pkg::InstallJournal other;
    other.packageId = "untouched";
    // Another version.
    std::string wrong = good;
    const size_t version = wrong.find("1:vi1e");
    REQUIRE(version != std::string::npos);
    wrong[version + 4] = '2';
    CHECK(!other.load(wrong.data(), wrong.size()));
    // Cut, with bytes after it, and not a journal.
    CHECK(!other.load(good.data(), good.size() - 5));
    const std::string trailing = good + "x";
    CHECK(!other.load(trailing.data(), trailing.size()));
    CHECK(!other.load("hello", 5));
    CHECK(other.packageId == "untouched");

    CHECK(pkg::removeInstallJournal(path));
    CHECK(pkg::removeInstallJournal(path));  // gone is fine
    CHECK(!pkg::loadInstallJournal(path, loaded));
}

TEST_CASE("resumed from a checkpoint, the result is the one a single pass gives") {
    const fs::path dir = freshDir("install_resume");
    struct Case {
        std::string name;
        Package package;
        bool compressed;
    };
    const Case cases[] = {{"Plain.nsp", plainNsp(700 * 1024 + 3, 61), false},
                          {"Blocks.nsz", nsz(900 * 1024 + 9, 14, 71), true},
                          {"Solid.nsz", nsz(600 * 1024 + 1, 0, 81), true}};
    int number = 0;
    for (const Case& c : cases) {
        CAPTURE(c.name);
        const std::string once = "once" + std::to_string(number), twice = "twice" + std::to_string(number);
        number++;
        feed(dir / "state", once + "-0", c.name, c.package.bytes, c.compressed, 8192, 0);
        // Stops in the middle of the big entry. The solid stream has no safe
        // point inside itself: it goes on from the next one, after it.
        feed(dir / "state", twice + "-0", c.name, c.package.bytes, c.compressed, 8192,
             c.package.bytes.size() / 2);
        checkInstalled(dir / "state", once + "-0", c.package);
        checkInstalled(dir / "state", twice + "-0", c.package);
    }
}

TEST_CASE("a file kept as a folder of parts is read as one") {
    const fs::path dir = freshDir("install_parts");
    const Package package = nsz(700 * 1024, 14, 91);
    // What the torrent storage does past 4 GiB, with a limit a test can afford.
    const size_t limit = 64 * 1000;
    const fs::path folder = dir / "dl" / "Split.nsz";
    const size_t parts = (package.bytes.size() + limit - 1) / limit;
    REQUIRE(parts > 3);
    for (size_t i = 0; i < parts; i++) {
        char name[8];
        snprintf(name, sizeof(name), "%02zu", i);
        const size_t from = i * limit;
        writeFile(folder / name,
                  std::vector<uint8_t>(package.bytes.begin() + from,
                                       package.bytes.begin() + std::min(from + limit, package.bytes.size())));
    }
    CHECK(InstallService::sizeOf(folder.generic_string()) == package.bytes.size());

    pkg::PartedFile file;
    REQUIRE(file.open(folder));
    std::vector<uint8_t> across(3 * limit + 17);
    REQUIRE(file.read(limit - 9, across.data(), across.size()));  // over three borders
    CHECK(memcmp(across.data(), package.bytes.data() + limit - 9, across.size()) == 0);
    std::vector<uint8_t> tail(64);
    CHECK(file.read(package.bytes.size() - 64, tail.data(), 64));
    CHECK(!file.read(package.bytes.size() - 63, tail.data(), 64));  // past the end

    // A stranger in the folder: not a file of parts.
    const fs::path odd = dir / "dl" / "Odd.nsp";
    writeFile(odd / "00", {1, 2, 3});
    writeFile(odd / "notes.txt", {1});
    CHECK(InstallService::sizeOf(odd.generic_string()) == 0);

    Started app(dir / "state");
    REQUIRE(app.service.submit("split", "Split", {folder.generic_string()}, InstallTarget::SdCard));
    REQUIRE(app.waitFor("split", InstallState::Done));
    checkInstalled(dir / "state", "split-0", package);
}

TEST_CASE("the order: the game, its update, its add-on content") {
    std::vector<std::string> paths = {
        std::string("dl/DLC [") + kDlcId + "][v0].nsp",
        "dl/readme-without-id.nsp",
        std::string("dl/Update [") + kUpdateId + "][v65536].nsz",
        std::string("dl/Game [") + kBaseId + "][v0].nsp",
    };
    InstallService::order(paths);
    CHECK(paths[0] == "dl/readme-without-id.nsp");  // no ID: keeps its place among the first
    CHECK(paths[1].find("Game") != std::string::npos);
    CHECK(paths[2].find("Update") != std::string::npos);
    CHECK(paths[3].find("DLC") != std::string::npos);

    CHECK(InstallService::installable("a/b/Game.NSP"));
    CHECK(InstallService::installable("Game.nsz"));
    CHECK(!InstallService::installable("Game.xci"));
    CHECK(!InstallService::installable("Game.xcz"));
    CHECK(!InstallService::installable("Game.nsp.txt"));
}

TEST_CASE("the queue installs one at a time, each package of an item in order") {
    const fs::path dir = freshDir("install_queue");
    const fs::path state = dir / "state";
    const Package base = plainNsp(2 * 1024 * 1024, 101), update = nsz(1024 * 1024, 16, 111),
                  other = plainNsp(1024 * 1024, 121);
    const std::string basePath = write(dir / (std::string("Game [") + kBaseId + "].nsp"), base.bytes);
    const std::string updatePath = write(dir / (std::string("Game [") + kUpdateId + "].nsz"), update.bytes);
    const std::string otherPath = write(dir / "Other.nsp", other.bytes);
    Started app(state);
    app.service.debugBlockDelay(20);

    std::vector<std::string> running;  // ids, as each started
    const int token = app.service.subscribe([&running](const InstallEvent& e) {
        if (e.status.state == InstallState::Running && (running.empty() || running.back() != e.status.id))
            running.push_back(e.status.id);
    });
    // Given update first: the base still goes first.
    REQUIRE(app.service.submit("one", "Game", {updatePath, basePath}, InstallTarget::Internal));
    REQUIRE(app.service.submit("two", "Other", {otherPath}, InstallTarget::SdCard));
    REQUIRE(pump([&] { return app.status("one").state == InstallState::Running; }));
    CHECK(app.status("two").state == InstallState::Queued);
    CHECK(app.status("one").target == InstallTarget::Internal);
    CHECK(app.status("one").bytesTotal == base.bytes.size() + update.bytes.size());
    REQUIRE(app.waitFor("two", InstallState::Done));
    app.service.unsubscribe(token);
    CHECK(app.status("one").state == InstallState::Done);
    CHECK(app.status("one").packagesDone == 2);
    CHECK(running == std::vector<std::string>{"one", "two"});
    checkInstalled(state, "one-0", base);
    checkInstalled(state, "one-1", update);
    checkInstalled(state, "two-0", other);

    // The same title again: a message, not an error.
    REQUIRE(app.service.submit("again", "Game", {basePath}, InstallTarget::SdCard));
    REQUIRE(app.waitFor("again", InstallState::Done));
    CHECK(app.status("again").alreadyInstalled);
    CHECK(installedDir(state, "again-0").empty());

    app.service.remove("again");
    CHECK(pump([&] { return app.service.snapshot().size() == 2; }));
}

TEST_CASE("a suspend parks the install at a safe point and it goes on after") {
    const fs::path dir = freshDir("install_suspend");
    const fs::path state = dir / "state";
    const Package package = nsz(16 * 1024 * 1024, 16, 131);
    const std::string path = write(dir / "Big.nsz", package.bytes);
    Started app(state);
    app.service.debugBlockDelay(60);

    // Idle: stopped at once.
    bool idle = false;
    app.service.suspend([&idle] { idle = true; });
    CHECK(idle);
    CHECK(app.service.suspended());
    REQUIRE(app.service.submit("big", "Big", {path}, InstallTarget::SdCard));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    brls::runSync();
    CHECK(app.status("big").state == InstallState::Queued);  // nothing starts under a suspend
    app.service.resumeAll();

    REQUIRE(pump([&] { return app.status("big").bytesDone > 2 * 1024 * 1024; }));
    bool stopped = false;
    const auto asked = Clock::now();
    app.service.suspend([&stopped] { stopped = true; });
    REQUIRE(pump([&stopped] { return stopped; }));
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - asked).count();
    MESSAGE("the install stopped " << took << " ms after the suspend (worker: "
                                   << app.service.debugLongestStopMs() << " ms)");
    CHECK(took < 2000);
    const InstallStatus parked = app.status("big");
    CHECK(parked.state == InstallState::Queued);
    CHECK(parked.writeBps == 0);
    CHECK(fs::exists(pkg::installJournalPath(state.generic_string(), "big-0")));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    brls::runSync();
    CHECK(app.status("big").bytesDone == parked.bytesDone);  // nothing moves

    app.service.resumeAll();
    CHECK(!app.service.suspended());
    REQUIRE(app.waitFor("big", InstallState::Done));
    checkInstalled(state, "big-0", package);
    CHECK(!fs::exists(pkg::installJournalPath(state.generic_string(), "big-0")));
}

TEST_CASE("cancelled in the middle, the package is rolled back") {
    const fs::path dir = freshDir("install_cancel");
    const fs::path state = dir / "state";
    const Package package = plainNsp(6 * 1024 * 1024, 141);
    Started app(state);
    app.service.debugBlockDelay(60);
    bool removed = false;
    const int token = app.service.subscribe([&removed](const InstallEvent& e) { removed = removed || e.removed; });
    REQUIRE(app.service.submit("c", "Cancel", {write(dir / "Cancel.nsp", package.bytes)}, InstallTarget::SdCard));
    REQUIRE(pump([&] { return app.status("c").bytesDone > 1024 * 1024; }));
    CHECK(!installedDir(state, "c-0").empty());
    app.service.remove("c");
    REQUIRE(pump([&removed] { return removed; }));
    app.service.unsubscribe(token);
    CHECK(app.service.snapshot().empty());
    CHECK(installedDir(state, "c-0").empty());
    CHECK(!fs::exists(pkg::installJournalPath(state.generic_string(), "c-0")));
    CHECK(!leftovers(state, "c-0"));
}

TEST_CASE("closed in the middle: back as interrupted, to resume or to clean") {
    const fs::path dir = freshDir("install_restart");
    const fs::path state = dir / "state";
    const Package first = plainNsp(1024 * 1024, 151), second = nsz(12 * 1024 * 1024, 16, 161);
    const std::string firstPath = write(dir / (std::string("A [") + kBaseId + "].nsp"), first.bytes);
    const std::string secondPath = write(dir / (std::string("A [") + kUpdateId + "].nsz"), second.bytes);

    auto closeInTheMiddle = [&](const std::string& id) {
        Started app(state);
        app.service.debugBlockDelay(60);
        REQUIRE(app.service.submit(id, "A", {firstPath, secondPath}, InstallTarget::Internal));
        REQUIRE(pump([&] {
            const InstallStatus s = app.status(id);
            return s.packagesDone == 1 && s.bytesDone > first.bytes.size() + 2 * 1024 * 1024;
        }));
    };

    SUBCASE("resumed") {
        closeInTheMiddle("r");
        CHECK(fs::exists(pkg::installJournalPath(state.generic_string(), "r-1")));
        Started app(state);
        const InstallStatus back = app.status("r");
        CHECK(back.state == InstallState::Interrupted);
        CHECK(back.name == "A");
        CHECK(back.target == InstallTarget::Internal);
        CHECK(back.packagesDone == 1);
        CHECK(back.bytesTotal == first.bytes.size() + second.bytes.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(app.status("r").state == InstallState::Interrupted);  // waits to be told
        app.service.retry("r");
        REQUIRE(app.waitFor("r", InstallState::Done));
        checkInstalled(state, "r-0", first);
        checkInstalled(state, "r-1", second);
        CHECK(!fs::exists(pkg::installJournalPath(state.generic_string(), "r-1")));
    }
    SUBCASE("cleaned") {
        closeInTheMiddle("k");
        REQUIRE(!installedDir(state, "k-1").empty());
        Started app(state);
        REQUIRE(app.status("k").state == InstallState::Interrupted);
        app.service.remove("k");
        REQUIRE(pump([&] { return !leftovers(state, "k-1"); }));
        CHECK(app.service.snapshot().empty());
        // The package that had finished is installed and stays.
        checkInstalled(state, "k-0", first);
        CHECK(pump([&] {
            const std::vector<uint8_t> now = readFile(state / "install.json");
            return std::string(now.begin(), now.end()).find("\"k\"") == std::string::npos;
        }));
    }
    SUBCASE("a journal that is damaged is not trusted: the package starts over") {
        closeInTheMiddle("d");
        const std::string journal = pkg::installJournalPath(state.generic_string(), "d-1");
        std::vector<uint8_t> bytes = readFile(journal);
        REQUIRE(bytes.size() > 10);
        bytes.resize(bytes.size() - 7);
        writeFile(journal, bytes);
        Started app(state);
        app.service.retry("d");
        REQUIRE(app.waitFor("d", InstallState::Done));
        checkInstalled(state, "d-1", second);
    }
    SUBCASE("a list that is damaged falls back to the one before it") {
        closeInTheMiddle("o");
        fs::copy_file(state / "install.json", state / "install.json.old", fs::copy_options::overwrite_existing);
        writeFile((state / "install.json").generic_string(), std::vector<uint8_t>{'{', '"'});
        Started app(state);
        CHECK(app.status("o").state == InstallState::Interrupted);
        CHECK(app.status("o").packagesDone == 1);
    }
}

// Not a test: where an install spends its time (read, decode, write), for the
// performance log's item on the installer. Run with --no-skip -tc="bench*".
TEST_CASE("bench: an install's read, decode and write" * doctest::skip()) {
    perf_on = 1;
    const fs::path dir = freshDir("install_bench");
    struct Case {
        std::string name;
        Package package;
    };
    Case cases[] = {{"Plain.nsp", plainNsp(256 * 1024 * 1024, 7)}, {"Packed.nsz", nsz(256 * 1024 * 1024, 20, 9)}};
    {
        Started app(dir / "state");
        int n = 0;
        for (Case& c : cases) {
            const std::string path = write(dir / "dl" / c.name, c.package.bytes);
            c.package.bytes.clear();
            c.package.bytes.shrink_to_fit();
            for (int k = 0; k < PERF_COUNTERS; k++)
                perf_take(k);
            const std::string id = "b" + std::to_string(n++);
            const auto at = Clock::now();
            REQUIRE(app.service.submit(id, c.name, {path}, InstallTarget::SdCard));
            REQUIRE(app.waitFor(id, InstallState::Done));
            const double seconds = std::chrono::duration<double>(Clock::now() - at).count();
            const perf_counter_t read = perf_take(PERF_INSTALL_READ), decode = perf_take(PERF_INSTALL_DECODE),
                                 store = perf_take(PERF_INSTALL_WRITE);
            const double busy = static_cast<double>(read.total_us + decode.total_us + store.total_us);
            const double in = static_cast<double>(read.bytes) / (1024 * 1024);
            MESSAGE(c.name << ": " << in << " MB in, " << static_cast<double>(store.bytes) / (1024 * 1024)
                           << " MB out, " << seconds << " s | read " << 100.0 * read.total_us / busy << "% ("
                           << read.total_us / 1000.0 / in << " ms/MB) | decode " << 100.0 * decode.total_us / busy
                           << "% | backend " << 100.0 * store.total_us / busy << "%");
        }
    }
    perf_on = 0;
}
