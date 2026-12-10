// A tracker and one seed on 127.0.0.1, for the torrent tests: the service
// downloads from them as it would from a real swarm. Wire is one remote peer
// the test drives by hand.
#pragma once

extern "C" {
#include "torrent/core/bencode.h"
#include "torrent/core/mse.h"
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

// A peer that has gone away must make send() fail, not raise SIGPIPE (which
// ends a Linux test). Windows has no SIGPIPE, so the flag is 0 there.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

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

    // How the seed takes a connection. Plain: the BitTorrent handshake only;
    // anything else is closed, as by a client without MSE. Accept: MSE or
    // plain. Require: MSE only. MSE needs the torrent's hash.
    enum class Encryption { Plain, Accept, Require };
    void setEncryption(Encryption mode, const uint8_t infoHash[20] = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        encryption_ = mode;
        if (infoHash) memcpy(infoHash_, infoHash, 20);
    }
    // Connections that finished the MSE handshake.
    int mseSessions() const { return mseSessions_; }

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
        enum class Stage { First, Mse, Rc4, Plain } stage = Stage::First;
        std::string pending;  // MSE handshake bytes not read yet
        mse_client_t mse{};
    };

    static bool put(Peer& peer, std::string out) {
        if (peer.stage == Peer::Stage::Rc4) {
            uint8_t* raw = reinterpret_cast<uint8_t*>(&out[0]);
            rc4_crypt(&peer.mse.send_rc4, raw, raw, out.size());
        }
        return sendAll(peer.fd, out.data(), out.size());
    }

    // MSE or the clear, as the seed's mode allows; then the seed itself.
    bool takeSeed(Peer& peer, std::string bytes) {
        if (peer.stage == Peer::Stage::First) {
            Encryption mode;
            uint8_t hash[20];
            {
                std::lock_guard<std::mutex> lock(mutex_);
                mode = encryption_;
                memcpy(hash, infoHash_, 20);
            }
            const bool handshake = static_cast<uint8_t>(bytes[0]) == 19;
            if (handshake ? mode == Encryption::Require : mode == Encryption::Plain) return false;
            if (handshake) {
                peer.stage = Peer::Stage::Plain;
            } else {
                uint8_t priv[MSE_DH_LEN];
                mse_dh_private(priv);
                mse_server_start(&peer.mse, hash, priv);
                peer.stage = Peer::Stage::Mse;
            }
        }
        if (peer.stage == Peer::Stage::Mse) {
            peer.pending += bytes;
            uint8_t out[1024];
            size_t used = 0, made = 0;
            const mse_status_t status =
                mse_server_feed(&peer.mse, reinterpret_cast<const uint8_t*>(peer.pending.data()),
                                peer.pending.size(), &used, out, sizeof(out), &made);
            if (made && !sendAll(peer.fd, out, made)) return false;
            if (status == MSE_FAIL) return false;
            peer.pending.erase(0, used);
            if (status == MSE_CONTINUE) return true;
            peer.stage = Peer::Stage::Rc4;
            mseSessions_++;
            bytes.swap(peer.pending);
            peer.pending.clear();
        }
        if (peer.stage == Peer::Stage::Rc4 && !bytes.empty()) {
            uint8_t* raw = reinterpret_cast<uint8_t*>(&bytes[0]);
            rc4_crypt(&peer.mse.recv_rc4, raw, raw, bytes.size());
        }
        peer.in += bytes;
        return serveSeed(peer);
    }

    static bool sendAll(socket_t fd, const void* data, size_t size) {
        const char* p = static_cast<const char*>(data);
        while (size > 0) {
            const int n = static_cast<int>(send(fd, p, static_cast<int>(size), kSendFlags));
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
                if (open && peers_[i].tracker) {
                    peers_[i].in.append(chunk, static_cast<size_t>(n));
                    open = serveTracker(peers_[i]);
                } else if (open) {
                    open = takeSeed(peers_[i], std::string(chunk, static_cast<size_t>(n)));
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
            if (!put(peer, out)) return false;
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
                if (!put(peer, out)) return false;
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
                    if (!put(peer, out)) return false;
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
    Encryption encryption_ = Encryption::Plain;
    uint8_t infoHash_[20] = {};
    std::atomic<int> mseSessions_{0};
};

// One remote peer the test drives over a blocking socket: it dials the engine
// or is dialed by it, in MSE or in the clear. Every read has a deadline.
class Wire {
  public:
    explicit Wire(socket_t fd) : fd_(fd) {}
    Wire(const Wire&) = delete;
    Wire& operator=(const Wire&) = delete;
    ~Wire() {
        if (fd_ != INVALID_SOCK) net_close(fd_);
    }

    // A connection to 127.0.0.1:port, or INVALID_SOCK when it is refused.
    static socket_t dial(uint16_t port) {
        net_init();
        const socket_t fd = static_cast<socket_t>(socket(AF_INET, SOCK_STREAM, 0));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            net_close(fd);
            return INVALID_SOCK;
        }
        return fd;
    }
    // The next connection to `listener`, or INVALID_SOCK after `ms`.
    static socket_t accept(socket_t listener, int ms) {
        pollfd p{static_cast<decltype(pollfd::fd)>(listener), POLLIN, 0};
        if (poll(&p, 1, ms) <= 0) return INVALID_SOCK;
        return static_cast<socket_t>(::accept(listener, nullptr, nullptr));
    }

    bool open() const { return fd_ != INVALID_SOCK; }
    bool encrypted() const { return rc4_; }

    // The 68-byte handshake; `ext`: the extension protocol bit (BEP 10).
    static std::string handshake(const uint8_t hash[20], bool ext, char id = 'W') {
        std::string out = "\x13" "BitTorrent protocol";
        out += std::string(8, '\0');
        if (ext) out[25] = 0x10;
        out.append(reinterpret_cast<const char*>(hash), 20);
        out += std::string(20, id);
        return out;
    }

    // Dialing side of MSE, the handshake sent inside it as real clients do.
    bool dialMse(const uint8_t hash[20], const std::string& handshake, int ms = 3000) {
        uint8_t priv[MSE_DH_LEN];
        mse_dh_private(priv);
        uint8_t out[1024];
        size_t made = 0;
        if (mse_client_start(&mse_, hash, priv, nullptr, 0,
                             reinterpret_cast<const uint8_t*>(handshake.data()), handshake.size(), out,
                             sizeof(out), &made) == MSE_FAIL ||
            !sendAll(out, made))
            return false;
        return finishMse(false, ms);
    }
    // The first bytes the engine sends: MSE (answered) or a plain handshake.
    bool answer(const uint8_t hash[20], int ms = 3000) {
        if (!fill(ms)) return false;
        if (static_cast<uint8_t>(in_[0]) == 19) return true;
        uint8_t priv[MSE_DH_LEN];
        mse_dh_private(priv);
        mse_server_start(&mse_, hash, priv);
        return finishMse(true, ms);
    }

    bool send(std::string bytes) {
        if (rc4_) {
            uint8_t* raw = reinterpret_cast<uint8_t*>(&bytes[0]);
            rc4_crypt(&mse_.send_rc4, raw, raw, bytes.size());
        }
        return sendAll(bytes.data(), bytes.size());
    }
    // A message: its id, then its payload.
    bool sendMessage(const std::string& body) { return send(be32(static_cast<uint32_t>(body.size())) + body); }
    bool request(uint32_t piece, uint32_t begin, uint32_t length) {
        return sendMessage('\x06' + be32(piece) + be32(begin) + be32(length));
    }
    // An extension message: id 20, then the extended id and the dictionary.
    bool sendExtended(uint8_t id, const std::string& dict) {
        return sendMessage(std::string("\x14") + static_cast<char>(id) + dict);
    }

    // `n` bytes, decrypted.
    bool read(size_t n, std::string& out, int ms = 3000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (in_.size() < n) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            if (left <= 0 || !fill(static_cast<int>(left))) return false;
        }
        out = in_.substr(0, n);
        in_.erase(0, n);
        return true;
    }
    // The next message with id `id`, the others skipped: id then payload.
    bool next(uint8_t id, std::string& message, int ms = 3000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            std::string head;
            if (left <= 0 || !read(4, head, static_cast<int>(left))) return false;
            const uint32_t length = rd32(head, 0);
            if (length == 0) continue;
            if (length > (1u << 17) || !read(length, message, static_cast<int>(std::max<int64_t>(left, 1000))))
                return false;
            if (static_cast<uint8_t>(message[0]) == id) return true;
        }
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

  private:
    bool sendAll(const void* data, size_t size) {
        const char* p = static_cast<const char*>(data);
        while (size > 0) {
            const int n = static_cast<int>(::send(fd_, p, static_cast<int>(size), kSendFlags));
            if (n <= 0) return false;
            p += n;
            size -= static_cast<size_t>(n);
        }
        return true;
    }
    // More bytes, decrypted once MSE is done.
    bool fill(int ms) {
        pollfd p{static_cast<decltype(pollfd::fd)>(fd_), POLLIN, 0};
        if (poll(&p, 1, ms) <= 0) return false;
        char chunk[4096];
        const int n = static_cast<int>(recv(fd_, chunk, sizeof(chunk), 0));
        if (n <= 0) return false;
        if (rc4_) rc4_crypt(&mse_.recv_rc4, reinterpret_cast<uint8_t*>(chunk),
                            reinterpret_cast<uint8_t*>(chunk), static_cast<size_t>(n));
        in_.append(chunk, static_cast<size_t>(n));
        return true;
    }
    bool finishMse(bool server, int ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            uint8_t out[1024];
            size_t used = 0, made = 0;
            const uint8_t* bytes = reinterpret_cast<const uint8_t*>(in_.data());
            const mse_status_t status =
                server ? mse_server_feed(&mse_, bytes, in_.size(), &used, out, sizeof(out), &made)
                       : mse_client_feed(&mse_, bytes, in_.size(), &used, out, sizeof(out), &made);
            if (made && !sendAll(out, made)) return false;
            if (status == MSE_FAIL) return false;
            in_.erase(0, used);
            if (status == MSE_DONE) {
                rc4_ = true;
                if (!in_.empty())
                    rc4_crypt(&mse_.recv_rc4, reinterpret_cast<uint8_t*>(&in_[0]),
                              reinterpret_cast<uint8_t*>(&in_[0]), in_.size());
                return true;
            }
            if (used > 0 && !in_.empty()) continue;
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            if (left <= 0 || !fill(static_cast<int>(left))) return false;
        }
    }

    socket_t fd_;
    std::string in_;  // received, not read yet
    bool rc4_ = false;
    mse_client_t mse_{};
};

}  // namespace torrent_fixtures
