#ifdef __SWITCH__
#include <switch.h>
#endif

#include "Settings.hpp"
#include "Played.hpp"
#include "StreamProfile.hpp"
#include <jansson.h>
#include <algorithm>
#include <cstring>
#include <iomanip>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

using namespace brls;
using namespace brls::literals;

namespace {
namespace fs = std::filesystem;

Host* find_host(std::vector<Host>& hosts, const Host& target) {
    auto it = std::find_if(hosts.begin(), hosts.end(), [target](const Host& host) {
        return hosts_match(host, target);
    });
    return it != hosts.end() ? &(*it) : nullptr;
}

const Host* find_host(const std::vector<Host>& hosts, const Host& target) {
    auto it = std::find_if(hosts.begin(), hosts.end(), [target](const Host& host) {
        return hosts_match(host, target);
    });
    return it != hosts.end() ? &(*it) : nullptr;
}

void merge_host(Host& target, const Host& source) {
    if (!source.address.empty())
        target.address = source.address;
    if (!source.remoteAddress.empty())
        target.remoteAddress = source.remoteAddress;
    if (!source.hostname.empty())
        target.hostname = source.hostname;
    if (known_mac(source.mac))
        target.mac = source.mac;
}

std::string make_preferred_path(const fs::path& path) {
    auto preferred = path;
    preferred.make_preferred();
    return preferred.string();
}

std::string settings_file_path(const std::string& working_dir) {
    return make_preferred_path(fs::path(working_dir) / "settings.json");
}

// Written first, then moved over settings.json, so a power cut or a full
// card mid-save never leaves a cut-off settings file.
std::string settings_temp_path(const std::string& working_dir) {
    return settings_file_path(working_dir) + ".tmp";
}

// Settings screens save when they close, changed or not: the card is only
// written when the text differs from the last one written.
bool save_settings_file(json_t* root, const std::string& working_dir) {
    static std::string written, writtenPath;
    const std::string path = settings_file_path(working_dir);
    const std::string temp = settings_temp_path(working_dir);
    std::error_code ec;

    char* dumped = json_dumps(root, JSON_INDENT(4));
    if (!dumped) {
        brls::Logger::error("Settings: could not serialize");
        return false;
    }
    const std::string text = dumped;
    free(dumped);
    if (text == written && path == writtenPath && fs::exists(path, ec))
        return true;

    FILE* file = fopen(temp.c_str(), "wb");
    bool saved = file && fwrite(text.data(), 1, text.size(), file) == text.size();
    if (file)
        saved = fclose(file) == 0 && saved;
    if (!saved) {
        brls::Logger::error("Settings: could not write {}", temp);
        fs::remove(temp, ec);
        return false;
    }

    fs::rename(temp, path, ec);
    if (ec) {
        // Horizon won't rename over an existing file. If the app dies
        // between these two steps, load() picks up the .tmp copy.
        fs::remove(path, ec);
        fs::rename(temp, path, ec);
    }
    if (ec) {
        brls::Logger::error("Settings: could not replace {}: {}", path,
                            ec.message());
        return false;
    }
    written = text;
    writtenPath = path;
    return true;
}
}

bool Settings::is_handheld() {
#ifdef __SWITCH__
    return appletGetOperationMode() == AppletOperationMode_Handheld;
#else
    return false;
#endif
}

std::string getVideoCodecName(VideoCodec codec) {
    switch (codec) {
        case H264:
            return "settings/h264"_i18n;
        case H265:
            return "settings/h265"_i18n;
        case AV1:
            return "settings/av1"_i18n;
        default:
            return "settings/h264"_i18n;
    }
}

void Settings::set_working_dir(const std::string& working_dir) {
    const fs::path base_path = fs::path(working_dir).make_preferred();

    m_working_dir = base_path.string();
    m_key_dir = make_preferred_path(base_path / "key");
    m_boxart_dir = make_preferred_path(base_path / "boxart");
    m_log_path = make_preferred_path(base_path / "log.log");
    m_gamepad_mapping_path =
            make_preferred_path(base_path / "gamepad_mapping_v1.2.0.json");

    std::error_code error;
    fs::create_directories(base_path, error);
    fs::create_directories(fs::path(m_key_dir), error);
    fs::create_directories(fs::path(m_boxart_dir), error);
    
    load();
}

void Settings::add_host(const Host& host) {
    if (Host* existing = find_host(m_hosts, host)) {
        merge_host(*existing, host);
    } else if (!host.preferred_address().empty() && !host.mac.empty()) {
        m_hosts.push_back(host);
    }

    save();
}

void Settings::remove_host(const Host& host) {
    auto it = std::find_if(m_hosts.begin(), m_hosts.end(), [host](const Host& item) {
        return hosts_match(item, host);
    });
    
    if (it != m_hosts.end()) {
        m_hosts.erase(it);
        save();
    }
}

std::optional<StreamChoice> Settings::host_stream(const Host& host) const {
    const Host* saved = find_host(m_hosts, host);
    return saved ? saved->stream : std::nullopt;
}

void Settings::set_host_stream(const Host& host, std::optional<StreamChoice> stream) {
    if (Host* existing = find_host(m_hosts, host))
        existing->stream = stream;
}

bool Settings::set_host_addresses(const Host& host, const std::string& address,
                                  const std::string& remoteAddress) {
    if (!::set_host_addresses(m_hosts, host, address, remoteAddress))
        return false;
    save();
    return true;
}

void Settings::set_adaptive_bitrate(const Host& host, bool on) {
    if (Host* existing = find_host(m_hosts, host)) {
        existing->adaptiveBitrate = on;
        save();
    }
}

void Settings::add_favorite(const Host& host, const App& app) {
    if (Host* existing = find_host(m_hosts, host)) {
        auto app_it = std::find_if(existing->favorites.begin(), existing->favorites.end(), [app](auto h){
            return h.app_id == app.app_id;
        });

        if (app_it != existing->favorites.end()) {
            existing->favorites.erase(app_it);
        }
        
        existing->favorites.push_back(app);
        save();
    }
}

void Settings::remove_favorite(const Host& host, int app_id) {
    if (Host* existing = find_host(m_hosts, host)) {
        auto app_it = std::find_if(existing->favorites.begin(), existing->favorites.end(), [app_id](auto h){
            return h.app_id == app_id;
        });

        if (app_it != existing->favorites.end()) {
            existing->favorites.erase(app_it);
            save();
        }
    }
}

bool Settings::is_favorite(const Host& host, int app_id) {
    if (const Host* existing = find_host(m_hosts, host)) {
        auto app_it = std::find_if(existing->favorites.begin(), existing->favorites.end(), [app_id](auto h){
            return h.app_id == app_id;
        });

        if (app_it != existing->favorites.end()) {
            return true;
        }
    }

    return false;
}

bool Settings::has_any_favorite() {
    return !m_local_favorites.empty() ||
           std::any_of(m_hosts.begin(), m_hosts.end(), [&](const auto &item) {
               return !item.favorites.empty();
           });
}

void Settings::toggle_local_favorite(const LocalFavorite& favorite) {
    emu::toggleLocalFavorite(m_local_favorites, favorite);
    save();
}

bool Settings::is_local_favorite(const std::string& console, const std::string& romFile) const {
    return emu::isLocalFavorite(m_local_favorites, console, romFile);
}

bool Settings::is_switch_favorite(uint64_t id) const {
    return std::any_of(m_switch_favorites.begin(), m_switch_favorites.end(),
                       [id](const SwitchFavorite& f) { return f.id == id; });
}

void Settings::toggle_switch_favorite(const SwitchFavorite& favorite) {
    if (is_switch_favorite(favorite.id))
        std::erase_if(m_switch_favorites, [&](const SwitchFavorite& f) { return f.id == favorite.id; });
    else
        m_switch_favorites.push_back(favorite);
    save();
}

int64_t Settings::last_played(const std::string& source, const std::string& game) const {
    auto it = m_local_played.find(source);
    if (it == m_local_played.end())
        return 0;
    auto found = it->second.find(game);
    return found == it->second.end() ? 0 : found->second;
}

void Settings::set_last_played(const std::string& source, const std::string& game, int64_t when) {
    m_local_played[source][game] = when;
}

int64_t Settings::play_seconds(const std::string& source, const std::string& game) const {
    auto it = m_play_seconds.find(source);
    if (it == m_play_seconds.end())
        return 0;
    auto found = it->second.find(game);
    return found == it->second.end() ? 0 : found->second;
}

void Settings::add_play_seconds(const std::string& source, const std::string& game, int64_t seconds) {
    if (seconds > 0)
        m_play_seconds[source][game] += seconds;
}

void Settings::load() {
    loadBaseLayouts();

    json_t* root = json_load_file(settings_file_path(m_working_dir).c_str(), 0, nullptr);
    if (!root) {
        // A save that stopped before replacing settings.json.
        root = json_load_file(settings_temp_path(m_working_dir).c_str(), 0,
                              nullptr);
        if (root)
            brls::Logger::warning("Settings: recovered from the temp file");
    }
    
    if (root && json_typeof(root) == JSON_OBJECT) {
        if (json_t* hosts = json_object_get(root, "hosts")) {
            size_t size = json_array_size(hosts);
            for (size_t i = 0; i < size; i++) {
                if (json_t* json = json_array_get(hosts, i)) {
                    if (json_typeof(json) == JSON_OBJECT) {
                        Host host;
                        
                        if (json_t* address = json_object_get(json, "address")) {
                            if (json_typeof(address) == JSON_STRING) {
                                host.address = json_string_value(address);
                            }
                        }

                        if (json_t* remoteAddress = json_object_get(json, "remote_address")) {
                            if (json_typeof(remoteAddress) == JSON_STRING) {
                                host.remoteAddress = json_string_value(remoteAddress);
                            }
                        } else if (json_t* legacyRemoteAddress = json_object_get(json, "remoteAddress")) {
                            if (json_typeof(legacyRemoteAddress) == JSON_STRING) {
                                host.remoteAddress = json_string_value(legacyRemoteAddress);
                            }
                        }
                        
                        if (json_t* hostname = json_object_get(json, "hostname")) {
                            if (json_typeof(hostname) == JSON_STRING) {
                                host.hostname = json_string_value(hostname);
                            }
                        }
                        
                        if (json_t* mac = json_object_get(json, "mac")) {
                            if (json_typeof(mac) == JSON_STRING) {
                                host.mac = json_string_value(mac);
                            }
                        }

                        host.adaptiveBitrate = json_is_true(json_object_get(json, "adaptive_bitrate"));
                        host.stream = stream_choice_from_json(json_object_get(json, "stream"));

                        if (json_t* favorites = json_object_get(json, "favorites")) {
                            size_t size = json_array_size(favorites);
                            for (size_t i = 0; i < size; i++) {
                                if (json_t* json = json_array_get(favorites, i)) {
                                    if (json_typeof(json) == JSON_OBJECT) {
                                        App app;

                                        if (json_t* name = json_object_get(json, "name")) {
                                            if (json_typeof(name) == JSON_STRING) {
                                                app.name = json_string_value(name);
                                            }
                                        }

                                        if (json_t* id = json_object_get(json, "id")) {
                                            if (json_typeof(id) == JSON_INTEGER) {
                                                app.app_id = (int)json_integer_value(id);
                                            }
                                        }
                                        
                                        host.favorites.push_back(app);
                                    }
                                }
                            }
                        }
                        
                        m_hosts.push_back(host);
                    }
                }
            }
        }
        
        // Absent in settings written before console favorites existed.
        m_local_favorites =
            emu::parseLocalFavorites(json_object_get(root, "local_favorites"));
        m_switch_favorites = parseSwitchFavorites(json_object_get(root, "switch_favorites"));

        bool merged = false;
        if (json_t* settings = json_object_get(root, "settings")) {
#ifdef __SWITCH__
            merged = merge_stream_profiles(settings, true);
#else
            merged = merge_stream_profiles(settings, false);
#endif
            readPlayMap(json_object_get(settings, "local_played"), m_local_played);
            readPlayMap(json_object_get(settings, "local_play_seconds"), m_play_seconds);

            if (json_t* resolution = json_object_get(settings, "resolution")) {
                if (json_typeof(resolution) == JSON_INTEGER) {
                    m_resolution = (int)json_integer_value(resolution);
                }
            }

            if (json_t* native_resolution_scale = json_object_get(settings, "native_resolution_scale")) {
                if (json_typeof(native_resolution_scale) == JSON_INTEGER) {
                    set_native_resolution_scale((int)json_integer_value(native_resolution_scale));
                }
            }
            
            if (json_t* fps = json_object_get(settings, "fps")) {
                if (json_typeof(fps) == JSON_INTEGER) {
                    m_fps = (int)json_integer_value(fps);
                }
            }
            
            if (json_t* video_codec = json_object_get(settings, "video_codec")) {
                if (json_typeof(video_codec) == JSON_INTEGER) {
#ifdef __SWITCH__
                    m_video_codec = switchVideoCodec(json_integer_value(video_codec));
#else
                    m_video_codec = (VideoCodec)json_integer_value(video_codec);
#endif
                }
            }

            if (json_t* audio_backend = json_object_get(settings, "audio_backend")) {
                if (json_typeof(audio_backend) == JSON_INTEGER) {
                    m_audio_backend = (AudioBackend)json_integer_value(audio_backend);
                }
            }

#ifdef __SWITCH__
            m_audio_backend = AUDREN;
#endif

            if (json_t* bitrate = json_object_get(settings, "bitrate")) {
                if (json_typeof(bitrate) == JSON_INTEGER) {
                    m_bitrate = (int)json_integer_value(bitrate);
                }
            }

            if (json_t* enable_hdr = json_object_get(settings, "enable_hdr")) {
                m_enable_hdr = json_typeof(enable_hdr) == JSON_TRUE;
            }

            if (json_t* enable_upscaling = json_object_get(settings, "enable_upscaling")) {
                set_upscaling(json_typeof(enable_upscaling) == JSON_TRUE);
            }

            if (json_t* upscaling_mode = json_object_get(settings, "upscaling_mode")) {
                if (json_typeof(upscaling_mode) == JSON_INTEGER) {
                    set_upscaling_mode((UpscalingMode)json_integer_value(upscaling_mode));
                }
            }

            if (json_t* enable_dithering = json_object_get(settings, "enable_dithering")) {
                m_enable_dithering = json_typeof(enable_dithering) == JSON_TRUE;
            }

            if (json_t* dithering_strength = json_object_get(settings, "dithering_strength")) {
                if (json_typeof(dithering_strength) == JSON_INTEGER) {
                    m_dithering_strength = std::clamp((int)json_integer_value(dithering_strength), 1, 10);
                }
            }

            if (json_t* enable_rcas = json_object_get(settings, "enable_rcas")) {
                m_enable_rcas = json_typeof(enable_rcas) == JSON_TRUE;
            }

            if (json_t* rcas_strength = json_object_get(settings, "rcas_strength")) {
                if (json_typeof(rcas_strength) == JSON_INTEGER) {
                    m_rcas_strength = std::clamp((int)json_integer_value(rcas_strength), 0, 100);
                }
            }

            if (json_t* click_by_tap = json_object_get(settings, "click_by_tap")) {
                m_click_by_tap = json_typeof(click_by_tap) == JSON_TRUE;
            }
            
            if (json_t* decoder_threads = json_object_get(settings, "decoder_threads")) {
                if (json_typeof(decoder_threads) == JSON_INTEGER) {
                    m_decoder_threads = (int)json_integer_value(decoder_threads);
                }
            }

            if (json_t* frames_queue_size = json_object_get(settings, "frames_queue_size")) {
                if (json_typeof(frames_queue_size) == JSON_INTEGER) {
                    m_frames_queue_size = (int)json_integer_value(frames_queue_size);

                    // SANITY CHECK, APP WILL CRASH OTHERWISE
                    if (m_frames_queue_size < 1) m_frames_queue_size = 1;
                }
            }

            if (json_t* hw_decoding = json_object_get(settings, "use_hw_decoding")) {
                m_use_hw_decoding = json_typeof(hw_decoding) == JSON_TRUE;
            }

            if (json_t* sops = json_object_get(settings, "sops")) {
                m_sops = json_typeof(sops) == JSON_TRUE;
            }

            if (json_t* virtual_display = json_object_get(settings, "virtual_display")) {
                const int value = (int)json_integer_value(virtual_display);
                if (value == VIRTUAL_DISPLAY_ON || value == VIRTUAL_DISPLAY_OFF)
                    m_virtual_display = (VirtualDisplay)value;
            }
            
            if (json_t* play_audio = json_object_get(settings, "play_audio")) {
                m_play_audio = json_typeof(play_audio) == JSON_TRUE;
            }
            
            if (json_t* write_log = json_object_get(settings, "write_log")) {
                m_write_log = json_typeof(write_log) == JSON_TRUE;
            }

            if (json_t* debug_mode = json_object_get(settings, "debug_mode"))
                m_debug_mode = json_typeof(debug_mode) == JSON_TRUE;
            if (json_t* hold = json_object_get(settings, "hold_late_frame"))
                m_hold_late_frame = json_typeof(hold) != JSON_FALSE;

            if (json_t* library_view = json_object_get(settings, "library_view")) {
                if (json_typeof(library_view) == JSON_INTEGER)
                    set_library_view((int)json_integer_value(library_view));
            }

            if (json_t* library_sort = json_object_get(settings, "library_sort")) {
                if (json_typeof(library_sort) == JSON_INTEGER)
                    set_library_sort((int)json_integer_value(library_sort));
            }

            if (json_t* reduce_motion = json_object_get(settings, "reduce_motion")) {
                m_reduce_motion = json_typeof(reduce_motion) == JSON_TRUE;
            }

            if (json_t* dark_rooms = json_object_get(settings, "dark_rooms")) {
                m_dark_rooms = json_typeof(dark_rooms) == JSON_TRUE;
            }

            if (json_t* lock = json_object_get(settings, "lock_screen_minutes")) {
                const json_int_t minutes = json_integer_value(lock);
                if (json_is_integer(lock) && (minutes == 0 || minutes == 1 || minutes == 5))
                    m_lock_screen_minutes = (int)minutes;
            }

            if (json_t* stream = json_object_get(settings, "install_while_downloading")) {
                m_install_while_downloading = json_typeof(stream) == JSON_TRUE;
            }

            if (json_t* seed = json_object_get(settings, "live_seeding")) {
                m_live_seeding = json_typeof(seed) != JSON_FALSE;
            }

            if (json_t* ack = json_object_get(settings, "seeding_notice_ack")) {
                m_seeding_notice_ack = json_typeof(ack) == JSON_TRUE;
            }

            if (json_t* port = json_object_get(settings, "listen_port")) {
                m_listen_port = json_is_integer(port) && json_integer_value(port) >= 0 &&
                                        json_integer_value(port) <= 65535
                                    ? seeding::cleanPort((int)json_integer_value(port))
                                    : seeding::kDefaultPort;
            }

            if (json_t* cache = json_object_get(settings, "seed_cache_mb")) {
                m_seed_cache_mb = json_is_integer(cache) && json_integer_value(cache) >= 0 &&
                                          json_integer_value(cache) <= 65536
                                      ? seeding::cleanCacheMb((int)json_integer_value(cache))
                                      : 0;
            }

            if (json_t* warn = json_object_get(settings, "warn_stream_pause")) {
                m_warn_stream_pause = json_typeof(warn) != JSON_FALSE;
            }

            if (json_t* away = json_object_get(settings, "away_from_home")) {
                m_away_from_home = json_typeof(away) == JSON_TRUE;
            }

            if (json_t* web = json_object_get(settings, "web_manager")) {
                m_web_manager = json_typeof(web) == JSON_TRUE;
            }

            if (json_t* on = json_object_get(settings, "pc_backup_saves"))
                m_pc_backup_saves = json_typeof(on) != JSON_FALSE;
            if (json_t* on = json_object_get(settings, "pc_backup_states"))
                m_pc_backup_states = json_typeof(on) == JSON_TRUE;
            if (json_t* host = json_object_get(settings, "pc_backup_host"); host && json_is_string(host))
                m_pc_backup_host = json_string_value(host);
            if (json_t* last = json_object_get(settings, "pc_backup_last"); last && json_is_integer(last))
                m_pc_backup_last = (int64_t)json_integer_value(last);

            if (json_t* ss_user = json_object_get(settings, "screenscraper_user")) {
                if (json_typeof(ss_user) == JSON_STRING)
                    m_screenscraper_user = json_string_value(ss_user);
            }

            if (json_t* ss_password = json_object_get(settings, "screenscraper_password")) {
                if (json_typeof(ss_password) == JSON_STRING)
                    m_screenscraper_password = json_string_value(ss_password);
            }

            if (json_t* sgdb_key = json_object_get(settings, "steamgriddb_key")) {
                if (json_typeof(sgdb_key) == JSON_STRING)
                    m_steamgriddb_key = json_string_value(sgdb_key);
            }

            if (json_t* clock_max = json_object_get(settings, "decoder_clock_max")) {
                m_decoder_clock_max = json_typeof(clock_max) == JSON_TRUE;
            }

            if (json_t* sysclk = json_object_get(settings, "sysclk_stream"))
                m_sysclk_stream = json_typeof(sysclk) == JSON_TRUE;

            if (json_t* show_metrics = json_object_get(settings, "show_metrics")) {
                m_show_metrics = json_typeof(show_metrics) == JSON_TRUE;
            }

            if (json_t* metrics_mask = json_object_get(settings, "metrics_mask")) {
                if (json_typeof(metrics_mask) == JSON_INTEGER)
                    m_metrics_mask = (int)json_integer_value(metrics_mask);
            }

            if (json_t* metrics_position = json_object_get(settings, "metrics_position")) {
                if (json_typeof(metrics_position) == JSON_INTEGER)
                    m_metrics_position = (int)json_integer_value(metrics_position);
            }

            if (json_t* metrics_color = json_object_get(settings, "metrics_color")) {
                if (json_typeof(metrics_color) == JSON_INTEGER)
                    m_metrics_color = (int)json_integer_value(metrics_color);
            }

            if (json_t* metrics_background = json_object_get(settings, "metrics_background")) {
                if (json_typeof(metrics_background) == JSON_INTEGER)
                    m_metrics_background = (int)json_integer_value(metrics_background);
            }
            
            if (json_t* swap_ui_keys = json_object_get(settings, "swap_ui_keys")) {
                m_swap_ui_keys = json_typeof(swap_ui_keys) == JSON_TRUE;
            }

            if (json_t* swap_joycon_stick_to_dpad = json_object_get(settings, "swap_joycon_stick_to_dpad")) {
                m_swap_joycon_stick_to_dpad = json_typeof(swap_joycon_stick_to_dpad) == JSON_TRUE;
            }

            if (json_t* touchscreen_mouse_mode = json_object_get(settings, "touchscreen_mouse_mode")) {
                m_touchscreen_mouse_mode = json_typeof(touchscreen_mouse_mode) == JSON_TRUE;
            }
            
            if (json_t* swap_mouse_keys = json_object_get(settings, "swap_mouse_keys")) {
                m_swap_mouse_keys = json_typeof(swap_mouse_keys) == JSON_TRUE;
            }
            
            if (json_t* swap_mouse_scroll = json_object_get(settings, "swap_mouse_scroll")) {
                m_swap_mouse_scroll = json_typeof(swap_mouse_scroll) == JSON_TRUE;
            }
            
            if (json_t* volume_amplification = json_object_get(settings, "volume_amplification")) {
                m_volume_amplification = json_typeof(volume_amplification) == JSON_TRUE;
            }
            
            if (json_t* stream_volume = json_object_get(settings, "stream_volume")) {
                if (json_typeof(stream_volume) == JSON_INTEGER) {
                    m_volume = (int)json_integer_value(stream_volume);
                }
            }
            
            if (json_t* overlay_hold_time = json_object_get(settings, "overlay_hold_time")) {
                if (json_typeof(overlay_hold_time) == JSON_INTEGER) {
                    m_overlay_options.holdTime = (int)json_integer_value(overlay_hold_time);
                }
            }
            
            if (json_t* mouse_input_hold_time = json_object_get(settings, "mouse_input_hold_time")) {
                if (json_typeof(mouse_input_hold_time) == JSON_INTEGER) {
                    m_mouse_input_options.holdTime = (int)json_integer_value(mouse_input_hold_time);
                }
            }
            
            if (json_t* mouse_speed_multiplier = json_object_get(settings, "mouse_speed_multiplier")) {
                if (json_typeof(mouse_speed_multiplier) == JSON_INTEGER) {
                    m_mouse_speed_multiplier = (int)json_integer_value(mouse_speed_multiplier);
                }
            }

            if (json_t* deadzone_stick_left = json_object_get(settings, "deadzone_stick_left")) {
                if (json_typeof(deadzone_stick_left) == JSON_INTEGER) {
                    m_deadzone_stick_left = (float)json_integer_value(deadzone_stick_left) / 100.f;
                }
            }

            if (json_t* deadzone_stick_right = json_object_get(settings, "deadzone_stick_right")) {
                if (json_typeof(deadzone_stick_right) == JSON_INTEGER) {
                    m_deadzone_stick_right = (float)json_integer_value(deadzone_stick_right) / 100.f;
                }
            }
            
            if (json_t* rumble_force = json_object_get(settings, "rumble_force")) {
                if (json_typeof(rumble_force) == JSON_INTEGER) {
                    m_rumble_force = (int)json_integer_value(rumble_force);
                }
            }

            if (json_t* current_mapping_layout = json_object_get(settings, "current_mapping_layout")) {
                if (json_typeof(current_mapping_layout) == JSON_INTEGER) {
                    m_current_mapping_layout = (int)json_integer_value(current_mapping_layout);

                    // Older settings index into other built-in lists:
                    //   no marker:                  Xbox, Xbox with swapped letters
                    //   base_mapping_layouts == 3:  Switch, Xbox, Xbox with swapped letters
                    // The swapped one is now Xbox plus the swap setting.
                    json_t* scheme = json_object_get(settings, "mapping_layouts_scheme");
                    if (!scheme || json_typeof(scheme) != JSON_INTEGER ||
                        json_integer_value(scheme) < MAPPING_LAYOUTS_SCHEME) {
                        enum { OLD_SWITCH, OLD_XBOX, OLD_XBOX_SWAPPED };
                        json_t* base_layouts = json_object_get(settings, "base_mapping_layouts");
                        const bool hadSwitch = base_layouts && json_typeof(base_layouts) == JSON_INTEGER &&
                                               json_integer_value(base_layouts) == 3;
                        const std::vector<int> old = hadSwitch
                            ? std::vector<int>{OLD_SWITCH, OLD_XBOX, OLD_XBOX_SWAPPED}
                            : std::vector<int>{OLD_XBOX, OLD_XBOX_SWAPPED};
                        const int index = m_current_mapping_layout;
                        if (index < 0) {
                            m_current_mapping_layout = 0;
                        } else if (index < (int)old.size()) {
                            m_current_mapping_layout = old[index] == OLD_SWITCH ? 0 : 1;
                            if (old[index] == OLD_XBOX_SWAPPED)
                                m_swap_ui_keys = !m_swap_ui_keys;
                        } else {
                            m_current_mapping_layout =
                                BASE_MAPPING_LAYOUTS_COUNT + index - (int)old.size();
                        }
                    }
                }
            }

            if (json_t* keyboard_type = json_object_get(settings, "keyboard_type")) {
                if (json_typeof(keyboard_type) == JSON_INTEGER) {
                    m_keyboard_type = (KeyboardType)json_integer_value(keyboard_type);
                }
            }

            if (json_t* keyboard_fingers = json_object_get(settings, "keyboard_fingers")) {
                if (json_typeof(keyboard_fingers) == JSON_INTEGER) {
                    m_keyboard_fingers = json_integer_value(keyboard_fingers);
                }
            }

            if (json_t* overlay_system_button = json_object_get(settings, "overlay_system_button")) {
                if (json_typeof(overlay_system_button) == JSON_INTEGER) {
                    m_overlay_system_button = (ButtonOverrideType) json_integer_value(overlay_system_button);
                }
            }

            if (json_t* guide_system_button = json_object_get(settings, "guide_system_button")) {
                if (json_typeof(guide_system_button) == JSON_INTEGER) {
                    m_guide_system_button = (ButtonOverrideType) json_integer_value(guide_system_button);
                }
            }

            if (json_t* buttons = json_object_get(settings, "overlay_buttons")) {
                m_overlay_options.buttons.clear();
                size_t size = json_array_size(buttons);
                for (size_t i = 0; i < size; i++) {
                    if (json_t* j_button = json_array_get(buttons, i)) {
                        brls::ControllerButton button;
                        if (json_typeof(j_button) == JSON_INTEGER) {
                            button = (brls::ControllerButton)json_integer_value(j_button);
                            m_overlay_options.buttons.push_back(button);
                        }
                    }
                }
            }
            
            if (json_t* buttons = json_object_get(settings, "mouse_input_buttons")) {
                m_mouse_input_options.buttons.clear();
                size_t size = json_array_size(buttons);
                for (size_t i = 0; i < size; i++) {
                    if (json_t* j_button = json_array_get(buttons, i)) {
                        brls::ControllerButton button;
                        if (json_typeof(j_button) == JSON_INTEGER) {
                            button = (brls::ControllerButton)json_integer_value(j_button);
                            m_mouse_input_options.buttons.push_back(button);
                        }
                    }
                }
            }
            
            if (json_t* buttons = json_object_get(settings, "guide_key_buttons")) {
                m_guide_key_options.buttons.clear();
                size_t size = json_array_size(buttons);
                for (size_t i = 0; i < size; i++) {
                    if (json_t* j_button = json_array_get(buttons, i)) {
                        brls::ControllerButton button;
                        if (json_typeof(j_button) == JSON_INTEGER) {
                            button = (brls::ControllerButton)json_integer_value(j_button);
                            m_guide_key_options.buttons.push_back(button);
                        }
                    }
                }
            }
        }

        if (json_t* layouts = json_object_get(root, "mapping_layouts")) {
            size_t size = json_array_size(layouts);
            for (size_t i = 0; i < size; i++) {
                if (json_t* json = json_array_get(layouts, i)) {
                    if (json_typeof(json) == JSON_OBJECT) {
                        KeyMappingLayout layout;
                        layout.editable = true;

                        if (json_t* title = json_object_get(json, "title")) {
                            if (json_typeof(title) == JSON_STRING) {
                                layout.title = json_string_value(title);
                            }
                        }

                        if (json_t* mapping = json_object_get(json, "mapping")) {
                            const char *key;
                            json_t *value;
                            json_object_foreach(mapping, key, value) {
                                if (json_typeof(value) == JSON_STRING) {
                                    layout.mapping[std::atoi(key)] = std::atoi(json_string_value(value));
                                }
                            }
                        }

                        m_mapping_laouts.push_back(layout);
                    }
                }
            }
        }
        
        json_decref(root);

        if (merged)
            save();
    }
}

void Settings::save() {
    json_t* root = json_object();
    
    if (root) {
        if (json_t* hosts = json_array()) {
            for (const auto& host: m_hosts) {
                if (json_t* json = json_object()) {
                    json_object_set_new(json, "address", json_string(host.address.c_str()));
                    json_object_set_new(json, "remote_address", json_string(host.remoteAddress.c_str()));
                    json_object_set_new(json, "hostname", json_string(host.hostname.c_str()));
                    json_object_set_new(json, "mac", json_string(host.mac.c_str()));
                    json_object_set_new(json, "adaptive_bitrate", json_boolean(host.adaptiveBitrate));
                    if (host.stream)
                        json_object_set_new(json, "stream", stream_choice_json(*host.stream));
                    if (json_t* apps = json_array()) {
                        for (auto app: host.favorites) {
                            if (json_t* jsonApp = json_object()) {
                                json_object_set_new(jsonApp, "name", json_string(app.name.c_str()));
                                json_object_set_new(jsonApp, "id", json_integer(app.app_id));
                                json_array_append_new(apps, jsonApp);
                            }
                        }
                        json_object_set_new(json, "favorites", apps);
                    }
                    json_array_append_new(hosts, json);
                }
            }
            json_object_set_new(root, "hosts", hosts);
        }

        if (json_t* favorites = emu::localFavoritesJson(m_local_favorites))
            json_object_set_new(root, "local_favorites", favorites);
        json_object_set_new(root, "switch_favorites", switchFavoritesJson(m_switch_favorites));
        
        if (json_t* settings = json_object()) {
            json_object_set_new(settings, "resolution", json_integer(m_resolution));
            json_object_set_new(settings, "native_resolution_scale", json_integer(m_native_resolution_scale));
            json_object_set_new(settings, "fps", json_integer(m_fps));
            json_object_set_new(settings, "video_codec", json_integer(m_video_codec));
            json_object_set_new(settings, "audio_backend", json_integer(m_audio_backend));
            json_object_set_new(settings, "bitrate", json_integer(m_bitrate));
            json_object_set_new(settings, "single_profile", json_true());
            json_object_set_new(settings, "decoder_threads", json_integer(m_decoder_threads));
            json_object_set_new(settings, "decoder_clock_max", m_decoder_clock_max ? json_true() : json_false());
            json_object_set_new(settings, "sysclk_stream", m_sysclk_stream ? json_true() : json_false());
            json_object_set_new(settings, "frames_queue_size", json_integer(m_frames_queue_size));
            json_object_set_new(settings, "enable_hdr", m_enable_hdr ? json_true() : json_false());
            json_object_set_new(settings, "enable_upscaling", upscaling() ? json_true() : json_false());
            json_object_set_new(settings, "upscaling_mode", json_integer(upscaling_mode()));
            json_object_set_new(settings, "enable_dithering", m_enable_dithering ? json_true() : json_false());
            json_object_set_new(settings, "dithering_strength", json_integer(m_dithering_strength));
            json_object_set_new(settings, "enable_rcas", m_enable_rcas ? json_true() : json_false());
            json_object_set_new(settings, "rcas_strength", json_integer(m_rcas_strength));
            json_object_set_new(settings, "click_by_tap", m_click_by_tap ? json_true() : json_false());
            json_object_set_new(settings, "use_hw_decoding", m_use_hw_decoding ? json_true() : json_false());
            json_object_set_new(settings, "sops", m_sops ? json_true() : json_false());
            json_object_set_new(settings, "virtual_display", json_integer(m_virtual_display));
            json_object_set_new(settings, "play_audio", m_play_audio ? json_true() : json_false());
            json_object_set_new(settings, "write_log", m_write_log ? json_true() : json_false());
            json_object_set_new(settings, "debug_mode", m_debug_mode ? json_true() : json_false());
            json_object_set_new(settings, "hold_late_frame", m_hold_late_frame ? json_true() : json_false());
            json_object_set_new(settings, "library_view", json_integer(m_library_view));
            json_object_set_new(settings, "library_sort", json_integer(m_library_sort));
            json_object_set_new(settings, "reduce_motion", m_reduce_motion ? json_true() : json_false());
            json_object_set_new(settings, "dark_rooms", m_dark_rooms ? json_true() : json_false());
            json_object_set_new(settings, "warn_stream_pause", m_warn_stream_pause ? json_true() : json_false());
            json_object_set_new(settings, "lock_screen_minutes", json_integer(m_lock_screen_minutes));
            json_object_set_new(settings, "install_while_downloading",
                                m_install_while_downloading ? json_true() : json_false());
            json_object_set_new(settings, "live_seeding", m_live_seeding ? json_true() : json_false());
            json_object_set_new(settings, "seeding_notice_ack", m_seeding_notice_ack ? json_true() : json_false());
            json_object_set_new(settings, "listen_port", json_integer(m_listen_port));
            json_object_set_new(settings, "seed_cache_mb", json_integer(m_seed_cache_mb));
            json_object_set_new(settings, "away_from_home", m_away_from_home ? json_true() : json_false());
            json_object_set_new(settings, "web_manager", m_web_manager ? json_true() : json_false());
            json_object_set_new(settings, "pc_backup_saves", json_boolean(m_pc_backup_saves));
            json_object_set_new(settings, "pc_backup_states", json_boolean(m_pc_backup_states));
            json_object_set_new(settings, "pc_backup_host", json_string(m_pc_backup_host.c_str()));
            json_object_set_new(settings, "pc_backup_last", json_integer((json_int_t)m_pc_backup_last));
            json_object_set_new(settings, "screenscraper_user", json_string(m_screenscraper_user.c_str()));
            json_object_set_new(settings, "screenscraper_password", json_string(m_screenscraper_password.c_str()));
            json_object_set_new(settings, "steamgriddb_key", json_string(m_steamgriddb_key.c_str()));
            json_object_set_new(settings, "show_metrics", m_show_metrics ? json_true() : json_false());
            json_object_set_new(settings, "metrics_mask", json_integer(m_metrics_mask));
            json_object_set_new(settings, "metrics_position", json_integer(m_metrics_position));
            json_object_set_new(settings, "metrics_color", json_integer(m_metrics_color));
            json_object_set_new(settings, "metrics_background", json_integer(m_metrics_background));
            json_object_set_new(settings, "swap_ui_keys", m_swap_ui_keys ? json_true() : json_false());
            json_object_set_new(settings, "swap_joycon_stick_to_dpad", m_swap_joycon_stick_to_dpad ? json_true() : json_false());
            json_object_set_new(settings, "touchscreen_mouse_mode", m_touchscreen_mouse_mode ? json_true() : json_false());
            json_object_set_new(settings, "swap_mouse_keys", m_swap_mouse_keys ? json_true() : json_false());
            json_object_set_new(settings, "swap_mouse_scroll", m_swap_mouse_scroll ? json_true() : json_false());
            json_object_set_new(settings, "volume_amplification", m_volume_amplification ? json_true() : json_false());
            json_object_set_new(settings, "stream_volume", json_integer(m_volume));
            json_object_set_new(settings, "overlay_hold_time", json_integer(m_overlay_options.holdTime));
            json_object_set_new(settings, "mouse_input_hold_time", json_integer(m_mouse_input_options.holdTime));
            json_object_set_new(settings, "mouse_speed_multiplier", json_integer(m_mouse_speed_multiplier));
            json_object_set_new(settings, "deadzone_stick_left", json_integer(int(m_deadzone_stick_left * 100.f)));
            json_object_set_new(settings, "deadzone_stick_right", json_integer(int(m_deadzone_stick_right * 100.f)));
            json_object_set_new(settings, "rumble_force", json_integer(m_rumble_force));
            json_object_set_new(settings, "current_mapping_layout", json_integer(m_current_mapping_layout));
            json_object_set_new(settings, "mapping_layouts_scheme", json_integer(MAPPING_LAYOUTS_SCHEME));
            json_object_set_new(settings, "keyboard_type", json_integer(m_keyboard_type));
            json_object_set_new(settings, "keyboard_fingers", json_integer(m_keyboard_fingers));
            json_object_set_new(settings, "overlay_system_button", json_integer((int)m_overlay_system_button));
            json_object_set_new(settings, "guide_system_button", json_integer((int)m_guide_system_button));

            if (json_t* overlayButtons = json_array()) {
                for (auto button: m_overlay_options.buttons) {
                    json_array_append_new(overlayButtons, json_integer(button));
                }
                json_object_set_new(settings, "overlay_buttons", overlayButtons);
            }

            if (json_t* mouseInputButtons = json_array()) {
                for (auto button: m_mouse_input_options.buttons) {
                    json_array_append_new(mouseInputButtons, json_integer(button));
                }
                json_object_set_new(settings, "mouse_input_buttons", mouseInputButtons);
            }
            
            if (json_t* guideKeyButtons = json_array()) { 
                for (auto button: m_guide_key_options.buttons) {
                    json_array_append_new(guideKeyButtons, json_integer(button));
                }
                json_object_set_new(settings, "guide_key_buttons", guideKeyButtons);
            }
            
            json_object_set_new(settings, "local_played", writePlayMap(m_local_played));
            json_object_set_new(settings, "local_play_seconds", writePlayMap(m_play_seconds));

            json_object_set_new(root, "settings", settings);
        }

        if (json_t* hosts = json_array()) {
            for (const auto& mappint_layout: m_mapping_laouts) {
                if (!mappint_layout.editable) continue;
                
                if (json_t* json = json_object()) {
                    json_object_set_new(json, "title", json_string(mappint_layout.title.c_str()));
                    if (json_t* mapping = json_object()) {
                        for (auto key: mappint_layout.mapping) {
                            json_object_set_new(mapping, std::to_string(key.first).c_str(), json_string(std::to_string(key.second).c_str()));
                        }
                        json_object_set_new(json, "mapping", mapping);
                    }
                    json_array_append_new(hosts, json);
                }
            }
            json_object_set_new(root, "mapping_layouts", hosts);
        }
        
        save_settings_file(root, m_working_dir);
        json_decref(root);
    }
}

void Settings::loadBaseLayouts() {
    // Buttons pass through unchanged and the host emulates a Switch controller
    // (when it supports one), so games show Nintendo buttons
    KeyMappingLayout switchLayout {
        .title = "settings/keys_mapping_switch"_i18n,
        .editable = false,
        .mapping = {},
        .nintendoController = true
    };
    KeyMappingLayout defaultLayout {
        .title = "settings/keys_mapping_default"_i18n,
        .editable = false,
        .mapping = {}
    };

    m_mapping_laouts.push_back(switchLayout);
    m_mapping_laouts.push_back(defaultLayout);
}

int Settings::get_current_mapping_layout() {
    if (m_current_mapping_layout >= m_mapping_laouts.size())
        return 0;
    return m_current_mapping_layout;
}
