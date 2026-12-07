//
//  HttpServer.cpp
//  Equinox
//

#include "HttpServer.hpp"

#include "picohttpparser.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
static const Socket kNoSocket = INVALID_SOCKET;
static int closeSocket(Socket s) { return closesocket(s); }
static int pollSockets(pollfd* fds, size_t n, int ms) { return WSAPoll(fds, (ULONG)n, ms); }
static bool setNonBlocking(Socket s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
static bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
static void endSending(Socket s) { shutdown(s, SD_SEND); }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
using Socket = int;
static const Socket kNoSocket = -1;
static int closeSocket(Socket s) { return close(s); }
static int pollSockets(pollfd* fds, size_t n, int ms) { return poll(fds, (nfds_t)n, ms); }
static bool setNonBlocking(Socket s) {
    const int flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static void endSending(Socket s) { shutdown(s, SHUT_WR); }
#endif

// After a reply that closes the connection, what the browser still sends is
// read and dropped for a while: closing with it unread resets the connection,
// and the browser may lose the reply (an upload refused half way).
static constexpr int64_t kLingerMs = 3000;

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace web {

namespace {

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string lower(std::string text) {
    for (char& c : text)
        c = (char)std::tolower((unsigned char)c);
    return text;
}

const char* reason(int status) {
    switch (status) {
    case 100: return "Continue";
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    case 507: return "Insufficient Storage";
    default: return "Status";
    }
}

// A handler that throws answers 500 with the reason; the app goes on.
HttpReply failure(const std::string& why) {
    std::string text;
    for (char c : why) {
        if (c == '"' || c == '\\')
            text += '\\';
        if ((unsigned char)c >= 0x20)
            text += c;
    }
    return HttpReply::json(500, "{\"error\":\"internal\",\"detail\":\"" + text + "\"}");
}

}  // namespace

std::string urlDecode(const std::string& text, bool form) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); i++) {
        const char c = text[i];
        if (c == '%' && i + 2 < text.size() && std::isxdigit((unsigned char)text[i + 1]) && std::isxdigit((unsigned char)text[i + 2])) {
            out += (char)std::stoi(text.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else if (c == '+' && form) {
            out += ' ';
        } else {
            out += c;
        }
    }
    return out;
}

std::string HttpRequest::header(const std::string& name) const {
    for (const auto& [key, value] : headers)
        if (key == name)
            return value;
    return "";
}

std::string HttpRequest::param(const std::string& name) const {
    size_t at = 0;
    while (at <= query.size()) {
        const size_t end = std::min(query.find('&', at), query.size());
        const std::string pair = query.substr(at, end - at);
        const size_t eq = pair.find('=');
        if (urlDecode(pair.substr(0, eq)) == name)
            return eq == std::string::npos ? "" : urlDecode(pair.substr(eq + 1));
        at = end + 1;
    }
    return "";
}

HttpReply HttpReply::json(int status, std::string body) {
    HttpReply reply;
    reply.status = status;
    reply.body = std::move(body);
    return reply;
}

HttpReply HttpReply::error(int status, const std::string& code) {
    return json(status, "{\"error\":\"" + code + "\"}");
}

struct HttpServer::Connection {
    enum class State { Free, Headers, Body, Reply, Linger };
    State state = State::Free;
    Socket fd = kNoSocket;
    uint32_t peer = 0;
    std::unique_ptr<char[]> in{new char[kInBuffer]}, out{new char[kOutBuffer]};
    size_t inLen = 0, outLen = 0, outPos = 0;
    HttpRequest request;
    uint64_t bodyLeft = 0;
    std::unique_ptr<BodySink> sink;
    bool collecting = false;
    std::function<long(char*, size_t)> source;  // what is left of the reply
    bool keepAlive = false, closeAfter = false, head = false;
    int served = 0;
    int64_t last = 0, lingerUntil = 0;

    void reset() {
        if (sink)
            sink->abort();
        sink.reset();
        source = nullptr;
        request = HttpRequest();
        inLen = outLen = outPos = 0;
        bodyLeft = 0;
        collecting = keepAlive = closeAfter = head = false;
        served = 0;
        if (fd != kNoSocket)
            closeSocket(fd);
        fd = kNoSocket;
        state = State::Free;
    }
};

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(HttpHandler* handler, const std::vector<uint16_t>& ports, uint32_t address,
                       std::string& error) {
    stop();
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        error = "winsock";
        return false;
    }
#endif
    handler_ = handler;
    for (uint16_t port : ports) {
        const Socket s = socket(AF_INET, SOCK_STREAM, 0);
        if (s == kNoSocket) {
            error = "socket";
            break;
        }
#ifndef _WIN32
        int on = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof on);
#endif
        sockaddr_in where{};
        where.sin_family = AF_INET;
        where.sin_port = htons(port);
        where.sin_addr.s_addr = htonl(address);
        if (bind(s, (sockaddr*)&where, sizeof where) == 0 && listen(s, 8) == 0 && setNonBlocking(s)) {
            if (port == 0) {
                socklen_t size = sizeof where;
                getsockname(s, (sockaddr*)&where, &size);
            }
            listener_ = (intptr_t)s;
            port_ = ntohs(where.sin_port);
            quit_ = false;
            thread_ = std::thread([this] { loop(); });
            return true;
        }
        closeSocket(s);
        error = "bind";
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return false;
}

void HttpServer::stop() {
    if (!thread_.joinable())
        return;
    quit_ = true;
    thread_.join();
    closeSocket((Socket)listener_);
    listener_ = -1;
    port_ = 0;
#ifdef _WIN32
    WSACleanup();
#endif
}

void HttpServer::loop() {
    const Socket listener = (Socket)listener_;
    // Allocated once per run: the memory the server holds does not grow with use.
    std::vector<std::unique_ptr<Connection>> slots;
    for (int i = 0; i < kMaxConnections; i++)
        slots.push_back(std::make_unique<Connection>());

    const auto close = [this](Connection& c) {
        if (c.state != Connection::State::Free) {
            c.reset();
            open_--;
        }
    };

    const auto respond = [](Connection& c, HttpReply reply, bool mustClose) {
        if (mustClose)
            c.keepAlive = false;
        const bool streamed = (bool)reply.stream;
        c.closeAfter = !c.keepAlive || streamed;
        std::string head = "HTTP/1.1 " + std::to_string(reply.status) + " " + reason(reply.status) + "\r\n";
        head += "Content-Type: " + reply.type + "\r\n";
        if (!streamed)
            head += "Content-Length: " + std::to_string(reply.body.size()) + "\r\n";
        bool cache = false;
        for (const auto& [name, value] : reply.headers) {
            head += name + ": " + value + "\r\n";
            cache |= lower(name) == "cache-control";
        }
        if (!cache)
            head += "Cache-Control: no-store\r\n";
        head += "X-Content-Type-Options: nosniff\r\n";
        head += "Referrer-Policy: no-referrer\r\n";
        head += c.closeAfter ? "Connection: close\r\n\r\n" : "Connection: keep-alive\r\n\r\n";
        if (head.size() > kOutBuffer)
            head.resize(kOutBuffer);  // never: the headers are ours
        std::memcpy(c.out.get(), head.data(), head.size());
        c.outLen = head.size();
        c.outPos = 0;
        if (c.head) {
            c.source = nullptr;  // the headers a GET would have, no body
        } else if (streamed) {
            c.source = std::move(reply.stream);
        } else {
            auto body = std::make_shared<std::string>(std::move(reply.body));
            auto at = std::make_shared<size_t>(0);
            c.source = [body, at](char* buffer, size_t size) -> long {
                const size_t n = std::min(size, body->size() - *at);
                std::memcpy(buffer, body->data() + *at, n);
                *at += n;
                return (long)n;
            };
        }
        c.state = Connection::State::Reply;
    };

    const auto note = [this](std::string line) {
        if (!log)
            return;
        for (char& c : line)  // a decoded path must not forge log lines
            if ((unsigned char)c < 0x20)
                c = '?';
        log(line);
    };
    // Runs `f` (the handler); what it throws is a 500 or a 503, not a crash.
    const auto guarded = [&](const HttpRequest& r, const std::function<HttpReply()>& f) -> HttpReply {
        HttpReply reply;
        try {
            reply = f();
        } catch (const Busy& e) {
            note("web: " + r.method + " " + r.path + " busy: " + e.what());
            reply = HttpReply::error(503, "busy");
        } catch (const std::exception& e) {
            note("web: " + r.method + " " + r.path + " failed: " + e.what());
            reply = failure(e.what());
        } catch (...) {
            note("web: " + r.method + " " + r.path + " failed");
            reply = failure("unknown");
        }
        note("web: " + r.method + " " + r.path + " -> " + std::to_string(reply.status));
        return reply;
    };
    const auto guardedWrite = [&](Connection& c, size_t take) -> bool {
        try {
            return c.sink->write(c.in.get(), take);
        } catch (const std::exception& e) {
            note("web: " + c.request.path + " write failed: " + e.what());
        } catch (...) {
            note("web: " + c.request.path + " write failed");
        }
        return false;
    };

    // What arrived: headers, then a body. False: the connection is gone.
    const std::function<bool(Connection&)> advance = [&](Connection& c) -> bool {
        for (;;) {
            if (c.state == Connection::State::Headers) {
                if (c.inLen == 0)
                    return true;
                const char *method, *path;
                size_t methodLen, pathLen, count = kMaxHeaders;
                int minor = 0;
                phr_header headers[kMaxHeaders];
                const int used = phr_parse_request(c.in.get(), c.inLen, &method, &methodLen, &path, &pathLen, &minor,
                                                   headers, &count, 0);
                if (used == -2) {
                    if (c.inLen == kInBuffer)
                        respond(c, HttpReply::error(431, "headers_too_large"), true);
                    return true;
                }
                if (used < 0) {
                    respond(c, HttpReply::error(400, "bad_request"), true);
                    return true;
                }
                HttpRequest& r = c.request;
                r = HttpRequest();
                r.peer = c.peer;
                r.method.assign(method, methodLen);
                c.head = r.method == "HEAD";
                if (c.head)
                    r.method = "GET";  // answered as one, without the body
                const std::string target(path, pathLen);
                const size_t mark = target.find('?');
                r.path = urlDecode(target.substr(0, mark), false);
                if (mark != std::string::npos)
                    r.query = target.substr(mark + 1);
                bool chunked = false, badLength = false, sawLength = false;
                std::string connection;
                for (size_t i = 0; i < count; i++) {
                    if (!headers[i].name)
                        continue;
                    std::string name = lower(std::string(headers[i].name, headers[i].name_len));
                    std::string value(headers[i].value, headers[i].value_len);
                    if (name == "content-length") {
                        const bool bad = value.empty() || value.size() > 15 ||
                                         !std::all_of(value.begin(), value.end(),
                                                      [](char ch) { return std::isdigit((unsigned char)ch); });
                        // Two lengths that differ: which one is meant is not ours to guess.
                        badLength |= bad || (sawLength && std::stoull(value) != r.length);
                        if (!bad)
                            r.length = std::stoull(value);
                        sawLength = true;
                    } else if (name == "transfer-encoding") {
                        chunked = true;
                    } else if (name == "connection") {
                        connection = lower(value);
                    }
                    r.headers.emplace_back(std::move(name), std::move(value));
                }
                c.keepAlive = minor >= 1 ? connection.find("close") == std::string::npos
                                         : connection.find("keep-alive") != std::string::npos;
                std::memmove(c.in.get(), c.in.get() + used, c.inLen - used);
                c.inLen -= used;
                if (badLength) {
                    respond(c, HttpReply::error(400, "bad_length"), true);
                    return true;
                }
                if (chunked) {
                    respond(c, HttpReply::error(411, "length_required"), true);
                    return true;
                }
                note("web: " + r.method + " " + r.path);
                if (r.length == 0) {
                    respond(c, guarded(r, [&] { return handler_->handle(r); }), false);
                    return true;
                }
                if (lower(r.header("expect")) == "100-continue") {
                    static const char kContinue[] = "HTTP/1.1 100 Continue\r\n\r\n";
                    send(c.fd, kContinue, sizeof kContinue - 1, MSG_NOSIGNAL);
                }
                HttpReply refused;
                refused.status = 0;
                try {
                    c.sink = handler_->sink(r, refused);
                } catch (const std::exception& e) {
                    note("web: " + r.path + " sink failed: " + e.what());
                    c.sink.reset();
                    refused = failure(e.what());
                } catch (...) {
                    note("web: " + r.path + " sink failed");
                    c.sink.reset();
                    refused = failure("unknown");
                }
                c.bodyLeft = r.length;
                if (!c.sink && refused.status != 0) {
                    respond(c, refused, true);
                    return true;
                }
                if (!c.sink && r.length > kMaxBody) {
                    respond(c, HttpReply::error(413, "too_large"), true);
                    return true;
                }
                c.collecting = !c.sink;
                c.state = Connection::State::Body;
            }
            if (c.state == Connection::State::Body) {
                const size_t take = (size_t)std::min<uint64_t>(c.inLen, c.bodyLeft);
                if (take == 0)
                    return true;
                if (c.collecting) {
                    c.request.body.append(c.in.get(), take);
                } else if (!guardedWrite(c, take)) {
                    c.sink->abort();
                    HttpReply refusal = c.sink->refusal();
                    c.sink.reset();
                    respond(c, std::move(refusal), true);
                    return true;
                }
                std::memmove(c.in.get(), c.in.get() + take, c.inLen - take);
                c.inLen -= take;
                c.bodyLeft -= take;
                if (c.bodyLeft > 0)
                    return true;
                if (c.collecting) {
                    respond(c, guarded(c.request, [&] { return handler_->handle(c.request); }), false);
                } else {
                    HttpReply reply = guarded(c.request, [&] { return c.sink->finish(); });
                    c.sink.reset();
                    respond(c, std::move(reply), false);
                }
                return true;
            }
            return true;  // replying: what follows waits
        }
    };

    std::vector<pollfd> fds;
    std::vector<Connection*> polled;
    while (!quit_) {
        fds.clear();
        polled.clear();
        fds.push_back({listener, POLLIN, 0});
        for (auto& slot : slots) {
            if (slot->state == Connection::State::Free)
                continue;
            const short events = slot->state == Connection::State::Reply ? POLLOUT : POLLIN;
            fds.push_back({slot->fd, events, 0});
            polled.push_back(slot.get());
        }
        const int ready = pollSockets(fds.data(), fds.size(), 250);
        const int64_t now = nowMs();
        if (ready < 0) {
#ifndef _WIN32
            if (errno == EINTR)
                continue;
#endif
            break;
        }

        for (size_t i = 0; i < polled.size(); i++) {
            Connection& c = *polled[i];
            const short got = fds[i + 1].revents;
            if (c.state == Connection::State::Linger) {
                if (got & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) {
                    const int n = recv(c.fd, c.in.get(), (int)kInBuffer, 0);
                    if (n == 0 || (n < 0 && !wouldBlock())) {
                        close(c);
                        continue;
                    }
                }
                if (now > c.lingerUntil)
                    close(c);
                continue;
            }
            if (got & POLLIN) {
                const int n = recv(c.fd, c.in.get() + c.inLen, (int)(kInBuffer - c.inLen), 0);
                if (n > 0) {
                    c.inLen += n;
                    c.last = now;
                    advance(c);
                } else if (n == 0 || !wouldBlock()) {
                    close(c);
                    continue;
                }
            } else if (got & POLLOUT) {
                bool gone = false;
                // Keeps the socket full, but gives the others a turn.
                for (int round = 0; round < 8 && !gone; round++) {
                    if (c.outPos == c.outLen) {
                        c.outPos = c.outLen = 0;
                        long n = 0;
                        try {
                            n = c.source ? c.source(c.out.get(), kOutBuffer) : 0;
                        } catch (const std::exception& e) {
                            note(std::string("web: reply failed: ") + e.what());
                            n = -1;
                        } catch (...) {
                            note("web: reply failed");
                            n = -1;
                        }
                        if (n < 0) {
                            gone = true;
                            break;
                        }
                        if (n == 0) {
                            c.source = nullptr;
                            if (c.closeAfter) {
                                // Sent: the browser reads it, then hangs up.
                                endSending(c.fd);
                                if (c.sink)
                                    c.sink->abort();
                                c.sink.reset();
                                c.state = Connection::State::Linger;
                                c.lingerUntil = now + kLingerMs;
                                break;
                            }
                            c.state = Connection::State::Headers;
                            c.served++;
                            c.last = now;
                            c.request = HttpRequest();
                            advance(c);  // what the browser already sent
                            break;
                        }
                        c.outLen = (size_t)n;
                    }
                    const int sent = send(c.fd, c.out.get() + c.outPos, (int)(c.outLen - c.outPos), MSG_NOSIGNAL);
                    if (sent > 0) {
                        c.outPos += sent;
                        c.last = now;
                    } else {
                        if (!wouldBlock())
                            gone = true;
                        break;
                    }
                }
                if (gone) {
                    close(c);
                    continue;
                }
            } else if (got & (POLLERR | POLLHUP | POLLNVAL)) {
                close(c);
                continue;
            }
            const int64_t quiet = now - c.last;
            if ((c.state == Connection::State::Headers && quiet > kIdleMs) ||
                (c.state != Connection::State::Headers && quiet > kStallMs))
                close(c);
        }

        if (fds[0].revents & POLLIN) {
            auto freeSlot = std::find_if(slots.begin(), slots.end(),
                                         [](const auto& s) { return s->state == Connection::State::Free; });
            if (freeSlot == slots.end()) {
                // A browser keeps idle connections; a new one is worth more.
                Connection* idle = nullptr;
                // One that only lingers goes first.
                Connection* lingering = nullptr;
                for (auto& slot : slots) {
                    if (slot->state == Connection::State::Linger)
                        lingering = slot.get();
                    else if (slot->state == Connection::State::Headers && slot->inLen == 0 && slot->served > 0 &&
                             (!idle || slot->last < idle->last))
                        idle = slot.get();
                }
                if (lingering)
                    idle = lingering;
                if (idle) {
                    close(*idle);
                    freeSlot = std::find_if(slots.begin(), slots.end(),
                                            [](const auto& s) { return s->state == Connection::State::Free; });
                }
            }
            if (freeSlot != slots.end()) {
                sockaddr_in from{};
                socklen_t size = sizeof from;
                const Socket s = accept(listener, (sockaddr*)&from, &size);
                if (s != kNoSocket) {
                    const uint32_t peer = ntohl(from.sin_addr.s_addr);
                    if ((allow && !allow(peer)) || !setNonBlocking(s)) {
                        static const char kRefused[] =
                            "HTTP/1.1 403 Forbidden\r\nContent-Type: text/plain\r\nContent-Length: 10\r\n"
                            "Connection: close\r\n\r\nForbidden\n";
                        send(s, kRefused, sizeof kRefused - 1, MSG_NOSIGNAL);
                        closeSocket(s);
                    } else {
                        Connection& c = **freeSlot;
                        c.fd = s;
                        c.peer = peer;
                        c.state = Connection::State::Headers;
                        c.last = now;
                        open_++;
                    }
                }
            }
        }
    }
    for (auto& slot : slots)
        close(*slot);
}

}  // namespace web
