//
//  PcOutbox.cpp
//  Equinox
//

#include "PcOutbox.hpp"

#include "emu/PathUtf8.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace fs = std::filesystem;

namespace pcoutbox {

namespace {

std::string lower(std::string text) {
    for (char& c : text)
        c = (char)std::tolower((unsigned char)c);
    return text;
}

std::string extensionOf(const std::string& name) {
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? std::string() : lower(name.substr(dot));
}

bool hexOf(const std::string& text, size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

bool cancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

uint64_t sizeOf(const fs::path& path) {
    std::error_code ec;
    const uint64_t size = fs::file_size(path, ec);
    return ec ? 0 : size;
}

}  // namespace

bool validId(const std::string& id) { return hexOf(id, 16); }

bool validName(const std::string& name) {
    return name.find('/') == std::string::npos && name[0] != '.' && pcsaves::validPath(name);
}

std::vector<Item> parseItems(const std::string& body, const std::vector<Target>& targets) {
    std::vector<Item> out;
    for (const std::string_view block : pcsaves::blocks(body, "item")) {
        Item item;
        item.id = pcsaves::field(block, "id");
        item.name = pcsaves::field(block, "name");
        const std::string size = pcsaves::field(block, "size");
        item.size = size.empty() ? 0 : std::strtoull(size.c_str(), nullptr, 10);
        item.kind = pcsaves::field(block, "kind");
        item.console = pcsaves::field(block, "console");
        item.sha256 = lower(pcsaves::field(block, "sha256"));
        if (!validId(item.id) || item.name.empty() || !validName(item.name) || item.size == 0)
            continue;
        const std::string ext = extensionOf(item.name);
        if (item.package()) {
            if (item.console != "switch" || (ext != ".nsp" && ext != ".nsz"))
                continue;
        } else if (item.kind == "rom") {
            const auto target = std::find_if(targets.begin(), targets.end(),
                                             [&](const Target& t) { return t.slug == item.console; });
            if (target == targets.end() || !hexOf(item.sha256, 64) ||
                std::find(target->extensions.begin(), target->extensions.end(), ext) == target->extensions.end())
                continue;
        } else {
            continue;
        }
        out.push_back(std::move(item));
    }
    return out;
}

std::string consolesBody(const std::vector<Target>& targets) {
    std::string body;
    for (const Target& target : targets) {
        if (!pcsaves::validConsole(target.slug) || target.name.empty())
            continue;
        std::string name = target.name;
        std::replace(name.begin(), name.end(), '\t', ' ');
        std::replace(name.begin(), name.end(), '\n', ' ');
        body += target.slug + "\t" + name + "\t";
        for (size_t i = 0; i < target.extensions.size(); ++i)
            body += (i ? "," : "") + lower(target.extensions[i]);
        body += "\n";
    }
    return body;
}

Fetch fetchOf(const pcsaves::Reply& reply) {
    // A file's bytes are not XML: only the HTTP status says.
    switch (reply.status) {
    case 0:
        return Fetch::Unreachable;
    case 200:
        return Fetch::Done;
    case 404:
        return Fetch::Gone;
    case 412:
        return Fetch::Changed;
    case 503:
        return Fetch::Busy;
    default:
        return Fetch::Failed;
    }
}

Next nextAfter(Fetch fetch, int failures) {
    switch (fetch) {
    case Fetch::Done:
        return Next::Go;
    case Fetch::Cancelled:
        return Next::Stop;
    case Fetch::Gone:
        return Next::Drop;
    case Fetch::Disk:
        return Next::Pause;
    case Fetch::Changed:
        return Next::GiveUp;
    case Fetch::Busy:
    case Fetch::Unreachable:
        return Next::Retry;  // the PC streams or is away: no blame on the item
    case Fetch::Failed:
        break;
    }
    return failures + 1 >= kTries ? Next::GiveUp : Next::Retry;
}

Fetch read(pcsaves::Link& link, const std::string& id, uint64_t offset, uint64_t size, std::string& out) {
    pcsaves::Reply reply = link.get("outbox/file", "id=" + id + "&offset=" + std::to_string(offset));
    const Fetch fetch = fetchOf(reply);
    out.clear();
    if (fetch != Fetch::Done)
        return fetch;
    if (reply.total != size)
        return Fetch::Changed;
    if (reply.body.empty() || offset + reply.body.size() > size)
        return Fetch::Failed;  // nothing more, yet short; or more than there is
    out = std::move(reply.body);
    return Fetch::Done;
}

Fetch fetch(pcsaves::Link& link, const std::string& id, uint64_t size, const std::string& sha256,
            const std::string& part, const std::atomic<bool>* cancel, const std::function<void(uint64_t)>& progress,
            uint64_t* bytes) {
    const fs::path path = emu::fromUtf8(part);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    uint64_t offset = sizeOf(path);
    if (offset > size) {
        fs::remove(path, ec);
        offset = 0;
    }
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        if (!out)
            return Fetch::Disk;
        std::string data;
        while (offset < size) {
            if (cancelled(cancel))
                return Fetch::Cancelled;
            const Fetch got = read(link, id, offset, size, data);
            if (got != Fetch::Done)
                return got;
            if (!out.write(data.data(), (std::streamsize)data.size()) || !out.flush())
                return Fetch::Disk;  // the card: what was written stays for next time
            offset += data.size();
            if (bytes)
                *bytes += data.size();
            if (progress)
                progress(offset);
        }
    }
    const std::string got = pcsaves::sha256File(part, cancel);
    if (cancelled(cancel))
        return Fetch::Cancelled;  // the whole part stays: checked again next time
    if (got != sha256) {
        fs::remove(path, ec);
        return Fetch::Failed;
    }
    return Fetch::Done;
}

int64_t askAgainAt(Probe probe, int64_t now) {
    switch (probe) {
    case Probe::NoOutbox:
        return now + kNoOutboxWait;
    case Probe::Offline:
        return now + kOfflineWait;
    default:
        return 0;  // at the next check
    }
}

uint64_t leftToInstall(uint64_t size, uint64_t installed) { return installed >= size ? 0 : size - installed; }

pcsaves::Outcome report(pcsaves::Link& link, const std::string& id, bool ok, const std::string& message) {
    std::string query = "id=" + id + "&result=" + (ok ? "ok" : "failed");
    if (!message.empty())
        query += "&msg=" + pcsaves::encode(message);
    return pcsaves::outcomeOf(link.post("outbox/done", query, ""));
}

std::string partPath(const std::string& romsDir, const std::string& name, const std::string& id) {
    return romsDir + "/" + name + ".pc-" + id + ".part";
}

}  // namespace pcoutbox
