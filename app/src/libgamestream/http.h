/*
 * This file is part of Moonlight Embedded.
 *
 * Copyright (C) 2015 Iwan Timmer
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
#include <cstdint>
#include <functional>
#include <atomic>
#include <string>

// Total time for a request. Connecting is capped separately at
// HTTPConnectTimeout, so a PC that is gone fails fast even on a long request.
constexpr long HTTPConnectTimeout = 4;
// Shorter for the status check: it is how an asleep PC is noticed.
constexpr long HTTPServerInfoConnectTimeout = 2;

enum HTTPRequestTimeout : long {
    HTTPRequestTimeoutLow = 1,
    HTTPRequestTimeoutMedium = 5,
    HTTPRequestTimeoutLong = 120
};

int http_init(const std::string& key_directory);
int http_request(const std::string& url, Data* data, HTTPRequestTimeout timeout,
                 long connect_timeout = HTTPConnectTimeout);


// GET `url` on the connection http_ping keeps open to that host; the body
// goes to *reply. Same results as http_post_lines.
int http_get_kept(const std::string& url, long timeout_s, std::string* reply,
                  const std::atomic<bool>* cancel);

// POST `body` (JSON lines) to `url`. Returns GS_OK when the host answers
// status 200, GS_NOT_SUPPORTED when it has no such endpoint (HTTP or XML 404),
// GS_FAILED otherwise. Once *cancel becomes true the request is aborted.
int http_post_lines(const std::string& url, const std::string& body, long timeout_s,
                    const std::atomic<bool>* cancel = nullptr);

// One request of the PC file channel on a connection kept per host: POST
// `*body` (raw bytes) or, when body is null, GET. Any HTTP status is a reply:
// *status gets it (0 when no reply came), *reply the body and, when `total`
// is given, *total the X-Solstice-Size header. GS_OK when a reply came,
// GS_IO_ERROR when it did not or *cancel became true.
int http_exchange(const std::string& url, const std::string* body, long timeout_s, long* status,
                  std::string* reply, uint64_t* total, const std::atomic<bool>* cancel = nullptr);

// GET `url` and measure the round trip (request sent -> response complete) in
// milliseconds. A libcurl handle is kept and reused between calls, so only the
// first call on a connection pays for the TCP/TLS handshake; callers should
// discard one warm-up ping before collecting samples. Not thread-safe across
// concurrent callers (calls are serialized internally).
// Returns GS_OK, GS_NOT_SUPPORTED (HTTP 404) or GS_FAILED / GS_IO_ERROR.
int http_ping(const std::string& url, float* rtt_ms,
              HTTPRequestTimeout timeout = HTTPRequestTimeoutLow);

// GET `url`, discarding the body (only bytes are counted). `on_progress` is
// invoked at most every 100 ms while data arrives, plus once at the end, with
// the seconds since the request started and the total bytes received.
// `timeout_s` is the whole-request timeout. Once *cancel becomes true the
// transfer is aborted (GS_IO_ERROR).
// Returns GS_OK, GS_NOT_SUPPORTED (HTTP 404) or GS_FAILED / GS_IO_ERROR.
int http_download_discard(
    const std::string& url, long timeout_s,
    const std::function<void(double elapsed_s, uint64_t bytes)>& on_progress,
    const std::atomic<bool>* cancel = nullptr);
