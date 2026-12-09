#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "PcOutbox.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

using namespace pcoutbox;
namespace fs = std::filesystem;

namespace {

std::string arg(const std::string& query, const std::string& key) {
    std::stringstream in(query);
    std::string pair;
    while (std::getline(in, pair, '&'))
        if (pair.rfind(key + "=", 0) == 0)
            return pair.substr(key.size() + 1);
    return "";
}

const std::string kId = "0123456789abcdef";

// What Solstice's outbox does, in memory: one file, read in parts.
struct FakePc : pcsaves::Link {
    std::string data;
    uint64_t chunk = 1000;
    int status = 200;  // of outbox/file: 0, 404, 412 or 503 act like the PC would
    int failAfter = -1;  // reads that work before `status` applies
    int reads = 0;
    std::vector<uint64_t> offsets;
    std::vector<std::string> done;  // queries of outbox/done

    pcsaves::Reply get(const std::string& action, const std::string& q) override {
        if (action != "outbox/file" || arg(q, "id") != kId)
            return {404, "<root status_code=\"404\"/>"};
        const int code = failAfter < 0 || reads < failAfter ? 200 : status;
        ++reads;
        if (code == 0)
            return {};
        if (code != 200)
            return {code, "<root status_code=\"" + std::to_string(code) + "\"/>"};
        const uint64_t offset = std::strtoull(arg(q, "offset").c_str(), nullptr, 10);
        offsets.push_back(offset);
        const uint64_t n = offset < data.size() ? std::min<uint64_t>(chunk, data.size() - offset) : 0;
        return {200, data.substr((size_t)offset, (size_t)n), data.size()};
    }
    pcsaves::Reply post(const std::string& action, const std::string& q, const std::string&) override {
        if (action == "outbox/done") {
            done.push_back(q);
            return {200, "<root status_code=\"200\"/>"};
        }
        return {404, "<root status_code=\"404\"/>"};
    }
};

std::string bytes(size_t n) {
    std::string out(n, '\0');
    for (size_t i = 0; i < n; ++i)
        out[i] = (char)(i * 7 + 3);
    return out;
}

std::string shaOf(const fs::path& dir, const std::string& data) {
    const fs::path file = dir / "sha.tmp";
    std::ofstream(file, std::ios::binary) << data;
    const std::string sha = pcsaves::sha256File(file.string());
    fs::remove(file);
    return sha;
}

std::string readAll(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

struct Folder {
    fs::path root;
    Folder() {
        root = fs::temp_directory_path() / ("eqx_pc_outbox_" + std::to_string(std::rand()));
        fs::create_directories(root);
    }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

const std::vector<Target> kTargets = {{"snes", "Super Nintendo", {".sfc", ".smc", ".zip"}},
                                      {"gba", "Game Boy Advance", {".gba"}}};

std::string itemXml(const std::string& id, const std::string& name, const std::string& size, const std::string& kind,
                    const std::string& console, const std::string& sha) {
    return "<item><id>" + id + "</id><name>" + name + "</name><size>" + size + "</size><kind>" + kind +
           "</kind><console>" + console + "</console><sha256>" + sha + "</sha256></item>";
}

}  // namespace

TEST_CASE("items: only the ones that make sense") {
    const std::string sha(64, 'a');
    const std::string body =
        "<?xml version=\"1.0\"?><root status_code=\"200\">" +
        itemXml(kId, "Mario &amp; Luigi.sfc", "1024", "rom", "snes", sha) +
        itemXml("fedcba9876543210", "Game [0100000000010000].nsp", "4096", "package", "switch", "") +
        itemXml("1111111111111111", "Bad.sfc", "10", "rom", "snes", "") +             // no hash
        itemXml("2222222222222222", "Other.gba", "10", "rom", "nes", sha) +           // not our console
        itemXml("3333333333333333", "Wrong.gba", "10", "rom", "snes", sha) +          // not its extension
        itemXml("4444444444444444", "dir/Up.sfc", "10", "rom", "snes", sha) +         // folders
        itemXml("5555555555555555", "Game.xci", "10", "package", "switch", "") +      // not a package we take
        itemXml("ABCDEF0123456789", "Caps.sfc", "10", "rom", "snes", sha) +          // id not lowercase hex
        itemXml("6666666666666666", "Empty.sfc", "0", "rom", "snes", sha) + "</root>";
    const std::vector<Item> items = parseItems(body, kTargets);
    REQUIRE(items.size() == 2);
    CHECK(items[0].id == kId);
    CHECK(items[0].name == "Mario & Luigi.sfc");
    CHECK(items[0].size == 1024);
    CHECK_FALSE(items[0].package());
    CHECK(items[0].sha256 == sha);
    CHECK(items[1].package());
    CHECK(items[1].console == "switch");
}

TEST_CASE("consoles: one line each, as the PC reads them") {
    CHECK(consolesBody(kTargets) == "snes\tSuper Nintendo\t.sfc,.smc,.zip\ngba\tGame Boy Advance\t.gba\n");
    CHECK(consolesBody({{"Bad Slug", "X", {".x"}}}) == "");
}

TEST_CASE("names and ids") {
    CHECK(validId(kId));
    CHECK_FALSE(validId("0123"));
    CHECK(validName("Zelda (USA).sfc"));
    CHECK_FALSE(validName("a/b.sfc"));
    CHECK_FALSE(validName(".hidden"));
    CHECK(partPath("/roms/snes", "A.sfc", kId) == "/roms/snes/A.sfc.pc-" + kId + ".part");
}

TEST_CASE("fetch: in parts, then checked") {
    Folder folder;
    FakePc pc;
    pc.data = bytes(4500);
    const std::string sha = shaOf(folder.root, pc.data);
    const std::string part = (folder.root / "A.sfc.part").string();
    uint64_t got = 0, last = 0;
    CHECK(fetch(pc, kId, pc.data.size(), sha, part, nullptr, [&](uint64_t done) { last = done; }, &got) ==
          Fetch::Done);
    CHECK(readAll(part) == pc.data);
    CHECK(got == 4500);
    CHECK(last == 4500);
    CHECK(pc.offsets == std::vector<uint64_t>{0, 1000, 2000, 3000, 4000});
}

TEST_CASE("fetch: goes on from what the part holds") {
    Folder folder;
    FakePc pc;
    pc.data = bytes(3000);
    const std::string sha = shaOf(folder.root, pc.data);
    const fs::path part = folder.root / "A.sfc.part";

    pc.status = 0;  // the PC goes away after two parts
    pc.failAfter = 2;
    CHECK(fetch(pc, kId, pc.data.size(), sha, part.string(), nullptr) == Fetch::Unreachable);
    CHECK(fs::file_size(part) == 2000);

    pc.failAfter = -1;
    pc.offsets.clear();
    uint64_t got = 0;
    CHECK(fetch(pc, kId, pc.data.size(), sha, part.string(), nullptr, nullptr, &got) == Fetch::Done);
    CHECK(pc.offsets == std::vector<uint64_t>{2000});
    CHECK(got == 1000);
    CHECK(readAll(part) == pc.data);
}

TEST_CASE("fetch: a file that changed on the PC, or is gone") {
    Folder folder;
    FakePc pc;
    pc.data = bytes(1500);
    const std::string sha = shaOf(folder.root, pc.data);
    const std::string part = (folder.root / "A.sfc.part").string();

    pc.status = 412;
    pc.failAfter = 1;
    CHECK(fetch(pc, kId, pc.data.size(), sha, part, nullptr) == Fetch::Changed);

    // Another size than the one queued: changed too.
    FakePc other;
    other.data = bytes(1600);
    fs::remove(part);
    CHECK(fetch(other, kId, 1500, sha, part, nullptr) == Fetch::Changed);

    FakePc gone;
    gone.data = pc.data;
    gone.status = 404;
    gone.failAfter = 0;
    CHECK(fetch(gone, kId, 1500, sha, part, nullptr) == Fetch::Gone);

    FakePc busy;
    busy.data = pc.data;
    busy.status = 503;
    busy.failAfter = 0;
    CHECK(fetch(busy, kId, 1500, sha, part, nullptr) == Fetch::Busy);
}

TEST_CASE("fetch: a wrong hash leaves nothing behind") {
    Folder folder;
    FakePc pc;
    pc.data = bytes(1200);
    const fs::path part = folder.root / "A.sfc.part";
    CHECK(fetch(pc, kId, pc.data.size(), std::string(64, '0'), part.string(), nullptr) == Fetch::Failed);
    CHECK_FALSE(fs::exists(part));
}

TEST_CASE("fetch: stops when asked") {
    Folder folder;
    FakePc pc;
    pc.data = bytes(1200);
    std::atomic<bool> cancel{true};
    const fs::path part = folder.root / "A.sfc.part";
    CHECK(fetch(pc, kId, pc.data.size(), shaOf(folder.root, pc.data), part.string(), &cancel) ==
          Fetch::Cancelled);
    CHECK(pc.reads == 0);
}

TEST_CASE("read: one part, for the stream install") {
    FakePc pc;
    pc.data = bytes(2500);
    std::string out;
    CHECK(read(pc, kId, 2000, 2500, out) == Fetch::Done);
    CHECK(out == pc.data.substr(2000));
    CHECK(read(pc, kId, 2500, 2500, out) == Fetch::Failed);  // nothing past the end
}

TEST_CASE("report: how it ended") {
    FakePc pc;
    CHECK(report(pc, kId, true, "") == pcsaves::Outcome::Done);
    CHECK(report(pc, kId, false, "no space & more") == pcsaves::Outcome::Done);
    REQUIRE(pc.done.size() == 2);
    CHECK(pc.done[0] == "id=" + kId + "&result=ok");
    CHECK(pc.done[1] == "id=" + kId + "&result=failed&msg=no%20space%20%26%20more");
}

TEST_CASE("item 1: a PC error is not the card, and ends after a few tries") {
    // Any other status of the PC is its fault, not the card's.
    CHECK(fetchOf({500, "oops"}) == Fetch::Failed);
    CHECK(fetchOf({502, ""}) == Fetch::Failed);
    CHECK(fetchOf({400, ""}) == Fetch::Failed);
    FakePc pc;
    pc.data = bytes(1500);
    pc.status = 500;
    pc.failAfter = 1;
    Folder folder;
    CHECK(fetch(pc, kId, pc.data.size(), std::string(64, '0'), (folder.root / "A.part").string(), nullptr) ==
          Fetch::Failed);

    for (int failures = 0; failures + 1 < kTries; ++failures)
        CHECK(nextAfter(Fetch::Failed, failures) == Next::Retry);
    CHECK(nextAfter(Fetch::Failed, kTries - 1) == Next::GiveUp);
    CHECK(nextAfter(Fetch::Failed, kTries + 5) == Next::GiveUp);

    CHECK(nextAfter(Fetch::Done, 0) == Next::Go);
    CHECK(nextAfter(Fetch::Disk, 0) == Next::Pause);  // only the card pauses all downloads
    CHECK(nextAfter(Fetch::Disk, 9) == Next::Pause);
    CHECK(nextAfter(Fetch::Changed, 0) == Next::GiveUp);  // 412 is for good, for that id
    CHECK(nextAfter(Fetch::Gone, 0) == Next::Drop);
    CHECK(nextAfter(Fetch::Busy, 0) == Next::Wait);  // asleep or streaming: not a try
    CHECK(nextAfter(Fetch::Busy, 9) == Next::Wait);
    CHECK(nextAfter(Fetch::Unreachable, 9) == Next::Wait);

    // Re-review: the PC sleeps twice, then one 500: still a first try. The
    // runner turns Wait into DlResult::Later, which does not count, so
    // `failures` holds only the Retry runs.
    int failures = 0;
    for (Fetch got : {Fetch::Unreachable, Fetch::Busy, Fetch::Failed}) {
        const Next next = nextAfter(got, failures);
        if (next == Next::Retry)
            ++failures;
        CHECK(next != Next::GiveUp);
    }
    CHECK(failures == 1);
    CHECK(nextAfter(Fetch::Cancelled, 0) == Next::Stop);
}

TEST_CASE("item 1: a part that cannot be written is the card") {
    Folder folder;
    FakePc pc;
    pc.data = bytes(1200);
    const fs::path part = folder.root / "A.sfc.part";
    fs::create_directories(part);  // a folder where the file goes: it cannot open
    CHECK(fetch(pc, kId, pc.data.size(), shaOf(folder.root, pc.data), part.string(), nullptr) == Fetch::Disk);
}

TEST_CASE("item 8: a stop during the hash ends it and keeps the part") {
    Folder folder;
    FakePc pc;
    pc.data = bytes(3000);
    const fs::path part = folder.root / "A.sfc.part";
    std::atomic<bool> cancel{false};
    const std::string sha = shaOf(folder.root, pc.data);
    const auto stopAtEnd = [&](uint64_t at) {
        if (at == pc.data.size())
            cancel = true;
    };
    CHECK(fetch(pc, kId, pc.data.size(), sha, part.string(), &cancel, stopAtEnd) == Fetch::Cancelled);
    CHECK(readAll(part) == pc.data);  // whole: checked again next time, not fetched again

    cancel = false;
    pc.reads = 0;
    CHECK(fetch(pc, kId, pc.data.size(), sha, part.string(), &cancel) == Fetch::Done);
    CHECK(pc.reads == 0);
}

TEST_CASE("item 5: the space check counts only what is left") {
    CHECK(leftToInstall(1000, 0) == 1000);
    CHECK(leftToInstall(1000, 300) == 700);
    CHECK(leftToInstall(1000, 1000) == 0);
    CHECK(leftToInstall(1000, 1500) == 0);
}

TEST_CASE("item 9: a PC without an outbox, or off, is asked again later") {
    const int64_t now = 1000000;
    CHECK(askAgainAt(Probe::Outbox, now) == 0);
    CHECK(askAgainAt(Probe::Busy, now) == 0);
    CHECK(askAgainAt(Probe::NoOutbox, now) == now + kNoOutboxWait);
    CHECK(askAgainAt(Probe::Offline, now) == now + kOfflineWait);
    CHECK(kNoOutboxWait > kOfflineWait);
}
