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

#include "http.h"
#include "CryptoManager.hpp"
#include "client.h"
#include "errors.h"
#include <borealis/core/logger.hpp>

#include <curl/curl.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>

static bool curlGlobalInit = false;
static std::string certificateFilePath;
static std::string keyFilePath;

CURL* makeCurl();
void freeCurl(CURL* curl);

struct HTTP_DATA {
    char* memory;
    size_t size;
};

static size_t _write_curl(void* contents, size_t size, size_t nmemb,
                          void* userp) {
    size_t realsize = size * nmemb;
    auto* mem = (HTTP_DATA*)userp;

    mem->memory = (char*)realloc(mem->memory, mem->size + realsize + 1);
    if (mem->memory == NULL)
        return 0;

    memcpy(&(mem->memory[mem->size]), contents, realsize);
    mem->size += realsize;
    mem->memory[mem->size] = 0;
    return realsize;
}

int http_init(const std::string& key_directory) {
    if (!curlGlobalInit) {
#if LIBCURL_VERSION_NUM >= 0x075600
        curl_global_sslset(CURLSSLBACKEND_MBEDTLS, NULL, NULL);
#endif
        curl_global_init(CURL_GLOBAL_ALL);
        brls::Logger::info("Curl: {}", curl_version());
    } else {
        return GS_OK;
    }

    certificateFilePath = key_directory + "/" + CERTIFICATE_FILE_NAME;
    keyFilePath = key_directory + "/" + KEY_FILE_NAME;

    curlGlobalInit = true;
    return GS_OK;
}

CURL* makeCurl() {
    auto curl = curl_easy_init();

    if (!curl)
        return nullptr;

    curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_SSLENGINE_DEFAULT, 1L);
    curl_easy_setopt(curl, CURLOPT_SSLCERTTYPE, "PEM");
    curl_easy_setopt(curl, CURLOPT_SSLCERT, certificateFilePath.c_str());
    curl_easy_setopt(curl, CURLOPT_SSLKEYTYPE, "PEM");
    curl_easy_setopt(curl, CURLOPT_SSLKEY, keyFilePath.c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _write_curl);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_SESSIONID_CACHE, 0L);

    return curl;
}

void freeCurl(CURL* curl) {
    curl_easy_cleanup(curl);
}

int http_request(const std::string& url, Data* data,
                 HTTPRequestTimeout timeout, long connect_timeout) {
    brls::Logger::debug("Curl: Request:\n{}", url.c_str());

    auto curl = makeCurl();
    if (!curl) return GS_FAILED;

    auto* http_data = (HTTP_DATA*)malloc(sizeof(HTTP_DATA));
    http_data->memory = (char*)malloc(1);
    http_data->size = 0;

    curl_easy_setopt(curl, CURLOPT_WRITEDATA, http_data);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT,
                     std::min<long>(timeout, connect_timeout));

    CURLcode res = curl_easy_perform(curl);

    // Error paths release the handle too: an offline PC is polled often.
    if (res != CURLE_OK) {
        gs_set_error(curl_easy_strerror(res));
        brls::Logger::error("Curl: error: {}", gs_error().c_str());
        free(http_data->memory);
        free(http_data);
        freeCurl(curl);
        return GS_FAILED;
    } else if (http_data->memory == nullptr) {
        brls::Logger::error("Curl: memory = NULL");
        free(http_data);
        freeCurl(curl);
        return GS_OUT_OF_MEMORY;
    }

    *data = Data(http_data->memory, http_data->size);

    if (http_data->size > 3000) {
        brls::Logger::debug("Curl: Response: Ok");
    } else {
        brls::Logger::debug("Curl: Response:\n{}", http_data->memory);
    }

    free(http_data->memory);
    free(http_data);
    freeCurl(curl);

    return GS_OK;
}


static size_t _write_discard(void* contents, size_t size, size_t nmemb,
                             void* userp) {
    (void)contents;
    (void)userp;
    return size * nmemb;
}

static int status_to_result(CURL* curl) {
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    if (code == 404) {
        gs_set_error("Host does not support this feature");
        return GS_NOT_SUPPORTED;
    }
    if (code < 200 || code >= 300) {
        gs_set_error("HTTP error " + std::to_string(code));
        return GS_FAILED;
    }
    return GS_OK;
}

namespace {
// One kept-alive handle per host, so a slow or absent PC doesn't hold up
// requests to the others.
struct KeptHandle {
    std::mutex mutex;
    CURL* curl = nullptr;
};

KeptHandle* kept_handle(const std::string& url) {
    static std::mutex handlesMutex;
    static std::map<std::string, std::unique_ptr<KeptHandle>> handles;

    const auto schemeEnd = url.find("://");
    const auto hostEnd = url.find('/', schemeEnd == std::string::npos
                                           ? 0
                                           : schemeEnd + 3);
    const std::string hostKey = url.substr(0, hostEnd);

    std::lock_guard<std::mutex> lock(handlesMutex);
    auto& slot = handles[hostKey];
    if (!slot)
        slot = std::make_unique<KeptHandle>();
    return slot.get();
}
} // namespace

int http_ping(const std::string& url, float* rtt_ms,
              HTTPRequestTimeout timeout) {
    KeptHandle* handle = kept_handle(url);
    std::lock_guard<std::mutex> lock(handle->mutex);
    CURL*& pingCurl = handle->curl;

    if (!pingCurl) {
        pingCurl = makeCurl();
        if (!pingCurl) return GS_FAILED;
        curl_easy_setopt(pingCurl, CURLOPT_VERBOSE, 0L);
        curl_easy_setopt(pingCurl, CURLOPT_FAILONERROR, 0L);
        curl_easy_setopt(pingCurl, CURLOPT_FORBID_REUSE, 0L);
    }
    curl_easy_setopt(pingCurl, CURLOPT_WRITEFUNCTION, _write_discard);
    curl_easy_setopt(pingCurl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(pingCurl, CURLOPT_TIMEOUT, (long)timeout);
    curl_easy_setopt(pingCurl, CURLOPT_CONNECTTIMEOUT,
                     std::min<long>(timeout, HTTPConnectTimeout));

    auto start = std::chrono::steady_clock::now();
    CURLcode res = curl_easy_perform(pingCurl);
    auto end = std::chrono::steady_clock::now();

    if (res != CURLE_OK) {
        gs_set_error(curl_easy_strerror(res));
        return GS_IO_ERROR;
    }
    int status = status_to_result(pingCurl);
    if (status != GS_OK) return status;

    *rtt_ms =
        std::chrono::duration<float, std::milli>(end - start).count();
    return GS_OK;
}

static long xml_status_code(const std::string& body);
static int _xferinfo_cancel(void* userp, curl_off_t, curl_off_t, curl_off_t, curl_off_t);

static size_t _write_string(void* contents, size_t size, size_t nmemb, void* userp) {
    static_cast<std::string*>(userp)->append((const char*)contents, size * nmemb);
    return size * nmemb;
}

// GS_OK for HTTP and XML 200, GS_NOT_SUPPORTED for a 404 of either kind.
static int reply_result(CURL* curl, const std::string& reply) {
    int result = status_to_result(curl);
    const long xml = xml_status_code(reply);
    if (result == GS_OK && xml == 404)
        result = GS_NOT_SUPPORTED;
    else if (result == GS_OK && xml != 200)
        result = GS_FAILED;
    return result;
}

int http_get_kept(const std::string& url, long timeout_s, std::string* reply,
                  const std::atomic<bool>* cancel) {
    KeptHandle* handle = kept_handle(url);
    std::lock_guard<std::mutex> lock(handle->mutex);
    CURL*& curl = handle->curl;
    if (!curl) {
        curl = makeCurl();
        if (!curl)
            return GS_FAILED;
        curl_easy_setopt(curl, CURLOPT_VERBOSE, 0L);
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);
        curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 0L);
    }
    reply->clear();
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _write_string);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, reply);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, std::min<long>(timeout_s, HTTPConnectTimeout));
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, _xferinfo_cancel);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, (void*)cancel);
    const CURLcode res = curl_easy_perform(curl);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, nullptr);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 1L);
    if (res != CURLE_OK) {
        gs_set_error(curl_easy_strerror(res));
        return GS_IO_ERROR;
    }
    return reply_result(curl, *reply);
}

int http_post_lines(const std::string& url, const std::string& body, long timeout_s,
                    const std::atomic<bool>* cancel) {
    auto curl = makeCurl();
    if (!curl)
        return GS_FAILED;
    std::string reply;
    curl_easy_setopt(curl, CURLOPT_VERBOSE, 0L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _write_string);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &reply);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body.size());
    curl_slist* headers = curl_slist_append(nullptr, "Content-Type: text/plain");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, std::min<long>(timeout_s, HTTPConnectTimeout));
    if (cancel) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, _xferinfo_cancel);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, (void*)cancel);
    }

    const CURLcode res = curl_easy_perform(curl);
    int result = GS_FAILED;
    if (res != CURLE_OK) {
        gs_set_error(curl_easy_strerror(res));
    } else {
        result = reply_result(curl, reply);
    }
    curl_slist_free_all(headers);
    freeCurl(curl);
    return result;
}

static size_t _header_total(char* line, size_t size, size_t nmemb, void* userp) {
    const size_t n = size * nmemb;
    static const std::string key = "x-solstice-size:";
    if (n > key.size()) {
        std::string name(line, key.size());
        for (char& c : name)
            c = (char)std::tolower((unsigned char)c);
        if (name == key)
            *static_cast<uint64_t*>(userp) = std::strtoull(std::string(line + key.size(), n - key.size()).c_str(), nullptr, 10);
    }
    return n;
}

int http_exchange(const std::string& url, const std::string* body, long timeout_s, long* status,
                  std::string* reply, uint64_t* total, const std::atomic<bool>* cancel) {
    // Its own kept connection per host ("files+" keeps it apart from the
    // status polls'), so the chunks of one file share one TLS handshake.
    KeptHandle* handle = kept_handle("files+" + url);
    std::lock_guard<std::mutex> lock(handle->mutex);
    CURL*& curl = handle->curl;
    if (!curl) {
        curl = makeCurl();
        if (!curl)
            return GS_FAILED;
        curl_easy_setopt(curl, CURLOPT_VERBOSE, 0L);
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);
        curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 0L);
    }
    *status = 0;
    reply->clear();
    if (total)
        *total = 0;
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _write_string);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, reply);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, total ? _header_total : nullptr);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, (void*)total);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_slist* headers = nullptr;
    if (body) {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body->data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body->size());
        headers = curl_slist_append(nullptr, "Content-Type: application/octet-stream");
        headers = curl_slist_append(headers, "Expect:");
    } else {
        curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, std::min<long>(timeout_s, HTTPConnectTimeout));
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, cancel ? 0L : 1L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cancel ? _xferinfo_cancel : nullptr);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, (void*)cancel);

    const CURLcode res = curl_easy_perform(curl);

    // Nothing here may point at the caller's memory after it returns.
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, nullptr);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, nullptr);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, nullptr);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, nullptr);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, nullptr);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 1L);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, nullptr);
    curl_slist_free_all(headers);
    if (res != CURLE_OK) {
        gs_set_error(curl_easy_strerror(res));
        return GS_IO_ERROR;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, status);
    return GS_OK;
}

namespace {
struct SpeedState {
    const std::function<void(double, uint64_t)>* on_progress;
    std::chrono::steady_clock::time_point start;
    std::chrono::steady_clock::time_point lastReport;
    uint64_t bytes = 0;
    // Start of the body: a host without the endpoint answers HTTP 200 with
    // a short GameStream XML error instead of the data stream.
    std::string head;
};

} // namespace

// status_code from a GameStream XML reply (<root status_code="404" ...>),
// or 0 when the body is not one.
static long xml_status_code(const std::string& body) {
    if (body.find("<root") == std::string::npos)
        return 0;
    const std::string key = "status_code=\"";
    const size_t at = body.find(key);
    if (at == std::string::npos)
        return 0;
    return std::strtol(body.c_str() + at + key.size(), nullptr, 10);
}

static size_t _write_count(void* contents, size_t size, size_t nmemb,
                           void* userp) {
    auto* state = (SpeedState*)userp;
    size_t n = size * nmemb;
    if (state->head.size() < 256)
        state->head.append(static_cast<const char*>(contents),
                           std::min(n, 256 - state->head.size()));
    state->bytes += n;

    auto now = std::chrono::steady_clock::now();
    if (now - state->lastReport >= std::chrono::milliseconds(100)) {
        state->lastReport = now;
        if (*state->on_progress)
            (*state->on_progress)(
                std::chrono::duration<double>(now - state->start).count(),
                state->bytes);
    }
    return n;
}

// Non-zero aborts the transfer (CURLE_ABORTED_BY_CALLBACK).
static int _xferinfo_cancel(void* userp, curl_off_t, curl_off_t, curl_off_t,
                            curl_off_t) {
    auto* cancel = static_cast<const std::atomic<bool>*>(userp);
    return cancel->load() ? 1 : 0;
}

int http_download_discard(
    const std::string& url, long timeout_s,
    const std::function<void(double elapsed_s, uint64_t bytes)>& on_progress,
    const std::atomic<bool>* cancel) {
    brls::Logger::debug("Curl: Speedtest request:\n{}", url.c_str());

    auto curl = makeCurl();
    if (!curl) return GS_FAILED;

    SpeedState state;
    state.on_progress = &on_progress;
    state.start = state.lastReport = std::chrono::steady_clock::now();

    curl_easy_setopt(curl, CURLOPT_VERBOSE, 0L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _write_count);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &state);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT,
                     std::min<long>(timeout_s, HTTPConnectTimeout));
    if (cancel) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, _xferinfo_cancel);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
    }

    CURLcode res = curl_easy_perform(curl);
    auto end = std::chrono::steady_clock::now();

    int ret = GS_OK;
    if (res != CURLE_OK) {
        gs_set_error(curl_easy_strerror(res));
        brls::Logger::error("Curl: error: {}", gs_error().c_str());
        ret = GS_IO_ERROR;
    } else {
        ret = status_to_result(curl);
        const long xmlStatus =
            state.bytes <= state.head.size() ? xml_status_code(state.head) : 0;
        if (ret == GS_OK && xmlStatus == 404) {
            gs_set_error("Host does not support this feature");
            ret = GS_NOT_SUPPORTED;
        } else if (ret == GS_OK && xmlStatus != 0 && xmlStatus != 200) {
            gs_set_error("Host error " + std::to_string(xmlStatus));
            ret = GS_FAILED;
        }
        if (ret != GS_OK)
            brls::Logger::warning("Curl: speedtest refused: {}", gs_error());
    }
    freeCurl(curl);

    if (ret == GS_OK && on_progress)
        on_progress(std::chrono::duration<double>(end - state.start).count(),
                    state.bytes);
    return ret;
}

void http_cleanup() {
    curl_global_cleanup();
}
