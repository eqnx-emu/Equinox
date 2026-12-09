// Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
// GPL-3.0): src/install/install_backend.hpp.
// Changed by Equinox: the namespace; the benchmark mode and the title footprint and
// removal helpers were removed.

#pragma once

#include "package_stream.hpp"

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pkg {

// Where committed content lands. SD is the historical default; NAND
// (BuiltInUser / eMMC) is the write-ceiling experiment from PERF_PLAN 7.4 —
// eMMC is typically faster than the SD/FS path that caps install at ~16 MB/s.
enum class InstallStorageTarget {
    SdCard,
    Nand,
};

// Safe margin reserved in system memory (BuiltInUser / NAND) to prevent
// Horizon OS panics or NCM allocation failures when partition space is low.
inline constexpr uint64_t kNandSafetyMarginBytes = 512 * 1024 * 1024; // 512 MB

// Bytes a new placeholder of `size` needs free on its storage: the content
// plus, on NAND, the safety margin.
inline uint64_t placeholderSpaceNeed(uint64_t size, bool nand) {
    return size + (nand ? kNandSafetyMarginBytes : 0);
}

// Whether a new placeholder of `size` fits in `freeSpace`, as read from
// ncmContentStorageGetFreeSpaceSize. That figure already leaves out the
// placeholders made before in the same package: CreatePlaceHolder creates the
// file at its full size (Atmosphère ncm: fs::CreateFile(path, size)), so
// adding them again counts them twice.
inline bool placeholderFits(int64_t freeSpace, uint64_t size, bool nand) {
    return freeSpace >= 0 &&
           static_cast<uint64_t>(freeSpace) >= placeholderSpaceNeed(size, nand);
}

// Bytes the .nca entries of a package's PFS0 need as placeholders, leaving
// out the ones `installed` says are there already (or are not installed at
// all). Tickets, certificates and other files take no placeholder. NSZ
// entries (.ncz) are not counted: their real size is only known once each
// one is decoded. Saturates instead of wrapping on absurd headers.
// Whether the PFS0 is an update, read from its ticket's name: a rights id of
// 32 hex digits whose first 16 are the title id, and update title ids end in
// 800. False when there is no ticket or its name cannot be read.
inline bool packageIsUpdate(const std::vector<PackageEntryInfo>& entries) {
    for (const auto& entry : entries) {
        const std::string& name = entry.name;
        if (name.size() != 36)
            continue;
        std::string lowered = name;
        for (char& c : lowered)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lowered.compare(32, 4, ".tik") != 0)
            continue;
        bool hex = true;
        for (size_t i = 0; i < 32; ++i)
            hex = hex && std::isxdigit(static_cast<unsigned char>(lowered[i]));
        if (hex)
            return lowered.compare(13, 3, "800") == 0;
    }
    return false;
}

template <class Installed>
uint64_t packageContentNeed(const std::vector<PackageEntryInfo>& entries,
                            Installed&& installed) {
    uint64_t total = 0;
    for (const auto& entry : entries) {
        const std::string& name = entry.name;
        if (name.size() < 4)
            continue;
        std::string tail = name.substr(name.size() - 4);
        for (char& c : tail)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (tail != ".nca" || installed(name))
            continue;
        total = entry.size > UINT64_MAX - total ? UINT64_MAX : total + entry.size;
    }
    return total;
}

class InstallBackend {
public:
    virtual ~InstallBackend() = default;

    virtual bool beginPackage(const std::string& taskId,
                              const std::string& packageName) = 0;
    // Entries the backend wants dropped before any processing (PERF_PLAN 3.4:
    // delta fragments identified by an early CNMT parse). Default: keep all.
    virtual bool shouldSkipFile(const std::string& name) const {
        (void)name;
        return false;
    }
    // Called once with the PFS0 entries, before any file of a new package:
    // false (with error() set) when its contents cannot fit, so the install
    // stops before the rest is downloaded. Default: no up-front check.
    virtual bool checkPackageSpace(const std::vector<PackageEntryInfo>& entries) {
        (void)entries;
        return true;
    }
    virtual bool beginFile(const std::string& name, uint64_t size) = 0;
    virtual bool setFileSize(uint64_t size) = 0;
    virtual bool writeFile(const uint8_t* data, size_t size) = 0;
    virtual bool endFile() = 0;
    virtual bool commitPackage(bool& alreadyInstalled) = 0;
    virtual void rollbackPackage() = 0;

    // IMPROVEMENT_PLAN F-B: persistent resume of interrupted installs.
    //
    // checkpointPackage() snapshots backend bookkeeping (per-content
    // progress, ncm placeholder ids, the running SHA-256 state) as an opaque
    // blob for the install journal. Must be taken at a package-stream safe
    // point (between writeFile() calls); may flush buffered output so the
    // on-disk state matches the snapshot. Empty = nothing to checkpoint.
    virtual std::string checkpointPackage() { return {}; }

    // Detach from the in-flight package keeping partially written data on
    // disk (files / ncm placeholders) so a later resumePackage() can
    // continue. Backends without resume support fall back to full rollback.
    virtual void suspendPackage() { rollbackPackage(); }

    // Re-attach to a suspended package from a checkpointPackage() blob.
    // Verifies the recorded artifacts still exist and match; on failure any
    // leftover partial data is discarded, the backend stays idle and the
    // caller should fall back to beginPackage(). Streaming then continues
    // with writeFile() from the journaled stream position.
    virtual bool resumePackage(const std::string& taskId,
                               const std::string& packageName,
                               const std::string& state) {
        (void)taskId;
        (void)packageName;
        (void)state;
        return false;
    }

    virtual uint64_t installedBytes() const = 0;
    virtual uint64_t expectedBytes() const = 0;
    virtual const std::string& error() const = 0;

    // Base application id parsed from the package CNMT after the package
    // stream has finished, but before commit. Zero means it is not available.
    // LayeredFS transactions use this to reject an NSP for a different title
    // before any title metadata is committed. Declared last so adding it does
    // not shift the vtable slots of any pre-existing virtual.
    virtual uint64_t packageApplicationId() const { return 0; }

    // F5: free bytes on the install target right now (0 = unknown). Sampled
    // into the install liveness marker so a reboot mid-install can report
    // whether the target was running out of space. Declared last for the
    // same vtable reason as packageApplicationId().
    virtual uint64_t freeSpaceBytes() const { return 0; }
};

std::unique_ptr<InstallBackend> createInstallBackend(
    const std::string& workingRoot,
    InstallStorageTarget target = InstallStorageTarget::SdCard);

// Equinox, tests: the PC backend refuses to write more than this many bytes
// of one package, as a console that fills up does. 0: no limit.
void debugInstallRoom(uint64_t bytes);

// Equinox. What an install created on the console, written ahead: see the
// Switch backend. One file per task, next to its journal.
inline std::string installLedgerPath(const std::string& root,
                                     const std::string& taskId) {
    return root + "/install-ledger-" + taskId + ".bin";
}

// Undoes whatever an interrupted install of this task left on the console,
// with or without a journal. True when nothing of it is left.
bool sweepInstallLedger(const std::string& workingRoot,
                        const std::string& taskId, std::string& error);

// A task's saved install is over: reattaches to its checkpoint and rolls it
// back, sweeps its ledger, and removes its journal. A missing or damaged
// journal is not an error.
bool discardSavedInstall(const std::string& workingRoot,
                         const std::string& taskId, std::string& error);

} // namespace pkg
