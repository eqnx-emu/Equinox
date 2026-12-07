// A tracker and one seed on 127.0.0.1, for the torrent tests: the service
// downloads from them as it would from a real swarm.
#pragma once

extern "C" {
#include "torrent/core/bencode.h"
#include "torrent/core/net.h"
}

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace torrent_fixtures {

class Swarm {
  public:
    // `data` is the whole torrent; the seed has every piece.
    Swarm(std::vector<uint8_t> data, size_t pieceLength)
        : data_(std::move(data)), pieceLength_(pieceLength) {
        net_init();
        tracker_ = listener(trackerPort_);
        seed_ = listener(seedPort_);
        thread_ = std::thread([this] { run(); });
    }
    ~Swarm() {
        stop_ = true;
        thread_.join();
        for (Peer& peer : peers_) net_close(peer.fd);
        net_close(tracker_);
        net_close(seed_);
    }

    std::string announceUrl() const {
        return "http://127.0.0.1:" + std::to_string(trackerPort_) + "/announce";
    }
    // The request line of every announce so far.
    std::vector<std::string> announces() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return announces_;
    }
    bool announced(const std::string& what) const {
        for (const std::string& line : announces())
            if (line.find(what) != std::string::npos) return true;
        return false;
    }
    uint64_t bytesSent() const { return sent_; }
    // Milliseconds before each block is sent: keeps a download in the middle.
    void setBlockDelay(int ms) { delayMs_ = ms; }
    // The byte at `at` of the data goes out wrong, once.
    void corruptOnce(uint64_t at) { corruptAt_ = static_cast<int64_t>(at); }
    uint16_t seedPort() const { return seedPort_; }
    std::string seedAddress() const { return "127.0.0.1:" + std::to_string(seedPort_); }

    // What the seed does with the extension protocol (BEP 10) and ut_metadata
    // (BEP 9). None: it does not speak it, as before. Mute: it offers the
    // metadata and never sends it.
    enum class Metadata { None, Serve, Mute };
    // `info` is what the seed sends as the info dictionary, right or not.
    void setMetadata(Metadata mode, std::string info = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        metadataMode_ = mode;
        metadata_ = std::move(info);
    }
    int metadataRequests() const { return metadataRequests_; }
    // When each connection to the seed came, in steady-clock milliseconds.
    std::vector<int64_t> seedConnections() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return seedConnections_;
    }

    // A socket listening on 127.0.0.1. Never accepted, it is a mute peer: the
    // connection is made and nothing ever comes.
    static socket_t listener(uint16_t& port) {
        const socket_t fd = static_cast<socket_t>(socket(AF_INET, SOCK_STREAM, 0));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        listen(fd, 8);
        port = net_local_port(fd);
        return fd;
    }

  private:
    struct Peer {
        socket_t fd;
        bool tracker;
        bool shaken = false;
        std::string in;
    };

    static bool sendAll(socket_t fd, const void* data, size_t size) {
        const char* p = static_cast<const char*>(data);
        while (size > 0) {
            const int n = static_cast<int>(send(fd, p, static_cast<int>(size), 0));
            if (n <= 0) return false;
            p += n;
            size -= static_cast<size_t>(n);
        }
        return true;
    }

    void run() {
        while (!stop_) {
            std::vector<pollfd> fds = {{static_cast<decltype(pollfd::fd)>(tracker_), POLLIN, 0},
                                       {static_cast<decltype(pollfd::fd)>(seed_), POLLIN, 0}};
            for (const Peer& peer : peers_)
                fds.push_back({static_cast<decltype(pollfd::fd)>(peer.fd), POLLIN, 0});
            if (poll(fds.data(), static_cast<unsigned long>(fds.size()), 20) <= 0) continue;
            const size_t known = peers_.size();
            for (size_t i = 0; i < 2; i++) {
                if (!(fds[i].revents & POLLIN)) continue;
                const socket_t fd = static_cast<socket_t>(accept(fds[i].fd, nullptr, nullptr));
                if (fd == INVALID_SOCK) continue;
                peers_.push_back({fd, i == 0});
                if (i == 1) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    seedConnections_.push_back(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::steady_clock::now().time_since_epoch())
                                                   .count());
                }
            }
            for (size_t i = known; i-- > 0;) {
                if (!fds[i + 2].revents) continue;
                char chunk[4096];
                const int n = static_cast<int>(recv(peers_[i].fd, chunk, sizeof(chunk), 0));
                bool open = n > 0;
                if (open) {
                    peers_[i].in.append(chunk, static_cast<size_t>(n));
                    open = peers_[i].tracker ? serveTracker(peers_[i]) : serveSeed(peers_[i]);
                }
                if (!open) {
                    net_close(peers_[i].fd);
                    peers_.erase(peers_.begin() + static_cast<long>(i));
                }
            }
        }
    }

    // A scrape: every hash asked has the seed, 2 fetching it and 5 downloads.
    static std::string scrapeBody(const std::string& line) {
        std::string body = "d5:filesd";
        for (size_t at = line.find("info_hash="); at != std::string::npos; at = line.find("info_hash=", at)) {
            at += 10;
            std::string hash;
            while (at < line.size() && line[at] != '&' && line[at] != ' ') {
                if (line[at] == '%' && at + 2 < line.size()) {
                    hash += static_cast<char>(std::stoi(line.substr(at + 1, 2), nullptr, 16));
                    at += 3;
                } else {
                    hash += line[at++];
                }
            }
            body += "20:" + hash + "d8:completei1e10:downloadedi5e10:incompletei2ee";
        }
        return body + "ee";
    }

    // One announce, answered with the seed as the only peer; or one scrape.
    bool serveTracker(Peer& peer) {
        if (peer.in.find("\r\n\r\n") == std::string::npos) return true;
        const std::string line = peer.in.substr(0, peer.in.find("\r\n"));
        {
            std::lock_guard<std::mutex> lock(mutex_);
            announces_.push_back(line);
        }
        std::string body;
        if (line.find("/scrape?") != std::string::npos) {
            body = scrapeBody(line);
        } else {
            body = "d8:completei3e10:incompletei4e8:intervali1800e5:peers6:";
            body += std::string("\x7f\x00\x00\x01", 4);
            body += static_cast<char>(seedPort_ >> 8);
            body += static_cast<char>(seedPort_ & 0xFF);
            body += "e";
        }
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Length: " +
                                  std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" +
                                  body;
        sendAll(peer.fd, reply.data(), reply.size());
        return false;
    }

    // Handshake, a full bitfield and unchoke; then every request is served.
    bool serveSeed(Peer& peer) {
        std::string& in = peer.in;
        if (!peer.shaken) {
            if (in.size() < 68) return true;
            Metadata mode;
            std::string info;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                mode = metadataMode_;
                info = metadata_;
            }
            std::string hello = in.substr(0, 68);
            // Only to a client that speaks the extension protocol itself.
            if (!(hello[25] & 0x10)) mode = Metadata::None;
            memset(&hello[20], 0, 8);        // no extensions
            if (mode != Metadata::None) hello[25] = 0x10;
            memset(&hello[48], 'S', 20);     // the seed's peer id
            in.erase(0, 68);
            const size_t pieces = (data_.size() + pieceLength_ - 1) / pieceLength_;
            std::string bitfield((pieces + 7) / 8, '\0');
            for (size_t i = 0; i < pieces; i++) bitfield[i / 8] |= static_cast<char>(0x80 >> (i % 8));
            std::string out = hello + be32(static_cast<uint32_t>(bitfield.size() + 1)) + '\x05' +
                              bitfield + be32(1) + '\x01';
            if (mode != Metadata::None) {
                const std::string body = "d1:md11:ut_metadatai3ee13:metadata_sizei" +
                                         std::to_string(info.size()) + "ee";
                out += be32(static_cast<uint32_t>(body.size() + 2)) + '\x14' + '\0' + body;
            }
            sendAll(peer.fd, out.data(), out.size());
            peer.shaken = true;
        }
        while (in.size() >= 4) {
            const uint32_t length = rd32(in, 0);
            if (length > 1 << 17) return false;
            if (in.size() < 4 + length) break;
            if (length == 13 && in[4] == 6) {
                const uint32_t index = rd32(in, 5), begin = rd32(in, 9), size = rd32(in, 13);
                const uint64_t at = static_cast<uint64_t>(index) * pieceLength_ + begin;
                if (size > 1 << 16 || at + size > data_.size()) return false;
                if (delayMs_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delayMs_));
                std::string out = be32(9 + size) + '\x07' + be32(index) + be32(begin);
                out.append(reinterpret_cast<const char*>(data_.data()) + at, size);
                const int64_t wrong = corruptAt_;
                if (wrong >= 0 && static_cast<uint64_t>(wrong) >= at && static_cast<uint64_t>(wrong) < at + size) {
                    out[13 + (static_cast<uint64_t>(wrong) - at)] ^= 0x5a;
                    corruptAt_ = -1;
                }
                if (!sendAll(peer.fd, out.data(), out.size())) return false;
                sent_ += size;
            }
            if (length > 2 && in[4] == 20 && in[5] == 3) {
                // ut_metadata request: "d8:msg_typei0e5:piecei<n>ee".
                Metadata mode;
                std::string info;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    mode = metadataMode_;
                    info = metadata_;
                }
                metadataRequests_++;
                // As libtorrent: a body that is not one whole dictionary
                // ends the connection.
                const std::string body = in.substr(6, length - 2);
                const char* cursor = body.data();
                be_node_t dict, index;
                if (!be_decode(&cursor, body.data() + body.size(), &dict) || dict.type != BE_DICT ||
                    dict.raw_len != body.size() ||
                    !be_dict_get(dict.buf, dict.buf + dict.raw_len, "piece", 5, &index) || index.type != BE_INT ||
                    index.ival < 0)
                    return false;
                const size_t piece = static_cast<size_t>(index.ival);
                if (mode == Metadata::Serve && piece * 16384 < info.size()) {
                    const std::string head = "d8:msg_typei1e5:piecei" + std::to_string(piece) +
                                             "e10:total_sizei" + std::to_string(info.size()) + "ee";
                    const std::string part = info.substr(piece * 16384, 16384);
                    // Addressed with the id the client asked for: 1.
                    const std::string out = be32(static_cast<uint32_t>(head.size() + part.size() + 2)) +
                                            '\x14' + '\x01' + head + part;
                    if (!sendAll(peer.fd, out.data(), out.size())) return false;
                }
            }
            in.erase(0, 4 + length);
        }
        return true;
    }

    static std::string be32(uint32_t v) {
        const char raw[4] = {static_cast<char>(v >> 24), static_cast<char>(v >> 16),
                             static_cast<char>(v >> 8), static_cast<char>(v)};
        return std::string(raw, 4);
    }
    static uint32_t rd32(const std::string& s, size_t at) {
        return (static_cast<uint32_t>(static_cast<uint8_t>(s[at])) << 24) |
               (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 1])) << 16) |
               (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 2])) << 8) |
               static_cast<uint32_t>(static_cast<uint8_t>(s[at + 3]));
    }

    const std::vector<uint8_t> data_;
    const size_t pieceLength_;
    socket_t tracker_ = INVALID_SOCK, seed_ = INVALID_SOCK;
    uint16_t trackerPort_ = 0, seedPort_ = 0;
    std::vector<Peer> peers_;  // the thread's
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<int> delayMs_{0};
    std::atomic<uint64_t> sent_{0};
    std::atomic<int64_t> corruptAt_{-1};
    mutable std::mutex mutex_;
    std::vector<std::string> announces_;
    std::vector<int64_t> seedConnections_;
    Metadata metadataMode_ = Metadata::None;
    std::string metadata_;
    std::atomic<int> metadataRequests_{0};
};

}  // namespace torrent_fixtures
