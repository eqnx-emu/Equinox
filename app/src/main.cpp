//
//  main.cpp
//  Moonlight
//
//  Created by XITRIX on 26.05.2021.
//

// Switch include only necessary for demo videos recording
#ifdef __SWITCH__
#include <switch.h>
#endif


#include <cstdlib>

#include <borealis.hpp>
#include <algorithm>
#include <string>
#include <vector>

#include "download_service.hpp"
#include "install_service.hpp"
#include "seeding.hpp"
#include "torrent_service.hpp"
#include "emu/LibraryLog.hpp"
#include "LibrarySources.hpp"
#include "web_manager.hpp"
#include "perf_log.hpp"
#include "keep_awake.hpp"
#include "lock_screen.hpp"
#include "main_activity.hpp"
#include "room_frame.hpp"
#include "home_view.hpp"
#include "splash_view.hpp"
#include "Updater.hpp"

#if defined(EQX_EMU_UI)
#include "downloads_view.hpp"
#include "torrent_rows.hpp"
#include "emu/EmuLauncher.hpp"
#include "emu/LaunchLine.hpp"
#include "Played.hpp"
#include "Settings.hpp"
#include "SwitchGames.hpp"
#endif

#include "MoonlightSession.hpp"
#include "DebugMode.hpp"
#include "BitrateAdapter.hpp"
#include "pc_saves_service.hpp"
#include "StreamClock.hpp"
#ifdef EQX_TAILSCALE
#include "tailscale/tailscale.hpp"
#endif
#include "SwitchMoonlightSessionDecoderAndRenderProvider.hpp"


#if defined(_WIN32) && defined(__SDL2__)
#include <SDL.h>
#define SDL_MAIN
#endif

#if defined(__SDL3__)
#include <SDL3/SDL_main.h>
#elif defined(__SDL2__)
#include <SDL_main.h>
#endif
#include <main_args.hpp>

using namespace brls;
using namespace brls::literals; // for _i18n

#ifdef __SWITCH__
namespace {

s32 selectAllowedSwitchCore(u64 affinityMask, int ordinal) {
    s32 lastAllowedCore = -1;

    for (s32 core = 0; core < 4; core++) {
        if ((affinityMask & (1ULL << core)) == 0) {
            continue;
        }

        lastAllowedCore = core;
        if (ordinal == 0) {
            return core;
        }

        ordinal--;
    }

    return lastAllowedCore;
}

void preferSwitchCore(int ordinal) {
    s32 preferredCore = -1;
    u64 affinityMask = 0;
    if (R_FAILED(svcGetThreadCoreMask(&preferredCore, &affinityMask, CUR_THREAD_HANDLE))) {
        return;
    }

    s32 targetCore = selectAllowedSwitchCore(affinityMask, ordinal);
    if (targetCore >= 0 && targetCore != preferredCore) {
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, targetCore, static_cast<u32>(affinityMask));
    }
}

} // namespace
#endif

int main(int argc, char* argv[]) {
#if defined(__SWITCH__) && defined(EQX_NXLINK)
    // Sockets are up (userAppInit). Nothing when not sent by nxlink.
    nxlinkStdio();
#endif
    // Enable recording for Twitter memes
#ifdef __SWITCH__
    appletInitializeGamePlayRecording();
    appletSetWirelessPriorityMode(AppletWirelessPriorityMode_OptimizedForWlan);

    // Keep the UI loop away from the hottest streaming worker core.
    preferSwitchCore(0);

    // Keep the main thread above the workers so that the program stays
    // responsive when doing software decoding. Only the stream threads (0x1F,
    // moonlight-common-c) and the input poll (0x1E, InputManager.cpp) go above
    // it, so that a busy UI frame cannot delay them.
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x20);

    // auto at = appletGetAppletType();
    // g_application_mode = at == AppletType_Application || at == AppletType_SystemApplication;

    // // To get access to /dev/nvhost-nvjpg, we need nvdrv:{a,s,t}
    // // However, nvdrv:{a,s} have limited address space for gpu mappings
    // extern u32 __nx_nv_service_type, __nx_nv_transfermem_size;
    // __nx_nv_service_type     = NvServiceType_Factory;
    // __nx_nv_transfermem_size = (g_application_mode ? 16 : 3) * 0x100000;
#endif

    // Debug logging costs whole milliseconds per line over nxlink.
    brls::Logger::setLogLevel(brls::LogLevel::LOG_INFO);

    // Init the app and i18n
    if (!brls::Application::init()) {
        brls::Logger::error("Unable to init Borealis application");
        return EXIT_FAILURE;
    }

    registerDeepLinkHandler();


    MoonlightSession::set_provider(
            new SwitchMoonlightSessionDecoderAndRenderProvider());

    brls::Application::createWindow("title"_i18n);
    look::loadFonts();

    auto home = Application::getPlatform()->getHomeDirectory("Moonlight-Switch");
#if defined(EQX_FAKE_EMU)
    // Desktop testing: settings apart from the user's own.
    if (const char* apart = std::getenv("EQX_HOME"))
        home = apart;
#endif
    Settings::instance().set_working_dir(home);
    Settings::instance().set_launch_path(argc > 0 ? argv[0] : "");
    Updater::recoverInstall();
    streamclock::instance().recover();
    brls::Logger::info("Working dir, {}", home);

    // Have the application register an action on every activity that will quit
    // when you press BUTTON_START
    brls::Application::setGlobalQuit(false);
    brls::Application::setFPSStatus(false);

    // Register custom views (including tabs, which are views)

    brls::Application::registerXMLView("HomeView", HomeView::create);
    brls::Application::registerXMLView("RoomFrame", RoomFrame::create);

    look::enter("home");

    // Add custom values to the style
    brls::getStyle().addMetric("about/padding_top_bottom", 50);
    brls::getStyle().addMetric("about/padding_sides", 75);
    brls::getStyle().addMetric("about/description_margin", 50);

#if defined(EQX_FAKE_EMU)
    emu::seedFakeConsole();
#endif

    // Back from a console game, the runner passes a resume token; a shortcut to
    // one passes the same. The home screen opens straight on the console's
    // shelf, without the splash.
    bool resuming = false;
    std::string playedConsole;  // the game that just ended: its saves go to the PC
#if defined(PLATFORM_SWITCH)
    auto arg = emu::resumeArg(argc, argv);
    const bool play = !arg;
    if (play)
        arg = emu::resumeArg(argc, argv, emu::kPlayFlag);
    if (arg) {
        if (auto token = emu::decodeToken(*arg)) {
            token->play = play;
            // Back from the runner, not opened from a shortcut.
            if (!play) {
                playedConsole = token->console;
                Settings& settings = Settings::instance();
                // The runner runs in Equinox's place: the time since the game
                // opened, less what the console logged out of focus or asleep.
                const int64_t opened = settings.last_played(token->console, token->romFile);
                const auto events = switchgames::focusSince(opened);
                const int64_t seconds = events ? activeSeconds(*events, opened, switchgames::consoleTime()) : 0;
                if (seconds > 0) {
                    settings.add_play_seconds(token->console, token->romFile, seconds);
                    settings.save();
                }
            }
            emu::setPendingResume(*token);
            resuming = true;
        } else {
            brls::Logger::warning("Ignoring an invalid resume token");
        }
    }
#endif

    // Create and push the main activity to the stack if cannot run game from arguments
    if (resuming) {
        if (canStartApp(argc, argv))
            brls::Application::pushActivity(new MainActivity());
    } else if (!startFromArgs(argc, argv)) {
        brls::Application::pushActivity(new MainActivity());
        SplashView::show();
    }

    brls::Application::enableDebuggingView(Settings::instance().write_log());
    DebugMode::instance().apply(Settings::instance().debug_mode());

    perflog::start();
    DownloadService::instance().start();
    TorrentService::instance().setNotes(emu::liblog::write);
    // The trackers asked for a file list say the swarm too: the game's sources, with no scrape.
    TorrentService::instance().setSwarms([](const std::string& id, int32_t seeders, int32_t leechers, int32_t peers) {
        library::Sources sources;
        sources.seeders = seeders;
        sources.leechers = leechers;
        sources.peers = peers;
        library::SourceFinder::instance().heard(id, sources);
    });
    seeding::apply();  // live seeding, port and seed cache, before the engine starts
    TorrentService::instance().start();
    InstallService::instance().start();
    PcSavesService::instance().start();
    if (!playedConsole.empty())
        PcSavesService::instance().backupConsole(playedConsole);
    PcSavesService::instance().backupIfDue();
#ifdef EQX_TAILSCALE
    if (Settings::instance().away_from_home())
        tailscale::turn(true);
#endif
    webmgr::init();
#if defined(EQX_EMU_UI)
    watchInstalls();
    watchMagnets();
#endif
#if defined(PLATFORM_SWITCH)
    watchDiskStops();
    watchTorrentDiskStops();
#endif
    lockscreen::start();

    // Run the app.
    while (brls::Application::mainLoop()) {
        perflog::frame();
        keepawake::frame();
    }

    // Exit. Every thread must end here: one still alive keeps its stack mapped
    // and the Homebrew Loader cannot load the emulator that comes next.
    // The lock mode's backlight, auto-sleep and the processor's boost first,
    // while the applet service is surely open: whatever follows may fail.
    keepawake::shutdown();
    // Then our clock override, before the slow shutdowns below.
    streamclock::instance().end();
    webmgr::shutdown();
    PcSavesService::instance().shutdown();
    DownloadService::instance().shutdown();
    InstallService::instance().shutdown();
    TorrentService::instance().shutdown();
    library::SourceFinder::shutdownInstance();
    BitrateAdapter::shutdown();
    DebugMode::instance().shutdown();
#ifdef EQX_TAILSCALE
    tailscale::stop();
#endif

    return EXIT_SUCCESS;
}
