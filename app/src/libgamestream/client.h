/*
 * This file is part of Moonlight Embedded.
 *
 * Copyright (C) 2015-2017 Iwan Timmer
 *
 * Moonlight is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Moonlight is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Moonlight; if not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include "Data.hpp"
#include "Settings.hpp"
#include "http.h"
#include "xml.h"
#include <Limelight.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <functional>
#include <stdbool.h>

#define MIN_SUPPORTED_GFE_VERSION 3
#define MAX_SUPPORTED_GFE_VERSION 7

typedef struct _SERVER_DATA {
    std::string address;
    std::string serverInfoAppVersion;
    std::string serverInfoGfeVersion;
    std::string mac;
    std::string gpuType;
    bool paired;
    bool supports4K;
    int currentGame;
    int serverMajorVersion;
    std::string gsVersion;
    std::string hostname;
    SERVER_INFORMATION serverInfo;
    unsigned short httpPort;
    unsigned short httpsPort;
    bool isSunshine();

    _SERVER_DATA() = default;
    // serverInfo points into the strings above: a copy must point at its
    // own, not at the original's (which may be gone).
    _SERVER_DATA(const _SERVER_DATA& other) { *this = other; }
    _SERVER_DATA& operator=(const _SERVER_DATA& other);
} SERVER_DATA, *PSERVER_DATA;

void gs_set_error(std::string error);
std::string gs_error();

int gs_init(PSERVER_DATA server, const std::string address);
int gs_app_boxart(PSERVER_DATA server, int app_id, Data* out);
// Solstice only: other hosts fail or answer with something that is no image.
int gs_user_picture(PSERVER_DATA server, Data* out);
int gs_start_app(PSERVER_DATA server, PSTREAM_CONFIGURATION config, int appId, bool sops, bool localaudio, int gamepad_mask, VirtualDisplay virtualDisplay);
int gs_applist(PSERVER_DATA server, PAPP_LIST* app_list);
int gs_unpair(PSERVER_DATA server);
int gs_pair(PSERVER_DATA server, char* pin);
int gs_quit_app(PSERVER_DATA server);

// Solstice: adds the host's installed Steam games to its app list.
struct SteamImportResult {
    bool steamFound = false;
    int added = 0;
    int removed = 0;
    int installed = 0;
};
// GS_NOT_SUPPORTED when the host has no such endpoint (not Solstice, or older).
int gs_steam_import(PSERVER_DATA server, SteamImportResult* result);

// Solstice: debug-mode lines for `session` (docs/debug-mode.md). GS_NOT_SUPPORTED
// when the host has no such endpoint.
int gs_debug_send(const std::string& address, unsigned short https_port,
                  const std::string& session, const std::string& lines,
                  const std::atomic<bool>* cancel);

// Solstice: asks the host to encode this client's stream at `kbps`. *applied
// gets the bitrate the host chose. GS_NOT_SUPPORTED when the host has no such
// endpoint (Sunshine) or its encoder can't change live. Once *cancel becomes
// true the request is aborted.
int gs_set_bitrate(const std::string& address, unsigned short https_port, int kbps, int* applied,
                   const std::atomic<bool>* cancel);

// Solstice: one request of the file channel, /solstice/<action>?<query>
// (saves backup, files sent from the PC). POST `*body` or GET when null; see
// http_exchange for what comes back.
int gs_files_request(const std::string& address, unsigned short https_port, const std::string& action,
                     const std::string& query, const std::string* body, long timeout_s, long* status,
                     std::string* reply, uint64_t* total, const std::atomic<bool>* cancel);

// Solstice: the address the official Tailscale app gave the PC, empty when it
// is not connected. GS_OK only from a host with the endpoint.
int gs_tailscale_address(PSERVER_DATA server, std::string* address);

// Latency/speed probes against the Solstice host (GS_NOT_SUPPORTED on 404).
// Callers should discard one warm-up gs_ping before sampling so the TLS
// handshake is not measured (the curl handle is reused between pings). Pass
// HTTPRequestTimeoutMedium for that warm-up (it pays the handshake) and
// HTTPRequestTimeoutLow for measured pings.
int gs_ping(PSERVER_DATA server, float* rtt_ms, HTTPRequestTimeout timeout);
// seconds is clamped to [1,10]; the body is discarded, only bytes are counted.
// Setting *cancel aborts the transfer promptly (returns GS_IO_ERROR).
int gs_speedtest(PSERVER_DATA server, int seconds,
                 std::function<void(double elapsed_s, uint64_t bytes)> on_progress,
                 std::shared_ptr<std::atomic<bool>> cancel = nullptr);
