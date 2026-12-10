// Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
// GPL-3.0): discardSavedInstall of src/install/system_cleanup.cpp.
// Changed by Equinox: the namespace; the scan and removal of every orphan on the
// console were left out; a journal that cannot be reopened no longer stops the
// cleanup, the ledger of the task is swept instead (see install_backend.hpp).

#include "install_backend.hpp"
#include "install_journal.hpp"

#include <memory>
#include <string>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace pkg {
namespace {

#ifdef __SWITCH__
bool checkpointTarget(const std::string& state,
                      InstallStorageTarget& target) {
    if (state.size() < 12 || state.compare(0, 4, "NXB1") != 0)
        return false;
    uint64_t storage = 0;
    for (unsigned i = 0; i < 8; ++i)
        storage |= static_cast<uint64_t>(
            static_cast<unsigned char>(state[4 + i])) << (i * 8);
    if (storage == static_cast<uint64_t>(NcmStorageId_SdCard)) {
        target = InstallStorageTarget::SdCard;
        return true;
    }
    if (storage == static_cast<uint64_t>(NcmStorageId_BuiltInUser)) {
        target = InstallStorageTarget::Nand;
        return true;
    }
    return false;
}
#endif

} // namespace

bool discardSavedInstall(const std::string& rootPath,
                         const std::string& taskId,
                         std::string& error) {
    error.clear();
    const std::string path = installJournalPath(rootPath, taskId);
    InstallJournal journal;
    if (loadInstallJournal(path, journal)) {
        InstallStorageTarget target = InstallStorageTarget::SdCard;
        bool known = true;
#ifdef __SWITCH__
        known = checkpointTarget(journal.backendState, target);
#endif
        if (known) {
            std::unique_ptr<InstallBackend> backend =
                createInstallBackend(rootPath, target);
            if (backend->resumePackage(taskId, journal.packageId,
                                       journal.backendState))
                backend->rollbackPackage();
        }
    }
    // What the journal did not reach: placeholders made after its last
    // checkpoint, and a commit cut in the middle.
    if (!sweepInstallLedger(rootPath, taskId, error))
        return false;
    std::string journalError;
    if (!removeInstallJournal(path, &journalError)) {
        // The error that came first stays; the journal's is added after it.
        error = error.empty() ? journalError : error + " " + journalError;
        return false;
    }
    return true;
}

} // namespace pkg
