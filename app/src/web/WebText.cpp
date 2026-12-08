//
//  WebText.cpp
//  Equinox
//

#include "WebText.hpp"

namespace web {

const char* keyName(char32_t glyph) {
    // As borealis draws them (Hint::getKeyIcon).
    switch (glyph) {
    case 0xE0E0: return "A";
    case 0xE0E1: return "B";
    case 0xE0E2: return "X";
    case 0xE0E3: return "Y";
    case 0xE0E4: return "L";
    case 0xE0E5: return "R";
    case 0xE0E6: return "ZL";
    case 0xE0E7: return "ZR";
    case 0xE0EB: return "\u2191";  // up
    case 0xE0EC: return "\u2193";  // down
    case 0xE0ED: return "\u2190";  // left
    case 0xE0EE: return "\u2192";  // right
    case 0xE0EF: return "+";
    case 0xE0F0: return "\u2212";  // minus
    case 0xE104: return "L3";
    case 0xE105: return "R3";
    default: return "";
    }
}

std::string readableKeys(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); i++) {
        const unsigned char c = (unsigned char)text[i];
        // U+E000-U+F8FF is EE 80 80 - EF A3 BF in UTF-8.
        if ((c == 0xEE || c == 0xEF) && i + 2 < text.size() && ((unsigned char)text[i + 1] & 0xC0) == 0x80 &&
            ((unsigned char)text[i + 2] & 0xC0) == 0x80) {
            const char32_t cp = ((char32_t)(c & 0x0F) << 12) | ((char32_t)(text[i + 1] & 0x3F) << 6) |
                                (char32_t)(text[i + 2] & 0x3F);
            if (cp >= 0xE000 && cp <= 0xF8FF) {
                const char* name = keyName(cp);
                out += "\u27e6";
                out += *name ? name : "?";
                out += "\u27e7";
                i += 2;
                continue;
            }
        }
        out += (char)c;
    }
    return out;
}

}  // namespace web
