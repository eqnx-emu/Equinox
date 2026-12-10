// "My library": the catalog parser, where the catalog comes from, and what an
// entry says about itself. Every catalog here is made up for the test.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "torrent_fixtures.hpp"

#include "LibraryBadge.hpp"
#include "LibraryCatalog.hpp"
#include "LibraryImages.hpp"
#include "LibrarySources.hpp"
#include "LibraryFetch.hpp"
#include "LibraryStats.hpp"
#include "torrent/core/tracker.h"

#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <atomic>
#include <stdexcept>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace fs = std::filesystem;
namespace fx = torrent_fixtures;

namespace {

const std::string kHashA = "0123456789abcdef0123456789abcdef01234567";
const std::string kHashB = "89abcdef0123456789abcdef0123456789abcdef";

std::string magnet(const std::string& hash) {
    return "magnet:?xt=urn:btih:" + hash + "&tr=http://192.168.1.10:6969/announce";
}

std::string entry(const std::string& title, const std::string& hash, const std::string& more = "") {
    return "{\"title\": \"" + title + "\", \"magnet\": \"" + magnet(hash) + "\"" + more + "}";
}

std::string hashOf(int n) {
    char hex[41];
    snprintf(hex, sizeof(hex), "%040x", n);
    return hex;
}

void write(const fs::path& path, const std::string& text) { fx::writeFile(path, text.data(), text.size()); }

std::string read(const fs::path& path) {
    const std::vector<uint8_t> data = fx::readFile(path);
    return std::string(data.begin(), data.end());
}

// The rest of an entry, from the text its catalog was read from.
library::Details more(const std::string& text, const library::Entry& entry) {
    library::Details details;
    REQUIRE(library::detailsIn(text, entry, details));
    return details;
}

// A made-up game with every field, about `weight` bytes of JSON.
std::string fullEntry(int n, size_t weight) {
    const std::string name = "Jogo " + std::to_string(n);
    std::string description = "Texto inventado de " + name + ". ";
    while (description.size() + 600 < weight) description += "Mais uma frase sem sentido, com \\\"aspas\\\", [colchetes] e {chaves}. ";
    return "{\"title\": \"" + name + "\", \"size\": \"" + std::to_string(1 + n % 40) + "." + std::to_string(n % 10) +
           " GB\", \"year\": " + std::to_string(2000 + n % 27) +
           ", \"genre\": [\"Aventura\", \"Quebra-cabeça\"], \"developer\": \"Estúdio " + std::to_string(n % 97) +
           "\", \"publisher\": \"Editora " + std::to_string(n % 31) +
           "\", \"interface_lang\": [\"Português\", \"English\"], \"voice_lang\": [\"English\"], "
           "\"performance\": \"30 fps\", \"cover\": \"http://192.168.1.10/c/" + std::to_string(n) +
           ".jpg\", \"screenshots\": [\"http://192.168.1.10/s/" + std::to_string(n) + "-1.jpg\", \"http://192.168.1.10/s/" +
           std::to_string(n) + "-2.jpg\"], \"description\": \"" + description +
           "\", \"title_id\": \"0100" + hashOf(n).substr(28) + "\", \"magnet\": \"" + magnet(hashOf(n + 1)) + "\"}";
}

}  // namespace

TEST_CASE("catalog: a whole entry is read as it was written") {
    library::Catalog catalog;
    const std::string text = R"([{
        "title": "Jogo Fictício",
        "size": "14.4 GB",
        "year": 2017,
        "genre": ["Adventure", "Action"],
        "developer": "Estúdio Exemplo",
        "publisher": "Editora Exemplo",
        "interface_lang": ["Português"],
        "voice_lang": ["Inglês", "Japonês"],
        "performance": "30 fps",
        "cover": "https://pc.example/cover.jpg",
        "screenshots": ["http://192.168.1.10/s1.jpg", "https://pc.example/s2.jpg"],
        "description": "Linha um.\nLinha dois.",
        "title_id": "0100AAAAAAAAA000",
        "magnet": "magnet:?xt=urn:btih:0123456789ABCDEF0123456789abcdef01234567&dn=x&tr=http://192.168.1.10:6969/announce",
        "something_new": {"ignored": true}
    }])";
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    CHECK(catalog.ignored == 0);
    REQUIRE(catalog.entries.size() == 1);
    const library::Entry& e = catalog.entries[0];
    CHECK(e.title == "Jogo Fictício");
    CHECK(e.id == kHashA);
    CHECK(e.size == "14.4 GB");
    CHECK(e.year == 2017);
    CHECK(e.cover == "https://pc.example/cover.jpg");
    CHECK(e.titleId == 0x0100AAAAAAAAA000ull);
    CHECK(e.key == "jogo ficticio\nestudio exemplo\neditora exemplo\nadventure\naction");
    // The rest stays in the text, and is read from it when asked.
    const library::Details d = more(text, e);
    CHECK(d.magnet.rfind("magnet:?xt=urn:btih:0123456789ABCDEF", 0) == 0);
    CHECK(d.genre == std::vector<std::string>{"Adventure", "Action"});
    CHECK(d.developer == "Estúdio Exemplo");
    CHECK(d.publisher == "Editora Exemplo");
    CHECK(d.interfaceLang == std::vector<std::string>{"Português"});
    CHECK(d.voiceLang == std::vector<std::string>{"Inglês", "Japonês"});
    CHECK(d.performance == "30 fps");
    CHECK(d.screenshots.size() == 2);
    CHECK(d.description == "Linha um.\nLinha dois.");
}

TEST_CASE("catalog: the example of docs/ is read whole") {
    const fs::path file = fs::path(MOONLIGHT_ROOT) / "docs" / "library-catalog.example.json";
    library::Catalog catalog, fromText;
    REQUIRE(library::parseFile(file.generic_string(), catalog) == library::Problem::None);
    CHECK(catalog.ignored == 0);
    REQUIRE(catalog.entries.size() == 3);
    const library::Entry& e = catalog.entries[0];
    CHECK(e.title == "Example Game One");
    CHECK(e.id == kHashA);
    CHECK(e.bytes == 4200000000ull);
    CHECK(e.year == 2026);
    CHECK(e.cover == "https://example.invalid/covers/one.jpg");
    CHECK(e.titleId == 0x0100AAAAAAAAA000ull);
    CHECK(catalog.entries[1].id == kHashB);
    // The one with no magnet is kept, with no id.
    CHECK(catalog.entries[2].title == "Example Game Without a Magnet");
    CHECK(catalog.entries[2].id.empty());
    library::Details d;
    REQUIRE(library::readDetails(file.generic_string(), e, d));
    CHECK(d.genre == std::vector<std::string>{"Adventure", "Puzzle"});
    CHECK(d.developer == "Example Studio");
    CHECK(d.publisher == "Example Publisher");
    CHECK(d.interfaceLang.size() == 2);
    CHECK(d.voiceLang.size() == 1);
    CHECK(d.performance == "30 FPS");
    CHECK(d.screenshots.size() == 2);
    CHECK(d.description == "A made-up entry: every field the library reads.");
    CHECK(d.magnet.find("Example+Game+One") != std::string::npos);
    // Read whole from memory, it says the same.
    const std::string text = read(file);
    REQUIRE(library::parse(text, fromText) == library::Problem::None);
    REQUIRE(fromText.entries.size() == 3);
    for (size_t i = 0; i < 3; i++) {
        CHECK(fromText.entries[i].title == catalog.entries[i].title);
        CHECK(fromText.entries[i].id == catalog.entries[i].id);
        CHECK(fromText.entries[i].key == catalog.entries[i].key);
        CHECK(fromText.entries[i].offset == catalog.entries[i].offset);
        CHECK(fromText.entries[i].length == catalog.entries[i].length);
        CHECK(more(text, fromText.entries[i]).magnet == [&] {
            library::Details other;
            library::readDetails(file.generic_string(), catalog.entries[i], other);
            return other.magnet;
        }());
    }
}

TEST_CASE("catalog: a field that is missing, null or of the wrong type is empty; the entry stays") {
    library::Catalog catalog;
    const std::string text = "[" + entry("Only the two", kHashA) + "," +
                             entry("Wrong types", kHashB,
                                   R"(, "size": 14, "year": "2017", "genre": "Action", "developer": null,
                                      "publisher": ["x"], "interface_lang": [1, null, "Português", ""],
                                      "voice_lang": {}, "performance": true, "cover": 5,
                                      "screenshots": "http://x/y.jpg", "description": 7, "title_id": 1)") +
                             "]";
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 2);
    CHECK(catalog.ignored == 0);
    for (const library::Entry& e : catalog.entries) {
        CHECK(e.size.empty());
        CHECK(e.year == 0);
        CHECK(e.cover.empty());
        CHECK(e.titleId == 0);
        const library::Details d = more(text, e);
        CHECK(!d.magnet.empty());
        CHECK(d.genre.empty());
        CHECK(d.developer.empty());
        CHECK(d.publisher.empty());
        CHECK(d.voiceLang.empty());
        CHECK(d.performance.empty());
        CHECK(d.screenshots.empty());
        CHECK(d.description.empty());
    }
    CHECK(more(text, catalog.entries[1]).interfaceLang == std::vector<std::string>{"Português"});
}

TEST_CASE("catalog: entries without a title or with an unusable magnet are left out and counted") {
    library::Catalog catalog;
    const std::string text = "[" + entry("Zeta", kHashA) + R"(,
        {"title": "No magnet"},
        {"title": "No magnet either", "magnet": null, "size": "1 GB"},
        {"magnet": ")" + magnet(kHashB) + R"("},
        {"title": "   ", "magnet": ")" + magnet(kHashB) + R"("},
        {"title": "Empty magnet", "magnet": ""},
        {"title": "Short hash", "magnet": "magnet:?xt=urn:btih:1234"},
        {"title": "A torrent address", "magnet": "http://pc.example/a.torrent"},
        {"title": "A number", "magnet": 12},
        "a string", 7, null, [],
        )" + entry("Zeta again", kHashA) + "," + entry("alfa", kHashB) + "]";
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    CHECK(catalog.ignored == 11);  // the repeat of a hash too
    REQUIRE(catalog.entries.size() == 4);
    // By title, whatever the case.
    CHECK(catalog.entries[0].title == "alfa");
    CHECK(catalog.entries[1].title == "No magnet");
    CHECK(catalog.entries[2].title == "No magnet either");
    CHECK(catalog.entries[3].title == "Zeta");
    // No magnet (absent or null): kept, with no id, and each on its own.
    CHECK(catalog.entries[1].id.empty());
    CHECK(catalog.entries[2].id.empty());
    CHECK(catalog.entries[2].size == "1 GB");
    CHECK(library::entryKey(catalog.entries[1]) != library::entryKey(catalog.entries[2]));
    // Base32 is a magnet too; a link that names nobody to ask is still listed.
    REQUIRE(library::parse(R"([{"title": "B32", "magnet": "magnet:?xt=urn:btih:IFBEGRCFIZDUQSKKJNGE2TSPKBIVEU2U"}])",
                           catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 1);
    CHECK(catalog.entries[0].id == "4142434445464748494a4b4c4d4e4f5051525354");
}

TEST_CASE("catalog: what is not a list of entries is said so") {
    library::Catalog catalog;
    CHECK(library::parse("", catalog) == library::Problem::NotJson);
    CHECK(library::parse("[{\"title\": ", catalog) == library::Problem::NotJson);
    CHECK(library::parse("<html>404</html>", catalog) == library::Problem::NotJson);
    CHECK(library::parse("{\"games\": []}", catalog) == library::Problem::NotList);
    CHECK(library::parse("[]", catalog) == library::Problem::None);
    CHECK(catalog.entries.empty());
    CHECK(library::parse(" \n[ \t]\r\n", catalog) == library::Problem::None);
    // A byte order mark before the list is not part of it.
    CHECK(library::parse("\xEF\xBB\xBF[" + entry("With a mark", kHashA) + "]", catalog) == library::Problem::None);
    CHECK(catalog.entries.size() == 1);
    // Cut, a comma too many, or something after the list: not a catalog, and nothing of it is kept.
    const std::string one = entry("One", kHashA);
    for (const std::string& bad : std::vector<std::string>{"[" + one, "[" + one + ",", "[" + one + ",]", "[," + one + "]", "[" + one + "]x",
                                   "[" + one + "][]", "[" + one + " " + one + "]", "[" + one + "}", "[{]",
                                   "[" + one + ", {\"title\": \"cut in the mid", "[\"never closed]"}) {
        CAPTURE(bad);
        CHECK(library::parse(bad, catalog) == library::Problem::NotJson);
        CHECK(catalog.entries.empty());
        CHECK(catalog.ignored == 0);
    }
    for (const char* other : {"7", "\"text\"", "null", "true", "-1"})
        CHECK(library::parse(other, catalog) == library::Problem::NotList);
    CHECK(library::parse(std::string(library::kMaxBytes + 1, ' '), catalog) == library::Problem::TooLarge);
}

TEST_CASE("catalog: every text and list has a ceiling") {
    library::Catalog catalog;
    // Two bytes a character: the cut falls between characters.
    std::string longTitle, longText;
    for (int i = 0; i < 300; i++) longTitle += "é";
    for (int i = 0; i < 5000; i++) longText += "ã";
    std::string many = "[";
    for (int i = 0; i < 40; i++) many += std::string(i ? "," : "") + "\"g" + std::to_string(i) + "\"";
    many += "]";
    std::string shots = "[";
    for (int i = 0; i < 20; i++)
        shots += std::string(i ? "," : "") + "\"http://pc.example/" + std::to_string(i) + ".jpg\"";
    shots += "]";
    const std::string text =
        "[" + entry(longTitle, kHashA,
                    ", \"description\": \"" + longText + "\", \"genre\": " + many + ", \"screenshots\": " +
                        shots + ", \"developer\": \"" + std::string(900, 'd') + "\", \"size\": \"" +
                        std::string(100, '9') + "\", \"year\": 99999, \"cover\": \"https://pc.example/" +
                        std::string(2000, 'c') + "\", \"performance\": \"a\\u0001b\\tc\"") +
        "]";
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 1);
    const library::Entry& e = catalog.entries[0];
    const library::Details d = more(text, e);
    CHECK(e.title.size() == library::kMaxTitle);
    CHECK(e.title.size() % 2 == 0);
    CHECK(d.description.size() == library::kMaxDescription);
    CHECK(d.genre.size() == library::kMaxListItems);
    CHECK(d.screenshots.size() == library::kMaxScreenshots);
    CHECK(d.developer.size() == library::kMaxField);
    CHECK(e.size.size() == 32);
    CHECK(e.year == 0);
    CHECK(e.cover.empty());  // over the ceiling: not cut into another address
    CHECK(d.performance == "a b c");

    // Past kMaxEntries the rest is counted, not kept.
    std::string big = "[";
    for (size_t i = 0; i < library::kMaxEntries + 7; i++)
        big += std::string(i ? "," : "") + entry("T" + std::to_string(i), hashOf(static_cast<int>(i) + 1));
    big += "]";
    REQUIRE(big.size() < library::kMaxBytes);
    REQUIRE(library::parse(big, catalog) == library::Problem::None);
    CHECK(catalog.entries.size() == library::kMaxEntries);
    CHECK(catalog.ignored == 7);

    // An entry of more than kMaxEntryBytes is not one: counted, and the ones around it stay.
    const std::string fat = "[" + entry("Before", kHashA) + "," +
                            entry("Fat", hashOf(5), ", \"description\": \"" + std::string(library::kMaxEntryBytes, 'x') + "\"") +
                            "," + entry("After", kHashB) + "]";
    REQUIRE(library::parse(fat, catalog) == library::Problem::None);
    CHECK(catalog.ignored == 1);
    REQUIRE(catalog.entries.size() == 2);
    CHECK(catalog.entries[0].title == "After");
    CHECK(more(fat, catalog.entries[0]).magnet == magnet(kHashB));
    CHECK(more(fat, catalog.entries[1]).magnet == magnet(kHashA));

    // Lists inside lists past kMaxDepth are no entry either, and a file of things
    // that are not entries is counted without end, not interpreted without end.
    const std::string deep = "[" + entry("Before", kHashA) + "," + std::string(5000, '[') + std::string(5000, ']') +
                             "," + entry("After", kHashB, ", \"genre\": [\"Puzzle\"]") + "]";
    REQUIRE(library::parse(deep, catalog) == library::Problem::None);
    CHECK(catalog.ignored == 1);
    CHECK(catalog.entries.size() == 2);
    std::string zeros = "[";
    for (size_t i = 0; i < 4 * library::kMaxEntries + 10; i++) zeros += "0,";
    // Past the ceiling of things looked at, not even an entry is read.
    zeros += entry("Last", kHashA) + "]";
    REQUIRE(library::parse(zeros, catalog) == library::Problem::None);
    CHECK(catalog.entries.empty());
    CHECK(catalog.ignored == 4 * library::kMaxEntries + 11);
}

TEST_CASE("catalog: pictures only from http and https, never a path of the card") {
    library::Catalog catalog;
    const std::string text =
        "[" + entry("Local", kHashA,
                    R"x(, "cover": "sdmc:/switch/x.jpg",
                       "screenshots": ["file:///etc/passwd", "/switch/a.jpg", "C:\\a.jpg", "ftp://x/a.jpg",
                                       "javascript:alert(1)", "http://ok.example/a.jpg", "HTTPS://OK.example/b.jpg",
                                       "http://", "http://has space/a.jpg", "romfs:/img/a.png"])x") +
        "]";
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 1);
    CHECK(catalog.entries[0].cover.empty());
    CHECK(more(text, catalog.entries[0]).screenshots ==
          std::vector<std::string>{"http://ok.example/a.jpg", "HTTPS://OK.example/b.jpg"});
    CHECK(library::validUrl("http://192.168.1.10:8000/library.json"));
    CHECK(!library::validUrl("192.168.1.10/library.json"));
    CHECK(!library::validUrl("sdmc:/equinox/library/library.json"));
    CHECK(!library::validUrl(""));
}

TEST_CASE("typed address: trimmed, empty forgets it, anything else must be a URL") {
    std::string url = "kept";
    CHECK(library::typedUrl("  http://192.168.1.10:8000/library.json \r\n", url));
    CHECK(url == "http://192.168.1.10:8000/library.json");
    CHECK(library::typedUrl(" \t ", url));
    CHECK(url.empty());
    url = "kept";
    CHECK(!library::typedUrl("library.json", url));
    CHECK(!library::typedUrl("https://a.example/x y.json", url));
    CHECK(!library::typedUrl("https://" + std::string(library::kMaxUrl, 'a'), url));
    CHECK(url == "kept");
}

TEST_CASE("source: the URL when there is one, else the file on the card; never both") {
    const fs::path dir = fx::freshDir("equinox-library-source");
    library::Store store(dir.generic_string());
    const std::string fromUrl = "[" + entry("From the URL", kHashA) + "]";
    const std::string fromCard = "[" + entry("From the card", kHashB) + "]";
    int asked = 0;
    bool online = true;
    std::string served = fromUrl;
    const library::Fetch fetch = [&](const std::string& url, const std::string& path) {
        asked++;
        CHECK(url == "http://192.168.1.10:8000/library.json");
        if (!online) return library::Problem::Network;
        // As the download does: what came is on the card when it stops for being too much.
        write(path, served.substr(0, library::kMaxBytes + 1));
        return served.size() > library::kMaxBytes ? library::Problem::TooLarge : library::Problem::None;
    };

    SUBCASE("neither") {
        const library::Loaded loaded = store.load(true, fetch);
        CHECK(loaded.source == library::Source::None);
        CHECK(loaded.catalog.entries.empty());
        CHECK(loaded.problem == library::Problem::None);
        CHECK(asked == 0);
        CHECK(store.url().empty());
    }
    SUBCASE("only the file on the card: read each time, never written") {
        write(dir / "library.json", fromCard);
        const auto before = fs::last_write_time(dir / "library.json");
        library::Loaded loaded = store.load(true, fetch);
        CHECK(loaded.source == library::Source::Card);
        REQUIRE(loaded.catalog.entries.size() == 1);
        CHECK(loaded.catalog.entries[0].title == "From the card");
        CHECK(loaded.readAt > 0);
        CHECK(asked == 0);
        store.load(false, fetch);
        CHECK(loaded.file == store.userFile());
        library::Details details;
        CHECK(library::readDetails(loaded.file, loaded.catalog.entries[0], details));
        CHECK(details.magnet == magnet(kHashB));
        CHECK(read(dir / "library.json") == fromCard);
        CHECK(fs::last_write_time(dir / "library.json") == before);
        CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json"));

        SUBCASE("not a catalog") {
            write(dir / "library.json", "{\"oops\": 1}");
            loaded = store.load(true, fetch);
            CHECK(loaded.source == library::Source::Card);
            CHECK(loaded.problem == library::Problem::NotList);
            CHECK(loaded.catalog.entries.empty());
            CHECK(read(dir / "library.json") == "{\"oops\": 1}");
        }
        SUBCASE("too large") {
            const std::string huge = "[" + std::string(library::kMaxBytes, ' ') + "]";
            write(dir / "library.json", huge);
            loaded = store.load(true, fetch);
            CHECK(loaded.problem == library::Problem::TooLarge);
            CHECK(loaded.catalog.entries.empty());
            CHECK(fs::file_size(dir / "library.json") == huge.size());
        }
    }
    SUBCASE("only the URL: downloaded, kept, and shown without the network after") {
        CHECK(!store.setUrl("ftp://192.168.1.10/library.json"));
        CHECK(!store.setUrl("sdmc:/x.json"));
        REQUIRE(store.setUrl("http://192.168.1.10:8000/library.json"));
        CHECK(store.url() == "http://192.168.1.10:8000/library.json");
        library::Loaded loaded = store.load(true, fetch);
        CHECK(loaded.source == library::Source::Url);
        CHECK(loaded.problem == library::Problem::None);
        REQUIRE(loaded.catalog.entries.size() == 1);
        CHECK(asked == 1);
        // Opened again without refresh: the copy, no request.
        loaded = store.load(false, fetch);
        CHECK(asked == 1);
        REQUIRE(loaded.catalog.entries.size() == 1);
        CHECK(loaded.catalog.entries[0].title == "From the URL");
        CHECK(loaded.readAt > 0);
        CHECK(!loaded.stale);

        SUBCASE("the network is gone: the reason, and the copy from before") {
            online = false;
            loaded = store.load(true, fetch);
            CHECK(loaded.problem == library::Problem::Network);
            CHECK(loaded.stale);
            REQUIRE(loaded.catalog.entries.size() == 1);
            CHECK(loaded.catalog.entries[0].title == "From the URL");
        }
        SUBCASE("the address answers with something else: the copy stays") {
            served = "<html>router login</html>";
            loaded = store.load(true, fetch);
            CHECK(loaded.problem == library::Problem::NotJson);
            REQUIRE(loaded.catalog.entries.size() == 1);
            served = std::string(library::kMaxBytes + 10, 'x');
            loaded = store.load(true, fetch);
            CHECK(loaded.problem == library::Problem::TooLarge);
            REQUIRE(loaded.catalog.entries.size() == 1);
            // Cut in the middle of an entry: the copy from before, whole.
            served = "[" + entry("New one", kHashB) + ", {\"title\": \"Cut he";
            loaded = store.load(true, fetch);
            CHECK(loaded.problem == library::Problem::NotJson);
            CHECK(loaded.stale);
            REQUIRE(loaded.catalog.entries.size() == 1);
            CHECK(loaded.catalog.entries[0].title == "From the URL");
            CHECK(read(dir / "cache" / "catalog.json") == fromUrl);
            // Nothing of a download that was refused stays on the card.
            for (const auto& file : fs::directory_iterator(dir / "cache"))
                CHECK(file.path().extension() != ".part");
            library::Details details;
            CHECK(library::readDetails(loaded.file, loaded.catalog.entries[0], details));
            CHECK(details.magnet == magnet(kHashA));
        }
        SUBCASE("a download that was cut left its file: it goes at the next one") {
            write(dir / "cache" / "catalog.json.7.part", "[{\"title\": \"Half");
            write(dir / "cache" / "catalog.json.part", "[");
            loaded = store.load(true, fetch);
            CHECK(loaded.problem == library::Problem::None);
            CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json.7.part"));
            CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json.part"));
            CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json.old"));
            CHECK(read(dir / "cache" / "catalog.json") == fromUrl);
            // And when the address is taken away.
            write(dir / "cache" / "catalog.json.8.part", "[");
            REQUIRE(store.setUrl(""));
            CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json.8.part"));
        }
        SUBCASE("the swap of the copy was cut between its renames: the copy is found again") {
            fs::rename(dir / "cache" / "catalog.json", dir / "cache" / "catalog.json.old");
            online = false;
            loaded = store.load(false, fetch);
            CHECK(loaded.problem == library::Problem::None);
            REQUIRE(loaded.catalog.entries.size() == 1);
            CHECK(loaded.catalog.entries[0].title == "From the URL");
            CHECK(read(dir / "cache" / "catalog.json") == fromUrl);
            CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json.old"));
        }
        SUBCASE("the address changes while its catalog comes: what came is not kept") {
            const library::Fetch late = [&](const std::string&, const std::string& path) {
                write(path, "[" + entry("Late", kHashB) + "]");
                store.setUrl("http://192.168.1.10:8000/library.json?v=3");
                return library::Problem::None;
            };
            loaded = store.load(true, late);
            CHECK(loaded.problem != library::Problem::None);
            CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json"));
            for (const auto& file : fs::directory_iterator(dir / "cache"))
                CHECK(file.path().extension() != ".part");
        }
        SUBCASE("another address: the copy of the old one is not its catalog") {
            online = false;
            REQUIRE(store.setUrl("http://192.168.1.10:8000/library.json?v=2"));
            const library::Fetch other = [](const std::string&, const std::string&) {
                return library::Problem::Network;
            };
            loaded = store.load(true, other);
            CHECK(loaded.source == library::Source::Url);
            CHECK(loaded.problem == library::Problem::Network);
            CHECK(loaded.catalog.entries.empty());
        }
        SUBCASE("the address forgotten: nothing, the copy is not shown") {
            REQUIRE(store.setUrl(""));
            loaded = store.load(false, fetch);
            CHECK(loaded.source == library::Source::None);
            CHECK(loaded.catalog.entries.empty());
        }
    }
    SUBCASE("both: the URL, and the file on the card is left alone") {
        write(dir / "library.json", fromCard);
        const auto before = fs::last_write_time(dir / "library.json");
        REQUIRE(store.setUrl("http://192.168.1.10:8000/library.json"));
        library::Loaded loaded = store.load(true, fetch);
        CHECK(loaded.source == library::Source::Url);
        REQUIRE(loaded.catalog.entries.size() == 1);
        CHECK(loaded.catalog.entries[0].title == "From the URL");
        // Even when the URL fails and has no copy, the card's list is not mixed in.
        online = false;
        fs::remove_all(dir / "cache");
        loaded = store.load(true, fetch);
        CHECK(loaded.source == library::Source::Url);
        CHECK(loaded.catalog.entries.empty());
        CHECK(loaded.problem == library::Problem::Network);
        CHECK(read(dir / "library.json") == fromCard);
        CHECK(fs::last_write_time(dir / "library.json") == before);
        // Without the URL the card's file is the library again.
        REQUIRE(store.setUrl(""));
        loaded = store.load(true, fetch);
        CHECK(loaded.source == library::Source::Card);
        CHECK(loaded.catalog.entries[0].title == "From the card");
    }
}

TEST_CASE("pictures: one file per address") {
    const fs::path dir = fx::freshDir("equinox-library-images");
    library::Store store(dir.generic_string());
    const std::string cover = store.imagePath("http://pc.example/a.jpg");
    const std::string shot = store.imagePath("http://pc.example/a1.jpg");
    CHECK(cover != shot);
    CHECK(cover == store.imagePath("http://pc.example/a.jpg"));
    // Inside the library's own folder, whatever the address says.
    const std::string odd = store.imagePath("http://pc.example/../../../switch/x.nro");
    CHECK(fs::path(odd).parent_path() == fs::path(cover).parent_path());
}

TEST_CASE("large: 30 MB are read a piece at a time, and the long fields stay in the file") {
    const fs::path dir = fx::freshDir("equinox-library-large");
    const fs::path file = dir / "library.json";
    // Made here, not kept in the repository: 12,000 made-up games of about 2.7 KB.
    const int games = 12000;
    std::string text = "[\n";
    for (int i = 0; i < games; i++) text += std::string(i ? ",\n  " : "  ") + fullEntry(i, 2700);
    text += "\n]\n";
    REQUIRE(text.size() > 29 * 1024 * 1024);
    REQUIRE(text.size() < library::kMaxBytes);
    write(file, text);

    library::Catalog catalog;
    REQUIRE(library::parseFile(file.generic_string(), catalog) == library::Problem::None);
    CHECK(catalog.ignored == 0);
    REQUIRE(catalog.entries.size() == static_cast<size_t>(games));
    // What stays in memory of each game is small, whatever its text weighs.
    size_t kept = 0;
    for (const library::Entry& e : catalog.entries)
        kept += sizeof(e) + e.title.size() + e.id.size() + e.size.size() + e.cover.size() + e.key.size();
    CHECK(kept / games < 400);
    // In title order, and each one's details are where it says, across the pieces the file was read in.
    for (size_t i = 1; i < catalog.entries.size(); i++)
        CHECK(library::fold(catalog.entries[i - 1].title) <= library::fold(catalog.entries[i].title));
    for (size_t i = 0; i < catalog.entries.size(); i += 97) {
        const library::Entry& e = catalog.entries[i];
        library::Details d;
        REQUIRE(library::readDetails(file.generic_string(), e, d));
        const int n = std::stoi(e.title.substr(5));
        CHECK(d.magnet == magnet(hashOf(n + 1)));
        CHECK(d.developer == "Estúdio " + std::to_string(n % 97));
        CHECK(d.screenshots.size() == 2);
        CHECK(d.description.size() > 1500);
        CHECK(e.cover == "http://192.168.1.10/c/" + std::to_string(n) + ".jpg");
        CHECK(e.year == 2000 + n % 27);
    }
    // The same as read whole from memory.
    library::Catalog whole;
    REQUIRE(library::parse(text, whole) == library::Problem::None);
    REQUIRE(whole.entries.size() == catalog.entries.size());
    bool same = true;
    for (size_t i = 0; same && i < whole.entries.size(); i++) {
        const library::Entry &a = whole.entries[i], &b = catalog.entries[i];
        same = a.title == b.title && a.id == b.id && a.size == b.size && a.bytes == b.bytes && a.year == b.year &&
               a.cover == b.cover && a.titleId == b.titleId && a.key == b.key && a.rank == b.rank &&
               a.offset == b.offset && a.length == b.length;
    }
    CHECK(same);

    // Cut in the middle of an entry: an error, and nothing kept.
    write(file, text.substr(0, text.size() / 2));
    CHECK(library::parseFile(file.generic_string(), catalog) == library::Problem::NotJson);
    CHECK(catalog.entries.empty());
    // The file is another one: the details of an entry of the old one are not there.
    library::Details d;
    write(file, "[" + entry("Other", kHashA) + "]");
    CHECK_FALSE(library::readDetails(file.generic_string(), whole.entries[games / 2], d));
    CHECK_FALSE(library::readDetails(file.generic_string(), whole.entries[0], d));
    CHECK_FALSE(library::readDetails((dir / "none.json").generic_string(), whole.entries[0], d));
    CHECK(library::parseFile((dir / "none.json").generic_string(), catalog) == library::Problem::Unreadable);

    // Over the ceiling of bytes: said so before anything is interpreted.
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << "[";
        const std::string filler(1024 * 1024, ' ');
        for (size_t written = 0; written <= library::kMaxBytes; written += filler.size()) out << filler;
        out << "]";
    }
    CHECK(library::parseFile(file.generic_string(), catalog) == library::Problem::TooLarge);
    CHECK(catalog.entries.empty());
    fs::remove_all(dir);
}

TEST_CASE("badge: installed by the title ID, or where the torrent is in the queue") {
    library::Catalog catalog;
    REQUIRE(library::parse("[" + entry("With id", kHashA, R"(, "title_id": "0100AAAAAAAAA000")") + "," +
                               entry("Without id", kHashB) + "]",
                           catalog) == library::Problem::None);
    const library::Entry& with = catalog.entries[0];
    const library::Entry& without = catalog.entries[1];
    const std::set<uint64_t> console = {0x0100AAAAAAAAA000ull, 0x0100BBBBBBBBB000ull};
    using library::Badge;

    CHECK(library::badgeOf(with, {}, {}, {}) == Badge::None);
    CHECK(library::badgeOf(with, console, {}, {}) == Badge::Installed);
    // No title ID: never Installed by the console's list.
    CHECK(library::badgeOf(without, console, {}, {}) == Badge::None);

    const auto torrent = [](const std::string& id, TorrentState state) {
        TorrentStatus status;
        status.id = id;
        status.state = state;
        return std::vector<TorrentStatus>{status};
    };
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::FetchingInfo), {}) == Badge::Fetching);
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::Choosing), {}) == Badge::Choosing);
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::Queued), {}) == Badge::Queued);
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::Verifying), {}) == Badge::Downloading);
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::Running), {}) == Badge::Downloading);
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::Paused), {}) == Badge::Paused);
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::Failed), {}) == Badge::Failed);
    CHECK(library::badgeOf(with, {}, torrent(kHashA, TorrentState::Done), {}) == Badge::Finished);
    CHECK(library::badgeOf(with, console, torrent(kHashA, TorrentState::Done), {}) == Badge::Installed);
    // Downloading again what is installed: the queue is what is going on.
    CHECK(library::badgeOf(with, console, torrent(kHashA, TorrentState::Running), {}) == Badge::Downloading);
    // Another torrent's state is not this entry's.
    CHECK(library::badgeOf(without, {}, torrent(kHashA, TorrentState::Running), {}) == Badge::None);

    const auto install = [](const std::string& id, InstallState state) {
        InstallStatus status;
        status.id = id;
        status.state = state;
        return std::vector<InstallStatus>{status};
    };
    const std::vector<TorrentStatus> done = torrent(kHashB, TorrentState::Done);
    CHECK(library::badgeOf(without, {}, done, install(kHashB, InstallState::Running)) == Badge::Installing);
    CHECK(library::badgeOf(without, {}, done, install(kHashB, InstallState::Queued)) == Badge::Installing);
    // Installed from here: known without a title ID.
    CHECK(library::badgeOf(without, {}, done, install(kHashB, InstallState::Done)) == Badge::Installed);
    CHECK(library::badgeOf(without, {}, done, install(kHashB, InstallState::Failed)) == Badge::Finished);

    // Installed as it downloads: what the download does, until it is over.
    std::vector<TorrentStatus> streaming = torrent(kHashB, TorrentState::Running);
    streaming[0].stream = true;
    std::vector<InstallStatus> streamed = install(kHashB, InstallState::Running);
    streamed[0].streamed = true;
    CHECK(library::badgeOf(without, {}, streaming, streamed) == Badge::Downloading);
    streaming[0].state = TorrentState::Paused;
    CHECK(library::badgeOf(without, {}, streaming, streamed) == Badge::Paused);
    streaming[0].state = TorrentState::Done;
    streamed[0].state = InstallState::Done;
    CHECK(library::badgeOf(without, {}, streaming, streamed) == Badge::Installed);
}

TEST_CASE("action: an installed game is played; the queue comes first, and without a title ID there is nothing to open") {
    library::Catalog catalog;
    REQUIRE(library::parse("[" + entry("With id", kHashA, R"(, "title_id": "0100AAAAAAAAA000")") + "," +
                               entry("Without id", kHashB) + "]",
                           catalog) == library::Problem::None);
    const library::Entry& with = catalog.entries[0];
    const library::Entry& without = catalog.entries[1];
    const std::set<uint64_t> console = {0x0100AAAAAAAAA000ull};
    using library::Act;
    const auto act = [](const library::Entry& entry, const std::set<uint64_t>& installed,
                        const std::vector<TorrentStatus>& torrents, const std::vector<InstallStatus>& installs = {}) {
        const TorrentStatus* own = nullptr;
        for (const TorrentStatus& torrent : torrents)
            if (torrent.id == entry.id) own = &torrent;
        return library::actOf(entry, library::badgeOf(entry, installed, torrents, installs), installed, own);
    };
    const auto torrent = [](const std::string& id, TorrentState state) {
        TorrentStatus status;
        status.id = id;
        status.state = state;
        return std::vector<TorrentStatus>{status};
    };

    // Not installed: the download sheet.
    CHECK(act(with, {}, {}) == Act::Download);
    // Installed: played.
    CHECK(act(with, console, {}) == Act::Play);
    // Installed and in the queue: followed there while it is going on, whatever it is doing.
    for (TorrentState state : {TorrentState::FetchingInfo, TorrentState::Queued, TorrentState::Verifying,
                               TorrentState::Running, TorrentState::Paused, TorrentState::Failed})
        CHECK(act(with, console, torrent(kHashA, state)) == Act::Follow);
    CHECK(act(with, console, torrent(kHashA, TorrentState::Choosing)) == Act::Choose);
    // Downloaded and installed: played again.
    CHECK(act(with, console, torrent(kHashA, TorrentState::Done)) == Act::Play);
    // Being installed over the one of the console: followed.
    InstallStatus running;
    running.id = kHashA;
    running.state = InstallState::Running;
    CHECK(act(with, console, torrent(kHashA, TorrentState::Done), {running}) == Act::Follow);
    // Downloaded, not on the console: followed in the downloads room, where it installs.
    CHECK(act(with, {}, torrent(kHashA, TorrentState::Done)) == Act::Follow);

    // No title ID in the catalog: installed from here or not, nothing to open.
    CHECK(act(without, console, {}) == Act::Download);
    InstallStatus installed;
    installed.id = kHashB;
    installed.state = InstallState::Done;
    CHECK(act(without, console, torrent(kHashB, TorrentState::Done), {installed}) == Act::Follow);
    // A title ID that is not the entry's is not it.
    CHECK(act(with, {0x0100BBBBBBBBB000ull}, {}) == Act::Download);

    // Only details, no magnet: nothing to download; installed, it is played.
    library::Catalog plain;
    REQUIRE(library::parse(R"([{"title": "Only details", "title_id": "0100AAAAAAAAA000"}])", plain) ==
            library::Problem::None);
    REQUIRE(plain.entries.size() == 1);
    const library::Entry& noMagnet = plain.entries[0];
    CHECK(act(noMagnet, {}, {}) == Act::None);
    CHECK(act(noMagnet, console, {}) == Act::Play);
    // Nothing to download, so nothing to fit.
    CHECK(library::fittingOf(noMagnet, library::Badge::None, {}, {}).fit == library::Fit::NotNeeded);
}

// --- order, search, what fits ---------------------------------------------

namespace {

constexpr uint64_t kMiB = 1024ull * 1024, kGiB = 1024 * kMiB;

std::vector<std::string> titles(const library::Catalog& catalog, const library::Arranged& arranged) {
    std::vector<std::string> out;
    for (size_t i : arranged.order) out.push_back(catalog.entries[i].title);
    return out;
}

// alfa 2020 2 GB (Ação; Estúdio Norte) · Beta, no year, no size · Éden 2015 850 MB · zulu 2020 14,4 GB
library::Catalog sample() {
    library::Catalog catalog;
    const std::string text =
        "[" + entry("zulu", hashOf(1), R"(, "year": 2020, "size": "14,4 GB", "publisher": "Casa Azul")") + "," +
        entry("Éden", hashOf(2), R"(, "year": 2015, "size": "850 MB", "genre": ["Estratégia"])") + "," +
        entry("alfa", hashOf(3), R"(, "year": 2020, "size": "2 GB", "genre": ["Ação"], "developer": "Estúdio Norte")") +
        "," + entry("Beta", hashOf(4), R"(, "size": "big")") + "]";
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    return catalog;
}

}  // namespace

TEST_CASE("size: the catalog's text in bytes, or 0") {
    using library::sizeBytes;
    // "GB" by 1000, as the app shows sizes; "GiB" by 1024.
    CHECK(sizeBytes("850 MB") == 850000000ull);
    CHECK(sizeBytes("14.4 GB") == 14400000000ull);
    CHECK(sizeBytes("14,4 GB") == sizeBytes("14.4 GB"));
    CHECK(sizeBytes("2GB") == 2000000000ull);
    CHECK(sizeBytes(" 2 gib ") == 2 * kGiB);
    CHECK(sizeBytes("850 MiB") == 850 * kMiB);
    CHECK(sizeBytes("1.5 TB") == 1500000000000ull);
    CHECK(sizeBytes("512 KB") == 512000);
    CHECK(sizeBytes("512 KiB") == 512 * 1024);
    CHECK(sizeBytes("700 B") == 700);
    CHECK(sizeBytes("1,234.5 MB") == 1234500000ull);
    CHECK(sizeBytes("3 G") == 3000000000ull);
    for (const char* bad : {"", "   ", "GB", "big", "14.4", "14.4 XB", "-2 GB", "0 GB", ". GB", "2 GB or so",
                            "99999999 TB", "1e9 MB"})
        CHECK_MESSAGE(sizeBytes(bad) == 0, bad);
}

TEST_CASE("fold: no case, no accents") {
    CHECK(library::fold("ÉDEN Ação Ñandú Zażółć ŠKODA") == "eden acao nandu zazolc skoda");
    CHECK(library::fold("Игра") == library::fold("ИГРА"));
    CHECK(library::fold("日本語 ABC") == "日本語 abc");
    // Cut or broken UTF-8 does not read past the end.
    CHECK(library::fold(std::string("ab\xC3")) == std::string("ab\xC3"));
}

TEST_CASE("order: each way, with the ones that lack the value last") {
    const library::Catalog catalog = sample();
    using V = std::vector<std::string>;
    // The catalog itself: by title, é with e.
    CHECK(titles(catalog, library::arrange(catalog, {}, {})) == V{"alfa", "Beta", "Éden", "zulu"});
    const auto by = [&](library::Sort sort, std::vector<library::Mark> marks = {}) {
        library::Query query;
        query.sort = sort;
        return titles(catalog, library::arrange(catalog, marks, query));
    };
    CHECK(by(library::Sort::TitleZa) == V{"zulu", "Éden", "Beta", "alfa"});
    // Same year: title order. No year: last, both ways.
    CHECK(by(library::Sort::YearNew) == V{"alfa", "zulu", "Éden", "Beta"});
    CHECK(by(library::Sort::YearOld) == V{"Éden", "alfa", "zulu", "Beta"});
    CHECK(by(library::Sort::SizeBig) == V{"zulu", "alfa", "Éden", "Beta"});
    CHECK(by(library::Sort::SizeSmall) == V{"Éden", "alfa", "zulu", "Beta"});
    // alfa and Éden installed.
    std::vector<library::Mark> marks(4);
    marks[0].installed = marks[2].installed = true;
    CHECK(by(library::Sort::InstalledLast, marks) == V{"Beta", "zulu", "alfa", "Éden"});
    CHECK(by(library::Sort::InstalledFirst, marks) == V{"alfa", "Éden", "Beta", "zulu"});
    marks = {{true, library::Fit::NotNeeded}, {false, library::Fit::Unknown}, {false, library::Fit::CardOnly},
             {false, library::Fit::No}};
    CHECK(by(library::Sort::FitsFirst, marks) == V{"Éden", "zulu", "Beta", "alfa"});
    // Sources as kept: zulu 0, Beta 7, alfa 3, Éden none.
    marks = std::vector<library::Mark>(4);
    marks[0].seeders = 3;
    marks[1].seeders = 7;
    marks[3].seeders = 0;
    CHECK(by(library::Sort::SourcesMost, marks) == V{"Beta", "alfa", "zulu", "Éden"});
}

TEST_CASE("search: title, developer, publisher and genre; no case, no accents") {
    const library::Catalog catalog = sample();
    using V = std::vector<std::string>;
    const auto find = [&](const std::string& text) {
        library::Query query;
        query.search = text;
        return titles(catalog, library::arrange(catalog, {}, query));
    };
    CHECK(find("EDEN") == V{"Éden"});
    CHECK(find("éd") == V{"Éden"});
    CHECK(find("acao") == V{"alfa"});          // genre
    CHECK(find("estudio norte") == V{"alfa"}); // developer
    CHECK(find("AZUL") == V{"zulu"});          // publisher
    CHECK(find("est") == V{"alfa", "Éden"});   // Estúdio, Estratégia
    CHECK(find("l") == V{"alfa", "zulu"});
    CHECK(find("nothing like it").empty());
    CHECK(find("").size() == 4);
    // The magnet and the description are not searched.
    CHECK(find("192.168").empty());
}

TEST_CASE("fits: the download goes to the card and installs from it") {
    using library::Fit;
    using library::fitOf;
    const uint64_t size = 10 * kGiB;
    library::Space space;
    space.hasInternal = true;

    // Unreadable size: nothing is said.
    CHECK(fitOf(0, 0, 0, {100 * kGiB, true, 100 * kGiB}).fit == Fit::Unknown);

    // On the card: twice the size, to the byte.
    space.card = 2 * size;
    space.internal = 0;
    CHECK(fitOf(size, size, 0, space).fit == Fit::CardOnly);
    space.card = 2 * size - 1;
    CHECK(fitOf(size, size, 0, space).fit == Fit::DownloadOnly);

    // On the internal memory: the size on the card, and the size plus the margin inside.
    space.card = size;
    space.internal = size + library::kInternalMargin;
    CHECK(fitOf(size, size, 0, space).fit == Fit::InternalOnly);
    space.internal = size + library::kInternalMargin - 1;
    CHECK(fitOf(size, size, 0, space).fit == Fit::DownloadOnly);
    space.internal = 100 * kMiB;  // less than the margin itself
    CHECK(fitOf(size, size, 0, space).fit == Fit::DownloadOnly);

    // Both.
    space.card = 2 * size;
    space.internal = size + library::kInternalMargin;
    CHECK(fitOf(size, size, 0, space).fit == Fit::Both);

    // Not even the download: by how much.
    space.card = size - 1;
    library::Fitting no = fitOf(size, size, 0, space);
    CHECK(no.fit == Fit::No);
    CHECK(no.missing == 1);
    space.card = 0;
    CHECK(fitOf(size, size, 0, space).missing == size);

    // No internal memory to speak of (a PC): only the card counts.
    library::Space pc{2 * size, false, 500 * kGiB};
    CHECK(fitOf(size, size, 0, pc).fit == Fit::CardOnly);
    pc.card = size;
    CHECK(fitOf(size, size, 0, pc).fit == Fit::DownloadOnly);

    // What the queue will still write is not free.
    space = {3 * size, true, 0};
    CHECK(fitOf(size, size, size, space).fit == Fit::CardOnly);
    CHECK(fitOf(size, size, size + 1, space).fit == Fit::DownloadOnly);
    CHECK(fitOf(size, size, 2 * size + 1, space).fit == Fit::No);
    CHECK(fitOf(size, size, 2 * size + 1, space).missing == 1);
    CHECK(fitOf(size, size, 100 * size, space).missing == size);

    // Downloaded already: only the install is asked for.
    space = {size, true, 0};
    CHECK(fitOf(size, 0, 0, space).fit == Fit::CardOnly);
    space.card = size - 1;
    CHECK(fitOf(size, 0, 0, space).fit == Fit::DownloadOnly);
    space = {0, true, size + library::kInternalMargin};
    CHECK(fitOf(size, 0, 0, space).fit == Fit::InternalOnly);
    // Half downloaded: the rest, then the install.
    space = {size + size / 2, false, 0};
    CHECK(fitOf(size, size / 2, 0, space).fit == Fit::CardOnly);
    CHECK(fitOf(size, size / 2 + 1, 0, space).fit == Fit::DownloadOnly);
}

TEST_CASE("fits: with the queue as it is") {
    library::Catalog catalog;
    REQUIRE(library::parse("[" + entry("Ten", kHashA, R"(, "size": "10 GiB")") + "," +
                               entry("Unknown", kHashB, R"(, "size": "?")") + "]",
                           catalog) == library::Problem::None);
    const library::Entry& ten = catalog.entries[0];
    using library::Badge;
    using library::Fit;
    const auto torrent = [](const std::string& id, TorrentState state, uint64_t done, uint64_t total) {
        TorrentStatus status;
        status.id = id;
        status.state = state;
        status.bytesDone = done;
        status.bytesTotal = total;
        return status;
    };
    const library::Space space{20 * kGiB, false, 0};
    CHECK(library::fittingOf(ten, Badge::None, {}, space).fit == Fit::CardOnly);
    CHECK(library::fittingOf(catalog.entries[1], Badge::None, {}, space).fit == Fit::Unknown);
    CHECK(library::fittingOf(ten, Badge::Installed, {}, {}).fit == Fit::NotNeeded);
    // Another torrent has 1 GB to go: that much less.
    std::vector<TorrentStatus> queue = {torrent(kHashB, TorrentState::Running, 4 * kGiB, 5 * kGiB)};
    CHECK(library::fittingOf(ten, Badge::None, queue, space).fit == Fit::DownloadOnly);
    // A finished one writes no more.
    queue = {torrent(kHashB, TorrentState::Done, 5 * kGiB, 5 * kGiB)};
    CHECK(library::fittingOf(ten, Badge::None, queue, space).fit == Fit::CardOnly);
    // Its own torrent: what is left of it, by the torrent's own total.
    queue = {torrent(kHashA, TorrentState::Running, 6 * kGiB, 10 * kGiB)};
    CHECK(library::fittingOf(ten, Badge::Downloading, queue, {14 * kGiB, false, 0}).fit == Fit::CardOnly);
    CHECK(library::fittingOf(ten, Badge::Downloading, queue, {14 * kGiB - 1, false, 0}).fit == Fit::DownloadOnly);
    // Downloaded: the install alone.
    queue = {torrent(kHashA, TorrentState::Done, 10 * kGiB, 10 * kGiB)};
    CHECK(library::fittingOf(ten, Badge::Finished, queue, {10 * kGiB, false, 0}).fit == Fit::CardOnly);
    CHECK(library::fittingOf(ten, Badge::Finished, queue, {kGiB, false, 0}).fit == Fit::DownloadOnly);
    // A magnet still asking for its list: the catalog's size.
    queue = {torrent(kHashA, TorrentState::FetchingInfo, 0, 0)};
    CHECK(library::fittingOf(ten, Badge::Fetching, queue, {10 * kGiB, false, 0}).fit == Fit::DownloadOnly);
    CHECK(library::fittingOf(ten, Badge::Fetching, queue, {10 * kGiB - 1, false, 0}).fit == Fit::No);
}

TEST_CASE("marks: an entry without a magnet is never marked as a download") {
    library::Catalog catalog;
    REQUIRE(library::parse(R"([{"title": "Only details", "size": "10 GiB"},{"title": "With a magnet", "magnet": ")" +
                                magnet(kHashA) + R"(", "size": "10 GiB"}])",
                            catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 2);
    // The download fits on the card but not the install: the one with a magnet is
    // "download only", the other has nothing to fit.
    const library::Marked marked = library::markAll(catalog, {}, {}, {}, {11 * kGiB, false, 0});
    REQUIRE(marked.fits.size() == 2);
    CHECK(marked.fits[0].fit == library::Fit::NotNeeded);
    CHECK(marked.fits[1].fit == library::Fit::DownloadOnly);
}

TEST_CASE("marks: every entry at once says what each says alone") {
    library::Catalog catalog;
    std::string text = "[";
    for (int i = 1; i <= 40; i++)
        text += std::string(i > 1 ? "," : "") +
                entry("G" + std::to_string(i), hashOf(i),
                      ", \"size\": \"" + std::to_string(i % 7) + " GB\"" +
                          (i % 3 == 0 ? ", \"title_id\": \"0100" + hashOf(i).substr(28) + "\"" : ""));
    REQUIRE(library::parse(text + "]", catalog) == library::Problem::None);
    std::set<uint64_t> console;
    for (const library::Entry& e : catalog.entries)
        if (e.titleId && e.title.size() == 2) console.insert(e.titleId);
    REQUIRE(!console.empty());
    const auto torrent = [](int n, TorrentState state, uint64_t done, uint64_t total) {
        TorrentStatus status;
        status.id = hashOf(n);
        status.state = state;
        status.bytesDone = done;
        status.bytesTotal = total;
        return status;
    };
    const std::vector<TorrentStatus> queue = {torrent(4, TorrentState::Running, kGiB, 4 * kGiB),
                                              torrent(9, TorrentState::Done, 2 * kGiB, 2 * kGiB),
                                              torrent(11, TorrentState::FetchingInfo, 0, 0),
                                              torrent(99, TorrentState::Queued, 0, 3 * kGiB)};
    for (bool withInstall : {false, true}) {
        std::vector<InstallStatus> installs;
        if (withInstall) {
            InstallStatus install;
            install.id = hashOf(9);
            install.state = InstallState::Running;
            installs.push_back(install);
        }
        for (const library::Space& space :
             {library::Space{0, false, 0}, library::Space{9 * kGiB, true, 3 * kGiB}, library::Space{50 * kGiB, true, 50 * kGiB}}) {
            const library::Marked marked = library::markAll(catalog, console, queue, installs, space);
            REQUIRE(marked.badges.size() == catalog.entries.size());
            for (size_t i = 0; i < catalog.entries.size(); i++) {
                const library::Badge badge = library::badgeOf(catalog.entries[i], console, queue, installs);
                const library::Fitting fit = library::fittingOf(catalog.entries[i], badge, queue, space);
                CHECK(marked.badges[i] == badge);
                CHECK(marked.fits[i].fit == fit.fit);
                CHECK(marked.fits[i].missing == fit.missing);
            }
        }
    }
}

TEST_CASE("marks: a download's progress marks nothing again; a new state marks its own entry") {
    // 50 000 games of 2 GB, the console with none, room for a few.
    library::Catalog catalog;
    std::unordered_map<std::string, size_t> byId;
    for (int i = 0; i < 50000; i++) {
        library::Entry e;
        e.title = "G" + std::to_string(i);
        e.id = hashOf(i);
        e.bytes = 2 * kGiB;
        byId[e.id] = catalog.entries.size();
        catalog.entries.push_back(e);
    }
    const std::set<uint64_t> console;
    const library::Space space{20 * kGiB, false, 0};
    TorrentStatus running;
    running.id = hashOf(7);
    running.state = TorrentState::Running;
    running.bytesTotal = 2 * kGiB;
    std::vector<TorrentStatus> queue = {running};

    library::Marker marker;
    library::Marker::Update done = marker.update(catalog, byId, console, queue, {}, space, true);
    CHECK(done.all);
    CHECK(marker.passes() == 1);
    CHECK(marker.marked().badges[7] == library::Badge::Downloading);

    // 1 000 steps of a download: no pass over the catalog, nothing moved, so
    // neither the order nor the page is made again.
    for (int step = 1; step <= 1000; step++) {
        queue[0].bytesDone = static_cast<uint64_t>(step) * kMiB / 2;
        queue[0].downBps = 10 * kMiB;
        done = marker.update(catalog, byId, console, queue, {}, space, false);
        REQUIRE(!done.all);
        REQUIRE(!done.moved);
        REQUIRE(done.touched.empty());
    }
    CHECK(marker.passes() == 1);

    // Paused: its own entry, and only it.
    queue[0].state = TorrentState::Paused;
    done = marker.update(catalog, byId, console, queue, {}, space, false);
    CHECK(!done.all);
    CHECK(done.moved);
    CHECK(done.touched == std::vector<size_t>{7});
    CHECK(marker.marked().badges[7] == library::Badge::Paused);
    CHECK(marker.marked().badges[8] == library::Badge::None);
    const auto sameAsWhole = [&](const std::vector<InstallStatus>& installs) {
        const library::Marked whole = library::markAll(catalog, console, queue, installs, space);
        CHECK(whole.badges == marker.marked().badges);
        bool fits = true;
        for (size_t i = 0; i < whole.fits.size(); i++)
            fits = fits && whole.fits[i].fit == marker.marked().fits[i].fit &&
                   whole.fits[i].missing == marker.marked().fits[i].missing;
        CHECK(fits);
    };
    sameAsWhole({});

    // Downloaded: 1.5 GB less to write in the queue, more than kDrift, so
    // every entry is judged again.
    queue[0].state = TorrentState::Done;
    queue[0].bytesDone = queue[0].bytesTotal;
    done = marker.update(catalog, byId, console, queue, {}, space, false);
    CHECK(done.all);
    CHECK(marker.passes() == 2);
    CHECK(marker.marked().badges[7] == library::Badge::Finished);

    // Installing, then installed: the same entry.
    InstallStatus install;
    install.id = hashOf(7);
    install.state = InstallState::Running;
    done = marker.update(catalog, byId, console, queue, {install}, space, false);
    CHECK(done.touched == std::vector<size_t>{7});
    CHECK(marker.marked().badges[7] == library::Badge::Installing);
    sameAsWhole({install});
    install.state = InstallState::Done;
    done = marker.update(catalog, byId, console, queue, {install}, space, false);
    CHECK(done.touched == std::vector<size_t>{7});
    CHECK(marker.marked().badges[7] == library::Badge::Installed);
    CHECK(marker.passes() == 2);
    sameAsWhole({install});

    // A new torrent of 30 GB: what the others need moved by more than kDrift, all are marked again.
    TorrentStatus big;
    big.id = hashOf(9);
    big.state = TorrentState::Queued;
    big.bytesTotal = 30 * kGiB;
    queue.push_back(big);
    done = marker.update(catalog, byId, console, queue, {install}, space, false);
    CHECK(done.all);
    CHECK(done.moved);
    CHECK(marker.passes() == 3);
    CHECK(marker.marked().fits[8].fit == library::Fit::No);
    CHECK(marker.marked().badges[9] == library::Badge::Queued);

    // The same as a pass over everything would say.
    const library::Marked whole = library::markAll(catalog, console, queue, {install}, space);
    CHECK(whole.badges == marker.marked().badges);

    // A new console or free space: everything.
    done = marker.update(catalog, byId, console, queue, {install}, space, true);
    CHECK(done.all);
    CHECK(!done.moved);
}

TEST_CASE("only what fits: with the search and the order, and the ones without a size counted") {
    const library::Catalog catalog = sample();  // alfa, Beta, Éden, zulu
    using V = std::vector<std::string>;
    using library::Fit;
    std::vector<library::Mark> marks = {{false, Fit::CardOnly}, {false, Fit::Unknown}, {false, Fit::InternalOnly},
                                        {false, Fit::No}};
    library::Query query;
    query.fitsOnly = true;
    library::Arranged arranged = library::arrange(catalog, marks, query);
    CHECK(titles(catalog, arranged) == V{"alfa", "Éden"});
    CHECK(arranged.noSize == 1);
    // Download only is not "fits".
    marks[0].fit = Fit::DownloadOnly;
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == V{"Éden"});
    marks[0].fit = Fit::Both;
    // With an order.
    query.sort = library::Sort::SizeSmall;
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == V{"Éden", "alfa"});
    // With a search: the count is of what the search found.
    query.search = "al";
    arranged = library::arrange(catalog, marks, query);
    CHECK(titles(catalog, arranged) == V{"alfa"});
    CHECK(arranged.noSize == 0);
    query.search = "e";  // Beta, Éden, alfa (Estúdio Norte)
    arranged = library::arrange(catalog, marks, query);
    CHECK(titles(catalog, arranged) == V{"Éden", "alfa"});
    CHECK(arranged.noSize == 1);
    // Installed takes no more room: it stays.
    marks[3] = {true, Fit::NotNeeded};
    query.search.clear();
    query.sort = library::Sort::TitleAz;
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == V{"alfa", "Éden", "zulu"});
    // Off: everything, whatever fits.
    query.fitsOnly = false;
    arranged = library::arrange(catalog, marks, query);
    CHECK(arranged.order.size() == 4);
    CHECK(arranged.noSize == 0);
}

TEST_CASE("few sources: the limit, off at 0, unknown counts listed, the queue and the console never hidden") {
    using library::Mark;
    const auto seeds = [](int n) {
        Mark mark;
        mark.seeders = n;
        return mark;
    };
    // The limit: at most that many seeds.
    CHECK(library::fewSources(seeds(0), 3));
    CHECK(library::fewSources(seeds(3), 3));
    CHECK(!library::fewSources(seeds(4), 3));
    CHECK(library::fewSources(seeds(1), 1));
    CHECK(!library::fewSources(seeds(2), 1));
    // 0 (or below): off.
    CHECK(!library::fewSources(seeds(0), 0));
    CHECK(!library::fewSources(seeds(0), -1));
    // No number ("…", "?"): listed.
    CHECK(!library::fewSources(Mark{}, 3));
    // "0 peers": the torrent looks dead.
    Mark dead;
    dead.peers = 0;
    CHECK(library::fewSources(dead, 3));
    CHECK(!library::fewSources(dead, 0));
    // "5+ peers" says nothing of the seeds: listed.
    Mark peers;
    peers.peers = 5;
    CHECK(!library::fewSources(peers, 3));
    // Seeds known: they decide, whatever the peers.
    Mark both = seeds(9);
    both.peers = 0;
    CHECK(!library::fewSources(both, 3));
    // Downloading, in the queue, installed: never.
    Mark queued = seeds(0);
    queued.queued = true;
    CHECK(!library::fewSources(queued, 3));
    Mark installed = seeds(0);
    installed.installed = true;
    CHECK(!library::fewSources(installed, 3));
    queued = dead;
    queued.queued = true;
    CHECK(!library::fewSources(queued, 3));
}

TEST_CASE("few sources: left out of the list, the search and the pages, and counted") {
    const library::Catalog catalog = sample();  // alfa, Beta, Éden, zulu
    using V = std::vector<std::string>;
    std::vector<library::Mark> marks(4);
    marks[0].seeders = 2;   // alfa: few
    marks[1].seeders = 40;  // Beta
    marks[2].peers = 0;     // Éden: dead
    // zulu: nothing known
    library::Query query;
    query.hideFew = 3;
    REQUIRE(library::readsMarks(query));
    library::Arranged arranged = library::arrange(catalog, marks, query);
    CHECK(titles(catalog, arranged) == V{"Beta", "zulu"});
    CHECK(arranged.fewHidden == 2);
    CHECK(arranged.spared == 0);
    CHECK(library::pageAt(arranged.order.size(), 1, 9).pages == 2);
    // The search: only the ones it found are counted.
    query.search = "al";
    arranged = library::arrange(catalog, marks, query);
    CHECK(arranged.order.empty());
    CHECK(arranged.fewHidden == 1);
    query.search.clear();
    // With an order: the sources one too.
    query.sort = library::Sort::SourcesMost;
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == V{"Beta", "zulu"});
    query.sort = library::Sort::TitleAz;
    // On the screen when its number came: listed until the next page, and counted as such.
    marks[0].spared = true;
    arranged = library::arrange(catalog, marks, query);
    CHECK(titles(catalog, arranged) == V{"alfa", "Beta", "zulu"});
    CHECK(arranged.fewHidden == 1);
    CHECK(arranged.spared == 1);
    marks[0].spared = false;
    // Being downloaded: listed.
    marks[0].queued = true;
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == V{"alfa", "Beta", "zulu"});
    // A higher limit hides more; 0 hides none.
    marks[0].queued = false;
    query.hideFew = 40;
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == V{"zulu"});
    query.hideFew = 0;
    arranged = library::arrange(catalog, marks, query);
    CHECK(arranged.order.size() == 4);
    CHECK(arranged.fewHidden == 0);
    CHECK(!library::readsMarks(query));
}

TEST_CASE("few sources: the limit is kept with the room's settings, 3 when none or nonsense") {
    const fs::path dir = fx::freshDir("equinox-library-hide-few");
    library::Store store(dir.generic_string());
    CHECK(store.prefs().hideFew == 3);
    library::Prefs prefs = store.prefs();
    prefs.hideFew = 0;
    REQUIRE(store.setPrefs(prefs));
    CHECK(store.prefs().hideFew == 0);
    prefs.hideFew = 10;
    REQUIRE(store.setPrefs(prefs));
    CHECK(library::Store(dir.generic_string()).prefs().hideFew == 10);
    for (const char* text : {R"({"hide_few": -1})", R"({"hide_few": 1001})", R"({"hide_few": "2"})",
                             R"({"hide_few": 2.5})"}) {
        write(dir / "settings.json", text);
        CHECK(store.prefs().hideFew == 3);
    }
}

TEST_CASE("how the room is shown is kept, next to the URL; the search is not a setting") {
    const fs::path dir = fx::freshDir("equinox-library-prefs");
    {
        library::Store store(dir.generic_string());
        const library::Prefs first = store.prefs();
        CHECK(!first.grid);
        CHECK(first.sort == library::Sort::TitleAz);
        CHECK(!first.fitsOnly);
        REQUIRE(store.setUrl("http://192.168.1.10:8000/library.json"));
        REQUIRE(store.setPrefs({true, library::Sort::SizeBig, true}));
    }
    library::Store again(dir.generic_string());
    library::Prefs prefs = again.prefs();
    CHECK(prefs.grid);
    CHECK(prefs.sort == library::Sort::SizeBig);
    CHECK(prefs.fitsOnly);
    // One does not undo the other.
    CHECK(again.url() == "http://192.168.1.10:8000/library.json");
    REQUIRE(again.setUrl(""));
    CHECK(again.prefs().sort == library::Sort::SizeBig);
    for (int i = 0; i <= static_cast<int>(library::Sort::SourcesMost); i++) {
        REQUIRE(again.setPrefs({false, static_cast<library::Sort>(i), false}));
        CHECK(static_cast<int>(again.prefs().sort) == i);
    }
    // A file someone edited by hand into nonsense: the defaults.
    write(dir / "settings.json", R"({"view": 3, "sort": "sideways", "fits_only": "yes", "url": 9})");
    prefs = again.prefs();
    CHECK(!prefs.grid);
    CHECK(prefs.sort == library::Sort::TitleAz);
    CHECK(!prefs.fitsOnly);
    CHECK(again.url().empty());
}

// --- the copy kept, the pictures kept, pages --------------------------------

TEST_CASE("cache: the room opens from the copy; the network only the first time and when asked") {
    const fs::path dir = fx::freshDir("equinox-library-cache");
    library::Store store(dir.generic_string());
    const std::string address = "http://192.168.1.10:8000/library.json";
    std::string served = "[" + entry("First", kHashA) + "]";
    int asked = 0;
    bool online = true;
    const library::Fetch fetch = [&](const std::string&, const std::string& path) {
        asked++;
        if (!online) return library::Problem::Network;
        write(path, served);
        return library::Problem::None;
    };
    REQUIRE(store.setUrl(address));

    // No copy yet: opening the room is the first load, and it asks.
    library::Loaded loaded = store.load(false, fetch);
    CHECK(asked == 1);
    CHECK(loaded.problem == library::Problem::None);
    REQUIRE(loaded.catalog.entries.size() == 1);

    // From then on, opening never asks: also with the network gone, also
    // after the catalog changed where it lives.
    online = false;
    served = "[" + entry("First", kHashA) + "," + entry("Second", kHashB) + "]";
    for (int i = 0; i < 3; i++) {
        loaded = store.load(false, fetch);
        CHECK(loaded.problem == library::Problem::None);
        CHECK(!loaded.stale);
        CHECK(loaded.catalog.entries.size() == 1);
        CHECK(loaded.readAt > 0);
    }
    CHECK(asked == 1);

    // Asked to update, and it fails: the copy, and the reason.
    loaded = store.load(true, fetch);
    CHECK(asked == 2);
    CHECK(loaded.problem == library::Problem::Network);
    CHECK(loaded.stale);
    CHECK(loaded.catalog.entries.size() == 1);
    // Asked to update, and it works: the new list, kept.
    online = true;
    loaded = store.load(true, fetch);
    CHECK(loaded.catalog.entries.size() == 2);
    online = false;
    CHECK(store.load(false, fetch).catalog.entries.size() == 2);
    CHECK(asked == 3);

    SUBCASE("a damaged copy is no copy: it is asked for again") {
        write(dir / "cache" / "catalog.json", "[{\"title\": \"cut in the mid");
        loaded = store.load(false, fetch);
        CHECK(asked == 4);
        CHECK(loaded.problem == library::Problem::Network);
        CHECK(loaded.catalog.entries.empty());
        online = true;
        loaded = store.load(false, fetch);
        CHECK(asked == 5);
        CHECK(loaded.catalog.entries.size() == 2);
        CHECK(store.load(false, fetch).catalog.entries.size() == 2);
        CHECK(asked == 5);
    }
    SUBCASE("another address: the old copy is gone, also when the old address comes back") {
        REQUIRE(store.setUrl(address + "?other"));
        CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json"));
        loaded = store.load(false, fetch);
        CHECK(asked == 4);  // no copy of this one: asked, and offline
        CHECK(loaded.catalog.entries.empty());
        CHECK(loaded.problem == library::Problem::Network);
        REQUIRE(store.setUrl(address));
        loaded = store.load(false, fetch);
        CHECK(asked == 5);
        CHECK(loaded.catalog.entries.empty());
    }
    SUBCASE("to the card and back: the URL's copy does not outlive the change") {
        write(dir / "library.json", "[" + entry("Card", kHashB) + "]");
        REQUIRE(store.setUrl(""));
        CHECK_FALSE(fs::exists(dir / "cache" / "catalog.json"));
        loaded = store.load(false, fetch);
        CHECK(loaded.source == library::Source::Card);
        CHECK(asked == 3);
        REQUIRE(store.setUrl(address));
        loaded = store.load(false, fetch);
        CHECK(loaded.source == library::Source::Url);
        CHECK(loaded.catalog.entries.empty());
        CHECK(asked == 4);
    }
    SUBCASE("the same address typed again keeps the copy") {
        REQUIRE(store.setUrl(address));
        CHECK(store.load(false, fetch).catalog.entries.size() == 2);
        CHECK(asked == 3);
    }
}

TEST_CASE("cache: the file on the card says when it changed") {
    const fs::path dir = fx::freshDir("equinox-library-stamp");
    library::Store store(dir.generic_string());
    CHECK(store.cardStamp().empty());
    CHECK(store.load(false, nullptr).stamp.empty());
    write(dir / "library.json", "[" + entry("One", kHashA) + "]");
    const library::Loaded first = store.load(false, nullptr);
    CHECK(!first.stamp.empty());
    // Untouched: the same stamp, so what is in memory is still the file.
    CHECK(store.cardStamp() == first.stamp);
    CHECK(store.load(false, nullptr).stamp == first.stamp);
    // Another size: another stamp.
    write(dir / "library.json", "[" + entry("One", kHashA) + "," + entry("Two", kHashB) + "]");
    CHECK(store.cardStamp() != first.stamp);
    CHECK(store.load(false, nullptr).catalog.entries.size() == 2);
    fs::remove(dir / "library.json");
    CHECK(store.cardStamp().empty());
    CHECK(store.load(false, nullptr).source == library::Source::None);
}

TEST_CASE("pictures: the oldest go when they take too much; all go when asked") {
    const fs::path dir = fx::freshDir("equinox-library-trim");
    library::Store store(dir.generic_string());
    CHECK(store.trimImages(100) == 0);  // no folder yet
    std::vector<std::string> paths;
    const auto now = fs::file_time_type::clock::now();
    for (int i = 0; i < 5; i++) {
        paths.push_back(store.imagePath("http://pc.example/" + std::to_string(i) + ".jpg"));
        write(paths.back(), std::string(100, 'x'));
        // 0 is the oldest.
        fs::last_write_time(paths.back(), now - std::chrono::hours(10 - i));
    }
    CHECK(store.trimImages(1000) == 500);
    for (const std::string& path : paths) CHECK(fs::exists(path));
    CHECK(store.trimImages(250) == 200);
    CHECK_FALSE(fs::exists(paths[0]));
    CHECK_FALSE(fs::exists(paths[1]));
    CHECK_FALSE(fs::exists(paths[2]));
    CHECK(fs::exists(paths[3]));
    CHECK(fs::exists(paths[4]));
    store.clearImages();
    CHECK_FALSE(fs::exists(paths[4]));
    // The catalog and the settings are not pictures.
    REQUIRE(store.setPrefs({true, library::Sort::YearNew, false}));
    store.clearImages();
    CHECK(store.prefs().grid);
    CHECK(library::kMaxImageCache == 200ull * 1024 * 1024);
}

TEST_CASE("pages: how many, and the short last one") {
    using library::pageAt;
    library::Page page = pageAt(0, 24, 0);
    CHECK(page.pages == 1);
    CHECK(page.count == 0);
    page = pageAt(24, 24, 0);
    CHECK(page.pages == 1);
    CHECK(page.count == 24);
    page = pageAt(25, 24, 1);
    CHECK(page.pages == 2);
    CHECK(page.page == 1);
    CHECK(page.first == 24);
    CHECK(page.count == 1);
    page = pageAt(205, 24, 3);
    CHECK(page.pages == 9);
    CHECK(page.first == 72);
    CHECK(page.count == 24);
    // Past the end: the last page.
    page = pageAt(205, 24, 99);
    CHECK(page.page == 8);
    CHECK(page.first == 192);
    CHECK(page.count == 13);
    page = pageAt(5000, 50, 99);
    CHECK(page.pages == 100);
    CHECK(page.count == 50);
    CHECK(pageAt(10, 0, 0).pages == 1);
}

TEST_CASE("pages: a new search starts at page 1; a refresh keeps the selected game") {
    library::Catalog catalog;
    std::string text = "[";
    for (int i = 0; i < 130; i++) {
        char title[16];
        snprintf(title, sizeof(title), "Game %03d", i);
        text += std::string(i ? "," : "") + entry(title, hashOf(i + 1), i % 2 ? R"(, "genre": ["Odd"])" : "");
    }
    REQUIRE(library::parse(text + "]", catalog) == library::Problem::None);
    const library::Arranged all = library::arrange(catalog, {}, {});
    REQUIRE(all.order.size() == 130);
    const std::string selected = catalog.entries[77].id;  // "Game 077"

    // Something moved in the queue: the game stays selected, on its page.
    library::Place place = library::placeAfter(catalog, all, selected, 50, 0, false);
    CHECK(place.page == 1);
    CHECK(place.position == 77);
    // The other view has other pages; the game is the same.
    place = library::placeAfter(catalog, all, selected, 24, 1, false);
    CHECK(place.page == 3);
    CHECK(place.position == 77);

    // The user searched: page 1, first game, wherever the selected one is.
    library::Query query;
    query.search = "odd";
    const library::Arranged odd = library::arrange(catalog, {}, query);
    REQUIRE(odd.order.size() == 65);
    place = library::placeAfter(catalog, odd, selected, 24, 3, true);
    CHECK(place.page == 0);
    CHECK(place.position == 0);
    // The same list after an update of the catalog: the game still there keeps the selection.
    place = library::placeAfter(catalog, odd, selected, 24, 0, false);
    CHECK(place.page == 1);
    CHECK(catalog.entries[odd.order[place.position]].id == selected);

    // The selected game left the list: the page stays, on its first game.
    const std::string even = catalog.entries[100].id;
    place = library::placeAfter(catalog, odd, even, 24, 2, false);
    CHECK(place.page == 2);
    CHECK(place.position == 48);
    // The list got shorter than the page it was on: the last page.
    place = library::placeAfter(catalog, odd, even, 24, 5, false);
    CHECK(place.page == 2);
    CHECK(place.position == 48);
    // Nothing left to show.
    place = library::placeAfter(catalog, {}, selected, 24, 4, false);
    CHECK(place.page == 0);
    CHECK(place.position == 0);
}

TEST_CASE("title: the tags in square brackets are not shown, and the search still finds them") {
    const auto clean = library::cleanTitle;
    CHECK(clean("Paper Kite") == "Paper Kite");
    CHECK(clean("[NSP] Paper Kite") == "Paper Kite");
    CHECK(clean("Paper Kite [RUS]") == "Paper Kite");
    CHECK(clean("Paper [v1.2.0] Kite") == "Paper Kite");
    CHECK(clean("[NSP][RUS] Paper Kite [v1.2.0] [DLC]") == "Paper Kite");
    CHECK(clean("Paper Kite[DLC]: The Storm") == "Paper Kite : The Storm");
    CHECK(clean("  Paper   Kite  ") == "Paper Kite");
    // Parentheses stay.
    CHECK(clean("Paper Kite (2019) [NSP]") == "Paper Kite (2019)");
    // One inside another goes with it.
    CHECK(clean("Paper [a [b] c] Kite") == "Paper Kite");
    // A bracket that never closes, or closes without opening, is text.
    CHECK(clean("Paper Kite [beta") == "Paper Kite [beta");
    CHECK(clean("Paper [NSP] Kite [beta") == "Paper Kite [beta");
    CHECK(clean("Paper] Kite") == "Paper] Kite");
    // Only tags: the title as written.
    CHECK(clean("[NSP][RUS]") == "[NSP][RUS]");
    CHECK(clean("[ ]") == "[ ]");
    CHECK(clean("") == "");
    // Other alphabets pass as they are.
    CHECK(clean("[RUS] Бумажный змей [NSP]") == "Бумажный змей");
    CHECK(clean("紙の凧 [日本語]") == "紙の凧");
    CHECK(clean("Éden [PT-BR]") == "Éden");

    // In the catalog: shown and ordered clean, searched both ways.
    const std::string text = "[" + entry("[NSP] Zulu [RUS]", kHashA) + "," + entry("alfa [v1.0]", kHashB) + "," +
                             entry("[DLC]", hashOf(7)) + "]";
    library::Catalog catalog;
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 3);
    CHECK(catalog.entries[0].title == "[DLC]");
    CHECK(catalog.entries[1].title == "alfa");
    CHECK(catalog.entries[2].title == "Zulu");
    const auto find = [&](const std::string& search) {
        library::Query query;
        query.search = search;
        std::vector<std::string> titles;
        for (const size_t i : library::arrange(catalog, {}, query).order) titles.push_back(catalog.entries[i].title);
        return titles;
    };
    using V = std::vector<std::string>;
    CHECK(find("zulu") == V{"Zulu"});
    CHECK(find("RUS") == V{"Zulu"});
    CHECK(find("nsp") == V{"Zulu"});
    CHECK(find("v1.0") == V{"alfa"});
    CHECK(find("[nsp] zulu") == V{"Zulu"});
    CHECK(find("dlc") == V{"[DLC]"});
}

TEST_CASE("screenshots: a step stops at the ends; the one shown and its neighbours are kept") {
    using library::shotStep;
    using library::shotWindow;
    // Forward and back, one at a time.
    CHECK(shotStep(0, 8, 1) == 1);
    CHECK(shotStep(3, 8, 1) == 4);
    CHECK(shotStep(3, 8, -1) == 2);
    // The ends do not go round.
    CHECK(shotStep(7, 8, 1) == 7);
    CHECK(shotStep(0, 8, -1) == 0);
    // One picture, none, a place past the end, no direction.
    CHECK(shotStep(0, 1, 1) == 0);
    CHECK(shotStep(0, 1, -1) == 0);
    CHECK(shotStep(0, 0, 1) == 0);
    CHECK(shotStep(12, 8, 1) == 7);
    CHECK(shotStep(12, 8, -1) == 6);
    CHECK(shotStep(3, 8, 0) == 3);

    const auto window = [](size_t at, size_t count) {
        const library::ShotWindow w = shotWindow(at, count);
        std::vector<size_t> kept;
        for (size_t i = 0; i < count + 2; i++)
            if (w.has(i)) kept.push_back(i);
        return kept;
    };
    CHECK(window(3, 8) == std::vector<size_t>{2, 3, 4});
    CHECK(window(0, 8) == std::vector<size_t>{0, 1});
    CHECK(window(7, 8) == std::vector<size_t>{6, 7});
    CHECK(window(0, 1) == std::vector<size_t>{0});
    CHECK(window(1, 2) == std::vector<size_t>{0, 1});
    CHECK(window(9, 3) == std::vector<size_t>{1, 2});
    CHECK(window(0, 0).empty());
    // Never more than three, wherever it stands.
    for (size_t at = 0; at < 20; at++) CHECK(shotWindow(at, 20).count <= 3);
    // Walking to the end and back visits every picture once each way.
    size_t at = 0, steps = 0;
    while (shotStep(at, 5, 1) != at) at = shotStep(at, 5, 1), steps++;
    CHECK(at == 4);
    CHECK(steps == 4);
    while (shotStep(at, 5, -1) != at) at = shotStep(at, 5, -1), steps++;
    CHECK(at == 0);
    CHECK(steps == 8);
}

TEST_CASE("download sheet: what is picked, and where it fits, follow the files that are on") {
    using namespace library;
    const uint64_t GB = 1000ull * 1000 * 1000;
    // A game of 6 GB, an update of 1 GB, a text file and a video of 2 GB.
    const std::vector<PickFile> files = {{6 * GB, true}, {1 * GB, true}, {4000, false}, {2 * GB, false}};
    const auto pick = [&](std::vector<bool> on) { return pickedOf(files, on); };

    // The total follows the boxes; only packages count for the install.
    Picked all = pick({true, true, true, true});
    CHECK(all.files == 4);
    CHECK(all.bytes == 9 * GB + 4000);
    CHECK(all.packages == 7 * GB);
    Picked some = pick({false, true, true, false});
    CHECK(some.files == 2);
    CHECK(some.bytes == 1 * GB + 4000);
    CHECK(some.packages == 1 * GB);
    // None on, and a list of boxes shorter than the files.
    CHECK(pick({false, false, false, false}).files == 0);
    CHECK(pick({false, false, false, false}).bytes == 0);
    CHECK(pick({true}).files == 1);
    CHECK(pick({}).bytes == 0);

    Space space;
    space.card = 20 * GB;
    space.hasInternal = true;
    space.internal = 7 * GB;  // 7 GB of packages plus the margin do not fit
    Disks disks = disksFor(all, 0, space);
    CHECK(disks.download);
    CHECK(disks.asked);
    CHECK(disks.card);  // 20 - 9 leaves room for 7 more
    CHECK_FALSE(disks.internal);
    CHECK(disks.internalMissing == kInternalMargin);
    Where place = Where::Internal;
    CHECK(placeFor(disks, Where::Internal, place));  // wanted there, moved to the one that takes it
    CHECK(place == Where::Card);

    // Without the big game the selection fits where the catalog's size did not.
    disks = disksFor(some, 0, space);
    CHECK(disks.card);
    CHECK(disks.internal);
    CHECK(placeFor(disks, Where::Internal, place));
    CHECK(place == Where::Internal);
    CHECK(placeFor(disks, Where::Card, place));
    CHECK(place == Where::Card);

    // A card that takes the download and not the install beside it.
    space.card = 12 * GB;
    disks = disksFor(all, 0, space);
    CHECK(disks.download);
    CHECK_FALSE(disks.card);
    CHECK(disks.cardMissing == 4 * GB + 4000);
    CHECK_FALSE(placeFor(disks, Where::Card, place));  // neither: nothing is said
    // What the rest of the queue will still write counts against the card.
    space.card = 20 * GB;
    CHECK(disksFor(all, 0, space).card);
    CHECK_FALSE(disksFor(all, 5 * GB, space).card);
    // Not even the download: no place is asked, and what is missing is said.
    disks = disksFor(all, 15 * GB, space);
    CHECK_FALSE(disks.download);
    CHECK(disks.downloadMissing == 4 * GB + 4000);
    CHECK_FALSE(disks.asked);

    // Nothing that installs is on: download only, no place asked.
    disks = disksFor(pick({false, false, true, true}), 0, space);
    CHECK(disks.download);
    CHECK_FALSE(disks.asked);
    CHECK_FALSE(placeFor(disks, Where::Card, place));
    // Nothing on at all.
    disks = disksFor(pick({false, false, false, false}), 0, space);
    CHECK(disks.download);
    CHECK_FALSE(disks.asked);

    // A PC, or a console that does not say: no internal memory to pick.
    space.hasInternal = false;
    disks = disksFor(some, 0, space);
    CHECK(disks.card);
    CHECK_FALSE(disks.internal);
    CHECK(placeFor(disks, Where::Internal, place));
    CHECK(place == Where::Card);
    // The margin of the internal memory, to the byte.
    space.hasInternal = true;
    space.internal = 1 * GB + kInternalMargin;
    CHECK(disksFor(some, 0, space).internal);
    space.internal--;
    CHECK_FALSE(disksFor(some, 0, space).internal);
    CHECK(disksFor(some, 0, space).internalMissing == 1);

    // Installed as it downloads: only the text and the video reach the card,
    // and the packages need their size and the margin where they install.
    space = Space{2 * GB + 4000 + 7 * GB + kInternalMargin, true, 7 * GB + kInternalMargin};
    disks = disksFor(all, 0, space, true);
    CHECK(disks.download);
    CHECK(disks.card);
    CHECK(disks.internal);
    space.card--;
    disks = disksFor(all, 0, space, true);
    CHECK_FALSE(disks.card);
    CHECK(disks.cardMissing == 1);
    CHECK(disks.internal);
    CHECK_FALSE(disksFor(all, 0, space).card);  // the other way, the card needs 16 GB
    // Not even the files that are not packages: nothing asked.
    space.card = 2 * GB;
    disks = disksFor(all, 0, space, true);
    CHECK_FALSE(disks.download);
    CHECK(disks.downloadMissing == 4000);
}

TEST_CASE("install: where a game goes is asked, told, kept, and never swapped unasked") {
    using library::InstallStep;
    using library::Where;
    const uint64_t gb = 1000ull * 1000 * 1000, margin = library::kInternalMargin;

    // With the download: by what fits.
    CHECK(library::offerOf(library::Fit::Both) == library::Offer::Choose);
    CHECK(library::offerOf(library::Fit::CardOnly) == library::Offer::Card);
    CHECK(library::offerOf(library::Fit::InternalOnly) == library::Offer::Internal);
    for (const library::Fit fit : {library::Fit::DownloadOnly, library::Fit::No, library::Fit::Unknown,
                                   library::Fit::NotNeeded})
        CHECK(library::offerOf(fit) == library::Offer::None);

    const auto plan = [&](uint64_t card, uint64_t internal, const Where* chosen, bool hasInternal = true) {
        return library::installPlan(4 * gb, true, library::Space{card, hasInternal, internal}, chosen);
    };
    const Where card = Where::Card, internal = Where::Internal;

    // Nothing was said (a torrent added by hand): both, only one, none.
    CHECK(plan(10 * gb, 10 * gb, nullptr).step == InstallStep::Ask);
    CHECK(plan(10 * gb, 1 * gb, nullptr).step == InstallStep::Install);
    CHECK(plan(10 * gb, 1 * gb, nullptr).where == Where::Card);
    CHECK(plan(1 * gb, 10 * gb, nullptr).step == InstallStep::Install);
    CHECK(plan(1 * gb, 10 * gb, nullptr).where == Where::Internal);
    CHECK(plan(1 * gb, 1 * gb, nullptr).step == InstallStep::NoSpace);
    // A console without internal memory to install on (a PC): the card, no question.
    CHECK(plan(10 * gb, 10 * gb, nullptr, false).step == InstallStep::Install);
    CHECK(plan(10 * gb, 10 * gb, nullptr, false).where == Where::Card);

    // Said with the download, and there is still room there.
    CHECK(plan(10 * gb, 10 * gb, &card).step == InstallStep::Install);
    CHECK(plan(10 * gb, 10 * gb, &card).where == Where::Card);
    CHECK(plan(10 * gb, 10 * gb, &internal).step == InstallStep::Install);
    CHECK(plan(10 * gb, 10 * gb, &internal).where == Where::Internal);
    // The room went between the download and the install: the other is offered, not taken.
    CHECK(plan(1 * gb, 10 * gb, &card).step == InstallStep::OfferOther);
    CHECK(plan(1 * gb, 10 * gb, &card).where == Where::Internal);
    CHECK(plan(10 * gb, 1 * gb, &internal).step == InstallStep::OfferOther);
    CHECK(plan(10 * gb, 1 * gb, &internal).where == Where::Card);
    // Neither has room: said about the place that was chosen.
    CHECK(plan(1 * gb, 1 * gb, &internal).step == InstallStep::NoSpace);
    CHECK(plan(1 * gb, 1 * gb, &internal).where == Where::Internal);
    CHECK(plan(1 * gb, 1 * gb, &card).where == Where::Card);

    // The internal memory keeps its margin; the card needs only the packages.
    CHECK(plan(4 * gb, 0, &card).step == InstallStep::Install);
    CHECK(plan(4 * gb - 1, 0, &card).step == InstallStep::NoSpace);
    CHECK(plan(0, 4 * gb + margin, &internal).step == InstallStep::Install);
    CHECK(plan(0, 4 * gb + margin - 1, &internal).step == InstallStep::NoSpace);
    // The console does not say what the card has: tried.
    CHECK(library::installPlan(4 * gb, false, library::Space{0, false, 0}, nullptr).step == InstallStep::Install);
}

// MARK: - Sources (tracker scrape)

namespace {

// A tracker's answer, made up: what each game has on it.
struct FakeTrackers {
    std::mutex mutex;
    std::map<std::string, std::map<std::string, int>> seeders;  // tracker: id: seeders
    std::set<std::string> silent;                               // trackers that do not answer
    struct Call {
        std::string tracker;
        std::vector<std::string> ids;
        std::chrono::steady_clock::time_point at;
    };
    std::vector<Call> calls;

    library::SourceFinder::Scrape scrape() {
        return [this](const std::string& tracker, const std::vector<std::string>& ids,
                      std::vector<library::Sources>& out, const std::function<bool()>&) {
            std::lock_guard<std::mutex> lock(mutex);
            calls.push_back({tracker, ids, std::chrono::steady_clock::now()});
            if (silent.count(tracker)) return false;
            out.assign(ids.size(), library::Sources{});
            for (size_t i = 0; i < ids.size(); i++)
                if (const auto found = seeders[tracker].find(ids[i]); found != seeders[tracker].end())
                    out[i] = {found->second, found->second * 2, 9, 0};
            return true;
        };
    }
    std::vector<Call> asked() {
        std::lock_guard<std::mutex> lock(mutex);
        return calls;
    }
};

bool settle(const library::SourceFinder& finder) {
    for (int i = 0; i < 400; i++) {
        if (finder.idle()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

std::string linkWith(const std::string& hash, const std::vector<std::string>& trackers) {
    std::string link = "magnet:?xt=urn:btih:" + hash;
    for (const std::string& tracker : trackers) link += "&tr=" + tracker;
    return link;
}

// A catalog file of `links`, one game each: its entries, and where it is.
std::vector<library::Entry> catalogOf(const fs::path& file, const std::vector<std::string>& links) {
    std::string text = "[";
    for (size_t i = 0; i < links.size(); i++)
        text += (i ? "," : "") + std::string("{\"title\": \"Jogo ") + std::to_string(i) + "\", \"magnet\": \"" +
                links[i] + "\"}";
    write(file, text + "]");
    library::Catalog catalog;
    REQUIRE(library::parseFile(file.generic_string(), catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == links.size());
    return catalog.entries;
}

const std::string kT1 = "udp://tracker.one.test:6969", kT2 = "http://tracker.two.test/announce";

}  // namespace

TEST_CASE("sources: the trackers of a link; one request per tracker for the page, fresh ones left out") {
    CHECK(library::trackersOf(linkWith(kHashA, {kT1, kT2, kT1, "wss://x.test"})) == std::vector<std::string>{kT1, kT2});
    CHECK(library::trackersOf(linkWith(kHashA, {})).empty());
    CHECK(library::trackersOf("not a link").empty());

    const std::time_t now = 1'800'000'000;
    library::SourcesById kept;
    kept[hashOf(3)] = {5, 1, 0, now - 60};                         // fresh: not asked
    kept[hashOf(4)] = {5, 1, 0, now - library::kSourcesFresh - 1};  // old: asked
    const std::vector<library::Asked> page = {
        {hashOf(1), {kT1, kT2}}, {hashOf(2), {kT1}}, {hashOf(3), {kT1}}, {hashOf(4), {kT2}}, {hashOf(5), {}}};
    const auto requests = library::byTracker(page, kept, now);
    REQUIRE(requests.size() == 2);
    CHECK(requests.at(kT1) == std::vector<std::string>{hashOf(1), hashOf(2)});
    CHECK(requests.at(kT2) == std::vector<std::string>{hashOf(1), hashOf(4)});
}

TEST_CASE("sources: the scrape answers, HTTP and UDP, read by hash and in order") {
    uint8_t hashes[2][20];
    memset(hashes[0], 0xA1, 20);
    memset(hashes[1], 0xB2, 20);
    tracker_scrape_t out[2];

    SUBCASE("HTTP: the files dictionary by raw hash; one it does not know is not found") {
        const std::string body = "d5:filesd20:" + std::string(20, '\xA1') +
                                 "d8:completei12e10:downloadedi340e10:incompletei7eeee";
        REQUIRE(tracker_parse_http_scrape(body.data(), body.size(), hashes, 2, out));
        CHECK(out[0].found);
        CHECK(out[0].seeders == 12);
        CHECK(out[0].leechers == 7);
        CHECK(out[0].downloads == 340);
        CHECK(!out[1].found);
        const std::string failure = "d14:failure reason6:no wayee";
        CHECK(!tracker_parse_http_scrape(failure.data(), failure.size(), hashes, 2, out));
        CHECK(!tracker_parse_http_scrape("garbage", 7, hashes, 2, out));
    }
    SUBCASE("UDP: seeders, completed, leechers per hash, after the action and the transaction") {
        const uint8_t reply[] = {0, 0, 0, 2, 0xCA, 0xFE, 0xBA, 0xBE,  // scrape, txid
                                 0, 0, 0, 4, 0, 0, 0, 50, 0, 0, 0, 3,   // 4 seed, 50 done, 3 fetch
                                 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
        REQUIRE(tracker_parse_udp_scrape(reply, sizeof(reply), 0xCAFEBABE, 2, out));
        CHECK(out[0].found);
        CHECK(out[0].seeders == 4);
        CHECK(out[0].downloads == 50);
        CHECK(out[0].leechers == 3);
        CHECK(out[1].found);
        CHECK(out[1].seeders == 0);
        // Another transaction, an error (action 3), a short one: nothing.
        CHECK(!tracker_parse_udp_scrape(reply, sizeof(reply), 0xCAFEBABF, 2, out));
        uint8_t error[sizeof(reply)];
        memcpy(error, reply, sizeof(reply));
        error[3] = 3;
        CHECK(!tracker_parse_udp_scrape(error, sizeof(error), 0xCAFEBABE, 2, out));
        CHECK(!tracker_parse_udp_scrape(reply, 7, 0xCAFEBABE, 2, out));
        // Only the rows that came: a reply cut after the first.
        REQUIRE(tracker_parse_udp_scrape(reply, 20, 0xCAFEBABE, 2, out));
        CHECK(out[0].found);
        CHECK(!out[1].found);
    }
    SUBCASE("the scrape address of an HTTP announce (BEP 48)") {
        char url[256];
        REQUIRE(tracker_scrape_url("http://t.test:6969/announce", url, sizeof(url)));
        CHECK(std::string(url) == "http://t.test:6969/scrape");
        REQUIRE(tracker_scrape_url("https://t.test/x/announce.php?passkey=1", url, sizeof(url)));
        CHECK(std::string(url) == "https://t.test/x/scrape.php?passkey=1");
        CHECK(!tracker_scrape_url("http://t.test/a", url, sizeof(url)));
        CHECK(!tracker_scrape_url("http://t.test/announce/other", url, sizeof(url)));
        CHECK(!tracker_scrape_url("udp://t.test:80/announce", url, sizeof(url)));
    }
}

TEST_CASE("sources: kept and fresh, no request; old, one per tracker; no tracker, none") {
    const fs::path dir = fx::freshDir("equinox-library-sources");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> page = catalogOf(
        dir / "library.json", {linkWith(kHashA, {kT1, kT2}), linkWith(kHashB, {kT1}), linkWith(hashOf(7), {})});
    FakeTrackers trackers;
    trackers.seeders[kT1] = {{kHashA, 3}, {kHashB, 8}};
    trackers.seeders[kT2] = {{kHashA, 5}};

    SUBCASE("nothing kept: one request per tracker; the most any said; kept on the card") {
        {
            library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
            finder.want((dir / "library.json").generic_string(), page);
            REQUIRE(settle(finder));
            const auto asked = trackers.asked();
            REQUIRE(asked.size() == 2);
            for (const auto& call : asked)
                CHECK(call.ids == (call.tracker == kT1 ? std::vector<std::string>{kHashA, kHashB}
                                                       : std::vector<std::string>{kHashA}));
            CHECK(finder.get(kHashA).seeders == 5);
            CHECK(finder.get(kHashA).leechers == 10);
            CHECK(finder.get(kHashB).seeders == 8);
            // No tracker: never asked, nothing kept, "—".
            CHECK(finder.get(hashOf(7)).at == 0);
        }
        const library::SourcesById saved = store.sources();
        CHECK(saved.size() == 2);
        CHECK(saved.at(kHashA).seeders == 5);
        CHECK(saved.at(kHashB).seeders == 8);
    }
    SUBCASE("kept and fresh: shown, and no request") {
        const std::time_t now = std::time(nullptr);
        REQUIRE(store.setSources({{kHashA, {4, 0, 0, now - 60}}, {kHashB, {2, 0, 0, now - 60}}}));
        library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
        finder.want((dir / "library.json").generic_string(), page);
        REQUIRE(settle(finder));
        CHECK(trackers.asked().empty());
        CHECK(finder.requests() == 0);
        CHECK(finder.get(kHashA).seeders == 4);
    }
    SUBCASE("kept but old: asked again, and the new value replaces it") {
        const std::time_t old = std::time(nullptr) - library::kSourcesFresh - 5;
        REQUIRE(store.setSources({{kHashA, {40, 0, 0, old}}, {kHashB, {20, 0, 0, std::time(nullptr)}}}));
        library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
        finder.want((dir / "library.json").generic_string(), page);
        REQUIRE(settle(finder));
        CHECK(finder.requests() == 2);  // kHashA of both its trackers; kHashB is fresh
        for (const auto& call : trackers.asked()) CHECK(call.ids == std::vector<std::string>{kHashA});
        CHECK(finder.get(kHashA).seeders == 5);
        CHECK(finder.get(kHashB).seeders == 20);
    }
    SUBCASE("a page of links without trackers: nothing sent") {
        const std::vector<library::Entry> bare =
            catalogOf(dir / "bare.json", {linkWith(hashOf(8), {}), linkWith(hashOf(9), {})});
        library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
        finder.want((dir / "bare.json").generic_string(), bare);
        REQUIRE(settle(finder));
        CHECK(finder.requests() == 0);
    }
    SUBCASE("a tracker answers and does not know it: \"—\", not asked again for a while") {
        trackers.seeders[kT1] = {};
        trackers.silent = {kT2};
        library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
        finder.want((dir / "library.json").generic_string(), page);
        REQUIRE(settle(finder));
        CHECK(finder.requests() == 2);
        CHECK(finder.get(kHashA).seeders == -1);
        CHECK(finder.get(kHashA).at > 0);
        finder.want((dir / "library.json").generic_string(), {page[1], page[0]});
        REQUIRE(settle(finder));
        CHECK(finder.requests() == 2);
    }
    SUBCASE("no tracker answers (no network): what was kept stays, and the next page asks again") {
        const std::time_t old = std::time(nullptr) - library::kSourcesFresh - 5;
        REQUIRE(store.setSources({{kHashA, {7, 1, 0, old}}}));
        trackers.silent = {kT1, kT2};
        library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
        finder.want((dir / "library.json").generic_string(), page);
        REQUIRE(settle(finder));
        CHECK(finder.requests() == 2);
        CHECK(finder.get(kHashA).seeders == 7);
        CHECK(finder.get(kHashB).at == 0);
        CHECK(store.sources().at(kHashA).seeders == 7);
        trackers.silent.clear();
        finder.want((dir / "library.json").generic_string(), {page[1], page[0]});
        REQUIRE(settle(finder));
        CHECK(finder.requests() == 4);
        CHECK(finder.get(kHashA).seeders == 5);
    }
}

TEST_CASE("catalog: the swarm a catalog says, in the names catalogs use; none, -1") {
    const auto read = [](const std::string& fields) {
        library::Catalog catalog;
        const std::string text = "[{\"title\": \"Jogo\", \"magnet\": \"" + magnet(kHashA) + "\"" + fields + "}]";
        REQUIRE(library::parse(text, catalog) == library::Problem::None);
        REQUIRE(catalog.entries.size() == 1);
        return std::make_pair(catalog.entries[0].seeders, catalog.entries[0].leechers);
    };
    CHECK(read("") == std::make_pair(-1, -1));
    CHECK(read(", \"seeders\": 12, \"leechers\": 3") == std::make_pair(12, 3));
    CHECK(read(", \"seeds\": 5, \"leeches\": 0") == std::make_pair(5, 0));
    CHECK(read(", \"seeders\": \"40\", \"leechers\": \"7\"") == std::make_pair(40, 7));
    CHECK(read(", \"seeders\": 8.0") == std::make_pair(8, -1));
    // Only a count of peers: taken as the sources.
    CHECK(read(", \"peers\": 9") == std::make_pair(9, -1));
    CHECK(read(", \"peer_count\": 4, \"leechers\": 1") == std::make_pair(4, 1));
    // Seeders win over peers.
    CHECK(read(", \"seeders\": 2, \"peers\": 30") == std::make_pair(2, -1));
    // Leechers alone say nothing of the sources.
    CHECK(read(", \"leechers\": 6") == std::make_pair(-1, -1));
    // Not a count: as if absent.
    CHECK(read(", \"seeders\": -3") == std::make_pair(-1, -1));
    CHECK(read(", \"seeders\": 1.5") == std::make_pair(-1, -1));
    CHECK(read(", \"seeders\": \"many\"") == std::make_pair(-1, -1));
    CHECK(read(", \"seeders\": \"\"") == std::make_pair(-1, -1));
    CHECK(read(", \"seeders\": null") == std::make_pair(-1, -1));
    CHECK(read(", \"seeders\": 99999999999") == std::make_pair(-1, -1));
    CHECK(read(", \"seeders\": \"99999999999\"") == std::make_pair(-1, -1));
}

TEST_CASE("sources: a game whose catalog says its swarm is never asked, nor said to be asked") {
    const fs::path dir = fx::freshDir("equinox-library-sources-catalog");
    const library::Store store(dir.generic_string());
    std::vector<library::Entry> page =
        catalogOf(dir / "library.json", {linkWith(kHashA, {kT1}), linkWith(kHashB, {kT1})});
    page[0].seeders = 7;
    page[0].leechers = 2;
    FakeTrackers trackers;
    trackers.seeders[kT1] = {{kHashA, 3}, {kHashB, 8}};
    library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
    REQUIRE(settle(finder));
    finder.want((dir / "library.json").generic_string(), page);
    CHECK(!finder.asking(kHashA));
    REQUIRE(settle(finder));
    const auto asked = trackers.asked();
    REQUIRE(asked.size() == 1);
    CHECK(asked[0].ids == std::vector<std::string>{kHashB});
    CHECK(finder.get(kHashA).at == 0);
    CHECK(finder.get(kHashB).seeders == 8);
}

namespace {

// A job that waits for its gate, and says it ran, in order.
struct Ran {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> order;
    bool open = false;
    int started = 0;

    library::ImageQueue::Job job(const std::string& name) {
        return [this, name](library::ImagePriority) {
            std::unique_lock<std::mutex> lock(mutex);
            started++;
            changed.notify_all();
            changed.wait(lock, [this] { return open; });
            order.push_back(name);
            changed.notify_all();
        };
    }
    library::ImageQueue::Job quick(const std::string& name) {
        return [this, name](library::ImagePriority) {
            std::lock_guard<std::mutex> lock(mutex);
            order.push_back(name);
            changed.notify_all();
        };
    }
    bool waitStarted(int n) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(2), [&] { return started >= n; });
    }
    bool waitRan(size_t n) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(2), [&] { return order.size() >= n; });
    }
    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            open = true;
        }
        changed.notify_all();
    }
    std::vector<std::string> ran() {
        std::lock_guard<std::mutex> lock(mutex);
        return order;
    }
};

}  // namespace

TEST_CASE("pictures: the game focused first, then the page, then the page after it") {
    using P = library::ImagePriority;
    Ran ran;
    library::ImageQueue queue(1);
    // The one worker is busy: everything after this waits in the queue.
    REQUIRE(queue.push("busy", P::Page, ran.job("busy")));
    REQUIRE(ran.waitStarted(1));
    CHECK(queue.push("ahead1", P::Ahead, ran.quick("ahead1")));
    CHECK(queue.push("page1", P::Page, ran.quick("page1")));
    CHECK(queue.push("page2", P::Page, ran.quick("page2")));
    CHECK(queue.push("now1", P::Now, ran.quick("now1")));
    CHECK(queue.push("page3", P::Page, ran.quick("page3")));
    CHECK(queue.waiting() == 5);

    SUBCASE("in order of priority, and in the order asked within one") {
        ran.release();
        REQUIRE(ran.waitRan(6));
        CHECK(ran.ran() == std::vector<std::string>{"busy", "now1", "page1", "page2", "page3", "ahead1"});
    }
    SUBCASE("asked again higher, it moves up; never down, and its job is the first one") {
        CHECK(!queue.push("page2", P::Now, ran.quick("page2-again")));
        CHECK(queue.isWaiting("page2", P::Now));
        CHECK(!queue.push("now1", P::Ahead, ran.quick("now1-again")));
        CHECK(queue.isWaiting("now1", P::Now));
        CHECK(queue.raise("ahead1", P::Page));
        CHECK(queue.raise("page1", P::Ahead));  // waiting: true, but never lower
        CHECK(queue.isWaiting("page1", P::Page));
        CHECK(!queue.raise("unknown", P::Now));
        CHECK(queue.waiting() == 5);
        ran.release();
        REQUIRE(ran.waitRan(6));
        CHECK(ran.ran() == std::vector<std::string>{"busy", "now1", "page2", "page1", "page3", "ahead1"});
    }
    SUBCASE("the game left: back to its place, or out of the queue") {
        CHECK(queue.prioritize("now1", P::Ahead));
        CHECK(queue.isWaiting("now1", P::Ahead));
        CHECK(queue.drop("page2"));
        CHECK(!queue.drop("page2"));
        CHECK(!queue.drop("busy"));  // running: not waiting
        CHECK(!queue.prioritize("busy", P::Now));
        ran.release();
        REQUIRE(ran.waitRan(5));
        CHECK(ran.ran() == std::vector<std::string>{"busy", "page1", "page3", "ahead1", "now1"});
    }
    SUBCASE("a sheet open: the page after waits; the rest goes on; then it comes") {
        queue.holdAhead(true);
        ran.release();
        REQUIRE(ran.waitRan(5));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(ran.ran() == std::vector<std::string>{"busy", "now1", "page1", "page2", "page3"});
        CHECK(queue.waiting(P::Ahead) == 1);
        // Something new for the game open still goes first.
        CHECK(queue.push("now2", P::Now, ran.quick("now2")));
        REQUIRE(ran.waitRan(6));
        CHECK(queue.waiting(P::Ahead) == 1);
        queue.holdAhead(false);
        REQUIRE(ran.waitRan(7));
        CHECK(ran.ran().back() == "ahead1");
    }
    SUBCASE("cleared: nothing that waited runs") {
        queue.clear();
        CHECK(queue.waiting() == 0);
        ran.release();
        REQUIRE(ran.waitRan(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(ran.ran() == std::vector<std::string>{"busy"});
    }
}

TEST_CASE("pictures: a job is told the priority it ran at, for the log") {
    using P = library::ImagePriority;
    Ran ran;
    std::mutex seenLock;
    std::vector<std::pair<std::string, P>> seen;
    const auto noted = [&](const std::string& name) -> library::ImageQueue::Job {
        return [&, name](P at) {
            {
                std::lock_guard<std::mutex> lock(seenLock);
                seen.push_back({name, at});
            }
            ran.quick(name)(at);
        };
    };
    library::ImageQueue queue(1);
    REQUIRE(queue.push("busy", P::Page, ran.job("busy")));
    REQUIRE(ran.waitStarted(1));
    CHECK(queue.push("cover", P::Page, noted("cover")));
    CHECK(queue.push("next", P::Ahead, noted("next")));
    CHECK(queue.push("shot", P::Page, noted("shot")));
    // Raised for the game focused: it runs, and says it ran, as Now.
    CHECK(queue.raise("shot", P::Now));
    ran.release();
    REQUIRE(ran.waitRan(4));
    std::lock_guard<std::mutex> lock(seenLock);
    REQUIRE(seen.size() == 3);
    CHECK(seen[0] == std::make_pair(std::string("shot"), P::Now));
    CHECK(seen[1] == std::make_pair(std::string("cover"), P::Page));
    CHECK(seen[2] == std::make_pair(std::string("next"), P::Ahead));
    CHECK(std::string(library::nameOf(P::Now)) == "now");
    CHECK(std::string(library::nameOf(P::Page)) == "page");
    CHECK(std::string(library::nameOf(P::Ahead)) == "ahead");
}

TEST_CASE("pictures: the game focused never waits behind covers slow to come") {
    using P = library::ImagePriority;
    Ran slow, fast;
    library::ImageQueue queue(2);  // one worker for anything, one only for Now
    // Covers that hang: the worker for anything takes one, the others wait.
    std::atomic<int> coverOnReserved{-1}, shotOnReserved{-1};
    REQUIRE(queue.push("cover1", P::Page, [&](P at) {
        coverOnReserved = queue.onReserved() ? 1 : 0;
        slow.job("cover1")(at);
    }));
    REQUIRE(slow.waitStarted(1));
    CHECK(coverOnReserved == 0);
    CHECK(queue.push("cover2", P::Page, slow.job("cover2")));
    CHECK(queue.push("ahead1", P::Ahead, slow.job("ahead1")));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    // The worker for Now took none of them.
    CHECK(queue.waiting() == 2);
    CHECK(queue.push("shot1", P::Now, [&](P at) {
        shotOnReserved = queue.onReserved() ? 1 : 0;
        fast.quick("shot1")(at);
    }));
    REQUIRE(fast.waitRan(1));
    CHECK(fast.ran() == std::vector<std::string>{"shot1"});
    // The log can tell: it ran on the worker kept for Now.
    CHECK(shotOnReserved == 1);
    CHECK(!queue.onReserved());  // not a worker at all
    CHECK(queue.waiting() == 2);
    slow.release();
    REQUIRE(slow.waitRan(3));
}

TEST_CASE("pictures: a queue of one worker and none kept for Now takes anything") {
    using P = library::ImagePriority;
    Ran ran;
    library::ImageQueue cards(1, 0);  // as the card's queue
    CHECK(cards.push("ahead", P::Ahead, ran.quick("ahead")));
    REQUIRE(ran.waitRan(1));
    CHECK(cards.push("page", P::Page, ran.quick("page")));
    REQUIRE(ran.waitRan(2));
    CHECK(ran.ran() == std::vector<std::string>{"ahead", "page"});
}

TEST_CASE("pictures: a job that throws does not stop the queue; leaving drops what waits") {
    using P = library::ImagePriority;
    Ran ran;
    {
        library::ImageQueue queue(2);
        CHECK(queue.push("bad", P::Now, [](P) { throw std::runtime_error("made up"); }));
        CHECK(queue.push("good", P::Now, ran.quick("good")));
        REQUIRE(ran.waitRan(1));
        CHECK(ran.ran() == std::vector<std::string>{"good"});
        // Asked for again once done: a new job.
        CHECK(queue.push("good", P::Page, ran.quick("good")));
        REQUIRE(ran.waitRan(2));
    }
    std::atomic<int> runs{0};
    {
        library::ImageQueue queue(1);
        Ran gate;
        queue.push("busy", P::Now, gate.job("busy"));
        REQUIRE(gate.waitStarted(1));
        for (int i = 0; i < 20; i++) queue.push("later" + std::to_string(i), P::Page, [&runs](P) { runs++; });
        std::thread opener([&gate] {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            gate.release();
        });
        opener.join();
        // The destructor drops the 20 before the worker is free again (or a
        // few ran in between): it never hangs and never runs one after.
    }
    const int after = runs.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(runs.load() == after);
}

TEST_CASE("sources: asking while its tracker has not answered; then a value or \"—\"") {
    const fs::path dir = fx::freshDir("equinox-library-sources-asking");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> page =
        catalogOf(dir / "library.json", {linkWith(kHashA, {kT1}), linkWith(kHashB, {}), linkWith(hashOf(6), {kT1})});
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, release = false;
    const library::SourceFinder::Scrape scrape = [&](const std::string&, const std::vector<std::string>& ids,
                                                      std::vector<library::Sources>& out,
                                                      const std::function<bool()>&) {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        changed.notify_all();
        changed.wait(lock, [&] { return release; });
        out.assign(ids.size(), library::Sources{});
        for (size_t i = 0; i < ids.size(); i++)
            if (ids[i] == kHashA) out[i] = {4, 1, 0, 0};
        return true;
    };
    library::SourceFinder finder(store, scrape, std::chrono::milliseconds(0));
    // Not on any page yet: nothing is asked for it.
    REQUIRE(settle(finder));
    CHECK(!finder.asking(kHashA));
    const unsigned before = finder.version();
    finder.want((dir / "library.json").generic_string(), page);
    {
        std::unique_lock<std::mutex> lock(mutex);
        REQUIRE(changed.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
    }
    CHECK(finder.asking(kHashA));
    CHECK(finder.asking(hashOf(6)));
    CHECK(!finder.asking(hashOf(5)));  // not on the page
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    changed.notify_all();
    REQUIRE(settle(finder));
    CHECK(!finder.asking(kHashA));
    CHECK(finder.get(kHashA).seeders == 4);
    // Its tracker did not know it: "—", not "loading" any more.
    CHECK(!finder.asking(hashOf(6)));
    CHECK(finder.get(hashOf(6)).seeders == -1);
    // No tracker: never asked, and not "loading" once the round is over.
    CHECK(!finder.asking(kHashB));
    // The round's end moves the version: what is drawn of the page is read again.
    CHECK(finder.version() != before);
}

TEST_CASE("sources: leaving ends the thread at once, with a request hanging or a pause going on") {
    const fs::path dir = fx::freshDir("equinox-library-sources-leave");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> page =
        catalogOf(dir / "library.json", {linkWith(kHashA, {kT1}), linkWith(kHashB, {kT2})});
    std::atomic<bool> entered{false}, cancelled{false};
    // A tracker that never answers: it only gives up when told to stop.
    const library::SourceFinder::Scrape hang = [&](const std::string&, const std::vector<std::string>&,
                                                    std::vector<library::Sources>&,
                                                    const std::function<bool()>& stop) {
        entered = true;
        while (!stop()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        cancelled = true;
        return false;
    };
    const auto waitFor = [](const std::atomic<bool>& flag) {
        for (int i = 0; i < 400 && !flag.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return flag.load();
    };

    SUBCASE("shutdown, with a request hanging") {
        library::SourceFinder finder(store, hang, std::chrono::milliseconds(0));
        finder.want((dir / "library.json").generic_string(), page);
        REQUIRE(waitFor(entered));
        const auto from = std::chrono::steady_clock::now();
        finder.shutdown();
        CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(1));
        CHECK(cancelled.load());
        CHECK(!finder.asking(kHashA));
        finder.shutdown();  // again: nothing
    }
    SUBCASE("the destructor, with a request hanging") {
        std::chrono::steady_clock::time_point from;
        {
            library::SourceFinder finder(store, hang, std::chrono::milliseconds(0));
            finder.want((dir / "library.json").generic_string(), page);
            REQUIRE(waitFor(entered));
            from = std::chrono::steady_clock::now();
        }
        CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(1));
        CHECK(cancelled.load());
    }
    SUBCASE("shutdown, in the pause between two requests to one tracker") {
        FakeTrackers trackers;
        trackers.seeders[kT1] = {{kHashA, 1}, {kHashB, 1}};
        // Two pages for one tracker, with a long gap: the second waits for it.
        library::SourceFinder finder(store, trackers.scrape(), std::chrono::seconds(30));
        finder.want((dir / "library.json").generic_string(), {page[0]});
        REQUIRE(settle(finder));
        const std::vector<library::Entry> other =
            catalogOf(dir / "other.json", {linkWith(hashOf(11), {kT1})});
        finder.want((dir / "other.json").generic_string(), other);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto from = std::chrono::steady_clock::now();
        finder.shutdown();
        CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(1));
        CHECK(trackers.asked().size() == 1);
    }
}

TEST_CASE("sources: the trackers that know the most games first, udp before http; hosts for the log") {
    std::map<std::string, std::vector<std::string>> requests;
    requests["http://a.test/announce"] = {kHashA, kHashB};
    requests["udp://b.test:80"] = {kHashA};
    requests["udp://c.test:80"] = {kHashA, kHashB};
    requests["http://d.test/announce"] = {kHashB};
    const std::vector<library::Request> order = library::inOrder(requests);
    REQUIRE(order.size() == 4);
    CHECK(order[0].first == "udp://c.test:80");
    CHECK(order[1].first == "http://a.test/announce");
    CHECK(order[2].first == "udp://b.test:80");
    CHECK(order[3].first == "http://d.test/announce");
    CHECK(order[0].second == std::vector<std::string>{kHashA, kHashB});
    CHECK(library::hostOf("udp://tracker.one.test:6969/announce") == "tracker.one.test");
    CHECK(library::hostOf("http://tracker.two.test/announce?key=x") == "tracker.two.test");
    CHECK(library::hostOf("tracker.three.test") == "tracker.three.test");
    CHECK(library::hostOf("http://someone:secret@tracker.four.test/announce") == "tracker.four.test");
    CHECK(library::hostOf("udp://[2001:db8::1]:6969/announce") == "2001:db8::1");
    CHECK(library::hostOf("udp://[2001:db8::1") == "");
}

TEST_CASE("sources: a tracker that did not answer rests; the round says so in the log, hosts only") {
    const fs::path dir = fx::freshDir("equinox-library-sources-rest");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> one = catalogOf(dir / "one.json", {linkWith(kHashA, {kT1, kT2})});
    const std::vector<library::Entry> two = catalogOf(dir / "two.json", {linkWith(kHashB, {kT1, kT2})});
    FakeTrackers trackers;
    trackers.silent.insert(kT2);
    trackers.seeders[kT1][kHashA] = 3;
    trackers.seeders[kT1][kHashB] = 5;
    // Before the finder: it may still log while it is destroyed.
    std::mutex linesLock;
    std::vector<std::string> lines;
    library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
    finder.setLog([&](const std::string& line) {
        std::lock_guard<std::mutex> lock(linesLock);
        lines.push_back(line);
    });

    finder.want((dir / "one.json").generic_string(), one);
    REQUIRE(settle(finder));
    CHECK(finder.get(kHashA).seeders == 3);
    finder.want((dir / "two.json").generic_string(), two);
    REQUIRE(settle(finder));
    CHECK(finder.get(kHashB).seeders == 5);
    // The silent one was asked once, then rested: only the one that answers, the second time.
    size_t toSilent = 0;
    for (const auto& call : trackers.asked()) toSilent += call.tracker == kT2 ? 1 : 0;
    CHECK(toSilent == 1);
    CHECK(trackers.asked().size() == 3);

    std::lock_guard<std::mutex> lock(linesLock);
    std::string all;
    for (const std::string& line : lines) all += line + "|";
    CHECK(all.find("tracker.two.test no answer") != std::string::npos);
    CHECK(all.find("tracker.one.test answered") != std::string::npos);
    CHECK(all.find("1 resting") != std::string::npos);
    CHECK(all.find("round over") != std::string::npos);
    // Hosts only: no scheme, port or path of any tracker.
    CHECK(all.find("udp://") == std::string::npos);
    CHECK(all.find("http://") == std::string::npos);
    CHECK(all.find("/announce") == std::string::npos);
}

TEST_CASE("sources: what an announce learned counts as the game's sources, and stops its \"loading\"") {
    const fs::path dir = fx::freshDir("equinox-library-sources-heard");
    const library::Store store(dir.generic_string());
    FakeTrackers trackers;
    library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
    REQUIRE(settle(finder));
    const unsigned before = finder.version();
    finder.heard(kHashA, {12, 3, -1, 0});
    CHECK(finder.get(kHashA).seeders == 12);
    CHECK(finder.get(kHashA).leechers == 3);
    CHECK(finder.get(kHashA).at > 0);
    CHECK(!finder.asking(kHashA));
    CHECK(finder.version() != before);
    // Nothing said, or not a hash: nothing kept.
    finder.heard(kHashB, {-1, 4, -1, 0});
    CHECK(finder.get(kHashB).at == 0);
    finder.heard("not-a-hash", {5, 0, -1, 0});
    CHECK(finder.get("not-a-hash").at == 0);
    // Saved with the next round that asks anything.
    const std::vector<library::Entry> page = catalogOf(dir / "library.json", {linkWith(hashOf(4), {kT1})});
    finder.want((dir / "library.json").generic_string(), page);
    REQUIRE(settle(finder));
    CHECK(store.sources().at(kHashA).seeders == 12);
}

TEST_CASE("sources: peers alone from an announce; kept with the counts, saved, and the counts still asked") {
    const fs::path dir = fx::freshDir("equinox-library-sources-peers");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> page = catalogOf(dir / "library.json", {linkWith(kHashA, {kT1})});
    FakeTrackers trackers;
    library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
    REQUIRE(settle(finder));
    library::Sources onlyPeers;
    onlyPeers.peers = 20;
    finder.heard(kHashA, onlyPeers);
    CHECK(finder.get(kHashA).peers == 20);
    CHECK(finder.get(kHashA).seeders == -1);
    CHECK(!finder.asking(kHashA));
    // Peers are not counts: the trackers are still asked, and their counts keep the peers.
    CHECK(!library::fresh(finder.get(kHashA), std::time(nullptr)));
    CHECK(finder.get(kHashA).at == 0);
    trackers.seeders[kT1][kHashA] = 6;
    finder.want((dir / "library.json").generic_string(), page);
    REQUIRE(settle(finder));
    CHECK(finder.requests() == 1);
    CHECK(finder.get(kHashA).seeders == 6);
    CHECK(finder.get(kHashA).peers == 20);
    // Saved with the five values, and read back.
    CHECK(store.sources().at(kHashA).peers == 20);
    CHECK(store.sources().at(kHashA).seeders == 6);
    // Counted now: fresh for kSourcesFresh, peers or not; the next visit asks nothing.
    finder.want((dir / "library.json").generic_string(), {});
    finder.want((dir / "library.json").generic_string(), page);
    REQUIRE(settle(finder));
    CHECK(finder.requests() == 1);
    // "0 peers" is a value too: a torrent that looks dead.
    onlyPeers.peers = 0;
    finder.heard(kHashB, onlyPeers);
    CHECK(finder.get(kHashB).peers == 0);
}

TEST_CASE("sources: peers heard and trackers that know nothing: asked once in kSourcesFresh") {
    const fs::path dir = fx::freshDir("equinox-library-sources-peers-fresh");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> page = catalogOf(dir / "library.json", {linkWith(kHashA, {kT1})});
    FakeTrackers trackers;  // answers, knows nothing
    library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
    library::Sources onlyPeers;
    onlyPeers.peers = 7;
    finder.heard(kHashA, onlyPeers);
    finder.want((dir / "library.json").generic_string(), page);
    REQUIRE(settle(finder));
    CHECK(finder.requests() == 1);
    CHECK(finder.get(kHashA).seeders == -1);
    CHECK(finder.get(kHashA).peers == 7);
    finder.want((dir / "library.json").generic_string(), {});
    finder.want((dir / "library.json").generic_string(), page);
    REQUIRE(settle(finder));
    CHECK(finder.requests() == 1);
}

TEST_CASE("sources: counts heard after one tracker answered and before the next are kept") {
    const fs::path dir = fx::freshDir("equinox-library-sources-between");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> page = catalogOf(dir / "library.json", {linkWith(kHashA, {kT1, kT2})});
    library::SourceFinder* self = nullptr;
    int calls = 0;
    const library::SourceFinder::Scrape scrape = [&](const std::string&, const std::vector<std::string>& ids,
                                                      std::vector<library::Sources>& out,
                                                      const std::function<bool()>&) {
        out.assign(ids.size(), library::Sources{});
        out[0].seeders = 3;
        // After the first answer is kept, the announce says more.
        if (++calls == 2 && self) self->heard(kHashA, {50, 1, -1, 0});
        return true;
    };
    library::SourceFinder finder(store, scrape, std::chrono::milliseconds(0));
    self = &finder;
    finder.want((dir / "library.json").generic_string(), page);
    REQUIRE(settle(finder));
    CHECK(calls == 2);
    CHECK(finder.get(kHashA).seeders == 50);
}

TEST_CASE("sources: a file of four values (before the peers) is still read") {
    const fs::path dir = fx::freshDir("equinox-library-sources-four");
    const library::Store store(dir.generic_string());
    fs::create_directories(dir / "cache");
    write(dir / "cache" / "sources.json", "{\"" + kHashA + "\": [3, 1, 0, 1700000000]}");
    const library::SourcesById read = store.sources();
    REQUIRE(read.count(kHashA));
    CHECK(read.at(kHashA).seeders == 3);
    CHECK(read.at(kHashA).peers == -1);
}

TEST_CASE("sources: counts heard while a round runs are not lost when its tracker knew nothing") {
    const fs::path dir = fx::freshDir("equinox-library-sources-meanwhile");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> page = catalogOf(dir / "library.json", {linkWith(kHashA, {kT1})});
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, release = false;
    const library::SourceFinder::Scrape scrape = [&](const std::string&, const std::vector<std::string>& ids,
                                                      std::vector<library::Sources>& out,
                                                      const std::function<bool()>&) {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        changed.notify_all();
        changed.wait(lock, [&] { return release; });
        out.assign(ids.size(), library::Sources{});  // knew none
        return true;
    };
    // Whatever happens below, the scrape lets go, so the finder can be destroyed.
    struct Release {
        std::mutex& mutex;
        std::condition_variable& changed;
        bool& release;
        ~Release() {
            {
                std::lock_guard<std::mutex> lock(mutex);
                release = true;
            }
            changed.notify_all();
        }
    };
    library::SourceFinder finder(store, scrape, std::chrono::milliseconds(0));
    const Release letGo{mutex, changed, release};  // destroyed before the finder
    finder.want((dir / "library.json").generic_string(), page);
    {
        std::unique_lock<std::mutex> lock(mutex);
        REQUIRE(changed.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
    }
    finder.heard(kHashA, {5, 2, -1, 0});
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    changed.notify_all();
    REQUIRE(settle(finder));
    CHECK(finder.get(kHashA).seeders == 5);
}

TEST_CASE("details: one state for the sources and the torrent's prefetch") {
    using F = library::FetchState;
    CHECK(library::combined(F::Busy, F::Ready) == F::Busy);
    CHECK(library::combined(F::Failed, F::Busy) == F::Busy);
    CHECK(library::combined(F::Ready, F::Failed) == F::Ready);
    CHECK(library::combined(F::Unknown, F::Failed) == F::Failed);
    CHECK(library::combined(F::Unknown, F::Unknown) == F::Unknown);
    CHECK(library::combined(F::Ready, F::Unknown) == F::Ready);
}

TEST_CASE("sources: a tracker is asked once in its gap; suspended, nothing goes out") {
    const fs::path dir = fx::freshDir("equinox-library-sources-gap");
    const library::Store store(dir.generic_string());
    const std::vector<library::Entry> one = catalogOf(dir / "one.json", {linkWith(kHashA, {kT1})});
    const std::vector<library::Entry> two = catalogOf(dir / "two.json", {linkWith(kHashB, {kT1})});
    FakeTrackers trackers;
    const auto gap = std::chrono::milliseconds(300);
    library::SourceFinder finder(store, trackers.scrape(), gap);

    finder.want((dir / "one.json").generic_string(), one);
    REQUIRE(settle(finder));
    finder.want((dir / "two.json").generic_string(), two);
    REQUIRE(settle(finder));
    auto asked = trackers.asked();
    REQUIRE(asked.size() == 2);
    CHECK(asked[1].at - asked[0].at >= gap);

    // A stream or a game: the page waits, and goes once they are over.
    finder.suspend();
    const std::vector<library::Entry> three = catalogOf(dir / "three.json", {linkWith(hashOf(3), {kT2})});
    finder.want((dir / "three.json").generic_string(), three);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(finder.requests() == 2);
    CHECK(!finder.idle());
    finder.resume();
    REQUIRE(settle(finder));
    CHECK(finder.requests() == 3);
}

// MARK: Statistics by topic_id (all made up)

TEST_CASE("stats: topic ids, as digits only") {
    CHECK(library::topicOf("123456") == 123456u);
    CHECK(library::topicOf("0000042") == 42u);
    CHECK(library::topicOf("9999999999999999999") == 9999999999999999999ull);
    CHECK(library::topicOf("") == 0u);
    CHECK(library::topicOf("12a") == 0u);
    CHECK(library::topicOf("-5") == 0u);
    CHECK(library::topicOf("12345678901234567890") == 0u);  // 20 digits
}

TEST_CASE("stats: the file read; bad values left out") {
    library::StatsByTopic stats;
    const std::string text = R"({
        "101": {"seeds": 12, "leeches": 3},
        "102": {"seeds": "7", "leeches": 1.0},
        "103": {"seeds": 0},
        "104": {"seeds": -1, "leeches": 4},
        "105": {"seeds": 4294967296, "leeches": 1},
        "106": {"seeds": 2147483648},
        "107": {"seeds": 2147483647, "leeches": 4294967296},
        "108": {"seeds": 1.5},
        "109": {"leeches": 2},
        "abc": {"seeds": 1},
        "110": [1, 2],
        "111": {"seeds": "12345678901"}
    })";
    REQUIRE(library::parseStats(text, stats) == library::Problem::None);
    CHECK(stats.size() == 4);
    CHECK(stats.at(101).seeds == 12);
    CHECK(stats.at(101).leeches == 3);
    CHECK(stats.at(102).seeds == 7);
    CHECK(stats.at(102).leeches == 1);
    CHECK(stats.at(103).seeds == 0);
    CHECK(stats.at(103).leeches == -1);
    CHECK(stats.at(107).seeds == 2147483647);
    CHECK(stats.at(107).leeches == -1);
    CHECK(!stats.count(104));
    CHECK(!stats.count(105));
    CHECK(!stats.count(106));
    CHECK(!stats.count(108));
    CHECK(!stats.count(109));
    CHECK(!stats.count(110));
    CHECK(!stats.count(111));
    CHECK(library::parseStats("not json", stats) == library::Problem::NotJson);
    CHECK(library::parseStats("[1, 2]", stats) == library::Problem::NotList);
    CHECK(stats.empty());
}

TEST_CASE("stats: crossed with the catalog by topic_id; over the catalog's own counts; the rest as before") {
    const fs::path dir = fx::freshDir("equinox-library-stats-apply");
    const std::string text =
        "[{\"title\": \"Jogo A\", \"magnet\": \"" + linkWith(kHashA, {kT1}) +
        "\", \"topic_id\": \"201\", \"seeders\": 1},"
        "{\"title\": \"Jogo B\", \"magnet\": \"" + linkWith(kHashB, {kT1}) + "\", \"topic_id\": 202},"
        "{\"title\": \"Jogo C\", \"magnet\": \"" + linkWith(hashOf(3), {kT1}) + "\", \"topic_id\": \"999\"},"
        "{\"title\": \"Jogo D\", \"magnet\": \"" + linkWith(hashOf(4), {kT1}) + "\", \"topic_id\": \"x1\"}]";
    library::Catalog catalog;
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 4);
    const auto byTitle = [&](const std::string& title) -> library::Entry& {
        for (library::Entry& entry : catalog.entries)
            if (entry.title == title) return entry;
        FAIL("no " << title);
        return catalog.entries[0];
    };
    CHECK(byTitle("Jogo A").topic == 201u);
    CHECK(byTitle("Jogo B").topic == 202u);
    CHECK(byTitle("Jogo D").topic == 0u);
    library::StatsByTopic stats;
    REQUIRE(library::parseStats(R"({"201": {"seeds": 40, "leeches": 2}, "202": {"seeds": 0}})", stats) ==
            library::Problem::None);
    CHECK(library::applyStats(stats, catalog.entries) == 2);
    CHECK(byTitle("Jogo A").seeders == 40);  // the file over the catalog's 1
    CHECK(byTitle("Jogo A").leechers == 2);
    CHECK(byTitle("Jogo B").seeders == 0);
    CHECK(byTitle("Jogo B").leechers == -1);
    CHECK(byTitle("Jogo C").seeders == -1);  // not in the file: the trackers, as before
    CHECK(byTitle("Jogo D").seeders == -1);

    // The file first: a game it gives is never asked of its trackers; one it does not, is.
    const library::Store store(dir.generic_string());
    write(dir / "library.json", text);
    library::Catalog onCard;
    REQUIRE(library::parseFile((dir / "library.json").generic_string(), onCard) == library::Problem::None);
    library::applyStats(stats, onCard.entries);
    FakeTrackers trackers;
    trackers.seeders[kT1][hashOf(3)] = 9;
    library::SourceFinder finder(store, trackers.scrape(), std::chrono::milliseconds(0));
    finder.want((dir / "library.json").generic_string(), onCard.entries);
    REQUIRE(settle(finder));
    const auto asked = trackers.asked();
    REQUIRE(asked.size() == 1);
    std::set<std::string> ids(asked[0].ids.begin(), asked[0].ids.end());
    CHECK(!ids.count(kHashA));
    CHECK(!ids.count(kHashB));
    CHECK(ids.count(hashOf(3)));
    CHECK(finder.get(hashOf(3)).seeders == 9);
}

TEST_CASE("stats: where they come from, how often, and an older copy when the download fails") {
    const fs::path dir = fx::freshDir("equinox-library-stats-load");
    library::Store store(dir.generic_string());
    const std::time_t now = std::time(nullptr);
    int fetches = 0;
    std::string served = R"({"301": {"seeds": 5}})";
    library::Problem answer = library::Problem::None;
    const library::Fetch fetch = [&](const std::string&, const std::string& path) {
        fetches++;
        if (answer != library::Problem::None) return answer;
        write(fs::u8path(path), served);
        return library::Problem::None;
    };

    SUBCASE("no address, no file: nothing") {
        const library::LoadedStats got = library::loadStats(store, false, fetch, now);
        CHECK(got.source == library::Source::None);
        CHECK(got.stats.empty());
        CHECK(fetches == 0);
    }
    SUBCASE("no address: the file beside the catalog") {
        write(dir / "library_stats.json", R"({"302": {"seeds": 8, "leeches": 1}})");
        const library::LoadedStats got = library::loadStats(store, true, fetch, now);
        CHECK(got.source == library::Source::Card);
        CHECK(got.stats.at(302).seeds == 8);
        CHECK(fetches == 0);
    }
    SUBCASE("an address: downloaded once, then the copy for a day; again with an update or a day later") {
        REQUIRE(store.setStatsUrl("https://stats.example.test/stats.json"));
        library::LoadedStats got = library::loadStats(store, false, fetch, now);
        CHECK(got.source == library::Source::Url);
        CHECK(got.stats.at(301).seeds == 5);
        CHECK(fetches == 1);
        served = R"({"301": {"seeds": 6}})";
        got = library::loadStats(store, false, fetch, now + 60);
        CHECK(fetches == 1);
        CHECK(got.stats.at(301).seeds == 5);
        got = library::loadStats(store, true, fetch, now + 60);
        CHECK(fetches == 2);
        CHECK(got.stats.at(301).seeds == 6);
        got = library::loadStats(store, false, fetch, now + library::kStatsEvery + 60);
        CHECK(fetches == 3);

        // A failure keeps the copy, said to be older; one that is not JSON too.
        answer = library::Problem::Network;
        got = library::loadStats(store, true, fetch, now + 120);
        CHECK(got.problem == library::Problem::Network);
        CHECK(got.stale);
        CHECK(got.stats.at(301).seeds == 6);
        answer = library::Problem::None;
        served = "not json";
        got = library::loadStats(store, true, fetch, now + 180);
        CHECK(got.problem == library::Problem::NotJson);
        CHECK(got.stale);
        CHECK(got.stats.at(301).seeds == 6);

        // Another address: the old copy goes, and is never shown for the new one.
        REQUIRE(store.setStatsUrl("https://other.example.test/s.json"));
        CHECK(!fs::exists(fs::u8path(store.statsCacheFile())));
        answer = library::Problem::Network;
        got = library::loadStats(store, false, fetch, now + 240);
        CHECK(got.stats.empty());
        CHECK(!got.stale);
    }
    SUBCASE("too large on the card: left out") {
        write(dir / "library_stats.json", std::string(library::kMaxStatsBytes + 1, ' '));
        const library::LoadedStats got = library::loadStats(store, false, fetch, now);
        CHECK(got.problem == library::Problem::TooLarge);
        CHECK(got.stats.empty());
    }
    SUBCASE("an address that is not one is not kept") {
        CHECK(!store.setStatsUrl("ftp://stats.example.test/x"));
        CHECK(store.statsUrl().empty());
    }
}

TEST_CASE("stats: read in order: other fields skipped, escapes, broken or too deep files refused") {
    library::StatsByTopic stats;
    const std::string text = R"({
        "401": {"seeds": 3, "extra": {"a": [1, {"b": "x\"y"}], "c": null}, "leeches": 2, "ok": true},
        "40\u0032": {"seeds": 9},
        "403": {"seeds": 1e1},
        "404": {"seeds": [5]},
        "note": "made up \ data",
        "405": {"seeds": 6, "seeds": 7}
    })";
    REQUIRE(library::parseStats(text, stats) == library::Problem::None);
    CHECK(stats.at(401).seeds == 3);
    CHECK(stats.at(401).leeches == 2);
    CHECK(!stats.count(402));  // an escaped key is not taken as digits
    CHECK(stats.at(403).seeds == 10);
    CHECK(!stats.count(404));
    CHECK(stats.at(405).seeds == 7);
    REQUIRE(library::parseStats("\xEF\xBB\xBF{\"601\": {\"seeds\": 2}}", stats) == library::Problem::None);
    CHECK(stats.at(601).seeds == 2);
    CHECK(library::parseStats("{}", stats) == library::Problem::None);
    CHECK(stats.empty());
    CHECK(library::parseStats(R"({"401": {"seeds": 3})", stats) == library::Problem::NotJson);  // cut short
    CHECK(stats.empty());
    CHECK(library::parseStats(R"({"401": {"seeds": 3}} trailing)", stats) == library::Problem::NotJson);
    CHECK(library::parseStats("", stats) == library::Problem::NotJson);
    CHECK(library::parseStats(R"("text")", stats) == library::Problem::NotList);
    std::string deep = "{\"1\": ";
    for (int i = 0; i < 40; i++) deep += "[";
    for (int i = 0; i < 40; i++) deep += "]";
    CHECK(library::parseStats(deep + "}", stats) == library::Problem::NotJson);
}

TEST_CASE("stats: an older copy stands in a week at most; a copy dated later than now is not fresh; a cut swap and parts") {
    const fs::path dir = fx::freshDir("equinox-library-stats-age");
    library::Store store(dir.generic_string());
    const std::time_t now = std::time(nullptr);
    int fetches = 0;
    library::Problem answer = library::Problem::None;
    const library::Fetch fetch = [&](const std::string&, const std::string& path) {
        fetches++;
        if (answer != library::Problem::None) return answer;
        write(fs::u8path(path), R"({"501": {"seeds": 4}})");
        return library::Problem::None;
    };
    REQUIRE(store.setStatsUrl("https://stats.example.test/a.json"));
    REQUIRE(library::loadStats(store, false, fetch, now).stats.size() == 1);
    REQUIRE(fetches == 1);

    // The clock was behind when the copy was written: not taken as fresh.
    library::loadStats(store, false, fetch, now - 2 * 24 * 60 * 60);
    CHECK(fetches == 2);

    answer = library::Problem::Network;
    library::LoadedStats got = library::loadStats(store, true, fetch, now + 6 * 24 * 60 * 60);
    CHECK(got.stale);
    CHECK(got.stats.size() == 1);
    got = library::loadStats(store, true, fetch, now + 8 * 24 * 60 * 60);
    CHECK(!got.stale);
    CHECK(got.stats.empty());

    // Cut between the two renames: the copy is under .old, and comes back.
    const fs::path cache = fs::u8path(store.statsCacheFile());
    fs::rename(cache, fs::u8path(store.statsCacheFile() + ".old"));
    write(fs::u8path(store.statsCacheFile() + ".7.part"), "left by a cut download");
    got = library::loadStats(store, false, fetch, now + 60);
    CHECK(fs::exists(cache));
    CHECK(got.stats.size() == 1);
    // What a cut download left goes before the next one.
    got = library::loadStats(store, true, fetch, now + 60);
    CHECK(!fs::exists(fs::u8path(store.statsCacheFile() + ".7.part")));
}

// MARK: info_dict

namespace {

std::string toBase64(const std::string& data) {
    static const char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const size_t left = data.size() - i;
        uint32_t group = static_cast<uint8_t>(data[i]) << 16;
        if (left > 1) group |= static_cast<uint8_t>(data[i + 1]) << 8;
        if (left > 2) group |= static_cast<uint8_t>(data[i + 2]);
        out += kDigits[group >> 18 & 63];
        out += kDigits[group >> 12 & 63];
        out += left > 1 ? kDigits[group >> 6 & 63] : '=';
        out += left > 2 ? kDigits[group & 63] : '=';
    }
    return out;
}

std::string hashHex(const std::string& data) {
    uint8_t hash[20];
    sha1(data.data(), data.size(), hash);
    char hex[41];
    for (int i = 0; i < 20; i++) snprintf(hex + i * 2, 3, "%02x", hash[i]);
    return hex;
}

}  // namespace

TEST_CASE("catalog: an info_dict is kept when it is the magnet's; anything else is refused, the entry stays") {
    const std::string info = fx::infoDict(fx::payload(70000), "listed.bin", 32 * 1024);
    const std::string other = fx::infoDict(fx::payload(70001), "other.bin", 32 * 1024);
    const std::string id = hashHex(info);
    const auto details = [&](const std::string& field) {
        library::Catalog catalog;
        const std::string text = "[" + entry("Listed", id, field) + "]";
        REQUIRE(library::parse(text, catalog) == library::Problem::None);
        REQUIRE(catalog.entries.size() == 1);
        return more(text, catalog.entries[0]);
    };

    const library::Details right = details(", \"info_dict\": \"" + toBase64(info) + "\"");
    CHECK(std::string(right.infoDict.begin(), right.infoDict.end()) == info);
    CHECK_FALSE(right.infoDictRefused);

    const library::Details none = details("");
    CHECK(none.infoDict.empty());
    CHECK_FALSE(none.infoDictRefused);

    for (const std::string& wrong : {
             ", \"info_dict\": \"" + toBase64(other) + "\"",                  // another torrent's
             ", \"info_dict\": \"" + toBase64(info).substr(1) + "\"",         // not base64
             ", \"info_dict\": \"" + toBase64(info) + "!!!!\"",               // not base64
             ", \"info_dict\": \"" + toBase64(info).insert(8, "=") + "===\"", // padding inside
             std::string(", \"info_dict\": 5"),                                 // not text
             std::string(", \"info_dict\": \"\"")}) {
        const library::Details refused = details(wrong);
        CHECK(refused.infoDict.empty());
        CHECK(refused.infoDictRefused);
    }
}

TEST_CASE("catalog: an info_dict without a magnet is ignored, and the details have no magnet") {
    // The info dictionary is checked against the magnet's info hash: without one it is not read.
    const std::string info = fx::infoDict(fx::payload(70002), "unlinked.bin", 32 * 1024);
    const std::string text = R"([{"title": "No magnet", "info_dict": ")" + toBase64(info) + R"("}])";
    const fs::path dir = fx::freshDir("equinox-library-no-magnet");
    const fs::path file = dir / "library.json";
    write(file, text);
    library::Catalog catalog;
    REQUIRE(library::parseFile(file.generic_string(), catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 1);
    CHECK(catalog.entries[0].id.empty());
    library::Details d;
    REQUIRE(library::readDetails(file.generic_string(), catalog.entries[0], d));
    CHECK(d.magnet.empty());
    CHECK(d.infoDict.empty());
    CHECK_FALSE(d.infoDictRefused);
}

TEST_CASE("catalog: an info_dict over the cap is refused; the entry stays") {
    // Past kMaxInfoDict once decoded: never decoded, never hashed.
    const std::string big(library::kMaxInfoDict + 3, 'x');
    library::Catalog catalog;
    const std::string text = "[" + entry("Big", kHashA, ", \"info_dict\": \"" + toBase64(big) + "\"") + "]";
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 1);
    const library::Details d = more(text, catalog.entries[0]);
    CHECK(d.infoDict.empty());
    CHECK(d.infoDictRefused);
}

TEST_CASE("file games: a game only a file lists is an entry, once, in title order; a source that is gone leaves none") {
    library::Catalog catalog;
    REQUIRE(library::parse(R"([{"title": "Zeta", "title_id": "0100AAA000000000"},
                               {"title": "Alpha", "title_id": "0100BBB000001001"}])",
                           catalog) == library::Problem::None);
    const std::vector<std::pair<uint64_t, std::string>> games = {
        {0x0100AAA000000000ull, "Zeta [0100AAA000000000][v0]"},  // in the catalog
        {0x0100BBB000000000ull, "Beta [0100BBB000000000][v0]"},  // its DLC is in the catalog
        {0x0100CCC000000000ull, "[NSP] Mid [0100CCC000000000][v0]"},
    };
    CHECK(library::addFileGames(catalog, games) == 1);
    REQUIRE(catalog.entries.size() == 3);
    CHECK(catalog.entries[0].title == "Alpha");
    CHECK(catalog.entries[1].title == "Mid");  // the tags are taken out
    CHECK(catalog.entries[2].title == "Zeta");
    CHECK(catalog.entries[1].fileOnly);
    CHECK(catalog.entries[1].titleId == 0x0100CCC000000000ull);
    CHECK(catalog.entries[1].id.empty());
    CHECK(library::entryKey(catalog.entries[1]) == "@" + std::to_string(0x0100CCC000000000ull));
    CHECK(catalog.entries[0].rank < catalog.entries[1].rank);
    CHECK_FALSE(catalog.entries[0].fileOnly);

    // Again: the same game is not added twice; without the source it is gone.
    CHECK(library::addFileGames(catalog, games) == 1);
    CHECK(catalog.entries.size() == 3);
    CHECK(library::addFileGames(catalog, {}) == 0);
    CHECK(catalog.entries.size() == 2);
}

TEST_CASE("catalog: latest_version, updates and dlcs are read; a catalog without them still loads") {
    // Versions are titledb's raw numbers: 196608 is 3 * 65536.
    const std::string text = "[" +
        entry("With updates", kHashA,
              ", \"title_id\": \"0100123456789000\", \"latest_version\": 196608,"
              " \"updates\": [{\"version\": 196608, \"date\": \"2026-03-01\"}, {\"version\": 65536}],"
              " \"dlcs\": [{\"title_id\": \"0100123456789001\", \"name\": \"Pack\", \"version\": 65536},"
              "            {\"title_id\": \"0100123456789002\", \"name\": \"Other\"}]") +
        ", " + entry("Old catalog", kHashB, ", \"title_id\": \"0100123456799000\"") + "]";
    library::Catalog catalog;
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 2);
    // The catalog is sorted by title, so the entries are looked up by title, not by position.
    const library::Entry* withUpdates = nullptr;
    const library::Entry* oldCatalog = nullptr;
    for (const library::Entry& e : catalog.entries) {
        if (e.title == "With updates") withUpdates = &e;
        if (e.title == "Old catalog") oldCatalog = &e;
    }
    REQUIRE(withUpdates != nullptr);
    REQUIRE(oldCatalog != nullptr);
    CHECK(withUpdates->latestVersion == 196608);
    CHECK(withUpdates->titleId == 0x0100123456789000ull);
    CHECK(oldCatalog->latestVersion == 0);
    const library::Details d = more(text, *withUpdates);
    REQUIRE(d.updates.size() == 2);
    CHECK(d.updates[0].version == 196608);
    CHECK(d.updates[0].date == "2026-03-01");
    CHECK(d.updates[1].version == 65536);
    CHECK(d.updates[1].date.empty());
    REQUIRE(d.dlcs.size() == 2);
    CHECK(d.dlcs[0].titleId == 0x0100123456789001ull);
    CHECK(d.dlcs[0].name == "Pack");
    CHECK(d.dlcs[0].version == 65536);
    CHECK(d.dlcs[1].version == 0);
    const library::Details oldDetails = more(text, *oldCatalog);
    CHECK(oldDetails.updates.empty());
    CHECK(oldDetails.dlcs.empty());
}

TEST_CASE("catalog: bad versions, dates and DLC ids are left out; the lists are bounded") {
    std::string updates, dlcs;
    for (size_t i = 0; i < library::kMaxUpdates + 5; i++)
        updates += "{\"version\": " + std::to_string(65536 * (i + 1)) + "},";
    for (size_t i = 0; i < library::kMaxDlcs + 5; i++) {
        char id[17];
        std::snprintf(id, sizeof id, "0100123456789%03zx", i + 1);
        dlcs += std::string("{\"title_id\": \"") + id + "\"},";
    }
    const std::string text = "[" +
        entry("Broken", kHashA,
              ", \"latest_version\": -5, \"updates\": [{\"version\": 0}, {\"version\": -1}, \"x\","
              " {\"version\": \"65536\"}, {\"version\": 4294967296}, {\"version\": 131072, \"date\": \"soon\"}],"
              " \"dlcs\": [{\"title_id\": \"xyz\"}, {\"name\": \"no id\"}, \"x\"]") +
        ", " + entry("Long", kHashB, ", \"updates\": [" + updates.substr(0, updates.size() - 1) +
                                     "], \"dlcs\": [" + dlcs.substr(0, dlcs.size() - 1) + "]") + "]";
    library::Catalog catalog;
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    REQUIRE(catalog.entries.size() == 2);
    CHECK(catalog.entries[0].latestVersion == 0);
    const library::Details broken = more(text, catalog.entries[0]);
    REQUIRE(broken.updates.size() == 1);
    CHECK(broken.updates[0].version == 131072);
    CHECK(broken.updates[0].date.empty());
    CHECK(broken.dlcs.empty());
    const library::Details long_ = more(text, catalog.entries[1]);
    CHECK(long_.updates.size() == library::kMaxUpdates);
    CHECK(long_.dlcs.size() == library::kMaxDlcs);
}

TEST_CASE("updates: a pending update is one with a newer version than the console's; nothing else is") {
    library::Entry game;
    game.titleId = 0x0100123456789000ull;
    game.latestVersion = 196608;
    library::InstalledVersions versions;
    CHECK(library::updateAvailable(game, true, versions));  // no update installed
    versions[game.titleId | library::kUpdateBit] = 65536;
    CHECK(library::updateAvailable(game, true, versions));  // an older one is
    versions[game.titleId | library::kUpdateBit] = 196608;
    CHECK_FALSE(library::updateAvailable(game, true, versions));  // up to date
    versions[game.titleId | library::kUpdateBit] = 262144;
    CHECK_FALSE(library::updateAvailable(game, true, versions));  // newer than the catalog knows
    CHECK_FALSE(library::updateAvailable(game, false, versions));  // not installed: nothing to update
    library::Entry none = game;
    none.latestVersion = 0;
    CHECK_FALSE(library::updateAvailable(none, true, versions));  // no version known
    library::Entry noId = game;
    noId.titleId = 0;
    CHECK_FALSE(library::updateAvailable(noId, true, versions));
    // A DLC's id is not the update's: only the game's own update counts.
    library::InstalledVersions dlcOnly{{game.titleId | 0x1000 | 1, 1}};
    CHECK(library::updateAvailable(game, true, dlcOnly));
}

TEST_CASE("arrange: updatesOnly keeps only the games with an update to install") {
    const std::string text = "[" + entry("Alfa", kHashA) + ", " + entry("Beta", kHashB) + "]";
    library::Catalog catalog;
    REQUIRE(library::parse(text, catalog) == library::Problem::None);
    std::vector<library::Mark> marks(2);
    marks[1].update = true;
    library::Query query;
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == std::vector<std::string>{"Alfa", "Beta"});
    query.updatesOnly = true;
    CHECK(library::readsMarks(query));
    CHECK(titles(catalog, library::arrange(catalog, marks, query)) == std::vector<std::string>{"Beta"});
}
