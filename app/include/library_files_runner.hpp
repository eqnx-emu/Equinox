//
//  library_files_runner.hpp
//  Equinox
//
//  The downloads of the packages an index address the user added
//  (utils/LibraryFiles.hpp): one task of DlKind::LibraryFile per file, run by
//  DownloadService like the others, so it waits its turn, pauses for a game or
//  a stream and comes back after a restart. A package installs as it comes,
//  through InstallService, read from the address with HTTP Range requests.
//  The install path is the one of the PC's packages (pc_outbox_runner.cpp).
//

#pragma once

#include "LibraryFiles.hpp"
#include "download_service.hpp"

#include <string>

namespace library::files {

// "libfile:<cacheName(url)>"; the same file has the same task.
std::string taskId(const std::string& url);

// The task of `file`, with its address (the credentials are kept in its
// params, never shown or logged).
emu::DlTask task(const IndexFile& file);

// The user cancelled the file at `url` in Downloads while it did not run: a
// package's install, begun before, goes too.
void cancelled(const std::string& url);

// DownloadService's runner of DlKind::LibraryFile (its worker thread).
emu::DlResult run(const emu::DlTask& task, DlContext& context);

}  // namespace library::files
