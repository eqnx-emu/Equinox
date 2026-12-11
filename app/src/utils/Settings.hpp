#pragma once

#include "Singleton.hpp"
#include <borealis.hpp>
#include <map>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "Host.hpp"
#include "SeedingPrefs.hpp"
#include "VideoCodec.hpp"
#include "SwitchFavorites.hpp"
#include "emu/LocalFavorites.hpp"

using LocalFavorite = emu::LocalFavorite;

std::string getVideoCodecName(VideoCodec codec);

// Values are stored in settings; 1 was MetalFX (Apple only, removed).
enum UpscalingMode : int { UPSCALING_OFF = 0, UPSCALING_FSR1 = 2 };

enum AudioBackend : int {
    SDL,
    AUDREN,
};

// What the PC streams from; the default leaves it to the PC's own settings.
enum VirtualDisplay : int { VIRTUAL_DISPLAY_DEFAULT, VIRTUAL_DISPLAY_ON, VIRTUAL_DISPLAY_OFF };

enum KeyboardType : int { COMPACT, FULLSIZED };

enum class ButtonOverrideType : int { NONE, SCREENSHOT, HOME };

struct KeyMappingLayout {
    std::string title;
    bool editable;
    std::map<int, int> mapping;
    // Report the controller to the host as a Nintendo controller instead of an Xbox one
    bool nintendoController = false;
};

// Button the game receives when physical button `button` is pressed: the
// layout's remap, then the optional A/B and X/Y swap.
inline brls::ControllerButton mapped_game_button(const KeyMappingLayout& layout,
                                                 bool swapFaceButtons,
                                                 brls::ControllerButton button) {
    auto it = layout.mapping.find(button);
    auto out = it != layout.mapping.end() ? (brls::ControllerButton)it->second
                                          : button;
    if (swapFaceButtons) {
        switch (out) {
            case brls::BUTTON_A: return brls::BUTTON_B;
            case brls::BUTTON_B: return brls::BUTTON_A;
            case brls::BUTTON_X: return brls::BUTTON_Y;
            case brls::BUTTON_Y: return brls::BUTTON_X;
            default: break;
        }
    }
    return out;
}

// Number of built-in layouts that precede the user-created ones: Switch and
// Xbox. The A/B and X/Y swap is a separate setting.
constexpr int BASE_MAPPING_LAYOUTS_COUNT = 2;
// Saved with the settings; bump when the built-in layouts change.
constexpr int MAPPING_LAYOUTS_SCHEME = 2;

struct KeyComboOptions {
    int holdTime;
    std::vector<brls::ControllerButton> buttons;
};

class Settings : public Singleton<Settings> {
  public:
    [[nodiscard]] std::string working_dir() const { return m_working_dir; }

    void set_working_dir(const std::string& working_dir);

    [[nodiscard]] std::string launch_path() const { return m_launch_path; }
    void set_launch_path(const std::string& launch_path) { m_launch_path = launch_path; }

    [[nodiscard]] std::string key_dir() const { return m_key_dir; }

    [[nodiscard]] std::string boxart_dir() const { return m_boxart_dir; }

    [[nodiscard]] std::string log_path() const { return m_log_path; }

    [[nodiscard]] std::string gamepad_mapping_path() const { return m_gamepad_mapping_path; }

    [[nodiscard]] std::vector<Host> hosts() const { return m_hosts; }

    void add_host(const Host& host);
    void remove_host(const Host& host);
    // Replaces both addresses of the saved PC, clearing an empty one, and
    // saves. add_host can't do it: it keeps a field the update leaves empty.
    bool set_host_addresses(const Host& host, const std::string& address,
                            const std::string& remoteAddress);
    // The PC's own resolution, FPS and bitrate; none goes back to the global
    // ones. Like the other setters, it does not save.
    void set_host_stream(const Host& host, std::optional<StreamChoice> stream);
    [[nodiscard]] StreamChoice global_stream() const { return {m_resolution, m_fps, m_bitrate}; }
    // What a stream from the PC at `address` uses.
    [[nodiscard]] StreamChoice stream_for(const std::string& address) const {
        return stream_choice_for(m_hosts, address, global_stream());
    }
    [[nodiscard]] StreamChoice stream_for(const Host& host) const {
        return host_stream(host).value_or(global_stream());
    }
    [[nodiscard]] std::optional<StreamChoice> host_stream(const Host& host) const;

    void set_adaptive_bitrate(const Host& host, bool on);
    void add_favorite(const Host& host, const App& app);
    void remove_favorite(const Host& host, int app_id);
    bool is_favorite(const Host& host, int app_id);
    // PC favorites and console games marked as favorite.
    bool has_any_favorite();

    // Console games marked as favorite, in the order they were starred.
    // Saved as "local_favorites" next to "hosts".
    [[nodiscard]] const std::vector<LocalFavorite>& local_favorites() const { return m_local_favorites; }
    // Adds the game, or removes it when already there, and saves.
    void toggle_local_favorite(const LocalFavorite& favorite);
    bool is_local_favorite(const std::string& console, const std::string& romFile) const;

    // The same, of the games installed on the console: "switch_favorites".
    [[nodiscard]] const std::vector<SwitchFavorite>& switch_favorites() const { return m_switch_favorites; }
    void toggle_switch_favorite(const SwitchFavorite& favorite);
    bool is_switch_favorite(uint64_t id) const;

    // When a game was last opened (seconds since the epoch), 0 if never. Saved
    // as "local_played": {"snes": {"<rom file>": <epoch>}}, where "pc" has
    // PcGames::keyOf(host, app) and "switch" has the game's id.
    int64_t last_played(const std::string& source, const std::string& game) const;
    void set_last_played(const std::string& source, const std::string& game, int64_t when);
    [[nodiscard]] const std::map<std::string, std::map<std::string, int64_t>>& played() const {
        return m_local_played;
    }
    // For how long, in seconds, by the same keys: "local_play_seconds". Not
    // the Switch's games: the console counts those.
    int64_t play_seconds(const std::string& source, const std::string& game) const;
    void add_play_seconds(const std::string& source, const std::string& game, int64_t seconds);

    // Library layout: 0 cartridge shelf, 1 list.
    [[nodiscard]] int library_view() const { return m_library_view; }
    void set_library_view(int view) { m_library_view = view == 1 ? 1 : 0; }

    // Value of emu::LibrarySort.
    [[nodiscard]] int library_sort() const { return m_library_sort; }
    void set_library_sort(int sort) { m_library_sort = sort >= 0 && sort <= 4 ? sort : 0; }

    [[nodiscard]] bool reduce_motion() const { return m_reduce_motion; }
    void set_reduce_motion(bool reduce) { m_reduce_motion = reduce; }

    // The rooms' colours at night.
    // Before a stream opens, say that the running downloads will be paused.
    [[nodiscard]] bool warn_stream_pause() const { return m_warn_stream_pause; }
    void set_warn_stream_pause(bool warn) { m_warn_stream_pause = warn; }

    // The downloads room locks the screen by itself after this many minutes
    // without input while something downloads or installs; 0 never.
    [[nodiscard]] int lock_screen_minutes() const { return m_lock_screen_minutes; }
    void set_lock_screen_minutes(int minutes) { m_lock_screen_minutes = minutes; }

    // What the download sheet offers first for a torrent with packages:
    // installed as it downloads, or downloaded and then installed.
    [[nodiscard]] bool install_while_downloading() const { return m_install_while_downloading; }
    void set_install_while_downloading(bool on) { m_install_while_downloading = on; }

    // Torrents: once one is downloaded, its pieces go on to other peers while
    // the app is open. The notice about it is shown once, before the first.
    [[nodiscard]] bool live_seeding() const { return m_live_seeding; }
    void set_live_seeding(bool on) { m_live_seeding = on; }
    [[nodiscard]] bool seeding_notice_ack() const { return m_seeding_notice_ack; }
    void set_seeding_notice_ack(bool seen) { m_seeding_notice_ack = seen; }
    // The PS1 "no BIOS file" notice was shown once.
    [[nodiscard]] bool ps1_bios_notice_ack() const { return m_ps1_bios_notice_ack; }
    void set_ps1_bios_notice_ack(bool seen) { m_ps1_bios_notice_ack = seen; }
    // The port torrents listen on: 0, one the system picks, or 1024-65535.
    [[nodiscard]] int listen_port() const { return m_listen_port; }
    void set_listen_port(int port) { m_listen_port = seeding::cleanPort(port); }
    // The seed cache's cap in MiB, 0 for Auto (seeding::cacheChoicesMb).
    [[nodiscard]] int seed_cache_mb() const { return m_seed_cache_mb; }
    void set_seed_cache_mb(int mb) { m_seed_cache_mb = seeding::cleanCacheMb(mb); }

    [[nodiscard]] bool dark_rooms() const { return m_dark_rooms; }
    void set_dark_rooms(bool dark) { m_dark_rooms = dark; }

    // Tailscale inside Equinox (EQX_TAILSCALE builds): runs while on.
    [[nodiscard]] bool away_from_home() const { return m_away_from_home; }
    void set_away_from_home(bool on) { m_away_from_home = on; }

    // The browser manager (web_manager.hpp): serves while on and the app is open.
    [[nodiscard]] bool web_manager() const { return m_web_manager; }
    void set_web_manager(bool on) { m_web_manager = on; }

    // Saves backup on a Solstice PC (pc_saves_service.hpp). States are big: off by default.
    [[nodiscard]] bool pc_backup_saves() const { return m_pc_backup_saves; }
    void set_pc_backup_saves(bool on) { m_pc_backup_saves = on; }
    [[nodiscard]] bool pc_backup_states() const { return m_pc_backup_states; }
    void set_pc_backup_states(bool on) { m_pc_backup_states = on; }
    // The PC's address; empty: the first paired Solstice that answers.
    [[nodiscard]] const std::string& pc_backup_host() const { return m_pc_backup_host; }
    void set_pc_backup_host(const std::string& address) { m_pc_backup_host = address; }
    // When the last backup of every console reached the PC, seconds since 1970.
    [[nodiscard]] int64_t pc_backup_last() const { return m_pc_backup_last; }
    void set_pc_backup_last(int64_t when) { m_pc_backup_last = when; }

    [[nodiscard]] const std::string& screenscraper_user() const { return m_screenscraper_user; }
    void set_screenscraper_user(const std::string& user) { m_screenscraper_user = user; }
    [[nodiscard]] const std::string& screenscraper_password() const { return m_screenscraper_password; }
    void set_screenscraper_password(const std::string& password) { m_screenscraper_password = password; }
    [[nodiscard]] const std::string& steamgriddb_key() const { return m_steamgriddb_key; }
    void set_steamgriddb_key(const std::string& key) { m_steamgriddb_key = key; }

    [[nodiscard]] int resolution() const { return m_resolution; }
    void set_resolution(int resolution) { m_resolution = resolution; }

    [[nodiscard]] int native_resolution_scale() const {
        return m_native_resolution_scale;
    }
    void set_native_resolution_scale(int native_resolution_scale) {
        switch (native_resolution_scale) {
        case 50:
        case 75:
        case 100:
        case 200:
            m_native_resolution_scale = native_resolution_scale;
            break;
        default:
            m_native_resolution_scale = 100;
            break;
        }
    }

    [[nodiscard]] int fps() const { return m_fps; }
    void set_fps(int fps) { m_fps = fps; }

    [[nodiscard]] VideoCodec video_codec() const { return m_video_codec; }
    void set_video_codec(VideoCodec video_codec) { m_video_codec = video_codec; }

    [[nodiscard]] AudioBackend audio_backend() const { return m_audio_backend; }
    void set_audio_backend(AudioBackend audio_backend) { m_audio_backend = audio_backend; }

    [[nodiscard]] int bitrate() const { return m_bitrate; }
    void set_bitrate(int bitrate) { m_bitrate = bitrate; }

    // True when the console is currently undocked (always false off-Switch).
    [[nodiscard]] static bool is_handheld();

    [[nodiscard]] bool request_hdr() const { 
        return false; 
    }
    void set_request_hdr(bool request_hdr) { m_enable_hdr = request_hdr; }

    [[nodiscard]] bool upscaling() const {
#ifdef SUPPORT_UPSCALING
        return m_upscaling_mode != UPSCALING_OFF;
#else
        return false;
#endif
    }
    void set_upscaling(bool upscaling) {
        m_upscaling_mode = upscaling ? UPSCALING_FSR1 : UPSCALING_OFF;
    }
    [[nodiscard]] UpscalingMode upscaling_mode() const {
#ifdef SUPPORT_UPSCALING
        return m_upscaling_mode;
#else
        return UPSCALING_OFF;
#endif
    }
    void set_upscaling_mode(UpscalingMode mode) {
        m_upscaling_mode = mode == UPSCALING_OFF ? UPSCALING_OFF : UPSCALING_FSR1;
    }

        [[nodiscard]] bool dithering() const {
        #ifdef SUPPORT_UPSCALING
            return m_enable_dithering;
        #else
            return false;
        #endif
        }
        void set_dithering(bool dithering) { m_enable_dithering = dithering; }

        [[nodiscard]] float dithering_strength() const {
        #ifdef SUPPORT_UPSCALING
            return static_cast<float>(m_dithering_strength);
        #else
            return 3.0f;
        #endif
        }
        void set_dithering_strength(float strength) {
            if (strength < 1.0f)
                strength = 1.0f;
            else if (strength > 10.0f)
                strength = 10.0f;

            m_dithering_strength = static_cast<int>(strength + 0.5f);
        }

        [[nodiscard]] bool rcas() const {
        #ifdef SUPPORT_UPSCALING
            return m_enable_rcas;
        #else
            return false;
        #endif
        }
        void set_rcas(bool rcas) { m_enable_rcas = rcas; }

        [[nodiscard]] float rcas_strength() const {
        #ifdef SUPPORT_UPSCALING
            return static_cast<float>(m_rcas_strength) / 100.0f;
        #else
            return 0.2f;
        #endif
        }
        void set_rcas_strength(float strength) {
            if (strength < 0.0f)
                strength = 0.0f;
            else if (strength > 1.0f)
                strength = 1.0f;

            m_rcas_strength = static_cast<int>(strength * 100.0f);
        }

    [[nodiscard]] bool click_by_tap() const { return m_click_by_tap; }
    void set_click_by_tap(bool click_by_tap) { m_click_by_tap = click_by_tap; }

    [[nodiscard]] int decoder_threads() const { return m_decoder_threads; }
    // The Switch's video decoder always at its highest clock (DecoderClock).
    void set_decoder_clock_max(bool max) { m_decoder_clock_max = max; }
    [[nodiscard]] bool decoder_clock_max() const { return m_decoder_clock_max; }
    // CPU and GPU raised through sys-clk while streaming (StreamClock).
    void set_sysclk_stream(bool on) { m_sysclk_stream = on; }
    [[nodiscard]] bool sysclk_stream() const { return m_sysclk_stream; }

    void set_frames_queue_size(int frames_queue_size) { m_frames_queue_size = frames_queue_size; }
    [[nodiscard]] int frames_queue_size() const { return m_frames_queue_size; }

    void set_sops(bool sops) { m_sops = sops; }
    [[nodiscard]] bool sops() const { return m_sops; }

    void set_virtual_display(VirtualDisplay virtual_display) { m_virtual_display = virtual_display; }
    [[nodiscard]] VirtualDisplay virtual_display() const { return m_virtual_display; }

    void set_play_audio(bool play_audio) { m_play_audio = play_audio; }
    [[nodiscard]] bool play_audio() const { return m_play_audio; }

    void set_write_log(bool write_log) { m_write_log = write_log; }
    [[nodiscard]] bool write_log() const { return m_write_log; }

    void set_debug_mode(bool on) { m_debug_mode = on; }
    [[nodiscard]] bool debug_mode() const { return m_debug_mode; }

    // Lowest latency pacing: show a late frame instead of dropping it, for at
    // most a few draws. Only offered in debug mode, to compare the two.
    void set_hold_late_frame(bool on) { m_hold_late_frame = on; }
    [[nodiscard]] bool hold_late_frame() const { return m_hold_late_frame; }

    // Compact FPS / latency / bitrate / loss readout over the stream.
    void set_show_metrics(bool show) { m_show_metrics = show; }
    [[nodiscard]] bool show_metrics() const { return m_show_metrics; }
    // Which metrics (MetricsHud::Metric bits) and how the pill looks.
    void set_metrics_mask(int mask) { m_metrics_mask = mask; }
    [[nodiscard]] int metrics_mask() const { return m_metrics_mask; }
    void set_metrics_position(int position) { m_metrics_position = position; }
    [[nodiscard]] int metrics_position() const { return m_metrics_position; }
    void set_metrics_color(int color) { m_metrics_color = color; }
    [[nodiscard]] int metrics_color() const { return m_metrics_color; }
    void set_metrics_background(int background) { m_metrics_background = background; }
    [[nodiscard]] int metrics_background() const { return m_metrics_background; }

    // Swaps A/B and X/Y for the game only; Equinox's own menus never swap.
    // Stored under the old "swap_ui_keys" name to keep existing settings.
    void set_swap_game_face_buttons(bool swap) { m_swap_ui_keys = swap; }
    [[nodiscard]] bool swap_game_face_buttons() const { return m_swap_ui_keys; }

    void set_swap_joycon_stick_to_dpad(bool value) { m_swap_joycon_stick_to_dpad = value; }
    [[nodiscard]] bool swap_joycon_stick_to_dpad() const { return m_swap_joycon_stick_to_dpad; }

    void set_swap_mouse_keys(bool swap_mouse_keys) { m_swap_mouse_keys = swap_mouse_keys; }
    [[nodiscard]] bool touchscreen_mouse_mode() const { return m_touchscreen_mouse_mode; }

    void set_touchscreen_mouse_mode(bool touchscreen_mouse_mode) { m_touchscreen_mouse_mode = touchscreen_mouse_mode; }
    [[nodiscard]] bool swap_mouse_keys() const { return m_swap_mouse_keys; }

    void set_swap_mouse_scroll(bool swap_mouse_scroll) { m_swap_mouse_scroll = swap_mouse_scroll; }
    [[nodiscard]] bool swap_mouse_scroll() const { return m_swap_mouse_scroll; }

    void set_guide_key_options(KeyComboOptions options) { m_guide_key_options = std::move(options); }
    [[nodiscard]] KeyComboOptions guide_key_options() const { return m_guide_key_options; }

    void set_overlay_options(KeyComboOptions options) { m_overlay_options = std::move(options); }
    [[nodiscard]] KeyComboOptions overlay_options() const { return m_overlay_options; }

    void set_mouse_input_options(KeyComboOptions options) { m_mouse_input_options = std::move(options); }
    [[nodiscard]] KeyComboOptions mouse_input_options() const { return m_mouse_input_options; }

    void set_volume_amplification(bool allow) { m_volume_amplification = allow; }
    [[nodiscard]] bool get_volume_amplification() const { return m_volume_amplification; }

    void set_volume(int volume) { m_volume = volume; }
    [[nodiscard]] int get_volume() const { return m_volume; }

    void set_use_hw_decoding(bool hw_decoding) { m_use_hw_decoding = hw_decoding; }
    [[nodiscard]] bool use_hw_decoding() const {
        return true;
    }

    void set_keyboard_type(KeyboardType type) { m_keyboard_type = type; }
    [[nodiscard]] KeyboardType get_keyboard_type() const { return m_keyboard_type; }

    void set_overlay_system_button(ButtonOverrideType type) { m_overlay_system_button = type; }
    [[nodiscard]] ButtonOverrideType get_overlay_system_button() const { return m_overlay_system_button; }

    void set_guide_system_button(ButtonOverrideType type) { m_guide_system_button = type; }
    [[nodiscard]] ButtonOverrideType get_guide_system_button() const { return m_guide_system_button; }

    void set_keyboard_fingers(int fingers) { m_keyboard_fingers = fingers; }
    [[nodiscard]] int get_keyboard_fingers() const { return m_keyboard_fingers; }

    void set_keyboard_locale(int locale) { m_keyboard_locale = locale; }
    [[nodiscard]] int get_keyboard_locale() const { return m_keyboard_locale; }

    void set_rumble_force(float rumble_force) { m_rumble_force = int(rumble_force * 100); }
    [[nodiscard]] float get_rumble_force() const { return float(m_rumble_force) / 100.f; }

    void set_mouse_speed_multiplier(int mouse_speed_multiplier) { m_mouse_speed_multiplier = mouse_speed_multiplier; }
    [[nodiscard]] int get_mouse_speed_multiplier() const { return m_mouse_speed_multiplier; }

    void set_deadzone_stick_left(float deadzone) { m_deadzone_stick_left = deadzone; }
    [[nodiscard]] float get_deadzone_stick_left() const { return m_deadzone_stick_left; }

    void set_deadzone_stick_right(float deadzone) { m_deadzone_stick_right = deadzone; }
    [[nodiscard]] float get_deadzone_stick_right() const { return m_deadzone_stick_right; }

    int get_current_mapping_layout();
    void set_current_mapping_layout(int layout) { m_current_mapping_layout = layout; }

    std::vector<KeyMappingLayout>* get_mapping_laouts() { return &m_mapping_laouts; }

    void load();
    void save();

  private:
    std::string m_working_dir;
    std::string m_launch_path;
    std::string m_key_dir;
    std::string m_boxart_dir;
    std::string m_log_path;
    std::string m_gamepad_mapping_path;

    std::vector<Host> m_hosts;
    std::map<std::string, std::map<std::string, int64_t>> m_local_played;
    std::map<std::string, std::map<std::string, int64_t>> m_play_seconds;
    std::vector<LocalFavorite> m_local_favorites;
    std::vector<SwitchFavorite> m_switch_favorites;
    int m_library_view = 0;
    int m_library_sort = 0;
    bool m_reduce_motion = false;
    bool m_dark_rooms = false;
    int m_lock_screen_minutes = 1;
    bool m_warn_stream_pause = true;
    bool m_install_while_downloading = false;
    bool m_live_seeding = true;
    bool m_seeding_notice_ack = false;
    bool m_ps1_bios_notice_ack = false;
    int m_listen_port = seeding::kDefaultPort;
    int m_seed_cache_mb = 0;
    bool m_away_from_home = false;
    bool m_web_manager = false;
    bool m_pc_backup_saves = true;
    bool m_pc_backup_states = false;
    std::string m_pc_backup_host;
    int64_t m_pc_backup_last = 0;
    std::string m_screenscraper_user;
    std::string m_screenscraper_password;
    std::string m_steamgriddb_key;
    int m_resolution = 1080;
    int m_native_resolution_scale = 100;
    int m_fps = 60;
    VideoCodec m_video_codec = H265;
    AudioBackend m_audio_backend = AUDREN;
    int m_bitrate = 20000;
    bool m_enable_hdr = false;
    UpscalingMode m_upscaling_mode = UPSCALING_OFF;
    bool m_enable_dithering = false;
    int m_dithering_strength = 3;
    bool m_enable_rcas = true;
    int m_rcas_strength = 20;
    bool m_click_by_tap = false;
    int m_decoder_threads = 4;
    bool m_decoder_clock_max = false;
    bool m_sysclk_stream = false;
    int m_frames_queue_size = 1;
    bool m_sops = false;
    VirtualDisplay m_virtual_display = VIRTUAL_DISPLAY_DEFAULT;
    bool m_play_audio = false;
    bool m_write_log = false;
    bool m_debug_mode = false;
    bool m_hold_late_frame = true;
    bool m_show_metrics = false;
    int m_metrics_mask = 15;
    int m_metrics_position = 2; // top right
    int m_metrics_color = 0;
    int m_metrics_background = 1; // translucent
    bool m_swap_ui_keys = false;
    bool m_swap_joycon_stick_to_dpad = false;
    bool m_touchscreen_mouse_mode = false;
    bool m_swap_mouse_keys = false;
    bool m_swap_mouse_scroll = false;
    int m_rumble_force = 100;
    int m_volume = 100;
    bool m_use_hw_decoding = true;
    KeyboardType m_keyboard_type = COMPACT;
    ButtonOverrideType m_overlay_system_button = ButtonOverrideType::NONE;
    ButtonOverrideType m_guide_system_button = ButtonOverrideType::NONE;
    int m_keyboard_fingers = 3;
    int m_keyboard_locale = 0;
    bool m_volume_amplification = false;
    int m_mouse_speed_multiplier = 34;
    int m_current_mapping_layout = 0;
    std::vector<KeyMappingLayout> m_mapping_laouts;
    KeyComboOptions m_guide_key_options{
        .holdTime = 0,
        .buttons = {},
    };
    KeyComboOptions m_overlay_options{
        .holdTime = 0,
        .buttons = {brls::ControllerButton::BUTTON_BACK,
                    brls::ControllerButton::BUTTON_START},
    };
    KeyComboOptions m_mouse_input_options{
        .holdTime = 0,
        .buttons = {},
    };

    float m_deadzone_stick_left = 0;
    float m_deadzone_stick_right = 0;

    void loadBaseLayouts();
};
