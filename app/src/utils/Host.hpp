#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct App {
    std::string name;
    int app_id;
};

// What to stream: a height (-1: the screen's), frames per second and kbps.
struct StreamChoice {
    int resolution = 1080;
    int fps = 60;
    int bitrate = 20000;
};

struct Host {
    std::string address;
    std::string remoteAddress;
    std::string hostname;
    std::string mac;
    std::vector<App> favorites;
    // Solstice lowers and raises the bitrate with the network (off by default).
    bool adaptiveBitrate = false;
    // This PC's own choice; without it the global one counts.
    std::optional<StreamChoice> stream;

    [[nodiscard]] std::vector<std::string> connection_addresses() const {
        std::vector<std::string> addresses;
        if (!address.empty())
            addresses.push_back(address);
        if (!remoteAddress.empty() && remoteAddress != address)
            addresses.push_back(remoteAddress);
        return addresses;
    }

    [[nodiscard]] std::string preferred_address() const {
        return !address.empty() ? address : remoteAddress;
    }

    [[nodiscard]] bool has_address(const std::string& value) const {
        return !value.empty() &&
               (address == value || remoteAddress == value);
    }
};

// The choice for the saved PC at `address`, or the global one.
inline StreamChoice stream_choice_for(const std::vector<Host>& hosts, const std::string& address,
                                      const StreamChoice& global) {
    for (const Host& host : hosts)
        if (host.has_address(address))
            return host.stream.value_or(global);
    return global;
}

// Hosts report 00:00:00:00:00:00 when the connection's interface has no MAC
// (VMs, VPNs such as Tailscale): that says nothing about which PC it is.
inline bool known_mac(const std::string& mac) {
    return mac.find_first_not_of("0:-") != std::string::npos;
}

inline bool hosts_match(const Host& lhs, const Host& rhs) {
    if (known_mac(lhs.mac) && known_mac(rhs.mac))
        return lhs.mac == rhs.mac;

    for (const auto& address : lhs.connection_addresses()) {
        if (rhs.has_address(address))
            return true;
    }

    return false;
}

// "a.b.c.d" or "a.b.c.d:port" as a number, a.b.c.d from the top byte down.
inline std::optional<uint32_t> ipv4_of(const std::string& address) {
    uint32_t value = 0;
    int parts = 0;
    size_t at = 0;
    while (parts < 4) {
        size_t end = at;
        while (end < address.size() && end - at < 3 && address[end] >= '0' && address[end] <= '9')
            ++end;
        if (end == at || std::stoi(address.substr(at, end - at)) > 255)
            return std::nullopt;
        value = value << 8 | std::stoi(address.substr(at, end - at));
        ++parts;
        at = end;
        if (parts < 4) {
            if (at >= address.size() || address[at] != '.')
                return std::nullopt;
            ++at;
        }
    }
    if (at != address.size() && address[at] != ':')
        return std::nullopt;
    return value;
}

inline bool is_private_ipv4(uint32_t ip) {
    const uint32_t a = ip >> 24, b = (ip >> 16) & 0xFF;
    return a == 10 || a == 127 || (a == 169 && b == 254) || (a == 192 && b == 168) ||
           (a == 172 && b >= 16 && b <= 31);
}

// Tailscale's addresses (100.64.0.0/10), which carriers use too.
inline bool is_cgnat_ipv4(uint32_t ip) { return (ip >> 22) == (100u << 2 | 1); }

// Typed addresses for away from home: a public or Tailscale IPv4, or a name
// (a Tailscale one, say). A private IPv4 or an IPv6 address is local.
inline bool is_remote_address(const std::string& address) {
    if (address.empty())
        return false;
    if (const auto ip = ipv4_of(address))
        return !is_private_ipv4(*ip);
    const size_t colon = address.find(':');
    return colon == std::string::npos || address.find(':', colon + 1) == std::string::npos;
}

// A PC found on the network comes with this network's public IP as its
// outside address. A saved one the search cannot know stays: a name or a
// Tailscale address, which the person typed.
inline Host with_saved_remote(Host found, const std::vector<Host>& saved) {
    for (const Host& s : saved) {
        if (s.remoteAddress.empty() || !hosts_match(s, found))
            continue;
        const auto ip = ipv4_of(s.remoteAddress);
        if (!ip || is_cgnat_ipv4(*ip))
            found.remoteAddress = s.remoteAddress;
        break;
    }
    return found;
}

// The address the official Tailscale app gave the PC, as its host reports it
// at home, becomes its outside address (with the home address's port). A
// name there stays: the person typed it. An older Tailscale address of this
// PC gives way, since the PC itself tells the current one.
inline std::optional<std::string> tailscale_remote(const Host& host,
                                                   const std::string& tailscale) {
    const auto ip = ipv4_of(tailscale);
    if (!ip || !is_cgnat_ipv4(*ip) || tailscale.find(':') != std::string::npos)
        return std::nullopt;
    if (!host.remoteAddress.empty() && !ipv4_of(host.remoteAddress))
        return std::nullopt;
    const size_t colon = host.address.find(':');
    const bool ipv4Port = colon != std::string::npos && host.address.find(':', colon + 1) == std::string::npos;
    std::string remote = tailscale + (ipv4Port ? host.address.substr(colon) : "");
    if (remote == host.remoteAddress)
        return std::nullopt;
    return remote;
}

// Sets both addresses of the saved PC that matches `host`; an empty one is
// cleared. False, with nothing changed, when no saved PC matches or both
// addresses would be empty.
inline bool set_host_addresses(std::vector<Host>& hosts, const Host& host,
                               const std::string& address,
                               const std::string& remoteAddress) {
    if (address.empty() && remoteAddress.empty())
        return false;
    auto it = std::find_if(hosts.begin(), hosts.end(), [&](const Host& saved) {
        return hosts_match(saved, host);
    });
    if (it == hosts.end())
        return false;
    it->address = address;
    it->remoteAddress = remoteAddress;
    return true;
}

// What a new address answered when asked for its serverinfo.
struct AddressProbe {
    std::string address;
    bool answered = false;
    std::string mac;
};

enum class AddressCheck { Same, OtherPc, NoAnswer };

// Same when every probed address answered with the saved PC's MAC. A
// different MAC anywhere is OtherPc; otherwise a silent address, or one
// without a MAC to compare (the answer's or the saved PC's), is NoAnswer.
inline AddressCheck address_check(const std::string& savedMac,
                                  const std::vector<AddressProbe>& probes) {
    AddressCheck result = AddressCheck::Same;
    for (const AddressProbe& p : probes) {
        if (p.answered && known_mac(p.mac) && known_mac(savedMac) && p.mac != savedMac)
            return AddressCheck::OtherPc;
        if (!p.answered || !known_mac(p.mac) || !known_mac(savedMac))
            result = AddressCheck::NoAnswer;
    }
    return result;
}
