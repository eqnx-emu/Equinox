#include "emu/ThumbSource.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "emu/CoverStore.hpp"
#include "emu/PathUtf8.hpp"

namespace fs = std::filesystem;

namespace emu {

namespace {

constexpr size_t kMaxName = 255;

using UrlOf = std::string (*)(const Console&, ThumbKind, const std::string&);

// The link in a small text file, if it is one.
std::string readLink(const std::string& path) {
    std::ifstream file(fromUtf8(path), std::ios::binary);
    std::string text(kMaxName + 1, '\0');
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(file.gcount()));
    return linkedThumb(text);
}

// A 200 that is not a PNG counts as NotFound.
FetchResult fetchPng(const std::string& url, const std::string& part, DataTransport& transport) {
    const FetchResult result = transport.toFile(url, part);
    return result == FetchResult::Ok && !looksLikePng(part) ? FetchResult::NotFound : result;
}

FetchResult fetchFrom(UrlOf urlOf, const Console& console, ThumbKind kind,
                      const std::vector<std::string>& names, const std::string& part,
                      DataTransport& transport) {
    for (const std::string& name : names) {
        std::error_code ec;
        fs::remove(fromUtf8(part), ec);  // so a link read below is this answer's
        FetchResult result = fetchPng(urlOf(console, kind, name), part, transport);
        if (result == FetchResult::NotFound && urlOf == mirrorUrl) {
            const std::string target = readLink(part);
            if (!target.empty()) result = fetchPng(urlOf(console, kind, target), part, transport);
        }
        if (result != FetchResult::NotFound) return result;
    }
    return FetchResult::NotFound;
}

FetchResult fetchPart(const Console& console, ThumbKind kind, const std::vector<std::string>& names,
                      const std::string& part, DataTransport& transport, ThumbSources& sources) {
    const std::vector<std::string> known{knownThumb(console)};
    const ThumbSources::Key key{console.slug, kind};

    const auto up = sources.libretro.find(key);
    if (up == sources.libretro.end() || up->second) {
        FetchResult result = fetchFrom(thumbUrl, console, kind, names, part, transport);
        if (result == FetchResult::NotFound) {
            if (up != sources.libretro.end()) return result;
            const FetchResult probe =
                fetchFrom(thumbUrl, console, kind, known, part, transport);
            if (probe == FetchResult::Ok || probe == FetchResult::NotFound)
                sources.libretro[key] = probe == FetchResult::Ok;
            if (probe == FetchResult::Ok) return FetchResult::NotFound;
            result = probe == FetchResult::NotFound ? FetchResult::Transient : probe;
        }
        if (result != FetchResult::Transient) return result;
    }

    const FetchResult result = fetchFrom(mirrorUrl, console, kind, names, part, transport);
    if (result != FetchResult::NotFound || sources.mirror.count(key)) return result;
    const FetchResult probe = fetchFrom(mirrorUrl, console, kind, known, part, transport);
    if (probe == FetchResult::Ok) {
        sources.mirror[key] = true;
        return FetchResult::NotFound;
    }
    // Neither can tell: libretro may be back by the next try.
    sources.libretro.erase(key);
    return probe == FetchResult::NotFound ? FetchResult::Transient : probe;
}

}  // namespace

std::string mirrorUrl(const Console& console, ThumbKind kind, const std::string& candidate) {
    std::string repo = console.libretroSystem;
    std::replace(repo.begin(), repo.end(), ' ', '_');
    const std::string url = thumbUrl(console, kind, candidate);
    const size_t name = url.rfind('/');
    const size_t folder = url.rfind('/', name - 1);
    return "https://raw.githubusercontent.com/libretro-thumbnails/" + urlEncode(repo) + "/master" +
           url.substr(folder);
}

std::string knownThumb(const Console& console) {
    if (console.slug == "snes") return "Super Mario World (USA)";
    if (console.slug == "gba") return "Pokemon - Emerald Version (USA, Europe)";
    if (console.slug == "gbc") return "Wario Land 3 (World) (En,Ja)";
    if (console.slug == "gb") return "Tetris (World) (Rev 1)";
    if (console.slug == "nes") return "Super Mario Bros. (World)";
    if (console.slug == "ps1") return "Crash Bandicoot (USA)";
    if (console.slug == "md") return "Sonic The Hedgehog (USA, Europe)";
    if (console.slug == "sms") return "Alex Kidd in Miracle World (USA, Europe)";
    if (console.slug == "gg") return "Sonic The Hedgehog (World) (Rev A)";
    return {};
}

std::string linkedThumb(const std::string& text) {
    const std::string extension = ".png";
    if (text.size() <= extension.size() || text.size() > kMaxName || !text.ends_with(extension))
        return {};
    for (unsigned char c : text)
        if (c < 0x20 || c == '/' || c == '\\') return {};
    return text.substr(0, text.size() - extension.size());
}

FetchResult fetchThumbFile(const Console& console, ThumbKind kind,
                           const std::vector<std::string>& names, const std::string& dest,
                           DataTransport& transport, ThumbSources& sources) {
    std::error_code ec;
    fs::create_directories(fromUtf8(dest).parent_path(), ec);
    const std::string part = dest + ".part";
    FetchResult result = fetchPart(console, kind, names, part, transport, sources);
    // A Game Boy game whose ROM was not looked at (a cover asked for by its title).
    // When the Game Boy servers do not answer, the miss stays a miss.
    if (result == FetchResult::NotFound && console.slug == "gbc") {
        const FetchResult gb = fetchPart(gameBoy(), kind, names, part, transport, sources);
        if (gb != FetchResult::Transient) result = gb;
    }
    if (result == FetchResult::Ok) {
        if (replaceFile(part, dest)) return result;
        result = FetchResult::Disk;
    }
    fs::remove(fromUtf8(part), ec);
    return result;
}

}  // namespace emu
