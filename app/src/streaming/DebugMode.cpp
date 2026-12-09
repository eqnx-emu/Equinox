#include "DebugMode.hpp"

#include "DebugLog.hpp"
#include "InputManager.hpp"
#include "client.h"
#include "errors.h"
#include "emu/DataRoot.hpp"

#include <borealis.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>

#ifdef __SWITCH__
#include <malloc.h>
#include <switch.h>
#endif

using namespace brls::literals;
namespace fs = std::filesystem;

namespace {

constexpr uint64_t kCardCap = 20ull * 1024 * 1024;  // all debug files on the card
// Small enough to finish within the request timeout on weak Wi-Fi.
constexpr size_t kRequestBytes = 64 * 1024;
constexpr auto kFlush = std::chrono::seconds(5);

std::string folder() { return std::string(emu::kDataRoot) + "/debug"; }

int64_t unixMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

double microsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
}

void prune(const std::string& keep) {
    std::error_code error;
    std::vector<DebugFile> files;
    for (const auto& entry : fs::directory_iterator(folder(), error)) {
        const std::string name = entry.path().filename().string();
        if (name.ends_with(".jsonl"))
            files.push_back({name, (uint64_t)entry.file_size(error)});
    }
    for (const auto& name : debugFilesOverCap(files, kCardCap, keep))
        fs::remove(folder() + "/" + name, error);
}

std::string readFrom(const std::string& path, uint64_t offset, size_t maxBytes) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    in.seekg((std::streamoff)offset);
    std::string data(maxBytes, '\0');
    in.read(data.data(), (std::streamsize)maxBytes);
    data.resize((size_t)in.gcount());
    return data;
}

void append(const std::string& path, const std::string& lines) {
    if (lines.empty())
        return;
    if (std::FILE* file = std::fopen(path.c_str(), "ab")) {
        std::fwrite(lines.data(), 1, lines.size(), file);
        std::fclose(file);
    }
}

#ifdef __SWITCH__
struct Console {
    bool clkrst = false, clocks = false, tsService = false, ts = false;
    ClkrstSession cpu{}, gpu{}, emc{}, nvdec{};
    TsSession soc{};

    void start() {
        clkrst = hosversionAtLeast(8, 0, 0) && R_SUCCEEDED(clkrstInitialize());
        clocks = clkrst && R_SUCCEEDED(clkrstOpenSession(&cpu, PcvModuleId_CpuBus, 3)) &&
                 R_SUCCEEDED(clkrstOpenSession(&gpu, PcvModuleId_GPU, 3)) &&
                 R_SUCCEEDED(clkrstOpenSession(&emc, PcvModuleId_EMC, 3)) &&
                 R_SUCCEEDED(clkrstOpenSession(&nvdec, PcvModuleId_NVDEC, 3));
        tsService = R_SUCCEEDED(tsInitialize());
        ts = tsService && (!hosversionAtLeast(10, 0, 0) ||
                           R_SUCCEEDED(tsOpenSession(&soc, TsDeviceCode_LocationExternal)));
    }
    void stop() {
        for (ClkrstSession* session : {&cpu, &gpu, &emc, &nvdec})
            if (serviceIsActive(&session->s))
                clkrstCloseSession(session);
        if (clkrst)
            clkrstExit();
        if (serviceIsActive(&soc.s))
            tsSessionClose(&soc);
        if (tsService)
            tsExit();
        *this = Console{};
    }
    std::optional<double> mhz(ClkrstSession& session) const {
        u32 hz = 0;
        if (!clocks || R_FAILED(clkrstGetClockRate(&session, &hz)))
            return std::nullopt;
        return hz / 1e6;
    }
    std::optional<double> temperature() {
        if (!ts)
            return std::nullopt;
        if (hosversionAtLeast(10, 0, 0)) {
            float celsius = 0;
            if (R_SUCCEEDED(tsSessionGetTemperature(&soc, &celsius)))
                return celsius;
            return std::nullopt;
        }
        s32 celsius = 0;
        if (R_SUCCEEDED(tsGetTemperature(TsLocation_External, &celsius)))
            return celsius;
        return std::nullopt;
    }
};
Console console;

std::string firmware() {
    SetSysFirmwareVersion version{};
    return R_SUCCEEDED(setsysGetFirmwareVersion(&version)) ? version.display_version : "";
}

std::string model() {
    SetSysProductModel model = SetSysProductModel_Invalid;
    if (R_FAILED(setsysGetProductModel(&model)))
        return "";
    switch (model) {
    case SetSysProductModel_Nx: return "erista";
    case SetSysProductModel_Iowa: return "mariko";
    case SetSysProductModel_Hoag: return "lite";
    case SetSysProductModel_Aula: return "oled";
    default: return std::to_string((int)model);
    }
}

std::string consoleName() {
    SetSysDeviceNickName name{};
    if (hosversionAtLeast(10, 1, 0) && R_SUCCEEDED(setsysGetDeviceNickname(&name)))
        return name.nickname;
    return "Switch";
}
#endif

}  // namespace

DebugMode::~DebugMode() { shutdown(); }

void DebugMode::shutdown() {
    if (running)
        stopThreads();
}

void DebugMode::apply(bool on) {
    std::error_code error;
    if (on == running)
        return;
    if (on) {
        fs::create_directories(folder(), error);
        // Tells the runners to write their own files.
        std::ofstream(folder() + "/enabled") << "1";
        {
            std::lock_guard<std::mutex> guard(lock);
            stopping = false;
            target.reset();
            targetChanges++;
        }
        cancelSend = false;
        running = true;
        sampler = std::thread(&DebugMode::sampleLoop, this);
        sender = std::thread(&DebugMode::sendLoop, this);
        return;
    }
    fs::remove(folder() + "/enabled", error);
    stopThreads();
}

void DebugMode::stopThreads() {
    {
        std::lock_guard<std::mutex> guard(lock);
        stopping = true;
    }
    cancelSend = true;
    wake.notify_all();
    if (sampler.joinable())
        sampler.join();
    if (sender.joinable())
        sender.join();
    running = false;
}

void DebugMode::streamStarted(const std::string& address, unsigned short httpsPort,
                              const std::string& hostVersion, const std::string& videoJson) {
    if (!running)
        return;
    std::lock_guard<std::mutex> guard(lock);
    target = Host{address, hostVersion, videoJson, httpsPort};
    targetChanges++;
    stream.reset();
}

void DebugMode::streamEnded(const std::string& why) {
    if (!running)
        return;
    event("stream_end", why);
    std::lock_guard<std::mutex> guard(lock);
    target.reset();
    targetChanges++;
    stream.reset();
}

void DebugMode::post(const DebugStreamState& state) {
    if (!running)
        return;
    std::lock_guard<std::mutex> guard(lock);
    const float gap = stream ? std::max(stream->gap_ms, state.gap_ms) : state.gap_ms;
    stream = state;
    stream->gap_ms = gap;
}

void DebugMode::event(std::string_view name, std::string_view message) {
    if (!running)
        return;
    JsonLine line(unixMs(), "e");
    line.text("ev", name);
    if (!message.empty())
        line.text("msg", message);
    std::lock_guard<std::mutex> guard(lock);
    events.push_back(line.line());
}

void DebugMode::mark() {
    if (!running)
        return;
    event("mark", "user");
    brls::Application::notify("settings/debug_marked"_i18n);
}

// A new file with its info line; a stream's also goes to the host, together
// with the card files earlier streams could not send. Sampler thread.
std::string DebugMode::openSession(const std::optional<Host>& host) {
    static std::mt19937 random{std::random_device{}()};
    const std::string id = debugSessionId(std::time(nullptr), (uint16_t)random());
    const std::string path = folder() + "/" + id + ".jsonl";
    prune(id + ".jsonl");

    JsonLine info(unixMs(), "info");
    info.whole("debug_version", 1).text("equinox", APP_VERSION);
#ifdef __SWITCH__
    info.text("fw", firmware()).text("model", model()).text("client", consoleName());
#else
    info.text("client", "pc");
#endif
    if (host) {
        info.text("host_app", host->version);
        if (!host->video.empty())
            info.object("video", host->video);
    }
    std::string lines = info.line();
    if (host)
        lines += JsonLine(unixMs(), "e").text("ev", "stream_start").line();
    append(path, lines);

    std::lock_guard<std::mutex> guard(lock);
    current = id;
    if (host) {
        outgoing.clear();
        outgoing.push_back({id, path, *host});
        std::error_code error;
        for (const auto& entry : fs::directory_iterator(folder(), error)) {
            const std::string name = entry.path().filename().string();
            if (name.ends_with(".jsonl") && name != id + ".jsonl")
                outgoing.push_back({debugFileSession(name), entry.path().string(), *host});
        }
    }
    return path;
}

std::string DebugMode::sample(int64_t nowMs) {
    const auto start = std::chrono::steady_clock::now();
    JsonLine line(nowMs, "s");

    std::optional<DebugStreamState> s;
    {
        std::lock_guard<std::mutex> guard(lock);
        s = stream;
        if (stream)
            stream->gap_ms = 0;
    }
    if (s) {
        const DebugStreamState before = lastStream.value_or(DebugStreamState{});
        const auto positive = [](float value) {
            return value > 0 ? std::optional<double>(value) : std::nullopt;
        };
        line.num("rx_fps", s->rx_fps)
            .num("dec_fps", s->dec_fps)
            .num("shown_fps", s->shown_fps)
            .num("gap_ms", s->gap_ms, 1)
            .whole("net_lost", (int64_t)grewBy(s->net_lost, before.net_lost))
            .whole("queue_drop", (int64_t)grewBy(s->queue_drop, before.queue_drop))
            .whole("kbps_ask", s->kbps_ask)
            .num("kbps_real", s->kbps_real, 0)
            .whole("w", s->w)
            .whole("h", s->h)
            .whole("fps", s->fps)
            .text("codec", s->codec)
            .num("loss_pct", s->loss_pct, 2)
            .whole("rtt_ms", s->rtt_ms)
            .whole("rtt_var_ms", s->rtt_var_ms)
            .num("host_ms", positive(s->host_ms), 2)
            .num("host_ms_max", positive(s->host_ms_max))
            .num("recv_ms", s->recv_ms, 2)
            .num("dec_ms", s->dec_ms, 2)
            .num("queue_ms", s->queue_ms, 2)
            .num("wait_ms_avg", s->wait_ms_avg, 2)
            .num("wait_ms_p95", s->wait_ms_p95, 2)
            .num("render_ms", s->render_ms, 2)
            .num("total_ms", s->total_ms)
            .flag("poor", s->poor)
            .flag("hold_late", s->hold_late)
            .num("cmd_ms", s->cmd_ms, 2)
            .num("slack_ms", s->slack_ms, 2)
            .whole("idr", (int64_t)grewBy(s->idr, before.idr));
        if (lastStream && s->poor != lastStream->poor)
            event(s->poor ? "poor_on" : "poor_off");
        if (lastStream && (s->w != lastStream->w || s->h != lastStream->h))
            event("resolution", std::to_string(s->w) + "x" + std::to_string(s->h));
    }
    lastStream = s;

    const auto& polls = MoonlightInputManager::instance().pollStats();
    const uint64_t count = polls.polls, pollUs = polls.interval_us, workUs = polls.work_us;
    if (const uint64_t newPolls = grewBy(count, lastPolls); newPolls && s) {
        line.num("poll_ms", grewBy(pollUs, lastPollUs) / 1000.0 / newPolls, 2)
            .num("poll_max_ms", polls.max_interval_us.exchange(0) / 1000.0, 2)
            .num("send_ms", grewBy(workUs, lastWorkUs) / 1000.0 / newPolls, 3);
    }
    lastPolls = count;
    lastPollUs = pollUs;
    lastWorkUs = workUs;

#ifdef __SWITCH__
    // Idle ticks can only be read on the core the thread runs on: visit each
    // of the three the app has.
    std::vector<double> cpu;
    lastIdle.resize(3);
    lastTicks.resize(3);
    s32 ownCore = 0;
    u64 ownMask = 0;
    const bool restore = R_SUCCEEDED(svcGetThreadCoreMask(&ownCore, &ownMask, CUR_THREAD_HANDLE));
    for (int core = 0; core < 3; core++) {
        u64 idle = 0;
        if (R_FAILED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core))) {
            cpu.push_back(NAN);
            continue;
        }
        svcSleepThread(0);
        const u64 ticks = armGetSystemTick();
        if (R_FAILED(svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE, core))) {
            cpu.push_back(NAN);
            continue;
        }
        cpu.push_back(busyPercent(idle, lastIdle[core], ticks, lastTicks[core]).value_or(NAN));
        lastIdle[core] = idle;
        lastTicks[core] = ticks;
    }
    if (restore)
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, ownCore, (u32)ownMask);
    line.list("cpu", cpu);

    // The process counts the whole heap newlib reserves at start, so it never
    // moves: malloc says what is in use and how much of the heap it took.
    const struct mallinfo heap = mallinfo();
    line.whole("mem_used_mb", (int64_t)((size_t)heap.uordblks >> 20))
        .whole("mem_heap_mb", (int64_t)((size_t)heap.arena >> 20));
    u64 total = 0;
    if (R_SUCCEEDED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)))
        line.whole("mem_total_mb", (int64_t)(total >> 20));

    line.num("cpu_mhz", console.mhz(console.cpu), 0)
        .num("gpu_mhz", console.mhz(console.gpu), 0)
        .num("emc_mhz", console.mhz(console.emc), 0)
        .num("dec_mhz", console.mhz(console.nvdec), 0)
        .num("temp_c", console.temperature());

    u32 percent = 0;
    if (R_SUCCEEDED(psmGetBatteryChargePercentage(&percent)))
        line.whole("bat_pct", percent);
    PsmChargerType charger = PsmChargerType_Unconnected;
    if (R_SUCCEEDED(psmGetChargerType(&charger)))
        line.flag("charging", charger != PsmChargerType_Unconnected);
    PsmBatteryChargeInfoFields battery{};
    if (hosversionAtLeast(17, 0, 0) && R_SUCCEEDED(psmGetBatteryChargeInfoFields(&battery)))
        line.whole("bat_mv", battery.battery_charge_milli_voltage);

    const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    line.flag("docked", docked);
    if (lastDocked && *lastDocked != docked)
        event(docked ? "docked" : "handheld");
    lastDocked = docked;

    NifmInternetConnectionType type{};
    u32 strength = 0;
    NifmInternetConnectionStatus status{};
    if (R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status))) {
        line.text("net", type == NifmInternetConnectionType_WiFi ? "wifi" : "ethernet");
        if (type == NifmInternetConnectionType_WiFi)
            line.whole("wifi_bars", strength);
    }
#endif

    line.num("dbg_us", microsSince(start), 0)
        .whole("dbg_send_us", (int64_t)senderUs.load())
        .whole("dbg_queue", (int64_t)queuedBytes.load());
    return line.line();
}

void DebugMode::sampleLoop() {
#ifdef __SWITCH__
    // Below the UI (0x20), the stream threads (0x1F) and the input poll (0x1E).
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
    console.start();
#endif
    std::string path, pending;
    uint64_t seenChanges = 0;
    int64_t lastWall = unixMs();
    auto lastFlush = std::chrono::steady_clock::now();

    for (;;) {
        std::optional<std::optional<Host>> switched;
        std::vector<std::string> newEvents;
        bool stop = false;
        {
            std::lock_guard<std::mutex> guard(lock);
            newEvents.swap(events);
            stop = stopping;
            if (targetChanges != seenChanges) {
                seenChanges = targetChanges;
                switched = target;
            }
        }
        if (stop) {
            for (const auto& e : newEvents)
                pending += e;
            break;
        }

        const int64_t now = unixMs();
        if (now - lastWall > 5000)  // the thread did not run: the console slept
            pending += JsonLine(lastWall, "e").text("ev", "sleep").line() +
                       JsonLine(now, "e").text("ev", "wake").line();
        lastWall = now;
        for (const auto& e : newEvents)
            pending += e;  // a stream's end still goes to its own file

        if (switched) {
            append(path, pending);
            pending.clear();
            path = openSession(*switched);
            lastStream.reset();
            lastFlush = std::chrono::steady_clock::now();
            wake.notify_all();  // the sender starts on the new host
        }

        pending += sample(now);
        if (std::chrono::steady_clock::now() - lastFlush >= kFlush) {
            append(path, pending);
            pending.clear();
            lastFlush = std::chrono::steady_clock::now();
        }

        std::unique_lock<std::mutex> guard(lock);
        wake.wait_for(guard, std::chrono::seconds(1), [this] { return stopping; });
    }

    append(path, pending);
#ifdef __SWITCH__
    console.stop();
#endif
}

// Sends what the card has and the host does not, a few requests a round so
// the upload stays small next to the stream. Never on the sampler's thread: a
// PC that is away only slows this one down.
void DebugMode::sendLoop() {
#ifdef __SWITCH__
    // The lowest hbloader allows. 0x3C was refused, so this thread kept the
    // UI's 0x20 from its creator (start()); the upload can wait.
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
#endif
    for (;;) {
        std::vector<Outgoing> work;
        std::string writing;
        {
            std::unique_lock<std::mutex> guard(lock);
            wake.wait_for(guard, kFlush, [this] { return stopping; });
            if (stopping)
                return;
            work = outgoing;
            writing = current;
        }
        const auto start = std::chrono::steady_clock::now();
        std::vector<std::string> done;
        bool refused = false;
        for (auto& file : work) {
            const int requests = file.id == writing ? 4 : 1;
            const std::string data = readFrom(file.path, file.sent, requests * kRequestBytes);
            size_t at = 0;
            int result = GS_OK;
            for (int i = 0; i < requests && at < data.size() && !cancelSend; i++) {
                const size_t end = debugBatchEnd(data, at, kRequestBytes);
                if (data[end - 1] != '\n')
                    break;  // a line still being written
                result = gs_debug_send(file.host.address, file.host.httpsPort, file.id,
                                       data.substr(at, end - at), &cancelSend);
                if (result != GS_OK)
                    break;
                at = end;
            }
            file.sent += at;
            std::error_code sizeError;
            const uint64_t size = fs::file_size(file.path, sizeError);
            if (file.id == writing)
                queuedBytes = size > file.sent ? size - file.sent : 0;
            if (result == GS_NOT_SUPPORTED) {
                refused = true;  // Sunshine: the card keeps everything
                break;
            }
            if (result != GS_OK)
                break;  // the PC is away: try again next round
            if (file.id != writing && !sizeError && file.sent >= size) {
                std::error_code error;
                fs::remove(file.path, error);
                done.push_back(file.id);
            }
        }
        senderUs = (uint64_t)microsSince(start);

        std::lock_guard<std::mutex> guard(lock);
        if (refused) {
            outgoing.clear();
            continue;
        }
        for (auto& file : outgoing) {
            for (const auto& sent : work)
                if (sent.id == file.id && sent.host.address == file.host.address)
                    file.sent = std::max(file.sent, sent.sent);
        }
        std::erase_if(outgoing, [&](const Outgoing& file) {
            return std::find(done.begin(), done.end(), file.id) != done.end();
        });
    }
}
