#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "Host.hpp"

namespace {
Host pc(const std::string& mac, const std::string& address, const std::string& remote) {
    Host h;
    h.mac = mac;
    h.address = address;
    h.remoteAddress = remote;
    h.hostname = "PC-" + mac;
    return h;
}
}  // namespace

TEST_CASE("set_host_addresses changes the local address of the PC with that MAC") {
    std::vector<Host> hosts{pc("AA", "192.168.0.10", "home.example.com"), pc("BB", "192.168.0.20", "")};
    CHECK(set_host_addresses(hosts, pc("AA", "", ""), "192.168.0.11", "home.example.com"));
    REQUIRE(hosts.size() == 2);
    CHECK(hosts[0].address == "192.168.0.11");
    CHECK(hosts[0].remoteAddress == "home.example.com");
    CHECK(hosts[0].hostname == "PC-AA");
    CHECK(hosts[1].address == "192.168.0.20");
}

TEST_CASE("set_host_addresses clears the remote address") {
    std::vector<Host> hosts{pc("AA", "192.168.0.10", "home.example.com")};
    CHECK(set_host_addresses(hosts, hosts[0], "192.168.0.10", ""));
    CHECK(hosts[0].remoteAddress.empty());
}

TEST_CASE("set_host_addresses: another PC's address does not create a duplicate") {
    std::vector<Host> hosts{pc("AA", "192.168.0.10", ""), pc("BB", "192.168.0.20", "")};
    CHECK(set_host_addresses(hosts, hosts[0], "192.168.0.20", ""));
    REQUIRE(hosts.size() == 2);
    CHECK(hosts[0].mac == "AA");
    CHECK(hosts[0].address == "192.168.0.20");
    CHECK(hosts[1].mac == "BB");
}

TEST_CASE("set_host_addresses refuses no address at all, or an unknown PC") {
    std::vector<Host> hosts{pc("AA", "192.168.0.10", "home.example.com")};
    CHECK_FALSE(set_host_addresses(hosts, hosts[0], "", ""));
    CHECK(hosts[0].address == "192.168.0.10");
    CHECK_FALSE(set_host_addresses(hosts, pc("CC", "", ""), "10.0.0.1", ""));
    CHECK(hosts.size() == 1);
}

TEST_CASE("set_host_addresses keeps only a remote address") {
    std::vector<Host> hosts{pc("AA", "192.168.0.10", "")};
    CHECK(set_host_addresses(hosts, hosts[0], "", "home.example.com"));
    CHECK(hosts[0].address.empty());
    CHECK(hosts[0].preferred_address() == "home.example.com");
}

TEST_CASE("ipv4_of reads an address with or without a port") {
    CHECK(ipv4_of("192.168.0.10") == 0xC0A8000Au);
    CHECK(ipv4_of("100.101.102.103:47989") == 0x64656667u);
    CHECK_FALSE(ipv4_of("gaming-pc"));
    CHECK_FALSE(ipv4_of("192.168.0"));
    CHECK_FALSE(ipv4_of("192.168.0.256"));
    CHECK_FALSE(ipv4_of("192.168.0.10x"));
    CHECK_FALSE(ipv4_of("fe80::1"));
}

TEST_CASE("is_remote_address: public, Tailscale and names are for away from home") {
    CHECK(is_remote_address("203.0.113.7"));
    CHECK(is_remote_address("100.101.102.103"));
    CHECK(is_remote_address("gaming-pc"));
    CHECK(is_remote_address("gaming-pc:47989"));
    CHECK(is_remote_address("pc.tail1234.ts.net"));
    CHECK_FALSE(is_remote_address("192.168.0.10"));
    CHECK_FALSE(is_remote_address("10.0.0.2:47989"));
    CHECK_FALSE(is_remote_address("172.16.5.4"));
    CHECK_FALSE(is_remote_address("fe80::1"));
    CHECK_FALSE(is_remote_address(""));
}

TEST_CASE("with_saved_remote keeps a typed Tailscale address or name of a PC found again") {
    const std::vector<Host> saved{pc("aa", "192.168.0.10", "100.101.102.103"), pc("bb", "192.168.0.11", "gaming-pc")};
    const Host again = with_saved_remote(pc("aa", "192.168.0.20", "203.0.113.7"), saved);
    CHECK(again.address == "192.168.0.20");
    CHECK(again.remoteAddress == "100.101.102.103");
    CHECK(with_saved_remote(pc("bb", "192.168.0.11", "203.0.113.7"), saved).remoteAddress == "gaming-pc");
}

TEST_CASE("with_saved_remote takes the public IP the search found") {
    const std::vector<Host> saved{pc("aa", "192.168.0.10", "198.51.100.1")};
    CHECK(with_saved_remote(pc("aa", "192.168.0.10", "203.0.113.7"), saved).remoteAddress == "203.0.113.7");
    CHECK(with_saved_remote(pc("cc", "192.168.0.12", "203.0.113.7"), saved).remoteAddress == "203.0.113.7");
}

TEST_CASE("address_check: same MAC saves, another MAC or no answer asks") {
    CHECK(address_check("AA", {}) == AddressCheck::Same);  // nothing new to check
    CHECK(address_check("AA", {{"192.168.0.11", true, "AA"}}) == AddressCheck::Same);
    CHECK(address_check("AA", {{"192.168.0.11", true, "BB"}}) == AddressCheck::OtherPc);
    CHECK(address_check("AA", {{"192.168.0.11", false, ""}}) == AddressCheck::NoAnswer);
    CHECK(address_check("AA", {{"192.168.0.11", true, ""}}) == AddressCheck::NoAnswer);  // no MAC to compare
    // Another PC wins over no answer: it is the stronger warning.
    CHECK(address_check("AA", {{"192.168.0.11", false, ""}, {"home.example.com", true, "BB"}}) ==
          AddressCheck::OtherPc);
    CHECK(address_check("AA", {{"192.168.0.11", true, "AA"}, {"home.example.com", false, ""}}) ==
          AddressCheck::NoAnswer);
}

TEST_CASE("address_check: a PC saved without a MAC is asked about, not called another PC") {
    CHECK(address_check("", {{"192.168.0.11", true, "AA"}}) == AddressCheck::NoAnswer);
    CHECK(address_check("", {{"192.168.0.11", false, ""}}) == AddressCheck::NoAnswer);
}

TEST_CASE("stream_choice_for: a PC's own choice, else the global one") {
    const StreamChoice global{1080, 60, 20000};
    std::vector<Host> hosts{pc("AA", "192.168.0.10", "home.example.com"), pc("BB", "192.168.0.20", "")};
    hosts[0].stream = StreamChoice{720, 40, 8000};

    for (const std::string address : {"192.168.0.10", "home.example.com"}) {
        const StreamChoice own = stream_choice_for(hosts, address, global);
        CHECK(own.resolution == 720);
        CHECK(own.fps == 40);
        CHECK(own.bitrate == 8000);
    }
    CHECK(stream_choice_for(hosts, "192.168.0.20", global).bitrate == 20000);  // no own choice
    CHECK(stream_choice_for(hosts, "192.168.0.99", global).resolution == 1080);  // not saved
}

TEST_CASE("a zeroed MAC, as over Tailscale, does not tell PCs apart") {
    const std::string zero = "00:00:00:00:00:00";
    CHECK_FALSE(known_mac(zero));
    CHECK_FALSE(known_mac(""));
    CHECK(known_mac("30:9c:23:02:e9:f7"));
    // The PC saved at home answers over Tailscale with no MAC: still that PC.
    CHECK(hosts_match(pc("30:9c:23:02:e9:f7", "192.168.0.10", "100.101.102.103"),
                      pc(zero, "100.101.102.103", "")));
    // Two PCs without a MAC are told apart by address.
    CHECK_FALSE(hosts_match(pc(zero, "192.168.0.10", ""), pc(zero, "192.168.0.20", "")));
    CHECK(address_check("AA", {{"100.101.102.103", true, zero}}) == AddressCheck::NoAnswer);
}

TEST_CASE("tailscale_remote takes the PC's Tailscale address for away from home") {
    // Nothing, or the public IP a search found, gives way.
    CHECK(tailscale_remote(pc("AA", "192.168.0.10", ""), "100.101.102.103") == "100.101.102.103");
    CHECK(tailscale_remote(pc("AA", "192.168.0.10", "203.0.113.7"), "100.101.102.103") == "100.101.102.103");
    // An older Tailscale address of the PC is replaced.
    CHECK(tailscale_remote(pc("AA", "192.168.0.10", "100.64.0.9"), "100.101.102.103") == "100.101.102.103");
    // The home address's port comes along.
    CHECK(tailscale_remote(pc("AA", "192.168.0.10:48000", ""), "100.101.102.103") == "100.101.102.103:48000");
}

TEST_CASE("tailscale_remote keeps a typed name and refuses other addresses") {
    CHECK_FALSE(tailscale_remote(pc("AA", "192.168.0.10", "my-pc.tailnet.ts.net"), "100.101.102.103"));
    CHECK_FALSE(tailscale_remote(pc("AA", "192.168.0.10", "100.101.102.103"), "100.101.102.103"));
    CHECK_FALSE(tailscale_remote(pc("AA", "192.168.0.10:48000", "100.101.102.103:48000"), "100.101.102.103"));
    CHECK_FALSE(tailscale_remote(pc("AA", "192.168.0.10", ""), "192.168.0.10"));
    CHECK_FALSE(tailscale_remote(pc("AA", "192.168.0.10", ""), "8.8.8.8"));
    CHECK_FALSE(tailscale_remote(pc("AA", "192.168.0.10", ""), "100.101.102.103:1"));
    CHECK_FALSE(tailscale_remote(pc("AA", "192.168.0.10", ""), ""));
}

TEST_CASE("at home the local address is tried before the Tailscale one") {
    // The order connect() and wake-up try them in, one after the other.
    Host home = pc("AA", "192.168.0.10:48000", "");
    home.remoteAddress = tailscale_remote(home, "100.101.102.103").value();
    CHECK(home.connection_addresses() == std::vector<std::string>{"192.168.0.10:48000", "100.101.102.103:48000"});
    CHECK(home.preferred_address() == "192.168.0.10:48000");
    // Found again by the search with a new local address: still first.
    const Host again = with_saved_remote(pc("AA", "192.168.0.20", "203.0.113.7"), {home});
    CHECK(again.connection_addresses() == std::vector<std::string>{"192.168.0.20", "100.101.102.103:48000"});
    // Only a PC with no local address goes straight to Tailscale.
    CHECK(pc("AA", "", "100.101.102.103").connection_addresses() == std::vector<std::string>{"100.101.102.103"});
}
