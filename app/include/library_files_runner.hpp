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

// "libfile:" and a hash of the source id and the file's name: the same file has
// the same task.
std::string taskId(const std::string& source, const std::string& name);

// The task of `file`. Its params hold the source's id and the file's name and
// size, never the address: a user and password are not written to the queue.
// The address is read again from the source when the task runs.
emu::DlTask task(const IndexFile& file);

// The user cancelled the file in Downloads while it did not run: a package's
// install, begun before, goes too.
void cancelled(const std::string& source, const std::string& name);

// DownloadService's runner of DlKind::LibraryFile (its worker thread).
emu::DlResult run(const emu::DlTask& task, DlContext& context);

}  // namespace library::files
