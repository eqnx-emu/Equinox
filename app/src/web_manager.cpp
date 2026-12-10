//
//  web_manager.cpp
//  Equinox
//

#include "web_manager.hpp"

#include "DebugMode.hpp"
#include "LibraryCatalog.hpp"
#include "LibraryFiles.hpp"
#include "Settings.hpp"
#include "SwitchGames.hpp"
#include "download_service.hpp"
#include "emu/DataRoot.hpp"
#include "emu/LibraryLog.hpp"
#include "emu/PathUtf8.hpp"
#include "home_view.hpp"
#include "install_service.hpp"
#include "library_view.hpp"
#include "look.hpp"
#include "metrics_hud.hpp"
#include "seeding.hpp"
#include "web/ConsoleGames.hpp"
#include "web/HttpServer.hpp"
#include "web/WebApi.hpp"
#include "web/WebAuth.hpp"
#include "web/WebConfig.hpp"
#include "web/ZipStream.hpp"
#ifdef EQX_TAILSCALE
#include "tailscale/tailscale.hpp"
#endif

#include <borealis.hpp>
#include <jansson.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <thread>

#if defined(PLATFORM_SWITCH)
#include <switch.h>
#elif defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace fs = std::filesystem;
using namespace brls::literals;

namespace webmgr {

namespace {

using Json = std::unique_ptr<json_t, decltype(&json_decref)>;

std::string dump(json_t* value) {
    char* text = json_dumps(value, JSON_COMPACT);
    std::string out = text ? text : "null";
    std::free(text);
    json_decref(value);
    return out;
}

int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

uint64_t random64() {
#if defined(PLATFORM_SWITCH)
    return randomGet64();
#else
    static std::random_device device;
    return ((uint64_t)device() << 32) ^ device();
#endif
}

// Set while the UI thread stops the server: the server thread must not wait
// for the UI then, which waits for it.
std::atomic<bool> gStopping{false};

// Runs `f` on the UI thread and waits for it; nothing when the UI does not
// answer in time or is stopping the server. Given up, `f` never runs: the
// answer and what was done stay the same.
template <class F> auto onUi(F f) -> std::optional<decltype(f())> {
    using T = decltype(f());
    struct Call {
        std::mutex mutex;
        bool given = false, started = false;
        std::promise<T> promise;
    };
    auto call = std::make_shared<Call>();
    std::future<T> result = call->promise.get_future();
    brls::sync([call, f]() mutable {
        std::lock_guard<std::mutex> lock(call->mutex);
        if (call->given)
            return;
        call->started = true;
        // What `f` throws goes back to the server thread (a 500), not
        // through the UI loop, where it would end the app.
        try {
            call->promise.set_value(f());
        } catch (...) {
            call->promise.set_exception(std::current_exception());
        }
    });
    for (int waited = 0; waited < 5000 && !gStopping; waited += 50)
        if (result.wait_for(std::chrono::milliseconds(50)) == std::future_status::ready)
            return result.get();
    std::lock_guard<std::mutex> lock(call->mutex);  // a running `f` ends first
    if (call->started)
        return result.get();
    call->given = true;
    return std::nullopt;
}

// The console's address on the home network, or empty.
std::string lanAddress() {
#if defined(PLATFORM_SWITCH)
    u32 ip = 0;
    if (R_FAILED(nifmGetCurrentIpAddress(&ip)) || ip == 0)
        return "";
    char text[16];
    std::snprintf(text, sizeof text, "%u.%u.%u.%u", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, ip >> 24);
    return text;
#elif defined(_WIN32)
    // Which interface would reach the internet; nothing is sent.
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
        return "";
    std::string text;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr.s_addr = htonl(0x01010101);
    sockaddr_in me{};
    int size = sizeof me;
    if (s != INVALID_SOCKET && connect(s, (sockaddr*)&to, sizeof to) == 0 &&
        getsockname(s, (sockaddr*)&me, &size) == 0) {
        const uint32_t ip = ntohl(me.sin_addr.s_addr);
        text = std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 0xFF) + "." +
               std::to_string((ip >> 8) & 0xFF) + "." + std::to_string(ip & 0xFF);
    }
    if (s != INVALID_SOCKET)
        closesocket(s);
    WSACleanup();
    return text;
#else
    return "127.0.0.1";
#endif
}

std::string uploadRoot() { return std::string(emu::kDataRoot) + "/web/uploads"; }

const char* stateName(InstallState state) {
    switch (state) {
    case InstallState::Queued: return "queued";
    case InstallState::Running: return "running";
    case InstallState::Done: return "done";
    case InstallState::Failed: return "failed";
    case InstallState::Interrupted: return "interrupted";
    }
    return "unknown";
}

web::config::Limits limits() {
    web::config::Limits l;
    l.layouts = (int)Settings::instance().get_mapping_laouts()->size();
#if defined(PLATFORM_SWITCH)
    l.console = true;
    l.maxKbps = 100000;
#endif
    return l;
}

// What the console has now, as the checks see it. UI thread.
web::config::Values current() {
    using web::config::Kind;
    Settings& s = Settings::instance();
    web::config::Values v;
    const auto num = [&v](const char* key, int n) { v[key] = {Kind::Choice, false, n, ""}; };
    const auto on = [&v](const char* key, bool b) { v[key] = {Kind::Bool, b, 0, ""}; };
    const auto text = [&v](const char* key, const std::string& t) { v[key] = {Kind::Text, false, 0, t}; };
    num("fps", s.fps());
    num("resolution", s.resolution());
    num("scale", s.native_resolution_scale());
    num("bitrate", s.bitrate());
    num("frame_pacing", std::clamp(s.frames_queue_size(), 1, 3));
    num("virtual_display", s.virtual_display());
    num("codec", s.video_codec() == H264 ? 0 : 1);
    on("decoder_clock", s.decoder_clock_max());
    on("sops", s.sops());
    on("swap", s.swap_game_face_buttons());
    num("layout", s.get_current_mapping_layout());
    num("overlay_time", s.overlay_options().holdTime);
    num("mouse_time", s.mouse_input_options().holdTime);
    num("guide_system", (int)s.get_guide_system_button());
    num("overlay_system", (int)s.get_overlay_system_button());
    num("rumble", (int)std::lround(s.get_rumble_force() * 100));
    on("dpad", s.swap_joycon_stick_to_dpad());
    num("stick_left", (int)std::lround(s.get_deadzone_stick_left() * 100));
    num("stick_right", (int)std::lround(s.get_deadzone_stick_right() * 100));
    on("pc_audio", s.play_audio());
    on("amplify", s.get_volume_amplification());
    num("keyboard", s.get_keyboard_type() == FULLSIZED ? 1 : 0);
    num("fingers", s.get_keyboard_fingers());
    on("touch", s.touchscreen_mouse_mode());
    on("mouse_keys", s.swap_mouse_keys());
    on("mouse_scroll", s.swap_mouse_scroll());
    num("mouse_speed", s.get_mouse_speed_multiplier());
    on("metrics", s.show_metrics());
    on("metric_fps", s.metrics_mask() & MetricsHud::FPS);
    on("metric_latency", s.metrics_mask() & MetricsHud::LATENCY);
    on("metric_bitrate", s.metrics_mask() & MetricsHud::BITRATE);
    on("metric_loss", s.metrics_mask() & MetricsHud::LOSS);
    num("metrics_position", s.metrics_position());
    num("metrics_color", s.metrics_color());
    num("metrics_background", s.metrics_background());
    text("ss_user", s.screenscraper_user());
    text("ss_password", s.screenscraper_password());
    text("sgdb", s.steamgriddb_key());
    num("theme", s.dark_rooms() ? 1 : 0);
    on("motion", s.reduce_motion());
    on("stream_pause", s.warn_stream_pause());
    on("log", s.write_log());
    on("debug_mode", s.debug_mode());
    on("live_seeding", s.live_seeding());
    num("listen_port", s.listen_port());
    num("seed_cache", s.seed_cache_mb());
    return v;
}

// The same words as the console's Settings. UI thread.
struct Words {
    std::string title, info, unit;
    std::vector<std::string> options;  // in the order of the field's choices
};

Words wordsOf(const std::string& key) {
    using brls::getStr;
    const auto t = [](const char* k) { return getStr(k); };
    const auto onOff = std::vector<std::string>{};
    if (key == "fps")
        return {t("settings/fps"), "", "", {"30", "40", "60", "120"}};
    if (key == "resolution")
        return {t("settings/resolution"), "", "", {t("settings/resolution_native"), "360p", "480p", "540p", "720p", "1080p", "1440p"}};
    if (key == "scale")
        return {t("settings/resolution_scale"), t("settings/info/resolution_scale"), "", {"0.5x", "0.75x", "1.0x", "2.0x"}};
    if (key == "bitrate")
        return {t("settings/video_bitrate"), t("settings/info/bitrate"), "kbps", {}};
    if (key == "frame_pacing")
        return {t("settings/frame_pacing"), t("settings/info/frame_pacing"), "",
                {t("settings/frame_pacing_latency"), t("settings/frame_pacing_balanced"), t("settings/frame_pacing_smooth")}};
    if (key == "virtual_display")
        return {t("settings/virtual_display"), t("settings/info/virtual_display"), "",
                {t("settings/virtual_display_default"), t("hints/on"), t("hints/off")}};
    if (key == "codec")
        return {t("settings/video_codec"), t("settings/info/codec"), "", {getVideoCodecName(H264), getVideoCodecName(H265)}};
    if (key == "decoder_clock")
        return {t("settings/decoder_clock_max"), t("settings/info/decoder_clock_max"), "", {}};
    if (key == "sops")
        return {t("settings/usops"), t("settings/info/usops"), "", {}};
    if (key == "swap")
        return {t("settings/swap_ui"), t("settings/info/swap"), "", {}};
    if (key == "layout") {
        Words w{t("settings/keys_mapping_title"), t("settings/info/layout"), "", {}};
        for (const KeyMappingLayout& layout : *Settings::instance().get_mapping_laouts())
            w.options.push_back(layout.title);
        return w;
    }
    const std::vector<std::string> times{t("settings/overlay_zero_time"), "1", "2", "3", "4", "5"};
    if (key == "overlay_time")
        return {t("settings/overlay") + ": " + t("settings/overlay_time"), "", "", times};
    if (key == "mouse_time")
        return {t("settings/mouse_input") + ": " + t("settings/overlay_time"), "", "", times};
    const std::vector<std::string> system{t("hints/off"), t("settings/buttons/screenshot"), t("settings/buttons/home")};
    if (key == "guide_system")
        return {t("settings/guide_key") + ": " + t("settings/use_system_button"), "", "", system};
    if (key == "overlay_system")
        return {t("settings/overlay") + ": " + t("settings/use_system_button"), "", "", system};
    if (key == "rumble")
        return {t("settings/rumble_force"), "", "%", {}};
    if (key == "dpad")
        return {t("settings/single_joycon") + ": " + t("settings/swap_stick_to_dpad"), "", "", {}};
    if (key == "stick_left" || key == "stick_right")
        return {t("settings/deadzone/title") + ": " + getStr("settings/deadzone/" + key), "", "%", {}};
    if (key == "pc_audio")
        return {t("settings/paop"), "", "", {}};
    if (key == "amplify")
        return {t("settings/volume_amplification"), "", "", {}};
    if (key == "keyboard")
        return {t("settings/keyboard_type"), "", "", {t("settings/keyboard_compact"), t("settings/keyboard_fullsized")}};
    if (key == "fingers")
        return {t("settings/keyboard_fingers"), "", "", {"3", "4", "5", t("hints/off")}};
    if (key == "touch")
        return {t("settings/touchscreen_mouse_mode"), "", "", {}};
    if (key == "mouse_keys")
        return {t("settings/swap_mouse_keys"), "", "", {}};
    if (key == "mouse_scroll")
        return {t("settings/swap_mouse_scroll"), "", "", {}};
    if (key == "mouse_speed")
        return {t("settings/mouse_speed"), "", "", {}};
    if (key == "metrics")
        return {t("settings/show_metrics"), t("settings/info/show_metrics"), "", {}};
    if (key.rfind("metric_", 0) == 0)
        return {getStr("settings/" + key), "", "", {}};
    if (key == "metrics_position")
        return {t("settings/metrics_position"), "", "", MetricsHud::positionNames()};
    if (key == "metrics_color")
        return {t("settings/metrics_color"), "", "", MetricsHud::colorNames()};
    if (key == "metrics_background")
        return {t("settings/metrics_background"), "", "", MetricsHud::backgroundNames()};
    if (key == "ss_user")
        return {t("settings/screenscraper") + ": " + t("settings/screenscraper_user"), t("settings/screenscraper_note"), "", {}};
    if (key == "ss_password")
        return {t("settings/screenscraper") + ": " + t("settings/screenscraper_password"), "", "", {}};
    if (key == "sgdb")
        return {t("settings/steamgriddb") + ": " + t("settings/steamgriddb_key"), t("settings/steamgriddb_note"), "", {}};
    if (key == "theme")
        return {t("settings/theme"), "", "", {t("settings/themes/light"), t("settings/themes/dark")}};
    if (key == "motion")
        return {t("settings/reduce_motion"), t("settings/reduce_motion_note"), "", {}};
    if (key == "stream_pause")
        return {t("settings/warn_stream_pause"), t("settings/warn_stream_pause_note"), "", {}};
    if (key == "log")
        return {t("streaming/show_logs"), "", "", {}};
    if (key == "debug_mode")
        return {t("settings/debug_mode"), t("settings/info/debug_mode"), "", {}};
    if (key == "live_seeding")
        return {t("settings/live_seeding"), t("settings/live_seeding_note"), "", {}};
    if (key == "listen_port")
        return {t("settings/listen_port"), t("settings/listen_port_note"), "port", {}};
    if (key == "seed_cache") {
        Words w{t("settings/seed_cache"), t("settings/seed_cache_note"), "", {}};
        for (int mb : seeding::cacheChoicesMb())
            w.options.push_back(mb == 0 ? t("settings/seed_cache_auto") : std::to_string(mb) + " MiB");
        return w;
    }
    (void)onOff;
    return {key, "", "", {}};
}

// Puts one checked value in place. UI thread.
void apply(const std::string& key, const web::config::Value& v) {
    Settings& s = Settings::instance();
    const int n = v.number;
    if (key == "fps") s.set_fps(n);
    else if (key == "resolution") s.set_resolution(n);
    else if (key == "scale") s.set_native_resolution_scale(n);
    else if (key == "bitrate") s.set_bitrate(n);
    else if (key == "frame_pacing") s.set_frames_queue_size(n);
    else if (key == "virtual_display") s.set_virtual_display((VirtualDisplay)n);
    else if (key == "codec") s.set_video_codec(n == 0 ? H264 : H265);
    else if (key == "decoder_clock") s.set_decoder_clock_max(v.on);
    else if (key == "sops") s.set_sops(v.on);
    else if (key == "swap") s.set_swap_game_face_buttons(v.on);
    else if (key == "layout") s.set_current_mapping_layout(n);
    else if (key == "overlay_time") {
        auto o = s.overlay_options();
        o.holdTime = n;
        s.set_overlay_options(o);
    } else if (key == "mouse_time") {
        auto o = s.mouse_input_options();
        o.holdTime = n;
        s.set_mouse_input_options(o);
    } else if (key == "guide_system") s.set_guide_system_button((ButtonOverrideType)n);
    else if (key == "overlay_system") s.set_overlay_system_button((ButtonOverrideType)n);
    else if (key == "rumble") s.set_rumble_force((n + 0.5f) / 100);
    else if (key == "dpad") s.set_swap_joycon_stick_to_dpad(v.on);
    else if (key == "stick_left") s.set_deadzone_stick_left(n / 100.f);
    else if (key == "stick_right") s.set_deadzone_stick_right(n / 100.f);
    else if (key == "pc_audio") s.set_play_audio(v.on);
    else if (key == "amplify") {
        s.set_volume_amplification(v.on);
        if (!v.on && s.get_volume() > 100)
            s.set_volume(100);
    } else if (key == "keyboard") s.set_keyboard_type(n == 1 ? FULLSIZED : COMPACT);
    else if (key == "fingers") s.set_keyboard_fingers(n);
    else if (key == "touch") s.set_touchscreen_mouse_mode(v.on);
    else if (key == "mouse_keys") s.set_swap_mouse_keys(v.on);
    else if (key == "mouse_scroll") s.set_swap_mouse_scroll(v.on);
    else if (key == "mouse_speed") s.set_mouse_speed_multiplier(n);
    else if (key == "metrics") s.set_show_metrics(v.on);
    else if (key.rfind("metric_", 0) == 0) {
        const int bit = key == "metric_fps" ? MetricsHud::FPS
                        : key == "metric_latency" ? MetricsHud::LATENCY
                        : key == "metric_bitrate" ? MetricsHud::BITRATE
                                                  : MetricsHud::LOSS;
        s.set_metrics_mask(v.on ? s.metrics_mask() | bit : s.metrics_mask() & ~bit);
    } else if (key == "metrics_position") s.set_metrics_position(n);
    else if (key == "metrics_color") s.set_metrics_color(n);
    else if (key == "metrics_background") s.set_metrics_background(n);
    else if (key == "ss_user") s.set_screenscraper_user(v.text);
    else if (key == "ss_password") s.set_screenscraper_password(v.text);
    else if (key == "sgdb") s.set_steamgriddb_key(v.text);
    else if (key == "theme") s.set_dark_rooms(n == 1);
    else if (key == "motion") s.set_reduce_motion(v.on);
    else if (key == "stream_pause") s.set_warn_stream_pause(v.on);
    else if (key == "log") s.set_write_log(v.on);
    else if (key == "debug_mode") s.set_debug_mode(v.on);
    else if (key == "live_seeding") {
        s.set_live_seeding(v.on);
        s.set_seeding_notice_ack(true);  // chosen here: no notice after it
    } else if (key == "listen_port") s.set_listen_port(n);
    else if (key == "seed_cache") s.set_seed_cache_mb(n);
}

class Manager : public web::Backend {
  public:
    Manager() : auth_(random64, steadyMs), api_(*this, auth_) {
        server_.allow = web::allowedPeer;
        // Every request goes to nxlink (EQX_NXLINK builds); the card's
        // library.log only keeps failures, changes and answers other than
        // 2xx/3xx, so a page full of icons does not flood it.
        server_.log = [](const std::string& line) {
            const size_t arrow = line.rfind(" -> ");
            const bool read = line.rfind("web: GET ", 0) == 0 || line.rfind("web: HEAD ", 0) == 0;
            const bool fine = arrow != std::string::npos && arrow + 4 < line.size() &&
                              (line[arrow + 4] == '2' || line[arrow + 4] == '3');
            const bool failed = line.find(" failed") != std::string::npos ||
                                line.find(" busy: ") != std::string::npos;
            if (failed || (arrow != std::string::npos ? !fine || !read : !read)) {
                emu::liblog::write(line);
                emu::liblog::flushSoon();
            } else {
#if defined(EQX_NXLINK)
                brls::Logger::info("{}", line);
#endif
            }
        };
    }

    web::WebAuth& auth() { return auth_; }
    web::HttpServer& server() { return server_; }
    web::WebApi& api() { return api_; }

    // MARK: Backend

    std::string asset(const std::string& name) override {
        // The page's fonts are the ones the console draws with.
        static const std::string fonts = "fonts/";
        const std::string path = name.rfind(fonts, 0) == 0 ? "ui_font/" + name.substr(fonts.size()) : "web/" + name;
        std::ifstream in(std::string(BRLS_RESOURCES) + path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }

    std::string strings() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (strings_.empty()) {
            // The build fills every language with what en-US has.
            const auto load = [](const std::string& locale) -> json_t* {
                json_t* root =
                    json_load_file((std::string(BRLS_RESOURCES) + "i18n/" + locale + "/main.json").c_str(), 0, nullptr);
                json_t* web = root ? json_object_get(root, "web") : nullptr;
                if (web)
                    json_incref(web);
                json_decref(root);
                return web;
            };
            json_t* words = load(locale_);
            if (!words)
                words = load("en-US");
            if (!words)
                words = json_object();
            json_object_set_new(words, "locale", json_string(locale_.c_str()));
            strings_ = dump(words);
        }
        return strings_;
    }

    std::string about() override {
        json_t* out = json_object();
        json_object_set_new(out, "version", json_string(APP_VERSION));
#if defined(PLATFORM_SWITCH)
        json_object_set_new(out, "console", json_true());
#else
        json_object_set_new(out, "console", json_false());
#endif
        return dump(out);
    }

    std::string settings() override {
        std::string out = settingsJson();
        if (out.empty())
            throw web::Busy("settings: the console did not answer");
        return out;
    }

    // The settings as the page shows them. Empty: the UI did not answer.
    static std::string settingsJson() {
        return onUi([] {
                   json_t* out = json_object();
                   json_t* groups = json_array();
                   for (const char* id : {"video", "controls", "audio", "input", "screen", "accounts", "system"}) {
                       json_t* g = json_object();
                       json_object_set_new(g, "id", json_string(id));
                       json_object_set_new(g, "title",
                                           json_string(brls::getStr(std::string("settings/groups/") + id + "/title").c_str()));
                       json_array_append_new(groups, g);
                   }
                   json_object_set_new(out, "groups", groups);
                   const web::config::Values now = current();
                   json_t* fields = json_array();
                   for (const web::config::Field& f : web::config::fields(limits())) {
                       using web::config::Kind;
                       const Words w = wordsOf(f.key);
                       json_t* j = json_object();
                       json_object_set_new(j, "key", json_string(f.key.c_str()));
                       json_object_set_new(j, "group", json_string(f.group.c_str()));
                       json_object_set_new(j, "title", json_string(w.title.c_str()));
                       if (!w.info.empty())
                           json_object_set_new(j, "info", json_string(w.info.c_str()));
                       json_object_set_new(j, "now", json_boolean(f.takes == web::config::Takes::Now));
                       const auto found = now.find(f.key);
                       if (found == now.end()) {
                           json_decref(j);
                           json_decref(fields);
                           json_decref(out);
                           throw std::runtime_error("settings: no value for " + f.key);
                       }
                       const web::config::Value& v = found->second;
                       switch (f.kind) {
                       case Kind::Bool:
                           json_object_set_new(j, "kind", json_string("bool"));
                           json_object_set_new(j, "value", json_boolean(v.on));
                           break;
                       case Kind::Choice: {
                           json_object_set_new(j, "kind", json_string("choice"));
                           json_object_set_new(j, "value", json_integer(v.number));
                           json_t* options = json_array();
                           for (size_t i = 0; i < f.choices.size(); i++) {
                               json_t* o = json_object();
                               json_object_set_new(o, "value", json_integer(f.choices[i]));
                               json_object_set_new(
                                   o, "label",
                                   json_string(i < w.options.size() ? w.options[i].c_str()
                                                                    : std::to_string(f.choices[i]).c_str()));
                               json_array_append_new(options, o);
                           }
                           json_object_set_new(j, "options", options);
                           break;
                       }
                       case Kind::Int:
                           json_object_set_new(j, "kind", json_string("int"));
                           json_object_set_new(j, "value", json_integer(v.number));
                           json_object_set_new(j, "min", json_integer(f.min));
                           json_object_set_new(j, "max", json_integer(f.max));
                           json_object_set_new(j, "unit", json_string(w.unit.c_str()));
                           break;
                       case Kind::Text:
                           json_object_set_new(j, "kind", json_string("text"));
                           json_object_set_new(j, "value", json_string(v.text.c_str()));
                           json_object_set_new(j, "max", json_integer((json_int_t)f.maxLength));
                           break;
                       case Kind::Secret:
                           // Never sent back: only whether there is one.
                           json_object_set_new(j, "kind", json_string("secret"));
                           json_object_set_new(j, "set", json_boolean(!v.text.empty()));
                           json_object_set_new(j, "max", json_integer((json_int_t)f.maxLength));
                           break;
                       }
                       json_array_append_new(fields, j);
                   }
                   json_object_set_new(out, "fields", fields);
                   return dump(out);
               })
            .value_or("");
    }

    bool applySettings(const std::string& json, std::string& result, std::string& error) override {
        struct Outcome {
            bool ok = false;
            std::string result, error;
        };
        const std::optional<Outcome> done = onUi([json] {
            Outcome o;
            web::config::Values next;
            if (!web::config::validate(json, current(), limits(), next, o.error))
                return o;
            Settings& s = Settings::instance();
            Json applied(json_array(), json_decref);
            bool later = false;
            const auto all = web::config::fields(limits());
            try {
                for (const auto& [key, value] : next) {
                    apply(key, value);
                    json_array_append_new(applied.get(), json_string(key.c_str()));
                    const web::config::Field* f = web::config::find(all, key);
                    later |= f && f->takes == web::config::Takes::NextStream;
                }
            } catch (...) {
                s.save();  // what went in stays, as on the console
                throw;
            }
            s.save();
            // What the console's own rows do at once.
            if (next.count("theme"))
                look::enter(look::current());
            if (next.count("log"))
                brls::Application::enableDebuggingView(s.write_log());
            if (next.count("debug_mode"))
                DebugMode::instance().apply(s.debug_mode());
            if (next.count("live_seeding") || next.count("listen_port") || next.count("seed_cache"))
                seeding::apply();
            if (next.count("ss_user") || next.count("ss_password") || next.count("sgdb"))
                DownloadService::instance().credentialsChanged();
            json_t* out = json_object();
            json_object_set_new(out, "applied", applied.release());
            json_object_set_new(out, "next_stream", json_boolean(later));
            o.result = dump(out);
            o.ok = true;
            return o;
        });
        if (!done) {
            error = "busy";
            return false;
        }
        result = done->result;
        error = done->error;
        return done->ok;
    }

    std::string title(uint64_t id) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = titles_.find(id);
            if (it != titles_.end())
                return it->second;
        }
        const std::string name = switchgames::read(id).title;
        std::lock_guard<std::mutex> lock(mutex_);
        titles_[id] = name;
        return name;
    }

    std::string games() override {
        const auto ids = switchgames::list();
        if (!ids)
            return "";
        json_t* out = json_array();
        for (uint64_t id : *ids) {
            const switchgames::Game g = switchgames::read(id);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                titles_[id] = g.title;
            }
            const consolegames::Usage u = consolegames::usage(id);
            json_t* j = json_object();
            json_object_set_new(j, "id", json_string(web::titleIdText(id).c_str()));
            json_object_set_new(j, "title", json_string(g.title.c_str()));
            json_object_set_new(j, "publisher", json_string(g.publisher.c_str()));
            json_object_set_new(j, "version", json_string(g.version.c_str()));
            json_object_set_new(j, "here", json_boolean(g.here));
            if (u.known) {
                json_object_set_new(j, "sd", json_integer((json_int_t)u.sd));
                json_object_set_new(j, "nand", json_integer((json_int_t)u.nand));
                json_object_set_new(j, "base", json_integer((json_int_t)u.base));
                json_object_set_new(j, "update", json_integer((json_int_t)u.update));
                json_object_set_new(j, "dlc", json_integer((json_int_t)u.dlc));
            }
            json_array_append_new(out, j);
        }
        return dump(out);
    }

    std::string icon(uint64_t id) override { return switchgames::icon(id); }

    std::string contents(uint64_t id) override {
        json_t* out = json_array();
        for (const consolegames::Content& c : consolegames::contents(id)) {
            json_t* j = json_object();
            json_object_set_new(j, "id", json_string(web::titleIdText(c.id).c_str()));
            json_object_set_new(j, "kind", json_string(c.kind == consolegames::Kind::Base     ? "base"
                                                       : c.kind == consolegames::Kind::Update ? "update"
                                                                                              : "dlc"));
            json_object_set_new(j, "version", json_integer(c.version));
            json_object_set_new(j, "storage", json_string(c.storage == consolegames::Storage::Sd     ? "sd"
                                                          : c.storage == consolegames::Storage::Nand ? "nand"
                                                          : c.storage == consolegames::Storage::Card ? "card"
                                                                                                     : "other"));
            json_object_set_new(j, "size", json_integer((json_int_t)c.size));
            json_array_append_new(out, j);
        }
        return dump(out);
    }

    bool remove(uint64_t id, uint64_t content, std::string& error) override {
        // Never while the installer may be writing to the console.
        for (const InstallStatus& s : InstallService::instance().snapshot())
            if (s.state == InstallState::Running || s.state == InstallState::Queued) {
                error = "installing";
                return false;
            }
        // Nor under the game itself, suspended behind Equinox.
        if (consolegames::running(id)) {
            error = "running";
            return false;
        }
        if (!consolegames::remove(id, content, error))
            return false;
        brls::sync([] { HomeView::installedChanged(); });
        return true;
    }

    size_t saveCount(std::optional<uint64_t> id) override {
        return consolegames::saveRoots(id, [](uint64_t) { return std::string(); }).size();
    }

    std::function<long(char*, size_t)> saves(std::optional<uint64_t> id, std::string& name,
                                             std::string& error) override {
        auto roots = consolegames::saveRoots(id, [this](uint64_t game) { return title(game); });
        if (roots.empty()) {
            error = "no_save";
            return nullptr;
        }
        char date[16];
        const std::time_t now = std::time(nullptr);
        std::strftime(date, sizeof date, "%Y-%m-%d", std::localtime(&now));
        name = consolegames::folderName((id ? title(*id) : std::string("Equinox")) + " saves " + date) + ".zip";
        // The quotes of the header must stay closed.
        std::replace(name.begin(), name.end(), '"', '\'');
        auto zip = std::make_shared<web::ZipStream>(std::move(roots));
        return [zip](char* buffer, size_t size) { return zip->read(buffer, size); };
    }

    std::string uploadFolder() override { return uploadRoot(); }

    bool freeSpace(const std::string& where, uint64_t& bytes) override {
        if (where == "nand")
            return InstallService::instance().freeSpace(InstallTarget::Internal, bytes);
#if defined(PLATFORM_SWITCH)
        return InstallService::instance().freeSpace(InstallTarget::SdCard, bytes);
#else
        std::error_code ec;
        fs::create_directories(emu::fromUtf8(uploadRoot()), ec);
        const fs::space_info info = fs::space(emu::fromUtf8(uploadRoot()), ec);
        if (ec)
            return false;
        bytes = info.available;
        return true;
#endif
    }

    bool install(const std::string& id, const std::string& name, std::vector<std::string> paths,
                 const std::string& target, std::string& error) override {
        InstallService::order(paths);
        if (!InstallService::instance().submit(id, name, paths,
                                               target == "nand" ? InstallTarget::Internal : InstallTarget::SdCard)) {
            error = "refused";
            return false;
        }
        return true;
    }

    void cancelInstall(const std::string& id) override { InstallService::instance().remove(id); }

    std::string installs() override {
        json_t* out = json_array();
        for (const InstallStatus& s : InstallService::instance().snapshot()) {
            json_t* j = json_object();
            json_object_set_new(j, "id", json_string(s.id.c_str()));
            json_object_set_new(j, "name", json_string(s.name.c_str()));
            json_object_set_new(j, "web", json_boolean(s.id.rfind("web-", 0) == 0));
            json_object_set_new(j, "state", json_string(stateName(s.state)));
            json_object_set_new(j, "packages", json_integer((json_int_t)s.paths.size()));
            json_object_set_new(j, "packagesDone", json_integer(s.packagesDone));
            json_object_set_new(j, "done", json_integer((json_int_t)s.bytesDone));
            json_object_set_new(j, "total", json_integer((json_int_t)s.bytesTotal));
            json_object_set_new(j, "bps", json_integer((json_int_t)s.writeBps));
            json_object_set_new(j, "already", json_boolean(s.alreadyInstalled));
            // Installed as a torrent downloads: listed until the torrent goes;
            // `waiting` for bytes the download has not brought yet.
            json_object_set_new(j, "streamed", json_boolean(s.streamed));
            json_object_set_new(j, "waiting", json_boolean(s.waiting));
            if (!s.error.empty())
                json_object_set_new(j, "error", json_string(s.error.c_str()));
            json_array_append_new(out, j);
        }
        return dump(out);
    }

    // On the UI thread, as the library room reads and writes the same file.
    bool library(Library& now) override {
        const auto read = onUi([] {
            const library::Store store;
            return Library{store.url(), store.statsUrl(), store.prefs().hideFew};
        });
        if (!read)
            return false;
        now = *read;
        return true;
    }

    bool setLibrary(const LibraryChange& change, std::string& error) override {
        // Nothing here throws: Store reports with false and error codes.
        const std::optional<std::string> done = onUi([change]() -> std::string {
            const std::optional<std::string>& url = change.url;
            const std::optional<std::string>& statsUrl = change.statsUrl;
            library::Store store;
            bool catalog = false, stats = false, few = false;
            std::string failed;
            if (url && *url != store.url()) {
                if (store.setUrl(*url))
                    catalog = true;
                else
                    failed = "url";
            }
            if (failed.empty() && statsUrl && *statsUrl != store.statsUrl()) {
                if (store.setStatsUrl(*statsUrl))
                    stats = true;
                else
                    failed = "stats_url";
            }
            if (failed.empty() && change.hideFew) {
                library::Prefs prefs = store.prefs();
                if (prefs.hideFew != *change.hideFew) {
                    prefs.hideFew = *change.hideFew;
                    if (store.setPrefs(prefs))
                        few = true;
                    else
                        failed = "hide_few";
                }
            }
            // One saved and the other not: the open library still follows the one saved.
            // What typing it in the room does: the catalog (and with it the
            // statistics) read again by an open library.
#if defined(EQX_EMU_UI)
            // The limit first: a catalog read again is then listed with it.
            if (few)
                LibraryView::hideFewChanged(*change.hideFew);
            if (catalog || stats)
                LibraryView::urlChanged(catalog);
#endif
            if (catalog || stats)
                emu::liblog::write(std::string("web: library ") + (catalog ? "catalog" : "") +
                                   (catalog && stats ? " and " : "") + (stats ? "statistics" : "") +
                                   " address saved");
            if (few)
                emu::liblog::write("web: library hides games with up to " + std::to_string(*change.hideFew) +
                                   " sources");
            return failed;
        });
        if (!done) {
            error = "busy";
            return false;
        }
        error = *done;
        if (!error.empty())
            error += ": not_saved";
        return error.empty();
    }

    // On the UI thread, as the library room reads and writes the same file.
    bool fileSources(std::vector<FileSource>& now) override {
        const auto read = onUi([] {
            std::vector<FileSource> list;
            library::files::Sources sources;
            library::files::loadSources(fileSourcesPath(), sources);
            for (const std::string& url : sources.urls)
                list.push_back({library::files::sourceIdOf(url), url});
            return list;
        });
        if (!read)
            return false;
        now = *read;
        return true;
    }

    bool addFileSource(const std::string& url, std::string& error) override {
        const auto done = onUi([url]() -> std::string {
            library::files::Sources sources;
            library::files::loadSources(fileSourcesPath(), sources);
            if (sources.urls.size() >= library::files::kMaxSourceUrls)
                return "limit";
            if (std::find(sources.urls.begin(), sources.urls.end(), url) != sources.urls.end())
                return "duplicate";
            sources.urls.push_back(url);
            if (!saveFileSources(sources))
                return "not_saved";
            emu::liblog::write("web: file source added");
            return "";
        });
        if (!done) {
            error = "busy";
            return false;
        }
        error = *done;
        return error.empty();
    }

    bool removeFileSource(const std::string& id, std::string& error) override {
        const auto done = onUi([id]() -> std::string {
            library::files::Sources sources;
            library::files::loadSources(fileSourcesPath(), sources);
            const auto found = std::find_if(sources.urls.begin(), sources.urls.end(), [&id](const std::string& url) {
                return library::files::sourceIdOf(url) == id;
            });
            if (found == sources.urls.end())
                return "not_found";
            sources.urls.erase(found);
            if (!saveFileSources(sources))
                return "not_saved";
            emu::liblog::write("web: file source removed");
            return "";
        });
        if (!done) {
            error = "busy";
            return false;
        }
        error = *done;
        return error.empty();
    }

    static std::string fileSourcesPath() { return library::folder() + "/cache/file_sources.json"; }

    // Saved, then an open library reads them again (UI thread).
    static bool saveFileSources(const library::files::Sources& sources) {
        std::error_code ignored;
        std::filesystem::create_directories(library::folder() + "/cache", ignored);
        if (library::files::saveSources(fileSourcesPath(), sources) == library::files::SaveResult::Unchanged)
            return false;
#if defined(EQX_EMU_UI)
        LibraryView::fileSourcesChanged();
#endif
        return true;
    }

    void did(const std::string& action) override {
        std::lock_guard<std::mutex> lock(mutex_);
        last_ = action;
        lastAt_ = (int64_t)std::time(nullptr);
        changes_++;
    }

    // MARK: State

    std::string last() {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_;
    }
    int64_t lastAt() {
        std::lock_guard<std::mutex> lock(mutex_);
        return lastAt_;
    }
    unsigned changes() {
        std::lock_guard<std::mutex> lock(mutex_);
        return changes_;
    }
    void bump() {
        std::lock_guard<std::mutex> lock(mutex_);
        changes_++;
    }
    void setLocale(const std::string& locale) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (locale_ != locale)
            strings_.clear();
        locale_ = locale;
    }

  private:
    web::WebAuth auth_;
    web::HttpServer server_;
    web::WebApi api_;
    std::mutex mutex_;
    std::map<uint64_t, std::string> titles_;
    std::string strings_, locale_ = "en-US", last_;
    int64_t lastAt_ = 0;
    unsigned changes_ = 0;
};

Manager* gManager = nullptr;
int gSuspended = 0;
std::string gError, gLan, gTailnet;
#ifdef EQX_TAILSCALE
brls::RepeatingTimer* gWatch = nullptr;
bool gTailnetUp = false;
#endif

Manager& manager() {
    if (!gManager)
        gManager = new Manager();
    return *gManager;
}

#ifdef EQX_TAILSCALE
// The tailnet's own address, while Equinox's tailnet is up.
std::string tailnetAddress() {
    const tailscale::Status ts = tailscale::status();
    return ts.running && ts.authorized && !ts.address.empty() ? ts.address : "";
}
#endif

// `restart`: back at once (the tailnet came or went). Files already received
// stay; the page drops its batch itself if its upload was cut.
void stopServer(bool restart = false) {
    Manager& m = manager();
    if (!m.server().running())
        return;
    gStopping = true;
    m.server().stop();
    gStopping = false;
    // Whatever was half sent goes; what was handed to the installer stays.
    if (!restart)
        m.api().dropUnsubmitted();
    m.bump();
}

void startServer() {
    Manager& m = manager();
    if (m.server().running())
        return;
    m.setLocale(brls::Application::getLocale());
    std::vector<uint16_t> ports{80};
    for (uint16_t p = 8080; p < 8090; p++)
        ports.push_back(p);
    gError.clear();
    std::string why;
    if (!m.server().start(&m.api(), ports, 0, why))
        gError = why;
    gLan = lanAddress();
#ifdef EQX_TAILSCALE
    // A listener made while the tailnet runs also listens on it (tailscale-nx's
    // socket layer); one made before does not: so it is made again on a change.
    gTailnetUp = !tailnetAddress().empty();
    gTailnet = gTailnetUp ? tailnetAddress() : "";
#endif
    m.bump();
}

void refresh() {
    const bool want = Settings::instance().web_manager() && gSuspended == 0;
    if (want)
        startServer();
    else
        stopServer();
}

void watchInstalls() {
    // Never unsubscribed: it lives as long as the app.
    InstallService::instance().subscribe([](const InstallEvent& event) {
        const InstallStatus& s = event.status;
        if (s.id.rfind("web-", 0) != 0)
            return;
        // Done, or dropped from the queue: the uploaded packages go, off the
        // UI thread (gigabytes on a FAT32 card take a while).
        if (event.removed || s.state == InstallState::Done) {
            if (gManager)
                gManager->api().forget(s.id);
            std::thread([folder = uploadRoot() + "/" + s.id] {
                std::error_code ec;
                fs::remove_all(emu::fromUtf8(folder), ec);
            }).detach();
        }
        if (!event.removed && s.state == InstallState::Done)
            brls::Application::notify(brls::getStr(s.alreadyInstalled ? "settings/web/already_notice" : "settings/web/installed_notice", s.name));
    });
}

// Folders of uploads that nothing waits for any more.
void sweepUploads() {
    std::error_code ec;
    std::set<std::string> waiting;
    for (const InstallStatus& s : InstallService::instance().snapshot())
        waiting.insert(s.id);
    for (const auto& entry : fs::directory_iterator(emu::fromUtf8(uploadRoot()), ec)) {
        const std::string name = emu::toUtf8(entry.path().filename());
        if (!waiting.count(name))
            fs::remove_all(entry.path(), ec);
    }
}

}  // namespace

void init() {
    watchInstalls();
    sweepUploads();
#ifdef EQX_TAILSCALE
    gWatch = new brls::RepeatingTimer();
    gWatch->setCallback([] {
        const bool up = !tailnetAddress().empty();
        if (!manager().server().running() || up == gTailnetUp)
            return;
        stopServer(true);
        refresh();
    });
    gWatch->start(1000);
#endif
    refresh();
}

void turn(bool on) {
    Settings::instance().set_web_manager(on);
    Settings::instance().save();
    if (!on)
        manager().auth().revokeAll();
    refresh();
}

void shutdown() {
#ifdef EQX_TAILSCALE
    if (gWatch)
        gWatch->stop();
#endif
    if (gManager)
        stopServer();
}

void suspend(std::function<void()> stopped) {
    gSuspended++;
    refresh();
    if (stopped)
        stopped();
}

void resumeAll() {
    if (gSuspended > 0)
        gSuspended--;
    refresh();
}

Status status() {
    Manager& m = manager();
    Status s;
    s.on = Settings::instance().web_manager();
    s.serving = m.server().running();
    s.paused = s.on && gSuspended > 0;
    const uint16_t port = m.server().port();
    const std::string tail = port == 80 ? "" : ":" + std::to_string(port);
    if (s.serving && !gLan.empty())
        s.lan = "http://" + gLan + tail;
    if (s.serving && !gTailnet.empty())
        s.tailnet = "http://" + gTailnet + tail;
    s.pin = m.auth().pin();
    s.error = s.on && !s.serving && !s.paused ? (gError.empty() ? "unknown" : gError) : "";
    s.browsers = m.server().connections();
    s.sessions = m.auth().sessions();
    s.last = m.last();
    s.lastAt = m.lastAt();
    return s;
}

unsigned changes() {
    Manager& m = manager();
    return m.changes() + m.auth().changes() * 7919u + (unsigned)m.server().connections() * 31u;
}

void newPin() { manager().auth().newPin(); }

void revokeSessions() { manager().auth().revokeAll(); }

}  // namespace webmgr
