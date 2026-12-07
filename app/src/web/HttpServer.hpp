//
//  HttpServer.hpp
//  Equinox
//
//  A small HTTP/1.1 server for the browser manager: one thread, at most
//  kMaxConnections at once, fixed buffers. Requests are parsed with
//  picohttpparser (MIT). Bodies up to kMaxBody arrive whole; a handler can
//  take a larger one as a stream instead (an upload). A reply is a string or
//  a stream pulled as the socket drains (a zip). Handlers run on the server
//  thread.
//

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace web {

struct HttpRequest {
    std::string method, path, query;
    std::vector<std::pair<std::string, std::string>> headers;  // names in lower case
    uint32_t peer = 0;                                          // IPv4, host order
    uint64_t length = 0;                                        // Content-Length
    std::string body;                                           // when not streamed

    std::string header(const std::string& lowerName) const;
    // A query parameter, decoded; empty when absent.
    std::string param(const std::string& name) const;
};

struct HttpReply {
    int status = 200;
    std::string type = "application/json";
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    // Instead of `body`: fills the buffer, returns the bytes written, 0 at
    // the end, -1 on an error (the connection is cut, so the browser sees a
    // broken download rather than a short file).
    std::function<long(char*, size_t)> stream;

    static HttpReply json(int status, std::string body);
    static HttpReply error(int status, const std::string& code);
};

// A request body taken as it arrives.
class BodySink {
  public:
    virtual ~BodySink() = default;
    // False stops the upload: finish() is not called, abort() is.
    virtual bool write(const char* data, size_t size) = 0;
    virtual HttpReply finish() = 0;
    // The body did not arrive whole, or write() refused it.
    virtual void abort() {}
    // When write() returned false.
    virtual HttpReply refusal() { return HttpReply::error(400, "upload_refused"); }
};

// Thrown by a handler when the app cannot answer now: 503 "busy".
struct Busy : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class HttpHandler {
  public:
    virtual ~HttpHandler() = default;
    virtual HttpReply handle(const HttpRequest& request) = 0;
    // Called when the headers are in and the request has a body. A sink
    // takes it as it comes; null with `refused.status` != 0 answers at once;
    // null otherwise reads it whole (up to kMaxBody) and calls handle().
    virtual std::unique_ptr<BodySink> sink(const HttpRequest& request, HttpReply& refused) {
        (void)request;
        (void)refused;
        return nullptr;
    }
};

class HttpServer {
  public:
    static constexpr int kMaxConnections = 4;
    static constexpr size_t kInBuffer = 64 * 1024, kOutBuffer = 32 * 1024;
    static constexpr size_t kMaxBody = 64 * 1024;
    static constexpr size_t kMaxHeaders = 32;
    static constexpr int kIdleMs = 15'000;       // between requests, and waiting for headers
    static constexpr int kStallMs = 60'000;      // no byte of a body, or none taken by the browser

    HttpServer() = default;
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Binds `address` (0: every interface) on the first of `ports` that is
    // free and starts the thread.
    bool start(HttpHandler* handler, const std::vector<uint16_t>& ports, uint32_t address, std::string& error);
    void stop();
    bool running() const { return thread_.joinable(); }
    uint16_t port() const { return port_; }
    int connections() const { return open_.load(); }

    // Who may connect, by address (host order). Called on the server thread.
    std::function<bool(uint32_t)> allow;
    // Each request and its answer, and what failed. Server thread.
    std::function<void(const std::string&)> log;

  private:
    struct Connection;
    void loop();

    HttpHandler* handler_ = nullptr;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<int> open_{0};
    intptr_t listener_ = -1;
    uint16_t port_ = 0;
};

// "%41b" -> "Ab"; '+' stays (paths) unless `form`.
std::string urlDecode(const std::string& text, bool form = true);

}  // namespace web
