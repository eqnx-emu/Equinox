//
//  pc_outbox_runner.hpp
//  Equinox
//
//  The downloads of what a paired Solstice PC sends (utils/PcOutbox.hpp): one
//  task of DlKind::PcFile per file, run by DownloadService like the others,
//  so it waits its turn, pauses for a game or a stream and comes back after a
//  restart. A game goes into its console's folder; a package installs as it
//  comes, through InstallService. PcSavesService asks the PCs for their
//  queues and submits the tasks.
//

#pragma once

#include "PcOutbox.hpp"
#include "download_service.hpp"

#include <string>
#include <vector>

namespace pcoutbox {

// "pcfile:<item id>"; the item's id, or "" when `taskId` is not one.
std::string taskId(const std::string& itemId);
std::string itemIdOf(const std::string& taskId);

// The task of `item`, reached at `addresses` (the PC's, best first).
emu::DlTask task(const Item& item, const std::vector<std::string>& addresses);

// The consoles of ours the PC may send games of.
std::vector<Target> targets();

// The user cancelled item `id` in Downloads while it did not run: a package's
// install, begun before, goes too.
void cancelled(const std::string& id);

// DownloadService's runner of DlKind::PcFile (its worker thread).
emu::DlResult run(const emu::DlTask& task, DlContext& context);

}  // namespace pcoutbox
