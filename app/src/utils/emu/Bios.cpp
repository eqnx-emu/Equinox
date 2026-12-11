#include "emu/Bios.hpp"

#include <cctype>
#include <filesystem>
#include <system_error>

namespace emu {

std::string biosDir(const std::string& root) { return root + "/bios"; }

bool ensureBiosFolder(const std::string& root) {
    namespace fs = std::filesystem;
    const std::string dir = biosDir(root);
    std::error_code ec;
    fs::create_directories(fs::path(dir), ec);
    return fs::is_directory(fs::path(dir), ec);
}

bool hasPsxBios(const std::string& dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::directory_iterator it(fs::path(dir), ec);
    if (ec) return false;
    const fs::directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) return false;
        std::error_code fileEc;
        if (!it->is_regular_file(fileEc)) continue;
        std::string name = it->path().filename().string();
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        // "scph" + at least one character + ".bin"
        if (name.size() >= 9 && name.compare(0, 4, "scph") == 0 &&
            name.compare(name.size() - 4, 4, ".bin") == 0)
            return true;
    }
    return false;
}

}  // namespace emu
