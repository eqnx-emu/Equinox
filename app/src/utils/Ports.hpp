// Games ported to the Switch, from the Homebrew App Store (hb-app.store).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "HttpDownload.hpp"

namespace ports {

// The card, with this app's own files in equinox/ports. Off the Switch (the
// unit tests), a folder next to where the test runs stands in for it.
#if defined(PLATFORM_SWITCH)
constexpr const char* kCard = "sdmc:";
#else
constexpr const char* kCard = "equinox-data/card";
#endif

// A port that this app offers: see PortList.cpp.
struct Port {
    const char* id;  // "name" in the catalog
    const char* title;
    const char* license;
    // The game whose files the player has to bring, or null for a port that is
    // ready to play; which files ("" for all of them) and where they go.
    const char* game = nullptr;
    const char* files = nullptr;
    const char* folder = nullptr;
    // Opened instead of the catalog's "binary".
    const char* program = nullptr;
};

const std::vector<Port>& all();
const Port* find(const std::string& id);
// Those with anything of theirs in equinox/ports.
std::vector<const Port*> known(const std::string& card = kCard);

// What the catalog says about a port now.
struct Package {
    std::string id, version, md5, program;
    uint64_t download = 0, unpacked = 0;  // bytes
    std::string about;
    uint64_t downloads = 0;  // how many times, by everyone
};

extern const char* const kCatalogUrl;
std::string imageUrl(const std::string& id);
std::string imagePath(const std::string& id);
// Only the ports above. Empty when the text is not the catalog.
std::map<std::string, Package> parseCatalog(const std::string& json);
// A download task's params: "part" says which unfinished file is its own.
std::string toJson(const Package& package);
std::optional<Package> parsePackage(const std::string& json);

// Whether a package may write there: in switch/, but not over this app.
bool allowed(const std::string& path);

struct File {
    char mode;  // the manifest's letter, see parseManifest
    std::string path;
    uint32_t crc = 0;
};

// The files a package installs, from its manifest.install: U is replaced by an
// update and removed with the port, E is replaced but stays, G is written only
// when missing. Nothing when a path is not allowed or there is no file.
std::optional<std::vector<File>> parseManifest(const std::string& text);

struct Installed {
    std::string version, program;
    std::vector<File> files;
};

std::optional<Installed> installed(const std::string& id, const std::string& card = kCard);

enum class Error { None, Network, Disk, Damaged, Refused, Cancelled };

struct Result {
    Error error = Error::None;
    long httpStatus = 0;  // Network: the status the server answered with, 0 for none
};

// Downloads, checks and unpacks the port beside the one in place, then swaps
// them. A failure leaves what was installed as it was. A network failure, a full
// card or a stop (the Progress callback returned false) keeps the download for
// the next attempt. A file the player or the game changed, or put there, stays.
Result install(const Package& package, const Progress& progress, const std::string& card = kCard);
// The half of install() after the download.
Error place(const Package& package, const Progress& progress, const std::string& card = kCard);
std::string partPath(const std::string& id, const std::string& card = kCard);
// Removes what a stopped install kept.
void discard(const std::string& id, const std::string& card = kCard);
// Finishes the swaps an exit cut short and removes what was only half unpacked.
void recover(const std::string& card = kCard);
// Deletes the files the install wrote, unless they changed since.
bool remove(const std::string& id, const std::string& card = kCard);

}  // namespace ports
