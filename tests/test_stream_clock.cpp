#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "StreamClock.hpp"

using namespace streamclock;

namespace {

struct FakeSysClk : Backend {
    bool installed = true;
    State state{true, false, 0, 0};
    std::vector<std::pair<uint32_t, uint32_t>> calls;

    std::optional<State> read() override {
        if (!installed)
            return std::nullopt;
        return state;
    }
    bool setOverride(uint32_t cpuHz, uint32_t gpuHz) override {
        calls.push_back({cpuHz, gpuHz});
        if (!installed)
            return false;
        state.cpuOverride = cpuHz;
        state.gpuOverride = gpuHz;
        return true;
    }
};

const std::string kMarker = "test_stream_clock.marker";

bool marked() {
    FILE* f = std::fopen(kMarker.c_str(), "rb");
    if (f)
        std::fclose(f);
    return f != nullptr;
}

struct Clean {
    Clean() { std::remove(kMarker.c_str()); }
    ~Clean() { std::remove(kMarker.c_str()); }
};

}  // namespace

TEST_CASE("turned off, the stream leaves the clocks alone") {
    Clean clean;
    FakeSysClk sysclk;
    StreamClock clock(sysclk, kMarker);
    CHECK_FALSE(clock.begin(false));
    clock.end();
    CHECK(sysclk.calls.empty());
    CHECK_FALSE(marked());
}

TEST_CASE("without sys-clk nothing happens and nothing fails") {
    Clean clean;
    FakeSysClk sysclk;
    sysclk.installed = false;
    StreamClock clock(sysclk, kMarker);
    CHECK_FALSE(clock.available());
    CHECK_FALSE(clock.begin(true));
    clock.end();
    clock.recover();
    CHECK(sysclk.calls.empty());
    CHECK_FALSE(marked());
}

TEST_CASE("turned on, the stream raises the clocks and its end returns them") {
    Clean clean;
    FakeSysClk sysclk;
    StreamClock clock(sysclk, kMarker);
    CHECK(clock.available());
    CHECK(clock.begin(true));
    CHECK(clock.active());
    CHECK(sysclk.state.cpuOverride == 1785000000u);
    CHECK(sysclk.state.gpuOverride == 921600000u);
    CHECK(marked());

    CHECK_FALSE(clock.begin(true));  // a second start does not stack
    clock.end();
    CHECK(sysclk.state.cpuOverride == 0);
    CHECK(sysclk.state.gpuOverride == 0);
    CHECK_FALSE(marked());

    clock.end();  // the view's destructor after terminate(): once only
    CHECK(sysclk.calls.size() == 2);
}

TEST_CASE("a profile for the running title keeps the user's clocks") {
    Clean clean;
    FakeSysClk sysclk;
    sysclk.state.titleProfile = true;
    StreamClock clock(sysclk, kMarker);
    CHECK_FALSE(clock.begin(true));
    clock.end();
    CHECK(sysclk.calls.empty());
}

TEST_CASE("an override the user set stays as it is") {
    Clean clean;
    FakeSysClk sysclk;
    sysclk.state.cpuOverride = 1224000000;
    StreamClock clock(sysclk, kMarker);
    CHECK_FALSE(clock.begin(true));
    clock.end();
    CHECK(sysclk.calls.empty());
    CHECK(sysclk.state.cpuOverride == 1224000000u);
}

TEST_CASE("sys-clk turned off in its own settings is left alone") {
    Clean clean;
    FakeSysClk sysclk;
    sysclk.state.enabled = false;
    StreamClock clock(sysclk, kMarker);
    CHECK_FALSE(clock.begin(true));
    CHECK(sysclk.calls.empty());
}

TEST_CASE("after a crash, the next start removes the override it left") {
    Clean clean;
    FakeSysClk sysclk;
    {
        StreamClock crashed(sysclk, kMarker);
        REQUIRE(crashed.begin(true));
    }  // no end(): the app died mid-stream
    REQUIRE(marked());

    StreamClock next(sysclk, kMarker);
    next.recover();
    CHECK(sysclk.state.cpuOverride == 0);
    CHECK(sysclk.state.gpuOverride == 0);
    CHECK_FALSE(marked());
}

TEST_CASE("after a crash, an override the user set since then is kept") {
    Clean clean;
    FakeSysClk sysclk;
    {
        StreamClock crashed(sysclk, kMarker);
        REQUIRE(crashed.begin(true));
    }
    sysclk.state.cpuOverride = 1020000000;  // set in the sys-clk overlay
    sysclk.calls.clear();

    StreamClock next(sysclk, kMarker);
    next.recover();
    CHECK(sysclk.calls.empty());
    CHECK(sysclk.state.cpuOverride == 1020000000u);
    CHECK_FALSE(marked());
}

TEST_CASE("a refused override is undone and leaves no marker") {
    Clean clean;
    struct Refusing : FakeSysClk {
        bool setOverride(uint32_t cpuHz, uint32_t gpuHz) override {
            FakeSysClk::setOverride(cpuHz, gpuHz);
            return cpuHz == 0;
        }
    } sysclk;
    StreamClock clock(sysclk, kMarker);
    CHECK_FALSE(clock.begin(true));
    CHECK_FALSE(clock.active());
    CHECK(sysclk.state.cpuOverride == 0);
    CHECK_FALSE(marked());
}
