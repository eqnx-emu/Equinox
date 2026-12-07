//
//  Multipart.cpp
//  Equinox
//

#include "Multipart.hpp"

#include <algorithm>
#include <cctype>

namespace web {

namespace {

std::string lower(std::string text) {
    for (char& c : text)
        c = (char)std::tolower((unsigned char)c);
    return text;
}

std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos)
        return "";
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

// `key=value` or `key="value"` among the `;` parameters of a header.
std::string parameter(const std::string& header, const std::string& key) {
    size_t at = 0;
    while (at < header.size()) {
        size_t semi = header.find(';', at);
        // A quoted value may hold a ';'.
        const size_t eq = header.find('=', at);
        if (eq != std::string::npos && (semi == std::string::npos || eq < semi)) {
            const std::string name = lower(trim(header.substr(at, eq - at)));
            size_t v = eq + 1;
            while (v < header.size() && header[v] == ' ')
                v++;
            std::string value;
            if (v < header.size() && header[v] == '"') {
                v++;
                while (v < header.size() && header[v] != '"') {
                    if (header[v] == '\\' && v + 1 < header.size())
                        v++;
                    value += header[v++];
                }
                semi = header.find(';', v);
            } else {
                value = trim(header.substr(v, (semi == std::string::npos ? header.size() : semi) - v));
            }
            if (name == key)
                return value;
        }
        if (semi == std::string::npos)
            break;
        at = semi + 1;
    }
    return "";
}

}  // namespace

std::string Multipart::boundaryOf(const std::string& contentType) {
    if (lower(contentType).rfind("multipart/form-data", 0) != 0)
        return "";
    const std::string boundary = parameter(contentType, "boundary");
    return boundary.size() <= 70 ? boundary : "";
}

Multipart::Multipart(const std::string& boundary) : delimiter_("\r\n--" + boundary) {
    // The first boundary has no line break before it: one is made up.
    pending_ = "\r\n";
    if (boundary.empty())
        fail("no_boundary");
}

bool Multipart::fail(const std::string& why) {
    state_ = State::Failed;
    error_ = why;
    pending_.clear();
    return false;
}

bool Multipart::headers(const std::string& block) {
    Part part;
    size_t at = 0;
    while (at < block.size()) {
        const size_t end = std::min(block.find("\r\n", at), block.size());
        const std::string line = block.substr(at, end - at);
        at = end + 2;
        const size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        const std::string name = lower(trim(line.substr(0, colon)));
        const std::string value = trim(line.substr(colon + 1));
        if (name == "content-disposition") {
            part.name = parameter(value, "name");
            part.filename = parameter(value, "filename");
        } else if (name == "content-type") {
            part.type = value;
        }
    }
    return !onBegin || onBegin(part);
}

bool Multipart::feed(const char* data, size_t size) {
    if (state_ == State::Failed)
        return false;
    if (state_ == State::Done)
        return true;
    pending_.append(data, size);
    const size_t keep = delimiter_.size() - 1;
    for (;;) {
        switch (state_) {
        case State::Preamble: {
            const size_t found = pending_.find(delimiter_);
            if (found == std::string::npos) {
                if (pending_.size() > keep)
                    pending_.erase(0, pending_.size() - keep);
                return true;
            }
            pending_.erase(0, found + delimiter_.size());
            state_ = State::AfterBoundary;
            break;
        }
        case State::AfterBoundary:
            if (pending_.size() < 2)
                return true;
            if (pending_.compare(0, 2, "--") == 0) {
                state_ = State::Done;
                pending_.clear();
                return true;
            }
            if (pending_.compare(0, 2, "\r\n") != 0)
                return fail("bad_boundary");
            pending_.erase(0, 2);
            state_ = State::Headers;
            break;
        case State::Headers: {
            const size_t end = pending_.find("\r\n\r\n");
            if (end == std::string::npos) {
                if (pending_.size() > kMaxHeaders)
                    return fail("headers_too_large");
                return true;
            }
            const std::string block = pending_.substr(0, end);
            pending_.erase(0, end + 4);
            if (!headers(block))
                return fail("refused");
            state_ = State::Body;
            break;
        }
        case State::Body: {
            const size_t found = pending_.find(delimiter_);
            if (found == std::string::npos) {
                if (pending_.size() > keep) {
                    const size_t safe = pending_.size() - keep;
                    if (onData && !onData(pending_.data(), safe))
                        return fail("refused");
                    pending_.erase(0, safe);
                }
                return true;
            }
            if (found > 0 && onData && !onData(pending_.data(), found))
                return fail("refused");
            pending_.erase(0, found + delimiter_.size());
            if (onEnd && !onEnd())
                return fail("refused");
            state_ = State::AfterBoundary;
            break;
        }
        case State::Done:
            pending_.clear();
            return true;
        case State::Failed:
            return false;
        }
    }
}

}  // namespace web
