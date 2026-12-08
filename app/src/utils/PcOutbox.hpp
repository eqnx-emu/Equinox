//
//  PcOutbox.hpp
//  Equinox
//
//  Files a paired Solstice PC sends to this console: games for the emulated
//  consoles, which land in their folder, and Switch packages (.nsp, .nsz),
//  which install as they come. The PC keeps a queue per console; Equinox asks
//  for it now and then, reads each file in parts by its id and says how it
//  ended. Borealis-free like PcSaves.hpp: the requests go through its Link.
//
//  A game's file is checked against the sha256 the PC gave. A package is not
//  hashed by the PC: its own hashes are checked as it installs, and the PC
//  refuses (412) a file that changed after it was queued.
//

#pragma once

#include "PcSaves.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pcoutbox {

// What one read asks for at most; the PC may give less.
constexpr uint64_t kChunk = 4 * 1024 * 1024;

struct Item {
    std::string id;  // 16 hex digits
    std::string name;  // the file's name, no folders
    uint64_t size = 0;
    std::string kind;  // "rom" or "package"
    std::string console;  // a slug of ours, or "switch" for a package
    std::string sha256;  // games only
    bool package() const { return kind == "package"; }
};

// A console the PC may send games of: what it shows and the names it takes.
struct Target {
    std::string slug, name;
    std::vector<std::string> extensions;  // ".sfc"
};

bool validId(const std::string& id);
// A plain file name the card and the PC both take.
bool validName(const std::string& name);
// The items of a GET outbox, without the ones that make no sense (a bad id or
// name, a game without a hash or for no console of ours, a package that is
// not .nsp or .nsz).
std::vector<Item> parseItems(const std::string& body, const std::vector<Target>& targets);
// The body of POST outbox/consoles: "slug\tname\t.ext1,.ext2" per line.
std::string consolesBody(const std::vector<Target>& targets);

enum class Fetch {
    Done,
    Changed,      // 412: the file changed on the PC after it was queued
    Gone,         // 404: the PC no longer has it for us
    Busy,         // 503: the PC streams
    Unreachable,  // no answer
    Failed,       // any other answer (5xx...), a short reply or a wrong file: the PC's side
    Disk,         // the card: the part could not be written here
    Cancelled,
};
Fetch fetchOf(const pcsaves::Reply& reply);

// What a run does after a fetch. Only Disk pauses the downloads (the card is
// full or broken). A PC that is away or busy (503, no answer) is waited for
// (Wait) without limit; the PC's errors are tried again (Retry), and after
// kTries of those the item fails and the PC hears of it. 412 (Changed) is
// final for that id: the PC queues the file again under a new id.
constexpr int kTries = 3;
enum class Next { Go, Wait, Retry, GiveUp, Pause, Drop, Stop };
// `failures`: the runs of this task that already ended in Retry (the runner
// returns DlResult::Transient for Retry only, DlResult::Later for Wait).
Next nextAfter(Fetch fetch, int failures);

// Up to `kChunk` bytes of item `id` from `offset`. `out` is the data; a 200
// whose whole size is not `size` is Changed.
Fetch read(pcsaves::Link& link, const std::string& id, uint64_t offset, uint64_t size, std::string& out);

// Brings item `id` into `part`, going on from what `part` already holds, then
// checks it against `sha256`. A part that does not match is removed. The
// check stops with `cancel` too (Cancelled; the part stays).
// progress(done) after each read. *bytes: what this call read from the PC.
Fetch fetch(pcsaves::Link& link, const std::string& id, uint64_t size, const std::string& sha256,
            const std::string& part, const std::atomic<bool>* cancel,
            const std::function<void(uint64_t)>& progress = nullptr, uint64_t* bytes = nullptr);

// The bytes of a package still to install when an earlier run installed
// `installed` of its `size`: what the card needs free.
uint64_t leftToInstall(uint64_t size, uint64_t installed);

// How a PC answered the check for what it sends, and when it is asked again
// (`now` in seconds): an old Solstice or a plain Sunshine has no outbox and an
// offline PC does not answer, so neither is asked every minute.
enum class Probe { Outbox, NoOutbox, Offline, Busy };
constexpr int64_t kNoOutboxWait = 30 * 60;
constexpr int64_t kOfflineWait = 5 * 60;
int64_t askAgainAt(Probe probe, int64_t now);

// POST outbox/done: the item leaves our queue on the PC.
pcsaves::Outcome report(pcsaves::Link& link, const std::string& id, bool ok, const std::string& message);

// Where a game being read waits: beside its final place, with the id so two
// sends of one name do not mix.
std::string partPath(const std::string& romsDir, const std::string& name, const std::string& id);

}  // namespace pcoutbox
