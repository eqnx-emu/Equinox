//
//  WebAuth.hpp
//  Equinox
//
//  Who may use the browser manager: a 6-digit PIN shown on the console gives
//  a session cookie. Wrong PINs lock the login for a while, longer each time.
//  Also which addresses may connect at all. Thread-safe.
//

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace web {

// Private networks (10/8, 172.16/12, 192.168/16), Tailscale's 100.64/10 and
// the console itself (127/8). `ip` in host byte order.
bool allowedPeer(uint32_t ip);
// "192.168.0.2" in host byte order, or 0.
uint32_t parseIpv4(const std::string& text);
// The Host header names this server by its address, not by a name a page on
// the internet could point at the console (DNS rebinding).
bool allowedHost(const std::string& host);

class WebAuth {
  public:
    using Clock = std::function<int64_t()>;     // milliseconds, steady
    using Random = std::function<uint64_t()>;   // uniform 64 bits

    static constexpr int kTriesBeforeLock = 5;
    static constexpr int64_t kFirstLockMs = 30'000, kLongestLockMs = 15 * 60'000;
    // So many wrong PINs in a row and the PIN changes.
    static constexpr int kTriesBeforeNewPin = 20;
    static constexpr int64_t kSessionIdleMs = 2 * 3600'000, kSessionMaxMs = 12 * 3600'000;
    static constexpr size_t kMaxSessions = 8;

    WebAuth(Random random, Clock clock);

    std::string pin() const;
    void newPin();

    enum class Login { Ok, Wrong, Locked };
    // Ok: `token` is the new session. Wrong or Locked: `waitMs` until the next try (0: none).
    Login login(const std::string& pin, std::string& token, int64_t& waitMs);
    // A session still alive; using it keeps it alive.
    bool check(const std::string& token);
    void logout(const std::string& token);
    void revokeAll();
    size_t sessions() const;
    // Changes whenever the PIN or the sessions do, for the console screen.
    unsigned changes() const;

    // The value of the "eqx" cookie in a Cookie header.
    static std::string tokenOf(const std::string& cookieHeader);
    static constexpr const char* kCookie = "eqx";

  private:
    struct Session {
        int64_t created, used;
    };
    void expire(int64_t now);
    std::string drawPin();

    Random random_;
    Clock clock_;
    mutable std::mutex mutex_;
    std::string pin_;
    std::map<std::string, Session> sessions_;
    int wrong_ = 0, wrongInRow_ = 0, locks_ = 0;
    int64_t lockedUntil_ = 0;
    unsigned changes_ = 0;
};

}  // namespace web
