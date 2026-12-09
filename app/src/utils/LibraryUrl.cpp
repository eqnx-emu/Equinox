//
//  LibraryUrl.cpp
//  Equinox
//

#include "LibraryUrl.hpp"

#include <algorithm>
#include <cctype>

namespace library {

bool validUrl(const std::string& url) {
    if (url.size() > kMaxUrl) return false;
    std::string start = url.substr(0, 8);
    for (char& c : start) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const size_t scheme = start.compare(0, 7, "http://") == 0 ? 7 : start.compare(0, 8, "https://") == 0 ? 8 : 0;
    if (scheme == 0 || url.size() == scheme) return false;
    return std::none_of(url.begin(), url.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return u <= 0x20 || u == 0x7f || c == '"' || c == '<' || c == '>' || c == '\\';
    });
}

bool typedUrl(const std::string& text, std::string& url) {
    const size_t first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    const std::string trimmed = first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
    if (!trimmed.empty() && !validUrl(trimmed)) return false;
    url = trimmed;
    return true;
}

}  // namespace library
