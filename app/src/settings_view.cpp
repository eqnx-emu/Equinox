//
//  settings_view.cpp
//  Equinox
//

#include "settings_view.hpp"
#include "DebugMode.hpp"

#include "Settings.hpp"
#include "StreamClock.hpp"
#include "AVFrameHolder.hpp"
#include "StreamCapacity.hpp"
#include "Updater.hpp"
#include "UpscalingSupport.hpp"
#include "button_selecting_dialog.hpp"
#include "download_service.hpp"
#include "emu/SsCredentials.hpp"
#include "home_view.hpp"
#include "ingame_overlay_view.hpp"
#include "look.hpp"
#include "streaming_input_overlay.hpp"
#include "streaming_view.hpp"
#include "mapping_layout_editor.hpp"
#include "options_sheet.hpp"
#include "pc_saves_service.hpp"
#include "emu/Console.hpp"
#include "qrcodegen.hpp"
#include "seeding.hpp"
#include "web_manager.hpp"
#ifdef EQX_TAILSCALE
#include "tailscale/tailscale.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <ctime>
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

// A link as a QR code, for a phone to open: Tailscale's login, the browser
// manager's page.
class QrView : public View {
  public:
    void show(const std::string& text) {
        modules.clear();
        size = 0;
        if (text.empty())
            return;
        try {
            const auto code = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::LOW);
            size = code.getSize();
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++)
                    modules.push_back(code.getModule(x, y));
        } catch (const std::exception&) {
            modules.clear(); // no code: the link is still written next to it
            size = 0;
        }
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, Style, FrameContext*) override {
        if (!size)
            return;
        const int quiet = 2;
        const float cell = std::floor(std::min(width, height) / (size + 2 * quiet));
        const float side = cell * (size + 2 * quiet), left = x + (width - side) / 2;
        nvgBeginPath(vg);
        nvgRect(vg, left, y, side, side);
        nvgFillColor(vg, nvgRGB(255, 255, 255));
        nvgFill(vg);
        nvgBeginPath(vg);
        for (int i = 0; i < size * size; i++)
            if (modules[i])
                nvgRect(vg, left + (quiet + i % size) * cell, y + (quiet + i / size) * cell, cell, cell);
        nvgFillColor(vg, nvgRGB(0, 0, 0));
        nvgFill(vg);
    }

  private:
    std::vector<bool> modules;
    int size = 0;
};

const std::vector<std::string>& SettingsView::groups() {
    static const std::vector<std::string> ids{"video", "controls", "audio", "input", "screen", "accounts", "system"};
    return ids;
}

const std::vector<std::string>& SettingsView::areas() {
    static const std::vector<std::string> ids{"area_streaming", "area_general"};
    return ids;
}

// Streaming: how the picture and the link are set. Everything else is general.
const std::vector<std::string>& SettingsView::groupsIn(const std::string& area) {
#ifdef EQX_TAILSCALE
    // Tailscale is what carries the stream away from home.
    static const std::vector<std::string> streaming{"video", "away"};
#else
    static const std::vector<std::string> streaming{"video"};
#endif
    static const std::vector<std::string> general{"controls", "audio", "input", "screen", "accounts", "system"};
    return area == "area_streaming" ? streaming : general;
}

SettingsView::SettingsView(const std::string& group, StreamingView* stream) : group(group), stream(stream) {
    // Where it is, as "Settings / Video / Advanced".
    const size_t cut = group.rfind("_advanced");
    const std::string owner = cut == std::string::npos ? group : group.substr(0, cut);
    const bool inGroup = group != "stream" && group != "more";
    const std::string title = inGroup ? brls::getStr("settings/groups/" + owner + "/title") : "";
    getAppletFrameItem()->title = cut == std::string::npos ? title : "settings/advanced"_i18n;
    if (inGroup) {
        top = (stream ? "settings/more"_i18n : "home/settings"_i18n) + " / " + title;
        if (cut != std::string::npos)
            top += " / " + "settings/advanced"_i18n;
    } else if (group == "more") {
        top = "settings/more"_i18n;
    }
    if (group == "screen" && !stream) {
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
#ifdef EQX_TAILSCALE
    if (group == "away" && !stream) {
        qr = new QrView();
        qr->setPositionType(PositionType::ABSOLUTE);
        qr->setPositionTop(20);
        qr->setPositionLeft(616);
        qr->setWidth(560);
        qr->setHeight(300);
        addView(qr);
        watch.setCallback([this] {
            if (tailscale::changes() != seen)
                fill();
        });
        watch.start(500);
    }
#endif
    if (group == "web") {
        qr = new QrView();
        qr->setPositionType(PositionType::ABSOLUTE);
        qr->setPositionTop(20);
        qr->setPositionLeft(616);
        qr->setWidth(560);
        qr->setHeight(300);
        addView(qr);
        seen = webmgr::changes();
        watch.setCallback([this] {
            if (webmgr::changes() != seen)
                fill();
        });
        watch.start(1000);
    }
    if (group == "backup") {
        seen = PcSavesService::instance().changes();
        watch.setCallback([this] {
            if (PcSavesService::instance().changes() != seen)
                fill();
        });
        watch.start(500);
    }
    if (group == "controls" && !stream) {
        registerAction("common/edit"_i18n, BUTTON_Y, [this](View*) {
            editLayout(Settings::instance().get_current_mapping_layout());
            return true;
        });
    }
    // The stream was set up with them, but the picture's adjustments change at once.
    onMove = [this, path = top, waits = stream && owner == "video", web = group == "web"] {
        static const std::vector<std::string> live{"dithering", "dithering_strength", "upscaling", "rcas",
                                                   "rcas_strength"};
        if (waits)
            top = std::find(live.begin(), live.end(), selected()) == live.end()
                      ? path + " · " + "settings/next_game"_i18n
                      : path;
        if (preview)
            preview->setAlpha(Settings::instance().show_metrics() && selected().rfind("metric", 0) == 0 ? 1 : 0);
        if (qr && web)
            qr->setAlpha(Settings::instance().web_manager() ? 1 : 0);
#ifdef EQX_TAILSCALE
        else if (qr)
            qr->setAlpha(selected() == "away_account" ? 1 : 0);
#endif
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
    if (pc)
        pcStream();
    else if (group == "stream")
        playing();
    else if (group == "more")
        more();
    else if (group == "area_streaming" || group == "area_general")
        area(group);
    else if (group == "video")
        video();
    else if (group == "video_advanced")
        videoAdvanced();
    else if (group == "controls")
        controls();
    else if (group == "controls_advanced")
        deadZones();
    else if (group == "audio")
        audio();
    else if (group == "input")
        input();
    else if (group == "screen")
        screen();
    else if (group == "accounts")
        accounts();
#ifdef EQX_TAILSCALE
    else if (group == "away")
        away();
#endif
    else if (group == "web")
        webManager();
    else if (group == "backup")
        pcBackup();
    else
        system();
}

void SettingsView::open(const std::string& next) {
    if (stream)
        Application::pushActivity(new Activity(new IngameOverlay(stream, next)));
    else
        HomeView::presentWithHeader(this, new SettingsView(next));
}

void SettingsView::advanced(const std::string& next, const std::function<void()>& rows) {
    std::string names;
    const std::vector<std::string> titles = titlesOf(rows);
    for (const std::string& title : titles)
        names += (names.empty() ? "" : "\n") + title;
    section.clear();
    add(next, "settings/advanced"_i18n, brls::getStr("settings/advanced_count", titles.size()), names,
        [this, next] { open(next); }, nullptr);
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

    amount("bitrate", "settings/video_bitrate"_i18n, {s.bitrate(), 500, kMaxKbps, 1000, mbps(s.bitrate()) + " Mbps"},
           [](int kbps) { Settings::instance().set_bitrate(kbps); },
           bitrateAdvice(s.global_stream()) + "\n\n" + about("bitrate"));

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

    choice("virtual_display", "settings/virtual_display"_i18n,
           {"settings/virtual_display_default"_i18n, "hints/on"_i18n, "hints/off"_i18n}, s.virtual_display(),
           [](int i) { Settings::instance().set_virtual_display((VirtualDisplay)i); }, about("virtual_display"));

    advanced("video_advanced", [this] { videoAdvanced(); });
}

void SettingsView::videoAdvanced() {
    Settings& s = Settings::instance();
    section = "settings/advanced"_i18n;

    static const std::vector<int> codecs{H264, H265};
    choice("codec", "settings/video_codec"_i18n, {getVideoCodecName(H264), getVideoCodecName(H265)},
           placeOf(codecs, s.video_codec()),
           [](int i) { Settings::instance().set_video_codec((VideoCodec)codecs[i]); }, about("codec"));

    add("hw", "settings/use_hw_decoding"_i18n, s.use_hw_decoding() ? "hints/on"_i18n : "hints/off"_i18n,
        about("use_hw_decoding"), nullptr, nullptr, -1, true);

// Only the deko3d build on the Switch picks the decoder clock.
#if defined(PLATFORM_SWITCH) && defined(BOREALIS_USE_DEKO3D)
    toggle("decoder_clock", "settings/decoder_clock_max"_i18n, s.decoder_clock_max(),
           [](bool on) { Settings::instance().set_decoder_clock_max(on); }, about("decoder_clock_max"));
    if (streamclock::instance().available())
        toggle("sysclk", "settings/sysclk_stream"_i18n, s.sysclk_stream(),
               [](bool on) { Settings::instance().set_sysclk_stream(on); }, about("sysclk_stream"));
#endif

    toggle("sops", "settings/usops"_i18n, s.sops(), [](bool on) { Settings::instance().set_sops(on); },
           about("usops"));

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
    // Each build has one audio driver: nothing to choose, so no row.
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
           [](bool on) { Settings::instance().set_swap_game_face_buttons(on); }, about("swap"));
    // Its editor needs a screen of its own.
    if (!stream)
        layouts();
    shortcuts();
    feel();
    advanced("controls_advanced", [this] { deadZones(); });
}

void SettingsView::deadZones() {
    Settings& s = Settings::instance();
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
    add("layout", title, names[std::clamp(now, 0, count - 1)], about("layout"),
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

// While a game streams: what is quick to reach, then every group.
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
    if (DebugMode::instance().on()) {
        add("debug_mark", "settings/debug_mark"_i18n, "", "", leave([] { DebugMode::instance().mark(); }),
            nullptr);
        if (s.frames_queue_size() <= 1)
            toggle("hold_late", "settings/hold_late_frame"_i18n, s.hold_late_frame(), [](bool on) {
                Settings::instance().set_hold_late_frame(on);
                AVFrameHolder::instance().setHoldLate(on);
            });
    }

    const int loudest = s.get_volume_amplification() ? 500 : 100;
    amount("volume", "streaming/volume"_i18n, {s.get_volume(), 0, loudest, 5, std::to_string(s.get_volume()) + "%"},
           [](int value) { Settings::instance().set_volume(value); });
    toggle("metrics", "settings/show_metrics"_i18n, s.show_metrics(),
           [](bool on) { Settings::instance().set_show_metrics(on); });
    toggle("stats", "streaming/debug_info"_i18n, game->draw_stats, [game](bool on) { game->draw_stats = on; });
    toggle("log", "streaming/show_logs"_i18n, s.write_log(), [](bool on) {
        Settings::instance().set_write_log(on);
        Application::enableDebuggingView(on);
    });
    add("more", "settings/more"_i18n, "", "", [this] { open("more"); }, nullptr);
}

void SettingsView::more() {
    for (const std::string& id : areas()) {
        const std::string key = "settings/groups/" + id;
        add(id, brls::getStr(key + "/title"), "", brls::getStr(key + "/summary"), [this, id] { open(id); }, nullptr);
    }
}

// One area: its groups, each one a screen of its own.
void SettingsView::area(const std::string& id) {
    for (const std::string& child : groupsIn(id)) {
        // Off, Tailscale would cut a game played away from home.
        if (stream && child == "away")
            continue;
        const std::string key = "settings/groups/" + child;
        add(child, brls::getStr(key + "/title"), "", brls::getStr(key + "/summary"), [this, child] { open(child); },
            nullptr);
    }
}

void SettingsView::screen() {
    Settings& s = Settings::instance();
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
}

void SettingsView::accounts() {
    Settings& s = Settings::instance();
    section = "settings/screenscraper"_i18n;
    // The account is kept either way; a build without the developer key never
    // sends it.
    const std::string account = emu::ssDevConfigured() ? "settings/screenscraper_note"_i18n
                                                       : "settings/screenscraper_no_dev"_i18n;
    const std::string none = "hints/not_set"_i18n;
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
    toggle("stream_pause", "settings/warn_stream_pause"_i18n, s.warn_stream_pause(),
           [](bool on) { Settings::instance().set_warn_stream_pause(on); }, "settings/warn_stream_pause_note"_i18n);
    if (!stream)
        add("web", "settings/groups/web/title"_i18n, s.web_manager() ? "hints/on"_i18n : "hints/off"_i18n,
            "settings/groups/web/summary"_i18n, [this] { open("web"); }, nullptr);
    if (!stream)
        add("backup", "settings/groups/backup/title"_i18n,
            s.pc_backup_saves() || s.pc_backup_states() ? "hints/on"_i18n : "hints/off"_i18n,
            "settings/groups/backup/summary"_i18n, [this] { open("backup"); }, nullptr);
    if (!stream) {
        section = "settings/downloads"_i18n;
        const int at = s.lock_screen_minutes() == 0 ? 0 : s.lock_screen_minutes() == 5 ? 2 : 1;
        choice("lock_screen", "settings/lock_screen"_i18n,
               {"hints/off"_i18n, brls::getStr("lock/minutes", 1), brls::getStr("lock/minutes", 5)}, at,
               [](int i) { Settings::instance().set_lock_screen_minutes(i == 0 ? 0 : i == 2 ? 5 : 1); },
               "settings/lock_screen_note"_i18n);
        toggle("install_while", "settings/install_while"_i18n, s.install_while_downloading(),
               [](bool on) { Settings::instance().set_install_while_downloading(on); },
               "settings/install_while_note"_i18n);
        seedingRows();
    }
    section = "settings/debug"_i18n;
    toggle("log", "streaming/show_logs"_i18n, s.write_log(), [](bool on) {
        Settings::instance().set_write_log(on);
        Application::enableDebuggingView(on);
    });
    toggle("debug_mode", "settings/debug_mode"_i18n, s.debug_mode(), [](bool on) {
        Settings::instance().set_debug_mode(on);
        DebugMode::instance().apply(on);
    }, about("debug_mode"));
    if (stream)
        return;
    section = "update/title"_i18n;
    add("update", "update/check_now"_i18n, APP_VERSION, "", [] { Updater::checkAndPrompt(false); }, nullptr);
}

// Torrents once downloaded: whether they share, on which port and with how
// much memory. Turning sharing off closes the seed at once; the port and
// the memory apply from the next torrent engine.
void SettingsView::seedingRows() {
    Settings& s = Settings::instance();
    toggle("live_seeding", "settings/live_seeding"_i18n, s.live_seeding(), [](bool on) {
        Settings& s = Settings::instance();
        s.set_live_seeding(on);
        s.set_seeding_notice_ack(true);  // the choice is made: no notice after it
        s.save();
        seeding::apply();
    }, "settings/live_seeding_note"_i18n);

    const int port = s.listen_port();
    std::shared_ptr<bool> token = alive;
    add("listen_port", "settings/listen_port"_i18n,
        port == 0 ? "settings/listen_port_auto"_i18n : std::to_string(port), "settings/listen_port_note"_i18n,
        [this, token, port] {
            Application::getImeManager()->openForNumber(
                [this, token](long typed) {
                    if (!seeding::validPort((int)std::clamp(typed, -1L, 65536L))) {
                        Application::notify("settings/listen_port_bad"_i18n);
                        return;
                    }
                    Settings& s = Settings::instance();
                    s.set_listen_port((int)typed);
                    s.save();
                    seeding::apply();
                    if (*token)
                        fill();
                },
                "settings/listen_port"_i18n, "settings/listen_port_bad"_i18n, 5, std::to_string(port));
        },
        nullptr);

    std::vector<std::string> caps;
    for (int mb : seeding::cacheChoicesMb())
        caps.push_back(mb == 0 ? "settings/seed_cache_auto"_i18n : std::to_string(mb) + " MiB");
    choice("seed_cache", "settings/seed_cache"_i18n, caps, seeding::cacheIndex(s.seed_cache_mb()), [](int i) {
        Settings& s = Settings::instance();
        s.set_seed_cache_mb(seeding::cacheChoicesMb()[i]);
        s.save();
        seeding::apply();
    }, "settings/seed_cache_note"_i18n);
}

// The browser manager: on, a page on the home network, its address as text
// and as a code, the PIN it asks for and what was done last.
void SettingsView::webManager() {
    section = "settings/groups/web/title"_i18n;
    seen = webmgr::changes();
    const webmgr::Status st = webmgr::status();
    figures = !st.on;  // on, the code is there
    toggle("web_on", "settings/web/title"_i18n, st.on, [](bool on) { webmgr::turn(on); }, "settings/web/info"_i18n);
    if (qr)
        qr->show(st.lan.empty() ? st.tailnet : st.lan);
    if (!st.on)
        return;
    if (st.paused) {
        add("web_state", "settings/web/address"_i18n, "settings/web/paused"_i18n, "settings/web/info"_i18n, nullptr,
            nullptr);
    } else if (!st.serving) {
        add("web_state", "settings/web/address"_i18n, "settings/web/failed"_i18n, "settings/web/failed_info"_i18n,
            nullptr, nullptr);
    } else {
        add("web_url", "settings/web/address"_i18n, st.lan.empty() ? "settings/web/no_network"_i18n : st.lan,
            "settings/web/address_info"_i18n, nullptr, nullptr);
        if (!st.tailnet.empty())
            add("web_tailnet", "settings/web/tailnet"_i18n, st.tailnet, "settings/web/tailnet_info"_i18n, nullptr,
                nullptr);
    }
    const std::string pin = st.pin.size() == 6 ? st.pin.substr(0, 3) + " " + st.pin.substr(3) : st.pin;
    add("web_pin", "settings/web/pin"_i18n, pin, "settings/web/pin_info"_i18n, [] { webmgr::newPin(); }, nullptr);

    std::string last = "settings/web/none"_i18n;
    if (!st.last.empty()) {
        char when[8];
        const std::time_t at = (std::time_t)st.lastAt;
        std::strftime(when, sizeof when, "%H:%M", std::localtime(&at));
        last = brls::getStr("settings/web/last", brls::getStr("settings/web/actions/" + st.last), when);
    }
    add("web_clients", "settings/web/clients"_i18n, brls::getStr("settings/web/clients_value", st.browsers), last,
        nullptr, nullptr);
    std::shared_ptr<bool> token = alive;
    add("web_sessions", "settings/web/sessions"_i18n, brls::getStr("settings/web/sessions_value", st.sessions),
        "settings/web/sessions_info"_i18n,
        [this, token] {
            auto* dialog = new Dialog("settings/web/sessions_confirm"_i18n);
            dialog->addButton("common/cancel"_i18n, [] {});
            dialog->addButton("settings/web/sessions"_i18n, [this, token] {
                webmgr::revokeSessions();
                if (*token)
                    fill();
            });
            dialog->open();
        },
        nullptr);
    figures = true;
}

namespace {

std::string outcomeText(pcsaves::Outcome outcome) {
    switch (outcome) {
    case pcsaves::Outcome::Done:
        return "settings/backup/done"_i18n;
    case pcsaves::Outcome::Unreachable:
        return "settings/backup/unreachable"_i18n;
    case pcsaves::Outcome::NotSupported:
        return "settings/backup/not_supported"_i18n;
    case pcsaves::Outcome::Busy:
        return "settings/backup/busy"_i18n;
    case pcsaves::Outcome::Cancelled:
        return "settings/backup/paused"_i18n;
    case pcsaves::Outcome::Failed:
        break;
    }
    return "settings/backup/failed"_i18n;
}

std::string sizeText(uint64_t bytes) {
    if (bytes < 1024 * 1024)
        return fmt::format("{} KB", (bytes + 1023) / 1024);
    return fmt::format("{:.1f} MB", bytes / (1024.0 * 1024.0));
}

// The host names a version "YYYYMMDD-HHMMSS-<hash>-<name>", in UTC.
std::string versionText(const std::string& id) {
    if (id.size() < 15 || id[8] != '-')
        return id;
    return brls::getStr("settings/backup/version", id.substr(6, 2) + "/" + id.substr(4, 2) + "/" + id.substr(0, 4),
                        id.substr(9, 2) + ":" + id.substr(11, 2));
}

}  // namespace

// Saves backup on a Solstice PC: what goes, to which PC, now, and bringing
// a console's saves back.
void SettingsView::pcBackup() {
    Settings& s = Settings::instance();
    PcSavesService& service = PcSavesService::instance();
    seen = service.changes();
    const PcSavesService::Status st = service.status();
    section = "settings/groups/backup/title"_i18n;
    toggle("backup_saves", "settings/backup/saves"_i18n, s.pc_backup_saves(),
           [](bool on) { Settings::instance().set_pc_backup_saves(on); }, "settings/backup/saves_info"_i18n);
    toggle("backup_states", "settings/backup/states"_i18n, s.pc_backup_states(),
           [](bool on) { Settings::instance().set_pc_backup_states(on); }, "settings/backup/states_info"_i18n);

    const std::vector<Host> hosts = s.hosts();
    std::vector<std::string> names{"settings/backup/host_auto"_i18n};
    int at = 0;
    for (const Host& host : hosts) {
        names.push_back(host.hostname.empty() ? host.preferred_address() : host.hostname);
        if (!s.pc_backup_host().empty() && host.has_address(s.pc_backup_host()))
            at = (int)names.size() - 1;
    }
    choice("backup_host", "settings/backup/host"_i18n, names, at,
           [hosts](int i) {
               Settings::instance().set_pc_backup_host(i <= 0 || i > (int)hosts.size()
                                                           ? std::string()
                                                           : hosts[i - 1].preferred_address());
           },
           "settings/backup/host_info"_i18n);

    std::string now = "settings/backup/never"_i18n;
    if (st.paused)
        now = "settings/backup/paused"_i18n;
    else if (st.running)
        now = st.total > 0 ? brls::getStr("settings/backup/running", st.done, st.total)
                           : "settings/backup/looking"_i18n;
    else if (st.hasLast && st.last.outcome == pcsaves::Outcome::Done)
        now = brls::getStr("settings/backup/result", st.last.uploaded, st.last.same);
    else if (st.hasLast)
        now = outcomeText(st.last.outcome);
    else if (s.pc_backup_last() > 0) {
        char when[32];
        const std::time_t last = (std::time_t)s.pc_backup_last();
        std::strftime(when, sizeof when, "%d/%m %H:%M", std::localtime(&last));
        now = brls::getStr("settings/backup/last", when);
    }
    const bool off = !s.pc_backup_saves() && !s.pc_backup_states();
    add("backup_now", "settings/backup/now"_i18n, now, "settings/backup/now_info"_i18n,
        [off] {
            if (off)
                Application::notify("settings/backup/nothing_on"_i18n);
            else
                PcSavesService::instance().backupAll(true);
        },
        nullptr, st.running && st.total > 0 ? (float)st.done / st.total : -1.0f, st.running);

    section = "settings/backup/restore_section"_i18n;
    for (const emu::Console& console : emu::consoles())
        add("restore_" + console.slug, console.name, "", "settings/backup/restore_info"_i18n,
            [this, slug = console.slug] { restoreFrom(slug); }, nullptr);
}

// Restore: the console's files on the PC, then (one file) its versions, then
// a confirmation. What is here is kept in saves/.before-restore first.
void SettingsView::restoreFrom(const std::string& console) {
    std::shared_ptr<bool> token = alive;
    Application::notify("settings/backup/loading"_i18n);
    PcSavesService::instance().list(
        pcsaves::kSaves, console, [token, console](pcsaves::Outcome outcome, std::vector<pcsaves::Entry> files) {
            if (!*token)
                return;
            if (outcome != pcsaves::Outcome::Done) {
                Application::notify(outcomeText(outcome));
                return;
            }
            if (files.empty()) {
                Application::notify("settings/backup/empty"_i18n);
                return;
            }
            auto confirm = [console](std::vector<pcsaves::Entry> chosen, std::string version, std::string what) {
                auto* dialog = new Dialog(brls::getStr("settings/backup/confirm", what));
                dialog->addButton("common/cancel"_i18n, [] {});
                dialog->addButton("settings/backup/restore"_i18n, [console, chosen, version] {
                    PcSavesService::instance().restore(
                        {pcsaves::kSaves, console, chosen, version}, [](pcsaves::Outcome outcome, int restored) {
                            Application::notify(outcome == pcsaves::Outcome::Done
                                                    ? brls::getStr("settings/backup/restored", restored)
                                                    : outcomeText(outcome));
                        });
                });
                dialog->open();
            };
            std::vector<OptionsSheet::Item> items;
            items.push_back({"settings/backup/all"_i18n,
                             [confirm, files] {
                                 confirm(files, "", brls::getStr("settings/backup/all_files", files.size()));
                             },
                             brls::getStr("settings/backup/all_files", files.size())});
            for (const pcsaves::Entry& file : files) {
                items.push_back(
                    {file.path,
                     [token, console, file, confirm] {
                         PcSavesService::instance().versions(
                             pcsaves::kSaves, console, file.path,
                             [token, file, confirm](pcsaves::Outcome outcome, std::vector<pcsaves::Version> old) {
                                 if (!*token)
                                     return;
                                 if (outcome != pcsaves::Outcome::Done) {
                                     Application::notify(outcomeText(outcome));
                                     return;
                                 }
                                 std::vector<OptionsSheet::Item> versions;
                                 versions.push_back({"settings/backup/current"_i18n,
                                                     [confirm, file] { confirm({file}, "", file.path); },
                                                     sizeText(file.size)});
                                 for (const pcsaves::Version& v : old) {
                                     // The version's own sha ("" from an older host): checked after the copy.
                                     pcsaves::Entry was = file;
                                     was.size = v.size;
                                     was.sha256 = v.sha256;
                                     versions.push_back({versionText(v.id),
                                                         [confirm, was, id = v.id] { confirm({was}, id, was.path); },
                                                         sizeText(v.size)});
                                 }
                                 OptionsSheet::open(file.path, std::move(versions));
                             });
                     },
                     sizeText(file.size)});
            }
            OptionsSheet::open("settings/backup/restore_section"_i18n, std::move(items));
        });
}

#ifdef EQX_TAILSCALE
// Tailscale inside Equinox: on, the console signs in with a link (never a
// typed key) and reaches the PC at its Tailscale address away from home.
void SettingsView::away() {
    section = "settings/away/section"_i18n;
    seen = tailscale::changes();
    const bool on = Settings::instance().away_from_home();
    const tailscale::Status ts = tailscale::status();
    const bool busy = ts.starting || ts.stopping;
    const std::string doing = ts.stopping ? "settings/away/stopping"_i18n : "settings/away/starting"_i18n;
    if (busy)
        add("away", "settings/away/title"_i18n, doing, "settings/away/info"_i18n, nullptr, nullptr, -1, true);
    else
        toggle("away", "settings/away/title"_i18n, on, [](bool on) {
            if (!tailscale::turn(on)) {
                Application::notify("settings/away/busy"_i18n);
                return;
            }
            Settings::instance().set_away_from_home(on);
            Settings::instance().save();
        }, "settings/away/info"_i18n);
    if (!on)
        return;

    const std::string title = "settings/away/account"_i18n;
    if (qr)
        qr->show(ts.running && !busy && !ts.sysmodule ? ts.loginUrl : "");
    if (ts.sysmodule) {
        add("away_account", title, "tailscale-nx", "settings/away/sysmodule"_i18n, nullptr, nullptr);
    } else if (busy) {
        add("away_account", title, doing, "settings/away/info"_i18n, nullptr, nullptr);
    } else if (!ts.running) {
        add("away_account", title, "settings/away/failed"_i18n, "settings/away/failed_info"_i18n, nullptr, nullptr);
    } else if (!ts.loginUrl.empty()) {
        figures = false;  // the code is there
        add("away_account", title, "settings/away/sign_in"_i18n, brls::getStr("settings/away/sign_in_info", ts.loginUrl),
            nullptr, nullptr);
        figures = true;
    } else if (!ts.authorized) {
        add("away_account", title, "settings/away/starting"_i18n, "settings/away/info"_i18n, nullptr, nullptr);
    } else {
        const std::string path = ts.path == 1 ? "settings/away/direct"_i18n : "settings/away/relay"_i18n;
        std::string info = ts.path < 0 ? "settings/away/no_path"_i18n : brls::getStr("settings/away/path", ts.peer, path);
        if (!ts.address.empty())
            info += "\n\n" + brls::getStr("settings/away/address", ts.address);
        add("away_account", title, "settings/away/connected"_i18n + (ts.path < 0 ? "" : " · " + path), info, nullptr,
            nullptr);
        std::shared_ptr<bool> token = alive;
        add("away_sign_out", "settings/away/sign_out"_i18n, "", "settings/away/sign_out_info"_i18n,
            [this, token] {
                auto* dialog = new Dialog("settings/away/sign_out_confirm"_i18n);
                dialog->addButton("common/cancel"_i18n, [] {});
                dialog->addButton("settings/away/sign_out"_i18n, [this, token] {
                    if (!tailscale::signOut())
                        Application::notify("settings/away/busy"_i18n);
                    if (*token)
                        fill();
                });
                dialog->open();
            },
            nullptr);
    }
}
#endif
