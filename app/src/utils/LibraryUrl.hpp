//
//  LibraryUrl.hpp
//  Equinox
//
//  The addresses of "My library" (the catalog and its statistics) as the user
//  types them, on the console's keyboard or on the browser page: one check for
//  both, with nothing else to link.
//

#pragma once

#include <cstddef>
#include <string>

namespace library {

constexpr size_t kMaxUrl = 1024;

// http:// or https://, at most kMaxUrl, no spaces or control characters.
bool validUrl(const std::string& url);

// What the user typed, without the spaces and line ends around it, into `url`.
// Empty is fine: it forgets the address. False when it is not a valid URL.
bool typedUrl(const std::string& text, std::string& url);

}  // namespace library
