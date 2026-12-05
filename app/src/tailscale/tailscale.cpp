//
//  tailscale.cpp
//  Equinox
//
//  The node keys stay in sdmc:/equinox/tailscale/state; signing out deletes
//  it. test.log next to it gets, every 2 s while a stream runs, the engine's
//  CPU, its path to the PC and the stream's loss and round trip; never a key
//  or the login link.
//
//  For tests only, tailscale.ini there changes how it starts, one key=value
//  per line:
//    control_url=https://controlplane.tailscale.com   (or a headscale server)
//    auth_key=tskey-auth-...    optional; without it a login link is shown
//    hostname=equinox
//    ca_cert=sdmc:/equinox/tailscale/ca.der   optional, for a test server
//    core=2                     optional: keep the engine on that core
//

#include "tailscale.hpp"

#include "MoonlightSession.hpp"
#include "emu/DataRoot.hpp"

#include <borealis.hpp>
#include <switch.h>

#include <Limelight.h>
#include <arpa/inet.h>
#include <sys/stat.h>

#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "runtime.hpp"
#include "tsnx.h"
#include "tsnx_app.h"
#include "tsnx_driver.h"
#include "tsnx_ssl.h"
#include "vsock.hpp"

extern "C" void tsnx_platform_random(uint8_t* buf, size_t len) { randomGet(buf, len); }

extern "C" [[noreturn]] void tsnx_platform_panic(const uint8_t* msg, size_t len) {
    brls::Logger::error("tailscale: engine panic: {}", std::string((const char*)msg, len));
    abort();
}

std::atomic<tsnx::VSock*> tailscale::layer{nullptr};
std::atomic<int> tailscale::inFlight{0};

namespace {

const std::string kDir = std::string(emu::kDataRoot) + "/tailscale";
const std::string kStatePath = kDir + "/state";
const std::string kLogPath = kDir + "/test.log";

struct Config {
    std::string control_url = "https://controlplane.tailscale.com";
    std::string auth_key, ca_cert;
    std::string hostname = "equinox";
    int core = -1;
};

bool readConfig(Config& c) {
    std::ifstream in(kDir + "/tailscale.ini");
    if (!in)
        return false;
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && std::isspace((unsigned char)line.back()))
            line.pop_back();
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos)
            continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "control_url")
            c.control_url = value;
        else if (key == "auth_key")
            c.auth_key = value;
        else if (key == "hostname")
            c.hostname = value;
        else if (key == "ca_cert")
            c.ca_cert = value;
        else if (key == "core")
            c.core = std::atoi(value.c_str());
    }
    return true;
}

std::unique_ptr<tsnx::Runtime> g_runtime;
std::unique_ptr<tsnx::VSock> g_vsock;
TsnxEngine* g_engine = nullptr;
TsnxDriver* g_driver = nullptr;
std::thread g_thread;
// Starting and stopping run here, one at a time, off the UI thread: stopping
// waits for the engine's thread and for calls still inside the socket layer.
std::thread g_worker;
std::atomic<int> g_busy{0}; // 1 starting, 2 stopping
std::atomic<bool> g_running{false};
// False from stop on: a call blocked on a tailnet socket gives up within 1 s.
std::atomic<bool> g_alive{false};
AppletHookCookie g_hook;
bool g_hooked = false;
std::atomic<bool> g_woke{false};
std::atomic<uint32_t> g_ip{0}, g_mask{0};

// "a.b.c.d name\n" per node, from the engine (MagicDNS).
std::mutex g_hostsMutex;
std::string g_hosts;

std::mutex g_statusMutex;
tailscale::Status g_status;
std::atomic<unsigned> g_changes{0};

std::mutex g_logMutex;

void writeLog(const std::string& line) {
    char when[16] = "";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* t = std::localtime(&now))
        std::strftime(when, sizeof when, "%H:%M:%S", t);
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (FILE* f = std::fopen(kLogPath.c_str(), "a")) {
        std::fprintf(f, "%s %s\n", when, line.c_str());
        std::fclose(f);
    }
}

// From the engine thread: the SD card write happens off its lock.
void logLater(std::string line) {
    brls::async([line = std::move(line)] { writeLog(line); });
}

const char* eventName(uint32_t kind) {
    switch (kind) {
        case TSNX_EVENT_AUTHORIZED: return "authorized";
        case TSNX_EVENT_ADDRESSES: return "address";
        case TSNX_EVENT_PEERS: return "peers";
        case TSNX_EVENT_HOME_DERP: return "home relay region";
        case TSNX_EVENT_ERROR: return "error";
        case TSNX_EVENT_ENDPOINTS: return "endpoints";
        case TSNX_EVENT_PEER_PATH: return "path";
        case TSNX_EVENT_CONTROL: return "control";
        default: return nullptr;
    }
}

// On the engine thread, with the runtime's lock held.
void onEvent(void*, const TsnxEvent* ev) {
    switch (ev->kind) {
        case TSNX_EVENT_NODE_KEY: {
            uint8_t node[32];
            tsnx_engine_node_key(g_engine, node);
            if (tsnx_state_set_node(kStatePath.c_str(), node) != 0)
                logLater("could not save the new node key");
            return;
        }
        case TSNX_EVENT_LOGIN_URL: {
            logLater("login needed: the link is on screen");
            std::lock_guard<std::mutex> lock(g_statusMutex);
            g_status.loginUrl = ev->text ? ev->text : "";
            g_status.authorized = false;
            g_changes++;
            return;
        }
        case TSNX_EVENT_AUTHORIZED: {
            std::lock_guard<std::mutex> lock(g_statusMutex);
            g_status.loginUrl.clear();
            g_status.authorized = true;
            g_changes++;
            break;
        }
        case TSNX_EVENT_PEERS:
        case TSNX_EVENT_ADDRESSES: {
            std::string hosts(4096, '\0');
            hosts.resize(std::min(hosts.size() - 1, tsnx_engine_hosts(g_engine, hosts.data(), hosts.size())));
            {
                std::lock_guard<std::mutex> lock(g_hostsMutex);
                g_hosts = std::move(hosts);
            }
            if (ev->kind == TSNX_EVENT_ADDRESSES && ev->text) {
                const std::string text = ev->text;
                std::lock_guard<std::mutex> lock(g_statusMutex);
                g_status.address = text.substr(0, text.find(' '));
                g_changes++;
            }
            break;
        }
        case TSNX_EVENT_PEER_PATH: {
            const std::string text = ev->text ? ev->text : "";
            std::lock_guard<std::mutex> lock(g_statusMutex);
            g_status.peer = text.substr(0, text.find_first_of(" ."));
            g_status.path = (int)ev->value;
            g_changes++;
            break;
        }
        default: break;
    }
    // Text only from the events whose text is addresses and node names: an
    // error's is free text from the control server.
    const bool withText = ev->kind == TSNX_EVENT_ADDRESSES || ev->kind == TSNX_EVENT_ENDPOINTS ||
                          ev->kind == TSNX_EVENT_PEER_PATH;
    if (const char* name = eventName(ev->kind))
        logLater(std::string(name) + ": " + (withText && ev->text ? ev->text : "") + " (" +
                 std::to_string(ev->value) + ")");
}

void onApplet(AppletHookType hook, void*) {
    if (hook == AppletHookType_OnResume)
        g_woke = true;
}

std::string describePeers() {
    TsnxActivePeer peers[4];
    const size_t n = std::min<size_t>(tsnx_engine_active_peers(g_engine, peers, 4), 4);
    if (n == 0)
        return "no peer in use";
    std::string out;
    for (size_t i = 0; i < n; i++) {
        const TsnxActivePeer& p = peers[i];
        char line[96];
        const char* path = p.direct == 1 ? "direct" : p.direct == 2 ? "peer relay" : "relay";
        std::snprintf(line, sizeof line, "%s%s %s %ums", i ? ", " : "", p.name, path, p.latency_ms);
        out += line;
        if (p.direct == 0 && p.relay_region)
            out += " region " + std::to_string(p.relay_region);
    }
    return out;
}

// The engine thread's own CPU since the last call, in % of one core, and the
// idle share of the core it runs on (the kernel counts idle per core: the
// current one), when it stayed on that core.
struct CpuMeter {
    uint64_t lastThread = 0, lastIdle = 0, lastTick = 0;
    int lastCore = -1;

    std::string sample() {
        uint64_t thread = 0, idle = 0;
        const int core = svcGetCurrentProcessorNumber();
        svcGetInfo(&thread, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX);
        svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE, UINT64_MAX);
        const uint64_t tick = armGetSystemTick();
        std::string out;
        if (lastTick && tick > lastTick) {
            const double span = (double)(tick - lastTick);
            char text[80];
            int n = std::snprintf(text, sizeof text, "engine cpu %.1f%%", 100.0 * (thread - lastThread) / span);
            if (core == lastCore)
                std::snprintf(text + n, sizeof text - n, ", core %d idle %.0f%%", core, 100.0 * (idle - lastIdle) / span);
            out = text;
        }
        lastThread = thread;
        lastIdle = idle;
        lastTick = tick;
        lastCore = core;
        return out;
    }
};

// Each round of the engine loop, with the lock held.
void onTick(TsnxDriver* d) {
    static uint64_t lastLog = 0, lastIp = 0;
    static CpuMeter cpu;
    const uint64_t now = armTicksToNs(armGetSystemTick());
    const uint32_t ip = g_ip.load();
    if (g_woke.exchange(false) || ip != lastIp) {
        logLater(ip ? "network up" : "network down");
        tsnx::VSock::SetLocalNet(ntohl(ip), (unsigned)__builtin_popcount(g_mask.load()));
        if (ip) {
            tsnx_engine_network_up(g_engine, tsnx_driver_now_ns());
            if (tsnx_driver_reopen_udp(d) == 0)
                tsnx_driver_refresh_endpoints(d);
        }
        lastIp = ip;
    }
    const bool streaming = LiGetEstimatedRttInfo(nullptr, nullptr);
    if (now - lastLog < (streaming ? 2'000'000'000ull : 60'000'000'000ull))
        return;
    lastLog = now;
    const std::string engine = cpu.sample() + "; " + describePeers();
    if (!streaming) {
        logLater(engine);
        return;
    }
    // The session belongs to the UI thread: its numbers are read there.
    brls::sync([engine] {
        std::string line = engine;
        if (MoonlightSession* session = MoonlightSession::activeSession()) {
            const VideoDecodeStats& s = session->session_stats()->video_decode_stats;
            uint32_t rtt = 0, variance = 0;
            LiGetEstimatedRttInfo(&rtt, &variance);
            char text[120];
            std::snprintf(text, sizeof text, "; stream %.0f kbps, loss %.1f%%, rtt %u ms (+-%u)",
                          s.current_bitrate_kbps, s.current_loss_percent, rtt, variance);
            line += text;
        }
        logLater(line);
    });
}

bool sysmoduleRunning();

// Between rounds, without the lock: the network check is an IPC.
void afterTick() {
    static uint64_t lastCheck = 0;
    const uint64_t now = armTicksToNs(armGetSystemTick());
    if (now - lastCheck < 5'000'000'000ull)
        return;
    lastCheck = now;
    u32 ip = 0, mask = 0, gateway = 0, dns1 = 0, dns2 = 0;
    if (R_FAILED(nifmGetCurrentIpConfigInfo(&ip, &mask, &gateway, &dns1, &dns2)))
        ip = mask = 0;
    g_mask = mask;
    g_ip = ip;
    // The sysmodule started after us: it carries the app's sockets now.
    if (sysmoduleRunning() && !g_busy) {
        logLater("the tailscale-nx sysmodule runs: stopping ours");
        brls::sync([] { tailscale::turn(false); });
    }
}

uint64_t consoleTime() {
    uint64_t t = 0;
    if (R_SUCCEEDED(timeGetCurrentTime(TimeType_NetworkSystemClock, &t)) && t > (uint64_t)TSNX_BUILD_UNIX)
        return t;
    if (R_SUCCEEDED(timeGetCurrentTime(TimeType_UserSystemClock, &t)))
        return t;
    return (uint64_t)std::time(nullptr);
}

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Whether the tailscale-nx sysmodule's service (tsnx:ctl) is there, through
// Atmosphere's HasService (65100): sm's GetService would wait for it.
bool sysmoduleRunning() {
    const SmServiceName name = smEncodeName("tsnx:ctl");
    u8 has = 0;
    const Result rc = hosversionAtLeast(12, 0, 0) ? tipcDispatchInOut(smGetServiceSessionTipc(), 65100, name, has)
                                                  : serviceDispatchInOut(smGetServiceSession(), 65100, name, has);
    return R_SUCCEEDED(rc) && (has & 1);
}

} // namespace

bool tailscale::resolve(const char* name, uint32_t* ip) {
    std::string wanted(name);
    for (char& c : wanted)
        c = (char)std::tolower((unsigned char)c);
    if (!wanted.empty() && wanted.back() == '.')
        wanted.pop_back();
    std::lock_guard<std::mutex> lock(g_hostsMutex);
    std::istringstream lines(g_hosts);
    std::string address, host;
    while (lines >> address >> host) {
        for (char& c : host)
            c = (char)std::tolower((unsigned char)c);
        if (host != wanted && host.compare(0, wanted.size() + 1, wanted + ".") != 0)
            continue;
        in_addr parsed{};
        if (inet_pton(AF_INET, address.c_str(), &parsed) != 1)
            continue;
        *ip = ntohl(parsed.s_addr);
        return true;
    }
    return false;
}

namespace {

void startEngine() {
    Config cfg;
    if (g_runtime || sysmoduleRunning())
        return;
    readConfig(cfg);
    mkdir(kDir.c_str(), 0777);
    writeLog("starting: control " + cfg.control_url + ", hostname " + cfg.hostname);

    uint8_t seed[32];
    randomGet(seed, sizeof seed);
    tsnx_seed_rng(seed);
    uint8_t machine[32], node[32], disco[32];
    if (tsnx_state_load_or_create(kStatePath.c_str(), machine, node, disco) != 0) {
        writeLog("cannot read or write " + kStatePath);
        return;
    }
    const std::vector<uint8_t> ca = cfg.ca_cert.empty() ? std::vector<uint8_t>{} : readFile(cfg.ca_cert);
    bool corrected = false;
    const uint64_t now = consoleTime();
    uint64_t unix = tsnx_sane_unix_time(now, cfg.control_url.c_str(), &corrected);
    const bool clockRight = unix != 0 && !corrected;
    if (!unix)
        unix = now;
    if (const uint32_t rc = tsnx_ssl_init(clockRight))
        writeLog("ssl service: " + std::to_string(rc));
    if (!ca.empty())
        if (const uint32_t rc = tsnx_ssl_add_root(ca.data(), ca.size()))
            writeLog("ca_cert not accepted: " + std::to_string(rc));

    TsnxConfig ecfg = {};
    ecfg.control_url = cfg.control_url.c_str();
    ecfg.auth_key = cfg.auth_key.empty() ? nullptr : cfg.auth_key.c_str();
    ecfg.hostname = cfg.hostname.c_str();
    ecfg.machine_key = machine;
    ecfg.node_key = node;
    ecfg.disco_key = disco;
    ecfg.extra_root_der = ca.empty() ? nullptr : ca.data();
    ecfg.extra_root_len = ca.size();
    g_engine = tsnx_engine_new(&ecfg, tsnx_driver_now_ns(), unix);
    if (!g_engine) {
        writeLog("engine init failed (control_url?)");
        tsnx_ssl_exit();
        return;
    }
    g_driver = tsnx_driver_new(g_engine, onEvent, nullptr);
    if (!g_driver) {
        writeLog("driver init failed");
        tsnx_engine_free(g_engine);
        tsnx_ssl_exit();
        return;
    }
    // Tailscale's port: a fixed one keeps the router's mapping.
    if (tsnx_driver_open_udp(g_driver, 41641) != 0 && tsnx_driver_open_udp(g_driver, 0) != 0)
        writeLog("no UDP socket: relay only");
    std::string error;
    g_runtime = tsnx::Runtime::Adopt(g_engine, g_driver, &error);
    if (!g_runtime) {
        writeLog("runtime: " + error);
        tsnx_driver_free(g_driver);
        tsnx_engine_free(g_engine);
        tsnx_ssl_exit();
        return;
    }
    g_vsock = std::make_unique<tsnx::VSock>(tailscale::realSockets(), *g_runtime);
    // A wildcard UDP socket (the stream's) gets a tailnet side only once it
    // sends there: streams at home stay as they were.
    g_vsock->SetEagerDualUdp(false);
    g_alive = true;
    g_vsock->SetAliveCheck([] { return g_alive.load(); });
    const int core = cfg.core;
    g_thread = std::thread([core] {
        if (core >= 0)
            svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
        g_runtime->Run(onTick, afterTick);
    });
    tailscale::layer = g_vsock.get();
    g_running = true;
}

void stopEngine() {
    if (!g_runtime)
        return;
    g_running = false;
    tailscale::layer = nullptr;
    g_alive = false;
    g_vsock->CloseAll();
    // Closes the engine's sockets: a later start gets its UDP port back.
    g_runtime->Suspend(tsnx::Runtime::kStopping, std::chrono::seconds(2));
    g_runtime->Stop();
    if (g_thread.joinable())
        g_thread.join();
    // A wrapped call that took the layer before it went null may still be
    // inside it: freed once none is, else kept until the app exits.
    int inside = tailscale::inFlight;
    for (int i = 0; i < 300 && inside; i++) {
        g_runtime->NotifyAll();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        inside = tailscale::inFlight;
    }
    if (inside == 0) {
        g_vsock.reset();
        g_runtime.reset();
        tsnx_driver_free(g_driver);
        tsnx_engine_free(g_engine);
    } else {
        writeLog("kept the engine: " + std::to_string(inside) + " calls still inside it");
        g_vsock.release();
        g_runtime.release();
    }
    g_driver = nullptr;
    g_engine = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        g_status = {};
        g_changes++;
    }
    {
        std::lock_guard<std::mutex> lock(g_hostsMutex);
        g_hosts.clear();
    }
    writeLog("stopped");
}

// From the UI thread; false, and nothing done, while another job runs.
bool aside(int busy, std::function<void()> job) {
    if (g_busy)
        return false;
    if (g_worker.joinable())
        g_worker.join(); // the last job, already done
    if (!g_hooked) {
        appletHook(&g_hook, onApplet, nullptr);
        g_hooked = true;
    }
    g_busy = busy;
    g_changes++;
    g_worker = std::thread([job = std::move(job)] {
        job();
        g_busy = 0;
        g_changes++;
    });
    return true;
}

} // namespace

bool tailscale::turn(bool on) { return on ? aside(1, startEngine) : aside(2, stopEngine); }

bool tailscale::signOut() {
    return aside(2, [] {
        stopEngine();
        std::remove(kStatePath.c_str());
        writeLog("signed out: node keys deleted");
        g_busy = 1;
        g_changes++;
        startEngine();
    });
}

void tailscale::stop() {
    if (g_worker.joinable())
        g_worker.join();
    stopEngine();
    if (g_hooked)
        appletUnhook(&g_hook);
}

tailscale::Status tailscale::status() {
    Status s;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        s = g_status;
    }
    s.running = g_running;
    s.starting = g_busy == 1;
    s.stopping = g_busy == 2;
    // At most one ask every 5 s, as while the engine runs.
    static uint64_t asked = 0;
    static bool sysmodule = false;
    const uint64_t now = armTicksToNs(armGetSystemTick());
    if (!asked || now - asked >= 5'000'000'000ull) {
        sysmodule = sysmoduleRunning();
        asked = now;
    }
    s.sysmodule = sysmodule;
    return s;
}

unsigned tailscale::changes() { return g_changes; }
