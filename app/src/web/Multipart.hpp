//
//  Multipart.hpp
//  Equinox
//
//  multipart/form-data read as it arrives, in pieces of any size: a file of
//  many gigabytes passes through without being held.
//

#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace web {

class Multipart {
  public:
    struct Part {
        std::string name, filename, type;
    };

    // The boundary of a Content-Type header, or empty.
    static std::string boundaryOf(const std::string& contentType);

    explicit Multipart(const std::string& boundary);

    // Each returns false to stop: feed() then fails.
    std::function<bool(const Part&)> onBegin;
    std::function<bool(const char*, size_t)> onData;
    std::function<bool()> onEnd;

    bool feed(const char* data, size_t size);
    // The closing boundary was read.
    bool done() const { return state_ == State::Done; }
    const std::string& error() const { return error_; }

    static constexpr size_t kMaxHeaders = 8 * 1024;

  private:
    enum class State { Preamble, AfterBoundary, Headers, Body, Done, Failed };
    bool fail(const std::string& why);
    bool headers(const std::string& block);

    std::string delimiter_;  // "\r\n--" + boundary
    State state_ = State::Preamble;
    std::string pending_;    // bytes that may start a delimiter
    std::string error_;
};

}  // namespace web
