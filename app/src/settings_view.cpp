//
//  settings_view.cpp
//  Equinox
//

#include "settings_view.hpp"

#include "Settings.hpp"
#include "StreamCapacity.hpp"
#include "Updater.hpp"
#include "UpscalingSupport.hpp"
#include "button_selecting_dialog.hpp"
#include "download_service.hpp"
#include "emu/SsCredentials.hpp"
#include "home_view.hpp"
#include "look.hpp"
#include "streaming_input_overlay.hpp"
#include "streaming_view.hpp"
#include "mapping_layout_editor.hpp"
#include "options_sheet.hpp"

#include <algorithm>
#include <cmath>
#include <fmt/core.h>

using namespace brls;
using namespace brls::literals;

namespace {

#if defined(PLATFORM_SWITCH)
constexpr int kMaxKbps = 100000;
// Rough Wi-Fi comfort limits of the Switch.
constexpr int kRiskyKbps = 50000, kLagKbps = 80000;
#else
constexpr int kMaxKbps = 150000;
constexpr int kRiskyKbps = 80000, kLagKbps = 120000;
#endif

std::string mbps(int kbps) { return fmt::format("{:.1f}", kbps / 1000.0f); }

// Same native-size source as MoonlightSession::start.
int minRecommended(const StreamChoice& c) {
    const Settings& s = Settings::instance();
    const bool native = c.resolution == -1;
    auto [w, h] = stream_size_for(c.resolution, native ? Application::windowWidth : 0,
                                  native ? Application::windowHeight : 0, s.native_resolution_scale());
    return min_recommended_bitrate_kbps(w, h, c.fps, s.video_codec());
}

// Below the minimum the picture suffers, then an ideal range, then values the
// network may not keep up with. High resolutions push the limits up so the
// ideal range never vanishes.
std::string bitrateAdvice(const StreamChoice& c) {
    const int kbps = c.bitrate, least = minRecommended(c);
    const int risky = std::max(kRiskyKbps, least * 2);
    const char* zone = kbps < least                                ? "settings/bitrate_below_min"
                       : kbps < risky                              ? "settings/bitrate_ideal"
                       : kbps < std::max(kLagKbps, risky * 3 / 2) ? "settings/bitrate_risky"
                                                                   : "settings/bitrate_lag";
    return brls::getStr("settings/bitrate_min_hint", mbps(kbps), mbps(least)) + " · " + brls::getStr(zone);
}

const std::vector<int> kRates{30, 40, 60, 120};
const std::vector<int> kHeights{-1, 360, 480, 540, 720, 1080, 1440};

std::vector<std::string> rateNames() { return {"30", "40", "60", "120"}; }
std::vector<std::string> heightNames() {
    return {"settings/resolution_native"_i18n, "360p", "480p", "540p", "720p", "1080p", "1440p"};
}

std::string about(const std::string& setting) { return brls::getStr("settings/info/" + setting); }

// The position of the value, or `otherwise`.
int placeOf(const std::vector<int>& values, int value, int otherwise = 0) {
    const auto found = std::find(values.begin(), values.end(), value);
    return found == values.end() ? otherwise : (int)(found - values.begin());
}

std::string buttonNames(const std::vector<ControllerButton>& buttons) {
    std::string text;
    for (const ControllerButton button : buttons)
        text += (text.empty() ? "" : " + ") + Hint::getKeyIcon(button, true);
    return text.empty() ? "hints/off"_i18n : text;
}

} // namespace

const std::vector<std::string>& SettingsView::groups() {
    static const std::vector<std::string> ids{"video", "audio", "controls", "shortcuts", "input", "system"};
    return ids;
}

SettingsView::SettingsView(const std::string& group, StreamingView* stream) : group(group), stream(stream) {
    getAppletFrameItem()->title = brls::getStr("settings/groups/" + group + "/title");
    if (group == "system") {
        preview = new MetricsPreview();
        preview->setPositionType(PositionType::ABSOLUTE);
        preview->setPositionTop(20);
        preview->setPositionLeft(616);
        preview->setWidth(560);
        preview->setHeight(300);
        preview->setMarginTop(0);
        preview->setMarginLeft(0);
        addView(preview);
    }
    if (group == "controls") {
        registerAction("common/edit"_i18n, BUTTON_Y, [this](View*) {
            editLayout(Settings::instance().get_current_mapping_layout());
            return true;
        });
    }
    onMove = [this] {
        if (preview)
            preview->setAlpha(Settings::instance().show_metrics() && selected().rfind("metric", 0) == 0 ? 1 : 0);
        const int layout = Settings::instance().get_current_mapping_layout();
        const auto& all = *Settings::instance().get_mapping_laouts();
        setActionAvailable(BUTTON_Y, selected() == "layout" && layout < (int)all.size() && all[layout].editable);
    };
    fill();
}

SettingsView::SettingsView(const Host& pc) : group("pc"), stream(nullptr), pc(pc) {
    getAppletFrameItem()->title = brls::getStr("settings/pc_title", pc.hostname);
    fill();
}

SettingsView::~SettingsView() { Settings::instance().save(); }

void SettingsView::build() {
    if (stream)
        playing();
    else if (pc)
        pcStream();
    else if (group == "video")
        video();
    else if (group == "audio")
        audio();
    else if (group == "controls")
        controls();
    else if (group == "shortcuts")
        shortcuts();
    else if (group == "input")
        input();
    else
        system();
}

// MARK: - Rows

void SettingsView::text(const std::string& key, const std::string& title, const std::string& value,
                        const std::string& now, std::function<void(const std::string&)> set,
                        const std::string& info) {
    std::shared_ptr<bool> token = alive;
    add(key, title, value, info,
        [this, token, title, now, set] {
            Application::getImeManager()->openForText(
                [this, token, set](const std::string& typed) {
                    set(typed);
                    DownloadService::instance().credentialsChanged();
                    if (*token)
                        fill();
                },
                title, "", 64, now, 0);
        },
        nullptr);
}

void SettingsView::buttons(const std::string& key, const std::string& message,
                           const std::vector<ControllerButton>& now,
                           std::function<void(std::vector<ControllerButton>)> set) {
    std::shared_ptr<bool> token = alive;
    add(key, section, buttonNames(now), "",
        [this, token, message, set] {
            ButtonSelectingDialog::create(message, [this, token, set](auto buttons) {
                set(buttons);
                if (*token)
                    fill();
            })->open();
        },
        nullptr);
}

// The button that opens the guide or the overlay; each has its own.
void SettingsView::systemButton(const std::string& key, bool guide) {
#if defined(PLATFORM_SWITCH)
    Settings& s = Settings::instance();
    choice(key, "settings/use_system_button"_i18n,
           {"hints/off"_i18n, "settings/buttons/screenshot"_i18n, "settings/buttons/home"_i18n},
           (int)(guide ? s.get_guide_system_button() : s.get_overlay_system_button()), [guide](int value) {
               Settings& s = Settings::instance();
               const auto next = (ButtonOverrideType)value;
               if (value != 0 && next == (guide ? s.get_overlay_system_button() : s.get_guide_system_button())) {
                   Application::notify("settings/system_button_duplication_error"_i18n);
                   return;
               }
               if (guide)
                   s.set_guide_system_button(next);
               else
                   s.set_overlay_system_button(next);
           });
#endif
}

// MARK: - Groups

void SettingsView::video() {
    Settings& s = Settings::instance();
    section = "settings/quality"_i18n;

    choice("fps", "settings/fps"_i18n, rateNames(), placeOf(kRates, s.fps(), 2),
           [](int i) { Settings::instance().set_fps(kRates[i]); },
           s.fps() > 60 ? "settings/fps_battery"_i18n : "");

    // Maps to frames_queue_size: 1 = no jitter reserve, 2 = one frame,
    // 3+ = two frames.
    const std::vector<std::string> pacings{"settings/frame_pacing_latency"_i18n, "settings/frame_pacing_balanced"_i18n,
                                           "settings/frame_pacing_smooth"_i18n};
    // Average milliseconds in AVFrameQueue before a 60 Hz screen draws the
    // frame, simulated for each of `kRates`.
    static const int waits[][3] = {{10, 60, 95}, {10, 45, 70}, {10, 30, 45}, {5, 30, 35}};
    const int rate = placeOf(kRates, s.fps(), 2);
    std::string wait = brls::getStr("settings/frame_pacing_wait", kRates[rate]);
    for (int i = 0; i < 3; i++)
        wait += "\n" + pacings[i] + ": " + std::to_string(waits[rate][i]) + " ms";
    choice("frame_pacing", "settings/frame_pacing"_i18n, pacings, std::clamp(s.frames_queue_size(), 1, 3) - 1,
           [](int i) { Settings::instance().set_frames_queue_size(i + 1); }, wait + "\n\n" + about("frame_pacing"));

    choice("resolution", "settings/resolution"_i18n, heightNames(), placeOf(kHeights, s.resolution()),
           [](int i) { Settings::instance().set_resolution(kHeights[i]); },
           s.resolution() > 720 ? "settings/resolution_battery"_i18n : "");

    static const std::vector<int> scales{50, 75, 100, 200};
    if (s.resolution() == -1)
        choice("scale", "settings/resolution_scale"_i18n, {"0.5x", "0.75x", "1.0x", "2.0x"},
               placeOf(scales, s.native_resolution_scale(), 2),
               [](int i) { Settings::instance().set_native_resolution_scale(scales[i]); },
               (s.native_resolution_scale() > 100 ? "settings/resolution_battery"_i18n + "\n\n" : "") +
                   about("resolution_scale"));

    choice("virtual_display", "settings/virtual_display"_i18n,
           {"settings/virtual_display_default"_i18n, "hints/on"_i18n, "hints/off"_i18n}, s.virtual_display(),
           [](int i) { Settings::instance().set_virtual_display((VirtualDisplay)i); }, about("virtual_display"));
    toggle("sops", "settings/usops"_i18n, s.sops(), [](bool on) { Settings::instance().set_sops(on); },
           about("usops"));

    static const std::vector<int> codecs{H264, H265};
    choice("codec", "settings/video_codec"_i18n, {getVideoCodecName(H264), getVideoCodecName(H265)},
           placeOf(codecs, s.video_codec()),
           [](int i) { Settings::instance().set_video_codec((VideoCodec)codecs[i]); }, about("codec"));

    static const std::vector<int> threads{0, 2, 3, 4};
    choice("threads", "settings/decoder_threads"_i18n, {"settings/zero_threads"_i18n, "2", "3", "4"},
           placeOf(threads, s.decoder_threads()),
           [](int i) { Settings::instance().set_decoder_threads(threads[i]); }, about("decoder"));

    add("hw", "settings/use_hw_decoding"_i18n, s.use_hw_decoding() ? "hints/on"_i18n : "hints/off"_i18n,
        about("use_hw_decoding"), nullptr, nullptr, -1, true);

    amount("bitrate", "settings/video_bitrate"_i18n, {s.bitrate(), 500, kMaxKbps, 1000, mbps(s.bitrate()) + " Mbps"},
           [](int kbps) { Settings::instance().set_bitrate(kbps); },
           bitrateAdvice(s.global_stream()) + "\n\n" + about("bitrate"));

    image();
}

// Off: the PC follows Settings > Video, whose values show greyed out. On:
// it starts from them and keeps its own.
void SettingsView::pcStream() {
    Settings& s = Settings::instance();
    const Host host = *pc;
    const std::optional<StreamChoice> own = s.host_stream(host);
    const StreamChoice c = own.value_or(s.global_stream());
    toggle("own", "settings/pc_own"_i18n, own.has_value(),
           [host](bool on) {
               Settings& s = Settings::instance();
               s.set_host_stream(host, on ? std::optional(s.global_stream()) : std::nullopt);
           },
           about("pc_own"));

    const std::string rate = rateNames()[placeOf(kRates, c.fps, 2)];
    const std::string height = heightNames()[placeOf(kHeights, c.resolution, 5)];
    const std::string bitrate = mbps(c.bitrate) + " Mbps";
    if (!own) {
        add("fps", "settings/fps"_i18n, rate, about("pc_own"), nullptr, nullptr, -1, true);
        add("resolution", "settings/resolution"_i18n, height, about("pc_own"), nullptr, nullptr, -1, true);
        add("bitrate", "settings/video_bitrate"_i18n, bitrate, about("pc_own"), nullptr, nullptr, -1, true);
        return;
    }
    const auto change = [host, c](auto edit) {
        StreamChoice next = c;
        edit(next);
        Settings::instance().set_host_stream(host, next);
    };
    choice("fps", "settings/fps"_i18n, rateNames(), placeOf(kRates, c.fps, 2),
           [change](int i) { change([i](StreamChoice& n) { n.fps = kRates[i]; }); },
           c.fps > 60 ? "settings/fps_battery"_i18n : "");
    choice("resolution", "settings/resolution"_i18n, heightNames(), placeOf(kHeights, c.resolution, 5),
           [change](int i) { change([i](StreamChoice& n) { n.resolution = kHeights[i]; }); },
           c.resolution > 720 ? "settings/resolution_battery"_i18n : "");
    amount("bitrate", "settings/video_bitrate"_i18n, {c.bitrate, 500, kMaxKbps, 1000, bitrate},
           [change](int kbps) { change([kbps](StreamChoice& n) { n.bitrate = kbps; }); },
           bitrateAdvice(c) + "\n\n" + about("bitrate"));
}

void SettingsView::image() {
#ifdef SUPPORT_UPSCALING
    if (!isVideoUpscalingSupported())
        return;
    Settings& s = Settings::instance();
    section = "settings/image_adjustments"_i18n;
    toggle("dithering", "settings/dithering"_i18n, s.dithering(),
           [](bool on) { Settings::instance().set_dithering(on); }, about("dithering"));
    if (s.dithering()) {
        const int level = (int)s.dithering_strength();
        amount("dithering_strength", "settings/dithering"_i18n, {level, 1, 10, 1, std::to_string(level) + "/10"},
               [](int value) { Settings::instance().set_dithering_strength((float)value); }, about("dithering"));
    }
    toggle("upscaling", "settings/upscaling"_i18n, s.upscaling(),
           [](bool on) { Settings::instance().set_upscaling(on); }, about("upscaling"));
    toggle("rcas", "settings/rcas_sharpening"_i18n, s.rcas(), [](bool on) { Settings::instance().set_rcas(on); },
           about("rcas"));
    if (s.rcas()) {
        const int level = (int)std::lround(s.rcas_strength() * 100);
        amount("rcas_strength", "settings/rcas_sharpening"_i18n, {level, 0, 100, 5, std::to_string(level) + "%"},
               [](int value) { Settings::instance().set_rcas_strength((value + 0.5f) / 100); }, about("rcas"));
    }
#endif
}

void SettingsView::audio() {
    Settings& s = Settings::instance();
    section = "settings/stream_settings"_i18n;
#if defined(__SWITCH__)
    choice("backend", "settings/audio_backend"_i18n, {"Audren"}, 0,
           [](int) { Settings::instance().set_audio_backend(AUDREN); });
#elif defined(__SDL3__)
    choice("backend", "settings/audio_backend"_i18n, {"SDL3"}, 0,
           [](int i) { Settings::instance().set_audio_backend((AudioBackend)i); });
#elif defined(__SDL2__)
    choice("backend", "settings/audio_backend"_i18n, {"SDL2"}, 0,
           [](int i) { Settings::instance().set_audio_backend((AudioBackend)i); });
#endif
    toggle("pc_audio", "settings/paop"_i18n, s.play_audio(), [](bool on) { Settings::instance().set_play_audio(on); });
    toggle("amplify", "settings/volume_amplification"_i18n, s.get_volume_amplification(), [](bool on) {
        Settings::instance().set_volume_amplification(on);
        if (!on && Settings::instance().get_volume() > 100)
            Settings::instance().set_volume(100);
    });
}

void SettingsView::controls() {
    Settings& s = Settings::instance();
    section = "settings/keys"_i18n;
    toggle("swap", "settings/swap_ui"_i18n, s.swap_game_face_buttons(),
           [](bool on) { Settings::instance().set_swap_game_face_buttons(on); });
    layouts();

    section = "settings/deadzone/title"_i18n;
    const auto zone = [this](const std::string& key, float now, std::function<void(float)> set) {
        const int percent = (int)std::lround(now * 100);
        amount(key, section + ": " + brls::getStr("settings/deadzone/" + key),
               {percent, 0, 99, 1, percent > 0 ? std::to_string(percent) + "%" : "hints/off"_i18n},
               [set](int value) { set(value / 100.f); });
    };
    zone("stick_left", s.get_deadzone_stick_left(),
         [](float value) { Settings::instance().set_deadzone_stick_left(value); });
    zone("stick_right", s.get_deadzone_stick_right(),
         [](float value) { Settings::instance().set_deadzone_stick_right(value); });

    feel();
}

void SettingsView::feel() {
    Settings& s = Settings::instance();
    section = "settings/keys"_i18n;
    const int rumble = (int)std::lround(s.get_rumble_force() * 100);
    amount("rumble", "settings/rumble_force"_i18n, {rumble, 0, 100, 5, std::to_string(rumble) + "%"},
           [](int value) { Settings::instance().set_rumble_force((value + 0.5f) / 100); });

    section = "settings/single_joycon"_i18n;
    toggle("dpad", "settings/swap_stick_to_dpad"_i18n, s.swap_joycon_stick_to_dpad(),
           [](bool on) { Settings::instance().set_swap_joycon_stick_to_dpad(on); });
}

void SettingsView::layouts() {
    Settings& s = Settings::instance();
    std::vector<std::string> names;
    for (const KeyMappingLayout& layout : *s.get_mapping_laouts())
        names.push_back(layout.title);
    const int now = s.get_current_mapping_layout(), count = (int)names.size();
    const std::string title = "settings/keys_mapping_title"_i18n;
    const auto put = [this](int next) {
        Settings::instance().set_current_mapping_layout(next);
        fill();
    };
    add("layout", title, names[std::clamp(now, 0, count - 1)], "",
        [this, names, title, now, put] {
            std::vector<OptionsSheet::Item> options;
            for (int i = 0; i < (int)names.size(); i++)
                options.push_back({names[i], [put, i] { put(i); }});
            options.push_back({"settings/keys_mapping_create_new"_i18n, [this, put] {
                                   KeyMappingLayout layout;
                                   layout.title = "settings/keys_mapping_new_title"_i18n;
                                   layout.editable = true;
                                   auto* all = Settings::instance().get_mapping_laouts();
                                   all->push_back(layout);
                                   put((int)all->size() - 1);
                                   editLayout((int)all->size() - 1);
                               }});
            OptionsSheet::open(title, std::move(options), now);
        },
        [put, now, count](int direction) { put((now + direction + count) % count); });
}

void SettingsView::editLayout(int index) {
    std::shared_ptr<bool> token = alive;
    HomeView::presentWithHeader(this, new MappingLayoutEditor(index, [this, token] {
        if (*token)
            fill();
    }));
}

void SettingsView::shortcuts() {
    const std::vector<std::string> times{"settings/overlay_zero_time"_i18n, "1", "2", "3", "4", "5"};
    Settings& s = Settings::instance();

    section = "settings/guide_key"_i18n;
    buttons("guide", "settings/guide_key_setup_message"_i18n, s.guide_key_options().buttons, [](auto buttons) {
        auto options = Settings::instance().guide_key_options();
        options.buttons = buttons;
        Settings::instance().set_guide_key_options(options);
    });
    systemButton("guide_system", true);

    if (stream)
        return;
    section = "settings/overlay"_i18n;
    buttons("overlay", "settings/overlay_setup_message"_i18n, s.overlay_options().buttons, [](auto buttons) {
        if (buttons.empty())
            return;
        auto options = Settings::instance().overlay_options();
        options.buttons = buttons;
        Settings::instance().set_overlay_options(options);
    });
    choice("overlay_time", "settings/overlay_time"_i18n, times, s.overlay_options().holdTime, [](int i) {
        auto options = Settings::instance().overlay_options();
        options.holdTime = i;
        Settings::instance().set_overlay_options(options);
    });
    systemButton("overlay_system", false);

    section = "settings/mouse_input"_i18n;
    buttons("mouse", "settings/mouse_input_setup_message"_i18n, s.mouse_input_options().buttons, [](auto buttons) {
        auto options = Settings::instance().mouse_input_options();
        options.buttons = buttons;
        Settings::instance().set_mouse_input_options(options);
    });
    choice("mouse_time", "settings/overlay_time"_i18n, times, s.mouse_input_options().holdTime, [](int i) {
        auto options = Settings::instance().mouse_input_options();
        options.holdTime = i;
        Settings::instance().set_mouse_input_options(options);
    });
}

void SettingsView::input() {
    Settings& s = Settings::instance();
    section = "settings/keyboard"_i18n;
    choice("keyboard", "settings/keyboard_type"_i18n,
           {"settings/keyboard_compact"_i18n, "settings/keyboard_fullsized"_i18n},
           s.get_keyboard_type() == FULLSIZED ? 1 : 0,
           [](int i) { Settings::instance().set_keyboard_type(i == 1 ? FULLSIZED : COMPACT); });
    static const std::vector<int> fingers{3, 4, 5, -1};
    choice("fingers", "settings/keyboard_fingers"_i18n, {"3", "4", "5", "hints/off"_i18n},
           placeOf(fingers, s.get_keyboard_fingers()),
           [](int i) { Settings::instance().set_keyboard_fingers(fingers[i]); });

    section = "settings/mouse"_i18n;
    toggle("touch", "settings/touchscreen_mouse_mode"_i18n, s.touchscreen_mouse_mode(),
           [](bool on) { Settings::instance().set_touchscreen_mouse_mode(on); });
    toggle("mouse_keys", "settings/swap_mouse_keys"_i18n, s.swap_mouse_keys(),
           [](bool on) { Settings::instance().set_swap_mouse_keys(on); });
    toggle("mouse_scroll", "settings/swap_mouse_scroll"_i18n, s.swap_mouse_scroll(),
           [](bool on) { Settings::instance().set_swap_mouse_scroll(on); });
    const int speed = s.get_mouse_speed_multiplier();
    amount("mouse_speed", "settings/mouse_speed"_i18n,
           {speed, 0, 100, 5, fmt::format("x{:.1f}", speed / 100.0f * 1.5f + 0.5f)},
           [](int value) { Settings::instance().set_mouse_speed_multiplier(value); });
}

// While a game streams.
void SettingsView::playing() {
    Settings& s = Settings::instance();
    StreamingView* game = stream;
    const auto leave = [](std::function<void()> then) {
        return [then] { Application::popActivity(TransitionAnimation::FADE, then); };
    };
    section = "streaming/options"_i18n;
    add("mouse_mode", "streaming/mouse_input"_i18n, "", "",
        leave([game] { Application::pushActivity(new Activity(new StreamingInputOverlay(game))); }), nullptr);
    add("disconnect", "streaming/disconnect"_i18n, "", "", leave([game] { game->terminate(false); }), nullptr);
    add("terminate", "streaming/terminate"_i18n, "", "", leave([game] { game->terminate(true); }), nullptr);

    const int loudest = s.get_volume_amplification() ? 500 : 100;
    amount("volume", "streaming/volume"_i18n, {s.get_volume(), 0, loudest, 5, std::to_string(s.get_volume()) + "%"},
           [](int value) { Settings::instance().set_volume(value); });
    image();
    feel();
    input();
    shortcuts();

    toggle("metrics", "settings/show_metrics"_i18n, s.show_metrics(),
           [](bool on) { Settings::instance().set_show_metrics(on); });
    toggle("stats", "streaming/debug_info"_i18n, game->draw_stats, [game](bool on) { game->draw_stats = on; });
    toggle("log", "streaming/show_logs"_i18n, s.write_log(), [](bool on) {
        Settings::instance().set_write_log(on);
        Application::enableDebuggingView(on);
    });
}

void SettingsView::system() {
    Settings& s = Settings::instance();
    section = "settings/interface"_i18n;
    choice("theme", "settings/theme"_i18n, {"settings/themes/light"_i18n, "settings/themes/dark"_i18n},
           s.dark_rooms() ? 1 : 0, [](int i) {
               Settings::instance().set_dark_rooms(i == 1);
               Settings::instance().save();
               look::enter(look::current());
           });
    toggle("motion", "settings/reduce_motion"_i18n, s.reduce_motion(),
           [](bool on) { Settings::instance().set_reduce_motion(on); }, "settings/reduce_motion_note"_i18n);

    section = "settings/screenscraper"_i18n;
    // The account is kept either way; a build without the developer key never
    // sends it.
    const std::string account = emu::ssDevConfigured() ? "settings/screenscraper_note"_i18n
                                                       : "settings/screenscraper_no_dev"_i18n;
    const std::string none = "hints/off"_i18n;
    text("ss_user", section + ": " + "settings/screenscraper_user"_i18n, s.screenscraper_user().empty() ? none : s.screenscraper_user(),
         s.screenscraper_user(), [](const std::string& typed) { Settings::instance().set_screenscraper_user(typed); },
         account);
    text("ss_password", section + ": " + "settings/screenscraper_password"_i18n, s.screenscraper_password().empty() ? none : "••••",
         s.screenscraper_password(),
         [](const std::string& typed) { Settings::instance().set_screenscraper_password(typed); }, account);

    section = "settings/steamgriddb"_i18n;
    const std::string key = s.steamgriddb_key();
    text("sgdb", section + ": " + "settings/steamgriddb_key"_i18n,
         key.empty()                                  ? none
         : DownloadService::instance().sgdbRejected() ? "settings/steamgriddb_refused"_i18n
                                                      : "••••" + key.substr(key.size() > 4 ? key.size() - 4 : 0),
         key,
         [](const std::string& typed) {
             std::string clean;
             for (char c : typed)
                 if (c != ' ' && c != '\t')
                     clean += c;
             Settings::instance().set_steamgriddb_key(clean);
         },
         "settings/steamgriddb_note"_i18n);

    section = "settings/ingame"_i18n;
    toggle("metrics", "settings/show_metrics"_i18n, s.show_metrics(),
           [](bool on) { Settings::instance().set_show_metrics(on); }, about("show_metrics"));
    figures = !s.show_metrics();  // the preview is there
    if (s.show_metrics()) {
        const std::pair<const char*, int> shown[] = {{"metric_fps", MetricsHud::FPS},
                                                     {"metric_latency", MetricsHud::LATENCY},
                                                     {"metric_bitrate", MetricsHud::BITRATE},
                                                     {"metric_loss", MetricsHud::LOSS}};
        for (const auto& [id, bit] : shown)
            toggle(id, brls::getStr(std::string("settings/") + id), (s.metrics_mask() & bit) != 0,
                   [bit = bit](bool on) {
                       const int mask = Settings::instance().metrics_mask();
                       Settings::instance().set_metrics_mask(on ? mask | bit : mask & ~bit);
                   });
        choice("metrics_position", "settings/metrics_position"_i18n, MetricsHud::positionNames(),
               s.metrics_position(), [](int i) { Settings::instance().set_metrics_position(i); });
        choice("metrics_color", "settings/metrics_color"_i18n, MetricsHud::colorNames(), s.metrics_color(),
               [](int i) { Settings::instance().set_metrics_color(i); });
        choice("metrics_background", "settings/metrics_background"_i18n, MetricsHud::backgroundNames(),
               s.metrics_background(), [](int i) { Settings::instance().set_metrics_background(i); });
    }

    figures = true;
    section = "settings/debug"_i18n;
    toggle("log", "settings/debugging_view"_i18n, s.write_log(), [](bool on) {
        Settings::instance().set_write_log(on);
        Application::enableDebuggingView(on);
    });
    section = "update/title"_i18n;
    add("update", "update/check_now"_i18n, APP_VERSION, "", [] { Updater::checkAndPrompt(false); }, nullptr);
}
