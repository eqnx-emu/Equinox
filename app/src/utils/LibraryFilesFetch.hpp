//
//  LibraryFilesFetch.hpp
//  Equinox
//
//  Gets the index JSON of a file source over HTTP(S), and keeps the last good
//  copy so the library still shows its files when the server is away. The
//  parsing is LibraryFiles.hpp; the install is library_files_runner.hpp.
//

#pragma once

#include <atomic>
#include <string>

namespace library::files {

// The index at `url` as its JSON text, at most kMaxIndexBytes. `cancel` stops
// it. On failure `error` is a short reason with no address in it.
bool fetchIndex(const std::string& url, std::string& json, std::string& error,
                const std::atomic<bool>* cancel = nullptr);

// The last good copy of an index: <folder>/cache/files/<cacheName(url)>.json.
bool readIndexCache(const std::string& folder, const std::string& url, std::string& json);
// Written to a .tmp beside it and renamed over it, so a cut-off write never
// leaves half an index.
bool writeIndexCache(const std::string& folder, const std::string& url, const std::string& json);

// The JSON of the index at `url`: from its address when `fetch` (and kept as the
// cache once it answers), else, or when that fails, from the cache. `fresh` is
// true only when the address answered in this call.
bool loadIndex(const std::string& folder, const std::string& url, bool fetch, const std::atomic<bool>* stop,
               std::string& json, bool* fresh = nullptr);

}  // namespace library::files
