#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "emu/Bios.hpp"

#include <filesystem>
#include <fstream>

#include "doctest/doctest.h"

namespace fs = std::filesystem;

namespace {

// A fresh data root for each test, so the runs do not see each other's files.
std::string freshRoot(const char* name) {
    fs::path root = fs::temp_directory_path() / (std::string("eqx-bios-test-") + name);
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    return root.string();
}

void touch(const std::string& path) { std::ofstream(path) << "x"; }

}  // namespace

TEST_CASE("bios folder lives under the data root") {
    CHECK(emu::biosDir("sdmc:/equinox") == "sdmc:/equinox/bios");
}

TEST_CASE("ensureBiosFolder creates the folder once") {
    const std::string root = freshRoot("create");
    CHECK(emu::ensureBiosFolder(root));
    CHECK(fs::is_directory(emu::biosDir(root)));
    CHECK(emu::ensureBiosFolder(root));
}

TEST_CASE("no BIOS in an empty or missing folder") {
    const std::string root = freshRoot("empty");
    CHECK_FALSE(emu::hasPsxBios(emu::biosDir(root)));
    CHECK_FALSE(emu::hasPsxBios(root + "/missing"));
}

TEST_CASE("a scph*.bin file counts, in any case") {
    const std::string root = freshRoot("found");
    emu::ensureBiosFolder(root);
    touch(emu::biosDir(root) + "/SCPH1001.BIN");
    CHECK(emu::hasPsxBios(emu::biosDir(root)));
}

TEST_CASE("other files do not count as a BIOS") {
    const std::string root = freshRoot("other");
    emu::ensureBiosFolder(root);
    touch(emu::biosDir(root) + "/scph.txt");
    touch(emu::biosDir(root) + "/bios.bin");
    touch(emu::biosDir(root) + "/scph.bin.part");
    fs::create_directories(emu::biosDir(root) + "/scph5501.bin");  // a folder, not a file
    CHECK_FALSE(emu::hasPsxBios(emu::biosDir(root)));
}
