#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "emu/CoverName.hpp"
#include "emu/DownloadQueue.hpp"
#include "emu/GameDataJob.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/ThumbSource.hpp"

using namespace emu;
namespace fs = std::filesystem;

namespace {

const std::string kPng = std::string("\x89PNG\r\n\x1a\n", 8) + "image data";
const std::string kSynopsis =
    R"({"response":{"jeu":{"synopsis":[{"langue":"en","text":"English"},{"langue":"pt","text":"Sinopse"}]}}})";

struct Answer {
    FetchResult result = FetchResult::NotFound;
    std::string content;
    long status = 200;
};

// Serves files from a URL map (anything else is a 404) and records every request.
struct FakeTransport : DataTransport {
    std::map<std::string, Answer> files;
    Answer api{FetchResult::Ok, kSynopsis, 200};
    std::vector<std::string> requested;

    FetchResult toFile(const std::string& url, const std::string& path) override {
        requested.push_back(url);
        auto it = files.find(url);
        if (it == files.end()) return FetchResult::NotFound;
        if (it->second.result == FetchResult::Ok || it->second.result == FetchResult::Transient ||
            it->second.result == FetchResult::Disk)
            std::ofstream(fromUtf8(path), std::ios::binary) << it->second.content;
        return it->second.result;
    }
    FetchResult toString(const std::string& url, std::string& body, long& httpStatus) override {
        requested.push_back(url);
        body = api.content;
        httpStatus = api.status;
        return api.result;
    }
    bool asked(const std::string& needle) const {
        for (const auto& url : requested)
            if (url.find(needle) != std::string::npos) return true;
        return false;
    }
};

struct Fixture {
    fs::path root;
    const Console* console = findConsole("snes");
    GameDataRequest req;
    GameDb db;
    FakeTransport net;
    ThumbSources sources;
    static constexpr ThumbKind kKinds[] = {ThumbKind::Boxart, ThumbKind::Snap, ThumbKind::Title};

    explicit Fixture(const char* name, const std::string& title = "Test Game",
                     const char* slug = "snes", const char* ext = ".sfc")
        : console(findConsole(slug)) {
        root = fs::temp_directory_path() / name;
        fs::remove_all(root);
        fs::create_directories(root);
        req.console = console;
        req.paths = pathsFor(*console, toUtf8(root));
        REQUIRE(ensureFolders(req.paths));
        req.rom.fileName = title + ext;
        req.rom.title = title;
        req.rom.path = req.paths.roms + "/" + req.rom.fileName;
        std::ofstream(fromUtf8(req.rom.path), std::ios::binary) << "123456789";
        db.loadText("#equinox-gamedb\t1\tabc\ncbf43926\tTest Game (USA)\tPuzzle\t1\tDev\tPub\t1994\t\n");
        req.db = &db;
        req.ss = {"dev", "pass", "Equinox", "me", "secret", "pt"};
        req.sources = &sources;
        for (ThumbKind kind : kKinds) serve(kind, knownThumb(*console));  // libretro is up
    }

    void serve(ThumbKind kind, const std::string& name) {
        net.files[thumbUrl(*console, kind, name)] = {FetchResult::Ok, kPng};
    }
    void libretroEmpty() {
        for (ThumbKind kind : kKinds) net.files.erase(thumbUrl(*console, kind, knownThumb(*console)));
    }
    void mirrorUp() {
        for (ThumbKind kind : kKinds) mirror(kind, knownThumb(*console));
    }
    void mirror(ThumbKind kind, const std::string& name, const std::string& content = kPng) {
        net.files[mirrorUrl(*console, kind, name)] = {FetchResult::Ok, content};
    }
    FetchResult cover() {
        return fetchThumbFile(*console, ThumbKind::Boxart, {"Test Game (USA)"},
                              coverPath(req.paths, "Test Game"), net, sources);
    }
    DataOutcome run(const std::function<bool(DataStep)>& onStep = [](DataStep) { return true; }) {
        return fetchGameData(req, net, onStep);
    }
    bool exists(const std::string& path) const { return fs::exists(fromUtf8(path)); }
    // Any ".part" left in the snaps or titles folders.
    bool partLeft() const {
        for (const std::string& dir : {req.paths.snaps, req.paths.titles})
            for (const auto& entry : fs::directory_iterator(fromUtf8(dir)))
                if (entry.path().extension() == ".part") return true;
        return false;
    }
};

}  // namespace

TEST_CASE("stepProgress goes from 0 to 1 in quarters") {
    CHECK(stepProgress(DataStep::Identify) == 0.0f);
    CHECK(stepProgress(DataStep::Snap) == 0.25f);
    CHECK(stepProgress(DataStep::Title) == 0.5f);
    CHECK(stepProgress(DataStep::Synopsis) == 0.75f);
    CHECK(stepProgress(DataStep::Done) == 1.0f);
}

TEST_CASE("identified game downloads everything") {
    Fixture f("equinox_gamedata_all");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.serve(ThumbKind::Title, "Test Game (USA)");

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.stop == DataStop::None);
    CHECK(out.meta.identified);
    CHECK(out.meta.crc == 0xCBF43926);
    CHECK(out.meta.canonical == "Test Game (USA)");
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(out.meta.synopsis == PartState::Ok);
    CHECK(out.meta.synopsisText == "Sinopse");
    CHECK(out.meta.synopsisLang == "pt");
    CHECK(out.meta.size == 9);
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Title, "Test Game")));
    CHECK_FALSE(f.partLeft());

    GameMeta saved;
    REQUIRE(loadMeta(metaPath(f.req.paths, "Test Game"), saved));
    CHECK(saved.crc == 0xCBF43926);
    CHECK(saved.size == out.meta.size);
    CHECK(saved.mtime == out.meta.mtime);
    uint64_t size = 0;
    int64_t mtime = 0;
    REQUIRE(romStat(f.req.rom.path, size, mtime));
    CHECK(metaFresh(saved, size, mtime));

    REQUIRE_FALSE(f.net.requested.empty());
    CHECK(f.net.requested.front().find("Test%20Game%20%28USA%29") != std::string::npos);
}

TEST_CASE("unknown rom still gets images by file name") {
    Fixture f("equinox_gamedata_unknown", "Plain Name");
    std::ofstream(fromUtf8(f.req.rom.path), std::ios::binary | std::ios::trunc) << "something else";
    f.serve(ThumbKind::Snap, "Plain Name");
    f.serve(ThumbKind::Title, "Plain Name");

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK_FALSE(out.meta.identified);
    CHECK(out.meta.canonical.empty());
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(f.net.requested.front().find("Plain%20Name") != std::string::npos);
    CHECK(f.net.requested.front().find("Test%20Game") == std::string::npos);
}

TEST_CASE("a PlayStation disc is not hashed: images and facts by file name") {
    // "123456789" is the crc the database knows; a disc must not be read to find it.
    Fixture f("equinox_gamedata_ps1", "Test Game", "ps1", ".cue");
    f.serve(ThumbKind::Snap, "Test Game");
    f.serve(ThumbKind::Title, "Test Game");

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK_FALSE(out.meta.identified);
    CHECK(out.meta.crc == 0);
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(out.meta.synopsis == PartState::Ok);
    CHECK(f.net.asked("systemeid=57"));
    CHECK_FALSE(f.net.asked("crc="));
    CHECK(f.net.asked("romnom=Test%20Game.cue"));
}

TEST_CASE("no snap anywhere") {
    Fixture f("equinox_gamedata_nosnap");
    f.serve(ThumbKind::Title, "Test Game (USA)");

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.snap == PartState::Missing);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(out.meta.synopsis == PartState::Ok);
    CHECK_FALSE(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
    CHECK(f.exists(metaPath(f.req.paths, "Test Game")));
}

TEST_CASE("offline in the middle") {
    Fixture f("equinox_gamedata_offline");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.net.files[thumbUrl(*f.console, ThumbKind::Title, "Test Game (USA)")] = {FetchResult::Transient, "xx"};

    const DataOutcome out = f.run();
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::Offline);
    CHECK_FALSE(f.partLeft());
    CHECK_FALSE(f.exists(metaPath(f.req.paths, "Test Game")));
    CHECK_FALSE(f.net.asked("screenscraper"));
}

TEST_CASE("a disk failure stops with disk, keeps earlier parts and marks nothing missing") {
    Fixture f("equinox_gamedata_disk");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.net.files[thumbUrl(*f.console, ThumbKind::Title, "Test Game (USA)")] = {FetchResult::Disk, "xx"};

    const DataOutcome out = f.run();
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::Disk);
    CHECK(out.meta.title != PartState::Missing);
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
    CHECK_FALSE(f.exists(thumbPath(f.req.paths, ThumbKind::Title, "Test Game")));
    CHECK_FALSE(f.partLeft());
    CHECK_FALSE(f.exists(metaPath(f.req.paths, "Test Game")));
    CHECK_FALSE(f.net.asked("screenscraper"));
    // The second candidate name is never tried after a write failure.
    CHECK_FALSE(f.net.asked("Test%20Game.png"));
}

TEST_CASE("quota stops the queue") {
    Fixture f("equinox_gamedata_quota");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.serve(ThumbKind::Title, "Test Game (USA)");
    f.net.api = {FetchResult::Ok, "", 430};

    const DataOutcome out = f.run();
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::Quota);
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Title, "Test Game")));
    CHECK_FALSE(f.exists(metaPath(f.req.paths, "Test Game")));
}

TEST_CASE("bad login stops the queue") {
    Fixture f("equinox_gamedata_login");
    f.net.api = {FetchResult::Ok, "", 403};
    const DataOutcome out = f.run();
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::BadLogin);
}

TEST_CASE("synopsis not found is recorded as missing") {
    Fixture f("equinox_gamedata_ssmiss");
    f.net.api = {FetchResult::Ok, "", 404};
    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.synopsis == PartState::Missing);
}

TEST_CASE("screenscraper unreachable is offline") {
    Fixture f("equinox_gamedata_ssoffline");
    f.net.api = {FetchResult::Transient, "", 0};
    const DataOutcome out = f.run();
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::Offline);
    CHECK_FALSE(f.exists(metaPath(f.req.paths, "Test Game")));
}

TEST_CASE("no screenscraper account") {
    Fixture f("equinox_gamedata_noss");
    f.req.ss = {};

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.synopsis == PartState::Skipped);
    CHECK(out.meta.synopsisText.empty());
    CHECK_FALSE(f.net.asked("screenscraper"));
}

TEST_CASE("cancel") {
    Fixture f("equinox_gamedata_cancel");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.serve(ThumbKind::Title, "Test Game (USA)");

    const DataOutcome out = f.run([](DataStep step) { return step != DataStep::Title; });
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::Cancelled);
    CHECK_FALSE(f.partLeft());
    CHECK_FALSE(f.exists(thumbPath(f.req.paths, ThumbKind::Title, "Test Game")));
    CHECK_FALSE(f.exists(metaPath(f.req.paths, "Test Game")));
}

TEST_CASE("a transport that reports cancelled ends the job") {
    Fixture f("equinox_gamedata_cancelled_transport");
    f.net.files[thumbUrl(*f.console, ThumbKind::Snap, "Test Game (USA)")] = {FetchResult::Cancelled};
    const DataOutcome out = f.run();
    CHECK(out.stop == DataStop::Cancelled);
    CHECK_FALSE(out.complete);
}

TEST_CASE("200 that is not a png") {
    Fixture f("equinox_gamedata_notpng");
    f.net.files[thumbUrl(*f.console, ThumbKind::Snap, "Test Game (USA)")] = {FetchResult::Ok, "<html>"};
    f.serve(ThumbKind::Title, "Test Game (USA)");

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.snap == PartState::Missing);
    CHECK_FALSE(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
    CHECK_FALSE(f.partLeft());
}

TEST_CASE("falls back to the file name when the canonical name has no image") {
    Fixture f("equinox_gamedata_fallback");
    f.serve(ThumbKind::Snap, "Test Game");

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(f.net.requested.size() >= 2);
}

TEST_CASE("screenscraper fills the facts and the images libretro lacks") {
    Fixture f("equinox_gamedata_ssmedia");
    f.serve(ThumbKind::Title, "Test Game (USA)");
    f.net.api.content =
        R"({"response":{"jeu":{"synopsis":[{"langue":"pt","text":"Sinopse"}],)"
        R"("developpeur":{"text":"SS Dev"},"joueurs":{"text":"1-4"},)"
        R"("medias":[{"type":"ss","region":"us","format":"png","url":"https://ss.example/snap"},)"
        R"({"type":"box-2D","region":"us","format":"png","url":"https://ss.example/box"}]}}})";
    f.net.files["https://ss.example/snap"] = {FetchResult::Ok, kPng};
    f.net.files["https://ss.example/box"] = {FetchResult::Ok, kPng};

    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.developer == "SS Dev");
    CHECK(out.meta.players == 4);
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
    CHECK(f.exists(coverPath(f.req.paths, "Test Game")));
    CHECK_FALSE(f.partLeft());

    GameMeta saved;
    REQUIRE(loadMeta(metaPath(f.req.paths, "Test Game"), saved));
    CHECK(saved.developer == "SS Dev");
    CHECK(saved.players == 4);
}

TEST_CASE("a screenscraper image that is not an image stays missing") {
    Fixture f("equinox_gamedata_ssbadmedia");
    f.net.api.content =
        R"({"response":{"jeu":{"medias":[{"type":"ss","region":"us","format":"png","url":"https://ss.example/snap"}]}}})";
    f.net.files["https://ss.example/snap"] = {FetchResult::Ok, "<html>"};
    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.snap == PartState::Missing);
    CHECK_FALSE(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
}

TEST_CASE("mirrorUrl: the repo of the system, and the name percent-encoded") {
    CHECK(mirrorUrl(*findConsole("snes"), ThumbKind::Boxart, "Pok\xC3\xA9 & Co. (USA)") ==
          "https://raw.githubusercontent.com/libretro-thumbnails/"
          "Nintendo_-_Super_Nintendo_Entertainment_System/master/Named_Boxarts/"
          "Pok%C3%A9%20%26%20Co.%20%28USA%29.png");
    CHECK(mirrorUrl(*findConsole("ps1"), ThumbKind::Title, "A").find("/Sony_-_PlayStation/master/Named_Titles/A.png") !=
          std::string::npos);
}

TEST_CASE("linkedThumb only follows a file name") {
    CHECK(linkedThumb("ActRaiser (Europe).png") == "ActRaiser (Europe)");
    CHECK(linkedThumb("Dragon Quest III - Soshite Densetsu e... (Japan).png") ==
          "Dragon Quest III - Soshite Densetsu e... (Japan)");
    for (const char* bad : {"", ".png", "..", "../x.png", "a/b.png", "a\\b.png", "a.txt", "a\nb.png"})
        CHECK(linkedThumb(bad).empty());
    CHECK(linkedThumb(std::string(300, 'a') + ".png").empty());
}

TEST_CASE("every console has an image to test its thumbnail servers with") {
    for (const Console& console : consoles()) CHECK_FALSE(knownThumb(console).empty());
    CHECK_FALSE(knownThumb(gameBoy()).empty());
}

TEST_CASE("a .gb gets its images and synopsis under the Game Boy") {
    Fixture f("equinox_gamedata_gb", "Test Game", "gbc", ".gb");
    for (ThumbKind kind : Fixture::kKinds) {
        f.net.files[thumbUrl(gameBoy(), kind, knownThumb(gameBoy()))] = {FetchResult::Ok, kPng};
        f.net.files[thumbUrl(gameBoy(), kind, "Test Game (USA)")] = {FetchResult::Ok, kPng};
    }

    const DataOutcome out = f.run();
    CHECK(out.stop == DataStop::None);
    CHECK(out.meta.identified);
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(f.net.asked("systemeid=9&"));
    CHECK_FALSE(f.net.asked("/Nintendo%20-%20Game%20Boy%20Color/"));
}

TEST_CASE("a Game Boy Color game saved as .gb keeps the Game Boy Color's images and synopsis") {
    Fixture f("equinox_gamedata_gb_dual", "Test Game", "gbc", ".gb");
    f.db.loadText("#equinox-gamedb\t1\tabc\ncbf43926\tTest Game (USA)\tPuzzle\t1\tDev\tPub\t1994\t\n", "gbc");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.serve(ThumbKind::Title, "Test Game (USA)");

    const DataOutcome out = f.run();
    CHECK(out.meta.identified);
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(f.net.asked("systemeid=10&"));
    CHECK_FALSE(f.net.asked("/Nintendo%20-%20Game%20Boy/"));
}

TEST_CASE("a Game Boy game found in gb.tsv is the Game Boy's, whatever its extension") {
    Fixture f("equinox_gamedata_gb_in_gbc", "Test Game", "gbc", ".gbc");
    f.db.loadText("#equinox-gamedb\t1\tabc\ncbf43926\tTest Game (USA)\tPuzzle\t1\tDev\tPub\t1994\t\n", "gb");
    for (ThumbKind kind : Fixture::kKinds) {
        f.net.files[thumbUrl(gameBoy(), kind, knownThumb(gameBoy()))] = {FetchResult::Ok, kPng};
        f.net.files[thumbUrl(gameBoy(), kind, "Test Game (USA)")] = {FetchResult::Ok, kPng};
    }

    const DataOutcome out = f.run();
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(f.net.asked("systemeid=9&"));
}

TEST_CASE("a .gbc keeps the Game Boy Color's images and synopsis") {
    Fixture f("equinox_gamedata_gbc", "Test Game", "gbc", ".gbc");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.serve(ThumbKind::Title, "Test Game (USA)");

    const DataOutcome out = f.run();
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(f.net.asked("systemeid=10&"));
    CHECK_FALSE(f.net.asked("/Nintendo%20-%20Game%20Boy/"));
}

TEST_CASE("a Game Boy Color cover libretro lacks is looked for under the Game Boy") {
    Fixture f("equinox_cover_gb", "Test Game", "gbc", ".zip");
    f.net.files[thumbUrl(gameBoy(), ThumbKind::Boxart, knownThumb(gameBoy()))] = {FetchResult::Ok, kPng};
    f.net.files[thumbUrl(gameBoy(), ThumbKind::Boxart, "Test Game (USA)")] = {FetchResult::Ok, kPng};

    CHECK(f.cover() == FetchResult::Ok);
    CHECK(f.exists(coverPath(f.req.paths, "Test Game")));
    CHECK(f.net.asked("/Nintendo%20-%20Game%20Boy%20Color/Named_Boxarts/Test%20Game%20%28USA%29.png"));
}

TEST_CASE("a cover neither system has is still a miss") {
    Fixture f("equinox_cover_none", "Test Game", "gbc", ".gbc");
    f.net.files[thumbUrl(gameBoy(), ThumbKind::Boxart, knownThumb(gameBoy()))] = {FetchResult::Ok, kPng};

    CHECK(f.cover() == FetchResult::NotFound);
}

TEST_CASE("a Game Boy server that does not answer leaves a .gbc miss a miss") {
    Fixture f("equinox_cover_gb_down", "Test Game", "gbc", ".gbc");
    f.net.files[thumbUrl(gameBoy(), ThumbKind::Boxart, knownThumb(gameBoy()))] = {FetchResult::Ok, kPng};
    f.net.files[thumbUrl(gameBoy(), ThumbKind::Boxart, "Test Game (USA)")] = {FetchResult::Transient};
    f.net.files[mirrorUrl(gameBoy(), ThumbKind::Boxart, "Test Game (USA)")] = {FetchResult::Transient};

    CHECK(f.cover() == FetchResult::NotFound);
}

TEST_CASE("with libretro empty, cover, snap and title come from the mirror") {
    Fixture f("equinox_mirror_all");
    f.libretroEmpty();
    for (ThumbKind kind : {ThumbKind::Boxart, ThumbKind::Snap, ThumbKind::Title})
        f.mirror(kind, "Test Game (USA)");
    CHECK(f.cover() == FetchResult::Ok);
    CHECK(f.exists(coverPath(f.req.paths, "Test Game")));
    const DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    // Found empty once: not asked again this session.
    f.net.requested.clear();
    f.cover();
    CHECK_FALSE(f.net.asked("thumbnails.libretro.com"));
}

TEST_CASE("libretro not answering: the mirror serves, and is not skipped later") {
    Fixture f("equinox_mirror_down");
    f.net.files[thumbUrl(*f.console, ThumbKind::Boxart, "Test Game (USA)")] = {FetchResult::Transient};
    f.mirror(ThumbKind::Boxart, "Test Game (USA)");
    CHECK(f.cover() == FetchResult::Ok);
    f.net.requested.clear();
    f.cover();
    CHECK(f.net.asked("thumbnails.libretro.com"));
}

TEST_CASE("missing is only believed from a server that has its known image") {
    Fixture f("equinox_mirror_missing");
    CHECK(f.cover() == FetchResult::NotFound);  // libretro is up and has none
    CHECK_FALSE(f.net.asked("githubusercontent"));

    Fixture g("equinox_mirror_missing2");
    g.libretroEmpty();
    CHECK(g.cover() == FetchResult::Transient);  // both are empty
    const DataOutcome out = g.run();
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::Offline);
    CHECK_FALSE(g.exists(metaPath(g.req.paths, "Test Game")));
    CHECK_FALSE(g.partLeft());

    g.mirrorUp();
    CHECK(g.cover() == FetchResult::NotFound);  // the mirror is up and has none
}

TEST_CASE("libretro with snaps but no covers does not say a game has no cover") {
    Fixture f("equinox_mirror_kinds");
    f.net.files.erase(thumbUrl(*f.console, ThumbKind::Boxart, knownThumb(*f.console)));
    f.mirror(ThumbKind::Boxart, "Test Game (USA)");
    CHECK(f.cover() == FetchResult::Ok);
}

TEST_CASE("the mirror answering 429 is transient, and a cancel ends the search") {
    Fixture f("equinox_mirror_429");
    f.libretroEmpty();
    f.net.files[mirrorUrl(*f.console, ThumbKind::Boxart, "Test Game (USA)")] = {FetchResult::Transient};
    CHECK(f.cover() == FetchResult::Transient);
    f.net.files[mirrorUrl(*f.console, ThumbKind::Boxart, "Test Game (USA)")] = {FetchResult::Cancelled};
    CHECK(f.cover() == FetchResult::Cancelled);
    f.net.files[thumbUrl(*f.console, ThumbKind::Boxart, knownThumb(*f.console))] = {FetchResult::Cancelled};
    f.sources = {};
    CHECK(f.cover() == FetchResult::Cancelled);
}

TEST_CASE("a mirror link is followed once, in the same folder") {
    Fixture f("equinox_mirror_link");
    f.libretroEmpty();
    f.mirrorUp();
    f.mirror(ThumbKind::Boxart, "Test Game (USA)", "Test Game (Europe).png");
    f.mirror(ThumbKind::Boxart, "Test Game (Europe)");
    CHECK(f.cover() == FetchResult::Ok);
    f.mirror(ThumbKind::Boxart, "Test Game (Europe)", "Test Game (Japan).png");
    f.mirror(ThumbKind::Boxart, "Test Game (Japan)");
    CHECK(f.cover() == FetchResult::NotFound);
}

TEST_CASE("data saved with a missing image by older versions is completed once") {
    Fixture f("equinox_mirror_repair");
    const std::string path = metaPath(f.req.paths, "Test Game");
    GameMeta old;
    REQUIRE(romStat(f.req.rom.path, old.size, old.mtime));
    old.snap = PartState::Ok;
    old.synopsis = PartState::Ok;
    old.synopsisText = "kept";
    old.canonical = "Test Game (USA)";
    REQUIRE(saveMeta(path, old));
    // What 1.12.1 wrote.
    std::string text;
    {
        std::ifstream in(fromUtf8(path), std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    text.insert(text.size() - 1, R"(,"title":"missing")");
    std::ofstream(fromUtf8(path), std::ios::binary) << text;

    GameMeta read;
    REQUIRE(loadMeta(path, read));
    CHECK(imagesPending(read));

    f.req.onlyPending = true;
    f.serve(ThumbKind::Title, "Test Game (USA)");
    f.net.requested.clear();
    DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.title == PartState::Ok);
    CHECK(out.meta.synopsisText == "kept");
    CHECK(f.net.requested.size() == 1);  // only the title

    // Still missing: recorded, and not pending any more.
    std::ofstream(fromUtf8(path), std::ios::binary) << text;
    f.net.files.erase(thumbUrl(*f.console, ThumbKind::Title, "Test Game (USA)"));
    CHECK(f.run().complete);
    REQUIRE(loadMeta(path, read));
    CHECK(read.title == PartState::Missing);
    CHECK_FALSE(imagesPending(read));

    // The user's own update downloads everything again.
    std::ofstream(fromUtf8(path), std::ios::binary) << text;
    f.req.onlyPending = false;
    CHECK(f.run().meta.synopsisText == "Sinopse");
}

TEST_CASE("a cover whose folder is gone makes it again") {
    Fixture f("equinox_gamedata_nofolder");
    f.serve(ThumbKind::Boxart, "Test Game (USA)");
    fs::remove_all(fromUtf8(f.req.paths.covers));
    CHECK(f.cover() == FetchResult::Ok);
    CHECK(f.exists(coverPath(f.req.paths, "Test Game")));
}

TEST_CASE("the stop says which server failed") {
    Fixture ss("equinox_gamedata_host_ss");
    ss.serve(ThumbKind::Snap, "Test Game (USA)");
    ss.serve(ThumbKind::Title, "Test Game (USA)");
    ss.net.api.result = FetchResult::Transient;
    DataOutcome out = ss.run();
    CHECK(out.stop == DataStop::Offline);
    CHECK(out.failedHost == kHostScreenScraper);

    Fixture lr("equinox_gamedata_host_lr");
    lr.net.files[thumbUrl(*lr.console, ThumbKind::Snap, "Test Game (USA)")] = {FetchResult::Disk, ""};
    out = lr.run();
    CHECK(out.stop == DataStop::Disk);
    CHECK(out.failedHost == kHostLibretro);
}

TEST_CASE("with ScreenScraper closed the images come and the rest waits") {
    Fixture f("equinox_gamedata_ssclosed");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.serve(ThumbKind::Title, "Test Game (USA)");
    f.req.ssClosed = true;
    const DataOutcome out = f.run();
    CHECK_FALSE(out.complete);
    CHECK(out.stop == DataStop::None);
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Snap, "Test Game")));
    CHECK(f.exists(thumbPath(f.req.paths, ThumbKind::Title, "Test Game")));
    CHECK_FALSE(f.net.asked("screenscraper"));
    CHECK_FALSE(f.exists(metaPath(f.req.paths, "Test Game")));
}

TEST_CASE("a repeat keeps the images it already has; asked for by hand, all come again") {
    Fixture f("equinox_gamedata_keep");
    f.serve(ThumbKind::Snap, "Test Game (USA)");
    f.serve(ThumbKind::Title, "Test Game (USA)");
    f.net.api.result = FetchResult::Transient;
    REQUIRE(f.run().stop == DataStop::Offline);

    f.net.api.result = FetchResult::Ok;
    f.net.requested.clear();
    f.req.keepImages = true;
    DataOutcome out = f.run();
    CHECK(out.complete);
    CHECK(out.meta.snap == PartState::Ok);
    CHECK(out.meta.title == PartState::Ok);
    CHECK_FALSE(f.net.asked("Named_"));

    f.net.requested.clear();
    f.req.keepImages = false;
    CHECK(f.run().complete);
    CHECK(f.net.asked("Named_Snaps"));
    CHECK(f.net.asked("Named_Titles"));
}
