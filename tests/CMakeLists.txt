cmake_minimum_required(VERSION 3.13)
project(moonlight_tests C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(MOONLIGHT_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")

add_executable(test_stream_capacity
    test_stream_capacity.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/StreamCapacity.cpp")
target_include_directories(test_stream_capacity PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_host_probe test_host_probe.cpp)
target_include_directories(test_host_probe PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_host_edit test_host_edit.cpp)
target_include_directories(test_host_edit PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_decoder_clock test_decoder_clock.cpp)
target_include_directories(test_decoder_clock PRIVATE
    "${MOONLIGHT_ROOT}/app/src/streaming"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_stream_log
    test_stream_log.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/StreamLog.cpp")
target_include_directories(test_stream_log PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_audio_jitter
    test_audio_jitter.cpp
    "${MOONLIGHT_ROOT}/app/src/streaming/audio/AudioJitter.cpp")
target_include_directories(test_audio_jitter PRIVATE
    "${MOONLIGHT_ROOT}/app/src/streaming/audio"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_input_latency
    test_input_latency.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/InputLatency.cpp")
target_include_directories(test_input_latency PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_decoded_cache
    test_decoded_cache.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/DecodedCache.cpp")
target_include_directories(test_decoded_cache PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_debug_log
    test_debug_log.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/DebugLog.cpp")
target_include_directories(test_debug_log PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_bitrate_control test_bitrate_control.cpp)
target_include_directories(test_bitrate_control PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_stream_clock test_stream_clock.cpp)
target_include_directories(test_stream_clock PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_shown_frames test_shown_frames.cpp)
target_include_directories(test_shown_frames PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_frame_waits test_frame_waits.cpp)
target_include_directories(test_frame_waits PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_stage_retry test_stage_retry.cpp)
target_include_directories(test_stage_retry PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_intro_timeline test_intro_timeline.cpp)
target_include_directories(test_intro_timeline PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_emu_console
    test_emu_console.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_console PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

find_library(JANSSON_LIB jansson)
find_library(MBEDCRYPTO_LIB mbedcrypto)
if(NOT JANSSON_LIB)
    message(FATAL_ERROR "jansson not found (needed by test_emu_manifest)")
endif()
if(NOT MBEDCRYPTO_LIB)
    message(FATAL_ERROR "mbedcrypto not found (needed by test_emu_manifest)")
endif()
add_executable(test_emu_manifest
    test_emu_manifest.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/RunnerManifest.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_manifest PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_manifest PRIVATE ${JANSSON_LIB} ${MBEDCRYPTO_LIB})

# Saves backup on a Solstice PC, against a fake host.
add_executable(test_pc_saves
    test_pc_saves.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/PcSaves.cpp")
target_include_directories(test_pc_saves PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_pc_saves PRIVATE ${MBEDCRYPTO_LIB})

# Files a Solstice PC sends to the console, against a fake PC.
add_executable(test_pc_outbox
    test_pc_outbox.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/PcOutbox.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/PcSaves.cpp")
target_include_directories(test_pc_outbox PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_pc_outbox PRIVATE ${MBEDCRYPTO_LIB})

add_executable(test_pc_games
    test_pc_games.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/PcGames.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverStore.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_pc_games PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_pc_games PRIVATE ${JANSSON_LIB})

add_executable(test_stream_profile test_stream_profile.cpp)
target_include_directories(test_stream_profile PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_stream_profile PRIVATE ${JANSSON_LIB})

add_executable(test_emu_roms
    test_emu_roms.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/RomScan.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverName.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_roms PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_emu_launch
    test_emu_launch.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/LaunchLine.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_launch PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
# The launch lines shared with the runners (tests/fixtures/launch_contract_v1.tsv).
target_compile_definitions(test_emu_launch PRIVATE
    EQX_LAUNCH_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/launch_contract_v1.tsv")

# BIOS folder and the PS1 BIOS file check, in a temp folder.
add_executable(test_emu_bios
    test_emu_bios.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Bios.cpp")
target_include_directories(test_emu_bios PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

# RunnerInstaller with a fake transport defined in the test (no curl).
add_executable(test_emu_installer
    test_emu_installer.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/RunnerInstaller.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ResumeState.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/RunnerManifest.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_installer PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_installer PRIVATE ${JANSSON_LIB} ${MBEDCRYPTO_LIB})

add_executable(test_emu_shelf
    test_emu_shelf.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverStore.cpp")
target_include_directories(test_emu_shelf PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_emu_favorites
    test_emu_favorites.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/LocalFavorites.cpp")
target_include_directories(test_emu_favorites PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_favorites PRIVATE ${JANSSON_LIB})

find_library(Z_LIB z)
if(NOT Z_LIB)
    message(FATAL_ERROR "zlib not found (needed by test_emu_crc)")
endif()
file(GLOB LZMA_SRC CONFIGURE_DEPENDS "${MOONLIGHT_ROOT}/extern/lzma/*.c")
add_executable(test_emu_crc
    test_emu_crc.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/RomCrc.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/SevenZip.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp"
    ${LZMA_SRC})
target_include_directories(test_emu_crc PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern"
    "${MOONLIGHT_ROOT}/extern/lzma")
target_link_libraries(test_emu_crc PRIVATE ${Z_LIB})

add_executable(test_emu_gamedb
    test_emu_gamedb.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/GameDb.cpp")
target_include_directories(test_emu_gamedb PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_compile_definitions(test_emu_gamedb PRIVATE MOONLIGHT_ROOT="${MOONLIGHT_ROOT}")

add_executable(test_emu_meta
    test_emu_meta.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/GameMeta.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverStore.cpp")
target_include_directories(test_emu_meta PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_meta PRIVATE ${JANSSON_LIB})

add_executable(test_emu_library_index
    test_emu_library_index.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/LibraryIndex.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/GameMeta.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/RomScan.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverStore.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverName.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_library_index PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_library_index PRIVATE ${JANSSON_LIB})

add_executable(test_emu_screenscraper
    test_emu_screenscraper.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ScreenScraper.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverName.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_screenscraper PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_screenscraper PRIVATE ${JANSSON_LIB})

add_executable(test_emu_steamgriddb
    test_emu_steamgriddb.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/SteamGridDb.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverName.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_steamgriddb PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_steamgriddb PRIVATE ${JANSSON_LIB})

add_executable(test_emu_library
    test_emu_library.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Library.cpp")
target_include_directories(test_emu_library PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_emu_gamedata
    test_emu_gamedata.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/GameDataJob.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ThumbSource.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/RomCrc.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/GameDb.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverName.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/CoverStore.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/GameMeta.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ScreenScraper.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/SevenZip.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp"
    ${LZMA_SRC})
target_include_directories(test_emu_gamedata PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern"
    "${MOONLIGHT_ROOT}/extern/lzma")
target_link_libraries(test_emu_gamedata PRIVATE ${JANSSON_LIB} ${Z_LIB})

add_executable(test_emu_video
    test_emu_video.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/VideoDefaults.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/Console.cpp")
target_include_directories(test_emu_video PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_video PRIVATE ${JANSSON_LIB})
target_compile_definitions(test_emu_video PRIVATE
    EQX_I18N_DIR="${MOONLIGHT_ROOT}/resources/i18n")

add_executable(test_emu_downloads
    test_emu_downloads.cpp
    test_emu_rescan.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/emu/DownloadQueue.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/DownloadStore.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ResumeState.cpp"
    "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp")
target_include_directories(test_emu_downloads PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_emu_downloads PRIVATE ${JANSSON_LIB})

add_executable(test_updater
    test_updater.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/UpdateStage.cpp")
target_include_directories(test_updater PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_switch_games
    test_switch_games.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/SwitchGames.cpp")
target_include_directories(test_switch_games PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_switch_games PRIVATE ${Z_LIB})

add_executable(test_played
    test_played.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/Played.cpp")
target_include_directories(test_played PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_played PRIVATE ${JANSSON_LIB})

add_executable(test_switch_favorites
    test_switch_favorites.cpp
    "${MOONLIGHT_ROOT}/app/src/utils/SwitchFavorites.cpp")
target_include_directories(test_switch_favorites PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")
target_link_libraries(test_switch_favorites PRIVATE ${JANSSON_LIB})

find_library(CURL_LIB curl)
# Without libcurl the tests below would be skipped with no message, and the
# CI loop over test_*.exe would still pass. Fail the configure instead.
if(NOT CURL_LIB)
    message(FATAL_ERROR "libcurl not found (needed by 11 tests: http_resumable, torrent_*, install, library, ports, web, ...)")
endif()
if(CURL_LIB)
    add_executable(test_http_resumable
        test_http_resumable.cpp
        "${MOONLIGHT_ROOT}/app/src/utils/HttpDownload.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/emu/ResumeState.cpp")
    target_include_directories(test_http_resumable PRIVATE
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern")
    target_compile_definitions(test_http_resumable PRIVATE APP_VERSION="test")
    target_link_libraries(test_http_resumable PRIVATE ${CURL_LIB} ${JANSSON_LIB})

    # The torrent engine (C, ported from PiPEnx) and the service on top of it.
    # torrent_fetch is a manual tool: it downloads a real torrent.
    file(GLOB TORRENT_CORE_SRC "${MOONLIGHT_ROOT}/app/src/torrent/core/*.c")
    list(APPEND TORRENT_CORE_SRC "${MOONLIGHT_ROOT}/app/src/torrent/vendor/dht/dht.c")
    set_source_files_properties("${MOONLIGHT_ROOT}/app/src/torrent/vendor/dht/dht.c" PROPERTIES
        COMPILE_DEFINITIONS "DHT_MAX_HASHES=128;DHT_MAX_PEERS=64;DHT_MAX_SEARCHES=32")
    add_library(torrent_core STATIC ${TORRENT_CORE_SRC})
    # The DHT stays off the network in the tests that do not test it.
    target_compile_definitions(torrent_core PRIVATE APP_VERSION="test" EQX_DHT_OFF_BY_DEFAULT)
    add_subdirectory("${MOONLIGHT_ROOT}/extern/libutp" "${CMAKE_BINARY_DIR}/libutp")
    target_link_libraries(torrent_core PUBLIC ${CURL_LIB} ${MBEDCRYPTO_LIB} libutp)
    add_executable(test_torrent_core test_torrent_core.cpp)
    target_include_directories(test_torrent_core PRIVATE
        "${MOONLIGHT_ROOT}/app/src"
        "${MOONLIGHT_ROOT}/extern")
    target_link_libraries(test_torrent_core PRIVATE torrent_core)
    # libutp's header brings windows.h, whose min and max break std::min.
    target_compile_definitions(test_torrent_core PRIVATE NOMINMAX)
    add_executable(test_torrent_dht test_torrent_dht.cpp)
    target_include_directories(test_torrent_dht PRIVATE
        "${MOONLIGHT_ROOT}/app/src"
        "${MOONLIGHT_ROOT}/extern")
    target_link_libraries(test_torrent_dht PRIVATE torrent_core)
    target_compile_definitions(test_torrent_dht PRIVATE NOMINMAX)
    # The torrent service starts installs as it downloads: the installer too.
    find_library(ZSTD_LIB zstd REQUIRED)
    foreach(target test_torrent_service torrent_fetch)
        add_executable(${target} ${target}.cpp
            "${MOONLIGHT_ROOT}/app/src/torrent_service.cpp"
            "${MOONLIGHT_ROOT}/app/src/install_service.cpp"
            "${MOONLIGHT_ROOT}/app/src/install/package_stream.cpp"
            "${MOONLIGHT_ROOT}/app/src/install/install_journal.cpp"
            "${MOONLIGHT_ROOT}/tests/install_backend_fake.cpp"
            "${MOONLIGHT_ROOT}/app/src/install/install_cleanup.cpp"
            "${MOONLIGHT_ROOT}/app/src/install/stream_buffer.cpp"
            "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp")
        target_include_directories(${target} PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/stubs"
            "${MOONLIGHT_ROOT}/app/include"
            "${MOONLIGHT_ROOT}/app/src"
            "${MOONLIGHT_ROOT}/app/src/utils"
            "${MOONLIGHT_ROOT}/app/src/install"
            "${MOONLIGHT_ROOT}/extern")
        target_link_libraries(${target} PRIVATE torrent_core ${JANSSON_LIB} ${ZSTD_LIB} ${MBEDCRYPTO_LIB})
    endforeach()

    # The package installer (ported from PiPEnx), against its PC backend.
    add_executable(test_install test_install.cpp
        "${MOONLIGHT_ROOT}/app/src/install_service.cpp"
        "${MOONLIGHT_ROOT}/app/src/install/package_stream.cpp"
        "${MOONLIGHT_ROOT}/app/src/install/install_journal.cpp"
        "${MOONLIGHT_ROOT}/tests/install_backend_fake.cpp"
        "${MOONLIGHT_ROOT}/app/src/install/install_cleanup.cpp"
        "${MOONLIGHT_ROOT}/app/src/install/stream_buffer.cpp"
        "${MOONLIGHT_ROOT}/app/src/torrent_service.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp")
    target_include_directories(test_install PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
        "${MOONLIGHT_ROOT}/app/include"
        "${MOONLIGHT_ROOT}/app/src"
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/app/src/install"
        "${MOONLIGHT_ROOT}/extern")
    target_link_libraries(test_install PRIVATE
        torrent_core ${JANSSON_LIB} ${ZSTD_LIB} ${MBEDCRYPTO_LIB})

    # Whether opening a stream warns about what it pauses.
    add_executable(test_stream_warning test_stream_warning.cpp)
    target_include_directories(test_stream_warning PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
        "${MOONLIGHT_ROOT}/app/include"
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern")

    # Whether the console is kept awake while a game downloads or installs.
    add_executable(test_keep_awake test_keep_awake.cpp)
    target_include_directories(test_keep_awake PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
        "${MOONLIGHT_ROOT}/app/include"
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern")

    # The lock mode of a long download: its policy, with a fake backlight.
    add_executable(test_lock_screen test_lock_screen.cpp)
    target_include_directories(test_lock_screen PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
        "${MOONLIGHT_ROOT}/app/include"
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern")

    # "My library": the catalog, where it comes from, what an entry says.
    add_executable(test_library test_library.cpp
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryCatalog.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryQuery.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibrarySources.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryImages.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryStats.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryUrl.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp")
    target_include_directories(test_library PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
        "${MOONLIGHT_ROOT}/app/include"
        "${MOONLIGHT_ROOT}/app/src"
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern")
    target_link_libraries(test_library PRIVATE torrent_core ${JANSSON_LIB})
    target_compile_definitions(test_library PRIVATE MOONLIGHT_ROOT="${MOONLIGHT_ROOT}")

    # library_bench is a manual tool: times and memory of a large made-up catalog.
    add_executable(library_bench library_bench.cpp
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryCatalog.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryQuery.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryStats.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryUrl.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp")
    get_target_property(LIBRARY_TEST_INCLUDES test_library INCLUDE_DIRECTORIES)
    target_include_directories(library_bench PRIVATE ${LIBRARY_TEST_INCLUDES})
    target_link_libraries(library_bench PRIVATE torrent_core ${JANSSON_LIB})

    find_library(ARCHIVE_LIB archive REQUIRED)
    add_executable(test_ports
        test_ports.cpp
        "${MOONLIGHT_ROOT}/app/src/utils/Ports.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/PortList.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/HttpDownload.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/emu/ReplaceFile.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/emu/ResumeState.cpp")
    target_include_directories(test_ports PRIVATE
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern")
    target_compile_definitions(test_ports PRIVATE APP_VERSION="test")
    target_link_libraries(test_ports PRIVATE
        ${ARCHIVE_LIB} ${CURL_LIB} ${JANSSON_LIB} ${MBEDCRYPTO_LIB} ${Z_LIB})

    # The browser manager: server, PIN and sessions, settings check, zip,
    # multipart and the routes, over a fake console. libarchive reads the zips.
    add_executable(test_web test_web.cpp
        "${MOONLIGHT_ROOT}/app/src/web/HttpServer.cpp"
        "${MOONLIGHT_ROOT}/app/src/web/Multipart.cpp"
        "${MOONLIGHT_ROOT}/app/src/web/WebApi.cpp"
        "${MOONLIGHT_ROOT}/app/src/web/WebAuth.cpp"
        "${MOONLIGHT_ROOT}/app/src/web/WebConfig.cpp"
        "${MOONLIGHT_ROOT}/app/src/web/WebText.cpp"
        "${MOONLIGHT_ROOT}/app/src/web/ZipStream.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryUrl.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryFiles.cpp"
        "${MOONLIGHT_ROOT}/extern/picohttpparser/picohttpparser.c")
    target_include_directories(test_web PRIVATE
        "${MOONLIGHT_ROOT}/app/src"
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern"
        "${MOONLIGHT_ROOT}/extern/picohttpparser")
    target_link_libraries(test_web PRIVATE ${ARCHIVE_LIB} ${JANSSON_LIB} ${Z_LIB})

    # Library file sources: index parse, the TitleID match, the sources file.
    # Pure logic; the sample index in tools/library-index/sample is read too.
    add_executable(test_library_files test_library_files.cpp
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryFiles.cpp"
        "${MOONLIGHT_ROOT}/app/src/utils/LibraryFilesFetch.cpp")
    target_include_directories(test_library_files PRIVATE
        "${MOONLIGHT_ROOT}/app/src/utils"
        "${MOONLIGHT_ROOT}/extern")
    target_link_libraries(test_library_files PRIVATE ${JANSSON_LIB})
    target_compile_definitions(test_library_files PRIVATE MOONLIGHT_ROOT="${MOONLIGHT_ROOT}")
endif()

add_executable(test_row_cursor test_row_cursor.cpp)
target_include_directories(test_row_cursor PRIVATE
    "${MOONLIGHT_ROOT}/app/src/utils"
    "${MOONLIGHT_ROOT}/extern")

add_executable(test_look_palette test_look_palette.cpp)
target_include_directories(test_look_palette PRIVATE
    "${MOONLIGHT_ROOT}/app/include"
    "${MOONLIGHT_ROOT}/extern")
