//
//  add_host_tab.cpp
//  Moonlight
//
//  Created by XITRIX on 26.05.2021.
//

#include "add_host_tab.hpp"
#include "helper.hpp"
#include "home_view.hpp"
#include <algorithm>
#include <memory>
#include <chrono>
#include <random>

using namespace brls;
using namespace brls::literals;

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif


namespace {
std::string strip_ipv4_port(const std::string& address) {
    const auto firstColon = address.find(':');
    if (firstColon == std::string::npos) {
        return address;
    }

    if (address.find(':', firstColon + 1) != std::string::npos) {
        return address;
    }

    return address.substr(0, firstColon);
}

bool is_private_ipv4(const in_addr& address) {
    const uint32_t value = ntohl(address.s_addr);
    const uint8_t a = (value >> 24) & 0xFF;
    const uint8_t b = (value >> 16) & 0xFF;

    return a == 10 || a == 127 || (a == 169 && b == 254) ||
           (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31);
}

bool should_store_manual_address_as_remote(const std::string& address) {
    const auto hostPart = strip_ipv4_port(address);
    if (hostPart.empty()) {
        return false;
    }

    in_addr parsed{};
    if (inet_pton(AF_INET, hostPart.c_str(), &parsed) != 1) {
        return false;
    }

    return !is_private_ipv4(parsed);
}
}

AddHostTab::AddHostTab() : RoomMenu(true) {
    if (GameStreamClient::can_find_host()) {
        registerAction("add_host/search_refresh"_i18n, ControllerButton::BUTTON_X, [this](View*) {
            findHost();
            return true;
        });
        findHost();
    } else {
        fill();
    }
}

void AddHostTab::fill() {
    std::vector<RoomItem> items;
    for (const Host& host : found) {
        const std::string address = host.preferred_address();
        items.push_back({address, {host.hostname, address}, "add_host/connect"_i18n,
                         [this, host] { connectHost(host); }, nullptr, [host, address] {
                             RoomInfo info;
                             info.placeholder = host.hostname;
                             info.facts = address;
                             return info;
                         }});
    }
    items.push_back({"manual", {"add_host/host_ip"_i18n, typed.empty() ? "192.168.1.109:47989" : typed},
                     "add_host/manual"_i18n, [this] { askAddress(); }, nullptr, [this] {
                         RoomInfo info;
                         info.text = !GameStreamClient::can_find_host() ? "add_host/search_error"_i18n
                                     : searching                        ? "add_host/search"_i18n
                                                                        : "";
                         return info;
                     }});
    setItems(std::move(items));
}

void AddHostTab::askAddress() {
    std::shared_ptr<bool> token = alive;
    Application::getImeManager()->openForText(
        [this, token](const std::string& text) {
            if (!*token || text.empty())
                return;
            typed = text;
            fill();
            Host host;
            (should_store_manual_address_as_remote(text) ? host.remoteAddress : host.address) = text;
            connectHost(host);
        },
        "add_host/host_ip"_i18n, "192.168.1.109:47989", 255, typed, 0);
}

void AddHostTab::findHost() {
    stopSearchHost();
    const uint64_t generation = searchGeneration;
    found.clear();
    searching = true;
    fill();
    // Called once per PC found. No token: the destructor cancels the search,
    // and find_hosts drops every answer from a cancelled search.
    GameStreamClient::find_hosts(
        [this, generation](const GSResult<std::vector<Host>>& result) {
            if (generation != searchGeneration) {
                return;
            }

            if (result.isSuccess()) {
                for (const Host& host : result.value()) {
                    const std::string address = host.preferred_address();
                    if (!address.empty() && std::none_of(found.begin(), found.end(), [&](const Host& other) {
                            return other.preferred_address() == address;
                        }))
                        found.push_back(host);
                }
            } else {
                searching = false;
                showError(result.error(), [] {});
            }
            fill();
        });
}

void AddHostTab::stopSearchHost() {
    searchGeneration++;
    GameStreamClient::cancel_find_hosts();
}

void AddHostTab::connectHost(const Host& host) {
    Dialog* loaderView = createLoadingDialog("add_host/try_connect"_i18n);
    loaderView->open();

    ASYNC_RETAIN
    GameStreamClient::instance().connect(
        host, [ASYNC_TOKEN, loaderView, host](const GSResult<SERVER_DATA>& result) {
            ASYNC_RELEASE
            loaderView->close([this, result, host] {
                if (result.isSuccess()) {
                    Host pairedHost = host;
                    pairedHost.hostname = result.value().hostname;
                    pairedHost.mac = result.value().mac;

                    if (result.value().paired) {
                        showAlert("add_host/paired_error"_i18n, [pairedHost] {
                            Settings::instance().add_host(pairedHost);
                            HomeView::hostAdded();
                        });

                        return;
                    }

                    // random_device is a fixed-seed generator on Switch:
                    // the clock makes each PIN different.
                    std::random_device device;
                    std::seed_seq seed{
                        device(),
                        (unsigned)std::chrono::steady_clock::now()
                            .time_since_epoch()
                            .count(),
                        (unsigned)std::chrono::system_clock::now()
                            .time_since_epoch()
                            .count()};
                    std::mt19937 random(seed);
                    const auto pin = fmt::format(
                        "{:04d}",
                        std::uniform_int_distribution<int>(0, 9999)(random));

                    // Cancel closes the dialog right away; the pending
                    // request is ignored when it ends.
                    auto cancelled = std::make_shared<bool>(false);
                    brls::Dialog* dialog = createLoadingDialog(
                        "add_host/pair_prefix"_i18n + pin +
                            "add_host/pair_postfix"_i18n,
                        [cancelled] {
                            *cancelled = true;
                        });
                    dialog->open();

                    ASYNC_RETAIN
                    GameStreamClient::instance().pair(
                        pairedHost, pin,
                        [ASYNC_TOKEN, pairedHost, dialog,
                         cancelled](const GSResult<bool>& result) {
                            ASYNC_RELEASE
                            if (*cancelled || isDialogClosing(dialog))
                                return;
                            dialog->dismiss([result, pairedHost] {
                                if (result.isSuccess()) {
                                    Settings::instance().add_host(pairedHost);
                                    HomeView::hostAdded();
                                } else {
                                    showError(result.error(), [] {});
                                }
                            });
                        });
                } else {
                    showError(result.error(), [] {});
                }
            });
        });
}

AddHostTab::~AddHostTab() {
    stopSearchHost();
}
