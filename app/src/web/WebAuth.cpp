//
//  WebAuth.cpp
//  Equinox
//

#include "WebAuth.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace web {

bool allowedPeer(uint32_t ip) {
    const auto in = [ip](uint32_t net, int bits) { return (ip >> (32 - bits)) == (net >> (32 - bits)); };
    return in(0x0A000000, 8) || in(0xAC100000, 12) || in(0xC0A80000, 16) || in(0x64400000, 10) ||
           in(0x7F000000, 8);
}

uint32_t parseIpv4(const std::string& text) {
    uint32_t ip = 0;
    int parts = 0;
    size_t i = 0;
    while (parts < 4) {
        if (i >= text.size() || !std::isdigit((unsigned char)text[i]))
            return 0;
        unsigned value = 0;
        size_t digits = 0;
        while (i < text.size() && std::isdigit((unsigned char)text[i]) && digits < 4) {
            value = value * 10 + (text[i++] - '0');
            digits++;
        }
        if (value > 255 || digits > 3)
            return 0;
        ip = (ip << 8) | value;
        if (++parts < 4) {
            if (i >= text.size() || text[i] != '.')
                return 0;
            i++;
        }
    }
    return i == text.size() ? ip : 0;
}

bool allowedHost(const std::string& host) {
    std::string name = host;
    const size_t colon = name.rfind(':');
    if (colon != std::string::npos) {
        const std::string port = name.substr(colon + 1);
        if (port.empty() || port.size() > 5 ||
            !std::all_of(port.begin(), port.end(), [](char c) { return std::isdigit((unsigned char)c); }))
            return false;
        name = name.substr(0, colon);
    }
    return name == "localhost" || parseIpv4(name) != 0;
}

// Rejection sampling: every PIN as likely as the others.
std::string WebAuth::drawPin() {
    uint64_t value;
    const uint64_t limit = UINT64_MAX - UINT64_MAX % 1000000;
    do
        value = random_();
    while (value >= limit);
    char text[8];
    std::snprintf(text, sizeof text, "%06u", (unsigned)(value % 1000000));
    return text;
}

WebAuth::WebAuth(Random random, Clock clock) : random_(std::move(random)), clock_(std::move(clock)) { newPin(); }

std::string WebAuth::pin() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pin_;
}

void WebAuth::newPin() {
    std::lock_guard<std::mutex> lock(mutex_);
    pin_ = drawPin();
    wrongInRow_ = 0;

    changes_++;
}

WebAuth::Login WebAuth::login(const std::string& pin, std::string& token, int64_t& waitMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t now = clock_();
    waitMs = 0;
    if (now < lockedUntil_) {
        waitMs = lockedUntil_ - now;
        return Login::Locked;
    }
    // Same time whatever matches.
    bool same = pin.size() == pin_.size();
    for (size_t i = 0; i < pin_.size(); i++)
        same &= i < pin.size() && pin[i] == pin_[i];
    if (!same) {
        wrongInRow_++;
        if (++wrong_ >= kTriesBeforeLock) {
            wrong_ = 0;
            const int64_t lockMs = std::min(kLongestLockMs, kFirstLockMs << std::min(locks_, 10));
            locks_++;
            lockedUntil_ = now + lockMs;
            waitMs = lockMs;
        }
        if (wrongInRow_ >= kTriesBeforeNewPin) {
            // Whoever is guessing starts over against a PIN they never saw.
            pin_ = drawPin();
            wrongInRow_ = 0;

        }
        changes_++;
        return Login::Wrong;
    }
    wrong_ = wrongInRow_ = locks_ = 0;
    expire(now);
    while (sessions_.size() >= kMaxSessions) {
        auto oldest = std::min_element(sessions_.begin(), sessions_.end(), [](const auto& a, const auto& b) {
            return a.second.used < b.second.used;
        });
        sessions_.erase(oldest);
    }
    char hex[33];
    const uint64_t a = random_(), b = random_();
    std::snprintf(hex, sizeof hex, "%016llx%016llx", (unsigned long long)a, (unsigned long long)b);
    token = hex;
    sessions_[token] = {now, now};
    changes_++;
    return Login::Ok;
}

void WebAuth::expire(int64_t now) {
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (now - it->second.used > kSessionIdleMs || now - it->second.created > kSessionMaxMs) {
            it = sessions_.erase(it);
            changes_++;
        } else {
            ++it;
        }
    }
}

bool WebAuth::check(const std::string& token) {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t now = clock_();
    expire(now);
    const auto it = sessions_.find(token);
    if (token.empty() || it == sessions_.end())
        return false;
    it->second.used = now;
    return true;
}

void WebAuth::logout(const std::string& token) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sessions_.erase(token))
        changes_++;
}

void WebAuth::revokeAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.clear();
    changes_++;
}

size_t WebAuth::sessions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

unsigned WebAuth::changes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return changes_;
}

std::string WebAuth::tokenOf(const std::string& header) {
    size_t at = 0;
    while (at < header.size()) {
        while (at < header.size() && (header[at] == ' ' || header[at] == ';'))
            at++;
        const size_t end = std::min(header.find(';', at), header.size());
        const std::string pair = header.substr(at, end - at);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos && pair.substr(0, eq) == kCookie)
            return pair.substr(eq + 1);
        at = end;
    }
    return "";
}

}  // namespace web
