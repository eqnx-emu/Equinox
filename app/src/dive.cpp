//
//  dive.cpp
//  Equinox
//

#include "dive.hpp"

#include "Settings.hpp"
#include "look.hpp"

#include <algorithm>

using namespace brls;

namespace {
constexpr float kSeconds = 0.5f;
}

void Dive::start(std::function<Picture()> grows, std::function<void()> done) {
    if (Settings::instance().reduce_motion() || grows().texture <= 0) {
        done();
        return;
    }
    since = getCPUTimeUsec();
    now = this;
    picture = std::move(grows);
    after = std::move(done);
}

void Dive::back() {
    after = nullptr;
    if (now == this)
        now = nullptr;
}

void Dive::end() {
    if (now)
        now->back();
}

void Dive::draw(NVGcontext* vg) {
    if (!now)
        return;
    const float t = std::min(1.0f, (getCPUTimeUsec() - now->since) / 1e6f / kSeconds), k = t * t * (3 - 2 * t);
    const Picture p = now->picture();
    if (p.texture > 0)
        look::picture(vg, p.texture, p.width, p.height, look::mix(p.x, 0, k), look::mix(p.y, 0, k),
                      look::mix(p.w, look::kWidth, k), look::mix(p.h, look::kHeight, k), 1);
    if (t >= 1 && now->after) {
        auto done = std::move(now->after);
        now->after = nullptr;
        sync(done);
    }
}
