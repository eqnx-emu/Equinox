#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "DecodedCache.hpp"

namespace fs = std::filesystem;

namespace {

// Made-up pixels: w x h RGBA, w * h * 4 bytes.
CachedPixels picture(int w, int h) {
    CachedPixels image;
    image.width = w;
    image.height = h;
    image.pixels = std::shared_ptr<unsigned char>(new unsigned char[static_cast<size_t>(w) * h * 4](),
                                                  std::default_delete<unsigned char[]>());
    return image;
}

}  // namespace

TEST_CASE("decoded: kept, found, and the least recently used goes first") {
    DecodedCache cache(100 * 4);  // 100 pixels
    cache.put("a", picture(5, 6));  // 30
    cache.put("b", picture(5, 6));  // 30
    cache.put("c", picture(5, 6));  // 30
    CHECK(cache.count() == 3);
    CHECK(cache.bytes() == 90 * 4);
    // "a" seen again: now the most recent, so "b" is the one that goes.
    CHECK(cache.get("a").pixels);
    cache.put("d", picture(5, 6));
    CHECK(cache.count() == 3);
    CHECK(!cache.get("b").pixels);
    CHECK(cache.get("a").pixels);
    CHECK(cache.get("c").pixels);
    CHECK(cache.get("d").pixels);
    CHECK(cache.bytes() <= cache.budget());
}

TEST_CASE("decoded: the same pixels are handed back, the size with them") {
    DecodedCache cache(1000);
    const CachedPixels put = picture(4, 3);
    cache.put("k", put);
    const CachedPixels got = cache.get("k");
    CHECK(got.pixels.get() == put.pixels.get());
    CHECK(got.width == 4);
    CHECK(got.height == 3);
    CHECK(!cache.get("other").pixels);
}

TEST_CASE("decoded: one larger than the budget, empty, or put again") {
    DecodedCache cache(10 * 4);
    cache.put("big", picture(4, 3));  // 12 pixels > 10
    CHECK(cache.count() == 0);
    cache.put("none", CachedPixels{});
    CHECK(cache.count() == 0);
    cache.put("k", picture(2, 2));
    cache.put("k", picture(3, 3));
    CHECK(cache.count() == 1);
    CHECK(cache.bytes() == 9 * 4);
    CHECK(cache.get("k").width == 3);
    // Put again too large: the old one does not stay either.
    cache.put("k", picture(5, 5));
    CHECK(cache.count() == 0);
    CHECK(cache.bytes() == 0);
}

TEST_CASE("decoded: a picture larger than all the others evicts as many as it needs") {
    DecodedCache cache(100 * 4);
    for (int i = 0; i < 10; i++) cache.put("s" + std::to_string(i), picture(2, 5));  // 10 each: full
    CHECK(cache.count() == 10);
    cache.put("wide", picture(7, 10));  // 70: seven of the oldest go
    CHECK(cache.count() == 4);
    CHECK(cache.get("wide").pixels);
    for (int i = 0; i < 7; i++) CHECK(!cache.get("s" + std::to_string(i)).pixels);
    for (int i = 7; i < 10; i++) CHECK(cache.get("s" + std::to_string(i)).pixels);
}

TEST_CASE("decoded: erase and clear free what they held") {
    DecodedCache cache(1000);
    cache.put("a", picture(2, 2));
    cache.put("b", picture(2, 2));
    cache.erase("a");
    cache.erase("absent");
    CHECK(cache.count() == 1);
    CHECK(cache.bytes() == 16);
    const std::weak_ptr<unsigned char> held = cache.get("b").pixels;
    cache.clear();
    CHECK(cache.count() == 0);
    CHECK(cache.bytes() == 0);
    CHECK(held.expired());
}

TEST_CASE("decoded: the budget of the app's cache is between 16 and 24 MB") {
    CHECK(kDecodedCacheBytes >= 16u * 1024 * 1024);
    CHECK(kDecodedCacheBytes <= 24u * 1024 * 1024);
    CHECK(DecodedCache::shared().budget() == kDecodedCacheBytes);
}

TEST_CASE("decoded: the key reads no file; the stamp changes when the file is written again") {
    CHECK(decodedKey("sdmc:/x/cover.jpg", 386) == decodedKey("sdmc:/x/cover.jpg", 386));
    CHECK(decodedKey("sdmc:/x/cover.jpg", 386) != decodedKey("sdmc:/x/cover.jpg", 579));
    CHECK(decodedKey("sdmc:/x/cover.jpg", 386) != decodedKey("sdmc:/x/other.jpg", 386));
    // No file there: still a key, so a lookup never touches the card.
    CHECK(!decodedKey("sdmc:/absent.jpg", 386).empty());

    const fs::path dir = fs::temp_directory_path() / "equinox-decoded-key";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path file = dir / "cover.jpg";
    {
        std::ofstream out(file, std::ios::binary);
        out << "first";
    }
    const std::string path = file.generic_string();
    const std::string first = fileStamp(path);
    CHECK(!first.empty());
    CHECK(fileStamp(path) == first);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    {
        std::ofstream out(file, std::ios::binary);
        out << "written again, longer";
    }
    CHECK(fileStamp(path) != first);
    CHECK(fileStamp((dir / "absent.jpg").generic_string()).empty());
    fs::remove_all(dir);
}

TEST_CASE("decoded: the stamp is kept with the pixels and handed back") {
    DecodedCache cache(1000);
    CachedPixels image = picture(2, 2);
    image.stamp = "21|1234";
    cache.put("k", image);
    CHECK(cache.get("k").stamp == "21|1234");
}
