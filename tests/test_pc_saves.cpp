#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "PcSaves.hpp"

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

using namespace pcsaves;
namespace fs = std::filesystem;

namespace {

std::string arg(const std::string& query, const std::string& key) {
    std::stringstream in(query);
    std::string pair;
    while (std::getline(in, pair, '&')) {
        if (pair.rfind(key + "=", 0) != 0)
            continue;
        std::string raw = pair.substr(key.size() + 1), out;
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '%' && i + 2 < raw.size()) {
                out += (char)std::stoi(raw.substr(i + 1, 2), nullptr, 16);
                i += 2;
            } else {
                out += raw[i];
            }
        }
        return out;
    }
    return "";
}

std::string xmlText(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '&')
            out += "&amp;";
        else if (c == '<')
            out += "&lt;";
        else
            out += c;
    }
    return out;
}

// What Solstice does, in memory: chunks in order, the check on commit,
// the console always wins and the file before goes to the versions.
struct FakeHost : Link {
    struct File {
        std::string data;
        int64_t mtime = 0;
        std::string sha;
        std::vector<std::string> versions;  // oldest first
        std::vector<std::string> versionShas;
    };
    std::map<std::string, File> files;
    std::map<std::string, std::string> parts;
    int status = 200;  // 0, 404 or 503 to act unreachable, old or busy
    int puts = 0;
    int skipNextPut = 0;  // makes the host lose a chunk: the next put gets 409
    std::string lastGetQuery;
    uint64_t getChunk = kChunk;

    static std::string key(const std::string& q) { return arg(q, "kind") + "/" + arg(q, "console") + "/" + arg(q, "path"); }

    Reply error(int code) { return {code, "<root status_code=\"" + std::to_string(code) + "\"/>", 0}; }

    Reply get(const std::string& action, const std::string& q) override {
        if (status != 200)
            return status == 0 ? Reply{} : error(status);
        if (action == "files/caps")
            return {200, "<root status_code=\"200\"><saves>1</saves><max_chunk>65536</max_chunk>"
                         "<max_file>67108864</max_file><versions>10</versions></root>"};
        if (action == "saves/list") {
            const std::string prefix = arg(q, "kind") + "/" + arg(q, "console") + "/";
            std::string body = "<root status_code=\"200\">";
            for (const auto& [k, f] : files)
                if (k.rfind(prefix, 0) == 0)
                    body += "<file><path>" + xmlText(k.substr(prefix.size())) + "</path><size>" +
                            std::to_string(f.data.size()) + "</size><mtime>" + std::to_string(f.mtime) +
                            "</mtime><sha256>" + f.sha + "</sha256><versions>" +
                            std::to_string(f.versions.size()) + "</versions></file>";
            return {200, body + "</root>"};
        }
        if (action == "saves/versions") {
            const auto it = files.find(key(q));
            if (it == files.end())
                return error(404);
            std::string body = "<root status_code=\"200\">";
            for (size_t i = it->second.versions.size(); i-- > 0;)
                body += "<version><id>v" + std::to_string(i) + "</id><size>" +
                        std::to_string(it->second.versions[i].size()) + "</size><sha256>" +
                        it->second.versionShas[i] + "</sha256></version>";
            return {200, body + "</root>"};
        }
        if (action == "saves/get") {
            lastGetQuery = q;
            const auto it = files.find(key(q));
            if (it == files.end())
                return error(404);
            std::string data = it->second.data;
            const std::string version = arg(q, "version");
            if (!version.empty())
                data = it->second.versions.at(std::stoul(version.substr(1)));
            const uint64_t offset = std::stoull(arg(q, "offset"));
            if (offset > data.size())
                return error(400);
            return {200, data.substr(offset, getChunk), data.size()};
        }
        return error(404);
    }

    Reply post(const std::string& action, const std::string& q, const std::string& body) override {
        if (status != 200)
            return status == 0 ? Reply{} : error(status);
        if (action == "saves/put") {
            ++puts;
            std::string& part = parts[key(q)];
            const uint64_t offset = std::stoull(arg(q, "offset"));
            if (offset != part.size())
                return {409, "<root status_code=\"409\"><received>" + std::to_string(part.size()) + "</received></root>"};
            if (skipNextPut > 0) {
                --skipNextPut;
                return {200, "<root status_code=\"200\"><received>" + std::to_string(part.size()) + "</received></root>"};
            }
            part += body;
            return {200, "<root status_code=\"200\"><received>" + std::to_string(part.size()) + "</received></root>"};
        }
        if (action == "saves/commit") {
            const std::string k = key(q);
            const std::string data = parts[k];
            parts.erase(k);
            if (std::to_string(data.size()) != arg(q, "size"))
                return error(422);
            File& f = files[k];
            const bool changed = f.data != data || f.sha.empty();
            if (changed && !f.sha.empty()) {
                f.versions.push_back(f.data);
                f.versionShas.push_back(f.sha);
            }
            f.data = data;
            f.sha = arg(q, "sha256");
            f.mtime = std::stoll(arg(q, "mtime"));
            return {200, std::string("<root status_code=\"200\"><changed>") + (changed ? "1" : "0") +
                             "</changed></root>"};
        }
        return error(404);
    }
};

struct Folder {
    fs::path root;
    Folder() {
        root = fs::temp_directory_path() / ("eqx_pc_saves_" + std::to_string(std::rand()));
        fs::remove_all(root);
        fs::create_directories(root);
    }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    std::string str() const { return root.generic_string(); }
    void write(const std::string& rel, const std::string& data) const {
        fs::create_directories((root / rel).parent_path());
        std::ofstream(root / rel, std::ios::binary) << data;
    }
    std::string read(const std::string& rel) const {
        std::ifstream in(root / rel, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
};

Caps hostCaps(FakeHost& host) {
    Caps c;
    REQUIRE(caps(host, c) == Outcome::Done);
    return c;
}

}  // namespace

TEST_CASE("names: the same rules as the host") {
    CHECK(validPath("game.srm"));
    CHECK(validPath("Sub dir/Pokémon (USA).sav"));
    CHECK_FALSE(validPath(""));
    CHECK_FALSE(validPath("../x"));
    CHECK_FALSE(validPath("a//b"));
    CHECK_FALSE(validPath("a/./b"));
    CHECK_FALSE(validPath("a/"));
    CHECK_FALSE(validPath("x."));
    CHECK_FALSE(validPath("x "));
    CHECK_FALSE(validPath("a:b"));
    CHECK_FALSE(validPath("a\\b"));
    CHECK_FALSE(validPath("con.srm"));
    CHECK_FALSE(validPath("LPT1"));
    CHECK(validPath("COM10.srm"));
    CHECK(validPath("console.srm"));
    CHECK_FALSE(validPath("1/2/3/4/5/6/7/8/9"));
    CHECK(validPath("1/2/3/4/5/6/7/8"));
    CHECK(validPath(std::string(kMaxName, 'a')));
    CHECK_FALSE(validPath(std::string(kMaxName + 1, 'a')));  // + ".part" on the host
    CHECK_FALSE(validPath(std::string("a\x01")));

    CHECK(validConsole("snes"));
    CHECK(validConsole("gb-color"));
    CHECK_FALSE(validConsole("SNES"));
    CHECK_FALSE(validConsole(""));
    CHECK_FALSE(validConsole(std::string(33, 'a')));
}

TEST_CASE("the words of the protocol") {
    CHECK(encode("a b/é&") == "a%20b%2F%C3%A9%26");
    CHECK(query("saves", "snes", "x y.srm") == "kind=saves&console=snes&path=x%20y.srm");
    CHECK(query("states", "gba") == "kind=states&console=gba");
    CHECK(xmlStatus("<root status_code=\"503\"/>") == 503);
    CHECK(xmlStatus("raw bytes") == 0);

    Caps c;
    CHECK(parseCaps("<root status_code=\"200\"><saves>1</saves><max_chunk>4194304</max_chunk>"
                    "<max_file>1</max_file><versions>10</versions></root>",
                    c));
    CHECK(c.maxChunk == kChunk);  // never more than Equinox sends
    CHECK(c.maxFile == 1);
    CHECK(c.versions == 10);
    CHECK_FALSE(parseCaps("<root status_code=\"200\"><saves>0</saves></root>", c));

    const auto list = parseList("<root><file><path>Tom &amp; Jerry &#39;s.srm</path><size>8</size><mtime>-5</mtime>"
                                "<sha256>ab</sha256><versions>2</versions></file><file><path></path></file></root>");
    REQUIRE(list.size() == 1);
    CHECK(list[0].path == "Tom & Jerry 's.srm");
    CHECK(list[0].size == 8);
    CHECK(list[0].mtime == -5);
    CHECK(list[0].versions == 2);
    CHECK(parseReceived("<root><received>42</received></root>") == 42);
    CHECK(parseChanged("<root><changed>1</changed></root>"));
    CHECK_FALSE(parseChanged("<root><changed>0</changed></root>"));
}

TEST_CASE("replies become outcomes") {
    CHECK(outcomeOf({0, "", 0}) == Outcome::Unreachable);
    CHECK(outcomeOf({404, "", 0}) == Outcome::NotSupported);
    CHECK(outcomeOf({503, "", 0}) == Outcome::Busy);
    CHECK(outcomeOf({200, "<root status_code=\"503\"/>", 0}) == Outcome::Busy);
    CHECK(outcomeOf({200, "<root status_code=\"422\"/>", 0}) == Outcome::Failed);
    CHECK(outcomeOf({500, "", 0}) == Outcome::Failed);
    CHECK(outcomeOf({200, "raw", 0}) == Outcome::Done);
}

TEST_CASE("sha256 and the daily backup") {
    Folder dir;
    dir.write("abc", "abc");
    CHECK(sha256File(dir.str() + "/abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    dir.write("empty", "");
    CHECK(sha256File(dir.str() + "/empty") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256File(dir.str() + "/missing") == "");

    CHECK(due(0, 100000));
    CHECK_FALSE(due(1000, 1000 + kDailyGap - 1));
    CHECK(due(1000, 1000 + kDailyGap));
    CHECK(due(5000, 4000));  // the clock went back
    CHECK(stamp(0).size() == 15);
}

TEST_CASE("scan: hidden, odd and too big files stay out") {
    Folder dir;
    dir.write("snes/a.srm", "1");
    dir.write("snes/sub/b.srm", "22");
    dir.write("snes/.hidden", "x");
    dir.write("snes/.cache/c.srm", "x");
    dir.write("snes/con.srm", "x");
    dir.write("snes/big.srm", std::string(100, 'x'));
    int skipped = 0;
    const auto found = scan(dir.str() + "/snes", 10, &skipped);
    REQUIRE(found.size() == 2);
    CHECK(found[0].path == "a.srm");
    CHECK(found[1].path == "sub/b.srm");
    CHECK(found[1].size == 2);
    CHECK(found[1].sha256.size() == 64);
    CHECK(found[1].mtime > 1600000000);
    CHECK(skipped == 2);
    CHECK(scan(dir.str() + "/none", 10).empty());
}

TEST_CASE("backup sends what changed, in chunks, and the host keeps versions") {
    Folder dir;
    FakeHost host;
    const Caps c = hostCaps(host);
    CHECK(c.maxChunk == 65536);
    dir.write("saves/snes/big.srm", std::string(200000, 'a'));
    dir.write("saves/snes/small.srm", "small");
    dir.write("saves/snes/zero.srm", "");
    dir.write("states/snes/s.state", "state");

    int calls = 0;
    Result r = backup(host, dir.str(), "snes", {kSaves}, c, nullptr, [&](int done, int total) {
        ++calls;
        CHECK(total == 3);
        CHECK(done == calls);
    });
    CHECK(r.outcome == Outcome::Done);
    CHECK(r.uploaded == 3);
    CHECK(r.bytes == 200005);
    CHECK(host.files["saves/snes/big.srm"].data.size() == 200000);
    CHECK(host.files["saves/snes/zero.srm"].data.empty());
    CHECK(host.files.count("states/snes/s.state") == 0);  // states only when asked
    CHECK(host.puts == 4 + 1 + 1);                         // 200000 / 65536 -> 4 chunks

    // Nothing new: nothing goes.
    host.puts = 0;
    r = backup(host, dir.str(), "snes", {kSaves, kStates}, c, nullptr);
    CHECK(r.uploaded == 1);  // the state, now asked
    CHECK(r.same == 3);
    CHECK(host.puts == 1);

    // The console wins; the file before is a version.
    dir.write("saves/snes/small.srm", "newer");
    r = backup(host, dir.str(), "snes", {kSaves}, c, nullptr);
    CHECK(r.uploaded == 1);
    CHECK(host.files["saves/snes/small.srm"].data == "newer");
    REQUIRE(host.files["saves/snes/small.srm"].versions.size() == 1);
    CHECK(host.files["saves/snes/small.srm"].versions[0] == "small");
}

TEST_CASE("a lost chunk resumes where the host is") {
    Folder dir;
    FakeHost host;
    const Caps c = hostCaps(host);
    dir.write("saves/gba/x.sav", std::string(150000, 'b'));
    host.skipNextPut = 1;
    const Result r = backup(host, dir.str(), "gba", {kSaves}, c, nullptr);
    CHECK(r.outcome == Outcome::Done);
    CHECK(host.files["saves/gba/x.sav"].data == std::string(150000, 'b'));
}

TEST_CASE("an absent, old or busy host stops the backup") {
    Folder dir;
    dir.write("saves/snes/a.srm", "1");
    FakeHost host;
    const Caps c = hostCaps(host);
    host.status = 0;
    CHECK(backup(host, dir.str(), "snes", {kSaves}, c, nullptr).outcome == Outcome::Unreachable);
    host.status = 503;
    CHECK(backup(host, dir.str(), "snes", {kSaves}, c, nullptr).outcome == Outcome::Busy);
    host.status = 404;
    Caps none;
    CHECK(caps(host, none) == Outcome::NotSupported);
    CHECK(backup(host, dir.str(), "BAD", {kSaves}, c, nullptr).outcome == Outcome::Failed);

    host.status = 200;
    std::atomic<bool> stop{true};
    CHECK(backup(host, dir.str(), "snes", {kSaves}, c, &stop).outcome == Outcome::Cancelled);
    CHECK(host.files.empty());
}

TEST_CASE("restore keeps what was here and brings the version back") {
    Folder dir;
    FakeHost host;
    host.getChunk = 7;  // many pieces
    const Caps c = hostCaps(host);
    dir.write("saves/snes/a.srm", "first save");
    backup(host, dir.str(), "snes", {kSaves}, c, nullptr);
    dir.write("saves/snes/a.srm", "second save");
    backup(host, dir.str(), "snes", {kSaves}, c, nullptr);
    dir.write("saves/snes/a.srm", "broken here");

    std::vector<Version> old;
    REQUIRE(versions(host, kSaves, "snes", "a.srm", old) == Outcome::Done);
    REQUIRE(old.size() == 1);
    CHECK(old[0].id == "v0");
    CHECK(old[0].sha256.size() == 64);

    // A version checked with its own sha; a wrong one leaves the file alone.
    CHECK(restore(host, dir.str(), kSaves, "snes", "a.srm", old[0].id, std::string(64, '0'), "20261208-095900",
                  nullptr) == Outcome::Failed);
    CHECK(dir.read("saves/snes/a.srm") == "broken here");
    CHECK(restore(host, dir.str(), kSaves, "snes", "a.srm", old[0].id, old[0].sha256, "20261208-100000", nullptr) ==
          Outcome::Done);
    CHECK(dir.read("saves/snes/a.srm") == "first save");
    CHECK(dir.read("saves/.before-restore/20261208-100000/saves/snes/a.srm") == "broken here");
    CHECK_FALSE(fs::exists(dir.root / "saves/snes/a.srm.restore.part"));

    // The current one, checked; a file that is not here yet is fine.
    std::vector<Entry> there;
    REQUIRE(list(host, kSaves, "snes", there) == Outcome::Done);
    fs::remove(dir.root / "saves/snes/a.srm");
    CHECK(restore(host, dir.str(), kSaves, "snes", "a.srm", "", there[0].sha256, "20261208-100100", nullptr) ==
          Outcome::Done);
    CHECK(dir.read("saves/snes/a.srm") == "second save");
}

TEST_CASE("a bad restore leaves the file as it was") {
    Folder dir;
    FakeHost host;
    const Caps c = hostCaps(host);
    dir.write("saves/snes/a.srm", "on host");
    backup(host, dir.str(), "snes", {kSaves}, c, nullptr);
    dir.write("saves/snes/a.srm", "mine");

    CHECK(restore(host, dir.str(), kSaves, "snes", "a.srm", "", std::string(64, '0'), "s1", nullptr) ==
          Outcome::Failed);
    CHECK(dir.read("saves/snes/a.srm") == "mine");
    CHECK_FALSE(fs::exists(dir.root / "saves/snes/a.srm.restore.part"));

    CHECK(restore(host, dir.str(), kSaves, "snes", "gone.srm", "", "", "s2", nullptr) == Outcome::NotSupported);
    CHECK(restore(host, dir.str(), kSaves, "snes", "../x", "", "", "s3", nullptr) == Outcome::Failed);
    CHECK(restore(host, dir.str(), "roms", "snes", "a.srm", "", "", "s4", nullptr) == Outcome::Failed);
    host.status = 503;
    CHECK(restore(host, dir.str(), kSaves, "snes", "a.srm", "", "", "s5", nullptr) == Outcome::Busy);
    CHECK(dir.read("saves/snes/a.srm") == "mine");
}

TEST_CASE("restore: a file that looks like an error is still a file") {
    Folder dir;
    FakeHost host;
    const Caps c = hostCaps(host);
    const std::string odd = "<root status_code=\"503\"/>";
    dir.write("saves/snes/odd.srm", odd);
    backup(host, dir.str(), "snes", {kSaves}, c, nullptr);
    fs::remove(dir.root / "saves/snes/odd.srm");
    CHECK(restore(host, dir.str(), kSaves, "snes", "odd.srm", "", "", "s1", nullptr) == Outcome::Done);
    CHECK(dir.read("saves/snes/odd.srm") == odd);

    CHECK(statusOutcome({200, "<root status_code=\"404\"/>", 0}) == Outcome::Done);
    CHECK(statusOutcome({404, "", 0}) == Outcome::NotSupported);
    CHECK(statusOutcome({503, "", 0}) == Outcome::Busy);
    CHECK(statusOutcome({500, "", 0}) == Outcome::Failed);
    CHECK(statusOutcome({0, "", 0}) == Outcome::Unreachable);
}

TEST_CASE("a stop ends the hash, the scan and the backup at once") {
    Folder dir;
    dir.write("saves/snes/a.srm", std::string(300000, 'a'));
    dir.write("saves/snes/b.srm", "b");
    dir.write("saves/snes/c.srm.restore.part", "half");
    std::atomic<bool> stop{true};
    CHECK(sha256File(dir.str() + "/saves/snes/a.srm", &stop) == "");
    CHECK(scan(dir.str() + "/saves/snes", kMaxFile, nullptr, &stop).empty());

    std::atomic<bool> go{false};
    const auto found = scan(dir.str() + "/saves/snes", kMaxFile, nullptr, &go);
    CHECK(found.size() == 2);  // the .restore.part stays out

    FakeHost host;
    const Caps c = hostCaps(host);
    const Result r = backup(host, dir.str(), "snes", {kSaves}, c, &stop);
    CHECK(r.outcome == Outcome::Cancelled);
    CHECK(host.puts == 0);

    // A stopped restore: nothing changes here.
    go = false;
    backup(host, dir.str(), "snes", {kSaves}, c, &go);
    std::vector<Entry> there;
    REQUIRE(list(host, kSaves, "snes", there) == Outcome::Done);
    CHECK(restore(host, dir.str(), kSaves, "snes", "b.srm", "", there[1].sha256, "s1", &stop) == Outcome::Cancelled);
    CHECK(dir.read("saves/snes/b.srm") == "b");
    CHECK_FALSE(fs::exists(dir.root / "saves/snes/b.srm.restore.part"));
}

TEST_CASE("a stopped backup waits in a file") {
    Folder dir;
    const std::string file = pendingPath(dir.str());
    CHECK(readPending(file).empty());
    CHECK(addPending(file, {false, {"snes"}}));
    CHECK(addPending(file, {false, {"gba", "snes", "../bad"}}));
    Pending p = readPending(file);
    CHECK_FALSE(p.all);
    CHECK(p.consoles == std::vector<std::string>{"snes", "gba"});

    CHECK(clearPending(file, {false, {"snes"}}));
    CHECK(readPending(file).consoles == std::vector<std::string>{"gba"});
    CHECK(clearPending(file, {false, {"gba"}}));
    CHECK_FALSE(fs::exists(fs::path(file)));

    CHECK(addPending(file, {false, {"snes"}}));
    CHECK(addPending(file, {true, {}}));
    p = readPending(file);
    CHECK(p.all);
    CHECK(p.consoles.empty());
    CHECK(clearPending(file, {false, {"snes"}}));
    CHECK(readPending(file).all);  // one console does not finish "all"
    CHECK(clearPending(file, {true, {}}));
    CHECK(readPending(file).empty());
}
