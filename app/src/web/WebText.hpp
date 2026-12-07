//
//  WebText.hpp
//  Equinox
//
//  The console writes its buttons with glyphs of the Switch's system font
//  (private use area, U+E000-U+F8FF), which a browser does not have. For the
//  page, each becomes its name between ⟦ and ⟧ ("⟦A⟧"),
//  which the page draws as a key; one it does not know becomes "⟦?⟧".
//

#pragma once

#include <string>

namespace web {

// The name of a button glyph ("A", "ZL", "↑"...), or empty when unknown.
const char* keyName(char32_t glyph);
// `text` (UTF-8) with every private-use glyph as "⟦name⟧".
std::string readableKeys(const std::string& text);

}  // namespace web
