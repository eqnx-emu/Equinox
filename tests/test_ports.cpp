#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <archive.h>
#include <archive_entry.h>
#include <mbedtls/md.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

#include "Ports.hpp"

namespace fs = std::filesystem;
using ports::Error;

namespace {

constexpr const char* kNro = "switch/fheroes2/fheroes2.nro";
const std::string kManifest =
    "U: switch/fheroes2/fheroes2.nro\nU: switch/fheroes2/data.txt\nG: switch/fheroes2/settings.ini\n";
const Progress kGoOn = [](uint64_t, uint64_t) { return true; };

struct Card {
    fs::path root = fs::temp_directory_path() / "eqx_test_ports";
    Card() {
        fs::remove_all(root);
        fs::create_directories(root / "equinox/ports");
    }
    ~Card() { fs::remove_all(root); }

    std::string path() const { return root.string(); }
    void write(const std::string& file, const std::string& text) const {
        fs::create_directories((root / file).parent_path());
        std::ofstream(root / file, std::ios::binary) << text;
    }
    std::string read(const std::string& file) const {
        std::ifstream in(root / file, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    bool has(const std::string& file) const { return fs::exists(root / file); }

    // The finished download of a package with these files.
    ports::Package download(const std::string& version, const std::map<std::string, std::string>& files) const {
        const std::string zip = ports::partPath("fheroes2", path());
        archive* a = archive_write_new();
        archive_write_set_format_zip(a);
        archive_write_open_filename(a, zip.c_str());
        for (const auto& [name, text] : files) {
            archive_entry* entry = archive_entry_new();
            archive_entry_set_pathname(entry, name.c_str());
            archive_entry_set_size(entry, static_cast<la_int64_t>(text.size()));
            archive_entry_set_filetype(entry, AE_IFREG);
            archive_entry_set_perm(entry, 0644);
            archive_write_header(a, entry);
            archive_write_data(a, text.data(), text.size());
            archive_entry_free(entry);
        }
        archive_write_free(a);

        const std::string bytes = read("equinox/ports/fheroes2.zip.part");
        unsigned char sum[16];
        mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_MD5), reinterpret_cast<const unsigned char*>(bytes.data()),
                   bytes.size(), sum);
        ports::Package package{"fheroes2", version, "", kNro, bytes.size(), 100};
        char two[3];
        for (unsigned char byte : sum) {
            std::snprintf(two, sizeof two, "%02x", byte);
            package.md5 += two;
        }
        return package;
    }
    ports::Package fheroes2(const std::string& version, const std::string& data) const {
        return download(version, {{"manifest.install", kManifest},
                                  {"info.json", "{}"},
                                  {kNro, "nro " + version},
                                  {"switch/fheroes2/data.txt", data},
                                  {"switch/fheroes2/settings.ini", "default"}});
    }
};

}  // namespace

TEST_CASE("a manifest lists the files to install") {
    const auto files = ports::parseManifest("U: switch/a/a.nro\r\nE: switch/a/b\nG: switch/a/c\nL: anything\n");
    REQUIRE(files);
    REQUIRE(files->size() == 3);
    CHECK((*files)[0].path == "switch/a/a.nro");
    CHECK((*files)[2].mode == 'G');
    CHECK_FALSE(ports::parseManifest(""));
}

TEST_CASE("only the ports' own folders may be written") {
    CHECK(ports::allowed("switch/openttd/openttd.nro"));
    for (const char* path :
         {"", "switch/", "switch/a/", "/switch/a/a.nro", "sdmc:/switch/a.nro", "switch/../atmosphere/x",
          "switch/a/../../x", "switch/./a", "switch//a", "switch\\a", "switch/a\\..\\..\\x", "switch/.. /x",
          "atmosphere/contents/x", "bootloader/x", "Nintendo/x", "emuMMC/x", "hbmenu.nro", "image.png",
          "switch/Equinox/Equinox.nro", "switch/equinox.nro", "switch/EQUINOX /x", "equinox/ports/x.json"}) {
        CAPTURE(path);
        CHECK_FALSE(ports::allowed(path));
        CHECK_FALSE(ports::parseManifest(std::string("U: switch/a/a.nro\nU: ") + path + "x/..\n"));
    }
}

TEST_CASE("the catalog is cut down to the ports offered") {
    const auto found = ports::parseCatalog(R"({"packages":[
        {"name":"fheroes2","version":"1.1","md5":"0123456789ABCDEF0123456789abcdef","binary":"/switch/fheroes2/fheroes2.nro","filesize":10,"extracted":20},
        {"name":"other","version":"1","md5":"0123456789abcdef0123456789abcdef","binary":"/switch/o.nro"}]})");
    REQUIRE(found.size() == 1);
    const ports::Package& package = found.at("fheroes2");
    CHECK(package.program == kNro);
    CHECK(package.download == 10240);
    const auto back = ports::parsePackage(ports::toJson(package));
    REQUIRE(back);
    CHECK(back->md5 == package.md5);
    CHECK(ports::parseCatalog("<html>").empty());
}

TEST_CASE("every port has files of its own on a card that ignores case") {
    std::set<std::string> ids;
    for (ports::Port port : ports::all()) {
        std::string id = port.id;
        std::transform(id.begin(), id.end(), id.begin(), [](unsigned char ch) { return std::tolower(ch); });
        CAPTURE(id);
        CHECK(ids.insert(id).second);
        CHECK(id.find_first_of("./") == std::string::npos);
        CHECK((!port.game || ports::allowed(std::string(port.folder) + "/x")));
    }
}

TEST_CASE("a port installs, updates and is removed without the player's files") {
    Card card;
    REQUIRE(ports::place(card.fheroes2("1", "one"), kGoOn, card.path()) == Error::None);
    CHECK(ports::installed("fheroes2", card.path())->version == "1");
    CHECK(card.read(kNro) == "nro 1");
    CHECK_FALSE(card.has("info.json"));
    CHECK_FALSE(card.has("equinox/ports/fheroes2.zip.part"));
    CHECK_FALSE(card.has("equinox/ports/fheroes2.new"));

    card.write("switch/fheroes2/settings.ini", "mine");
    card.write("switch/fheroes2/DATA/HEROES2.AGG", "game");
    REQUIRE(ports::place(card.fheroes2("2", "two"), kGoOn, card.path()) == Error::None);
    CHECK(card.read(kNro) == "nro 2");
    CHECK(card.read("switch/fheroes2/data.txt") == "two");
    CHECK(card.read("switch/fheroes2/settings.ini") == "mine");

    CHECK(ports::remove("fheroes2", card.path()));
    CHECK_FALSE(card.has(kNro));
    CHECK_FALSE(card.has("switch/fheroes2/data.txt"));
    CHECK(card.read("switch/fheroes2/settings.ini") == "mine");
    CHECK(card.read("switch/fheroes2/DATA/HEROES2.AGG") == "game");
    CHECK_FALSE(ports::installed("fheroes2", card.path()));
}

TEST_CASE("a download with another md5 installs nothing") {
    Card card;
    REQUIRE(ports::place(card.fheroes2("1", "one"), kGoOn, card.path()) == Error::None);
    ports::Package package = card.fheroes2("2", "two");
    package.md5 = std::string(32, '0');
    CHECK(ports::place(package, kGoOn, card.path()) == Error::Damaged);
    CHECK(card.read(kNro) == "nro 1");
    CHECK(ports::installed("fheroes2", card.path())->version == "1");
    CHECK_FALSE(card.has("equinox/ports/fheroes2.zip.part"));
}

TEST_CASE("a package that writes elsewhere is refused whole") {
    Card card;
    const auto package = card.download("1", {{"manifest.install", "U: " + std::string(kNro) + "\nU: atmosphere/x\n"},
                                             {kNro, "nro"},
                                             {"atmosphere/x", "x"}});
    CHECK(ports::place(package, kGoOn, card.path()) == Error::Refused);
    CHECK_FALSE(card.has(kNro));
    CHECK_FALSE(card.has("atmosphere"));
}

TEST_CASE("a stopped install keeps the download and leaves the old version") {
    Card card;
    REQUIRE(ports::place(card.fheroes2("1", "one"), kGoOn, card.path()) == Error::None);
    const auto package = card.fheroes2("2", "two");
    const Progress stopWhileUnpacking = [&](uint64_t done, uint64_t) { return done <= package.download; };
    CHECK(ports::place(package, stopWhileUnpacking, card.path()) == Error::Cancelled);
    CHECK(card.read(kNro) == "nro 1");
    CHECK(card.has("equinox/ports/fheroes2.zip.part"));
    CHECK_FALSE(card.has("equinox/ports/fheroes2.new"));
}

TEST_CASE("an install cut short by an exit is finished or undone") {
    Card card;
    card.write("equinox/ports/fheroes2.new/" + std::string(kNro), "half");
    ports::recover(card.path());
    CHECK_FALSE(card.has("equinox/ports/fheroes2.new"));
    CHECK_FALSE(card.has(kNro));

    card.write("equinox/ports/fheroes2.new/" + std::string(kNro), "whole");
    card.write("equinox/ports/fheroes2.new.json",
               R"({"version":"3","program":"switch/fheroes2/fheroes2.nro","files":[{"mode":"U","path":"switch/fheroes2/fheroes2.nro","crc":1}]})");
    ports::recover(card.path());
    CHECK(card.read(kNro) == "whole");
    CHECK(ports::installed("fheroes2", card.path())->version == "3");
}

TEST_CASE("an update cut short while its record is replaced still removes the old files") {
    Card card;
    REQUIRE(ports::place(card.fheroes2("1", "one"), kGoOn, card.path()) == Error::None);
    fs::rename(card.root / "equinox/ports/fheroes2.json", card.root / "equinox/ports/fheroes2.json.old");
    card.write("equinox/ports/fheroes2.new.json",
               R"({"version":"2","program":"switch/fheroes2/fheroes2.nro","files":[{"mode":"U","path":"switch/fheroes2/fheroes2.nro","crc":1}]})");

    SUBCASE("when the app starts") { ports::recover(card.path()); }
    SUBCASE("when it installs again") {
        ports::Package package = card.fheroes2("3", "three");
        package.md5 = std::string(32, '0');
        CHECK(ports::place(package, kGoOn, card.path()) == Error::Damaged);
    }
    CHECK(ports::installed("fheroes2", card.path())->version == "2");
    CHECK(card.has(kNro));
    CHECK_FALSE(card.has("switch/fheroes2/data.txt"));
}
