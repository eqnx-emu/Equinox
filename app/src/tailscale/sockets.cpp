//
//  sockets.cpp
//  Equinox
//
//  The app's socket calls, bound here with -Wl,--wrap (cmake/Tailscale.cmake),
//  so curl, moonlight-common-c and enet go through the tailscale-nx socket
//  layer: a socket to a tailnet address goes over the tailnet, any other stays
//  on the console's network. The engine's own sockets, and every call while it
//  is not running, go straight to libnx (__real_*). Adapted from
//  tailscale-nx's native/interpose/interpose.cpp.
//

#include "tailscale.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <vector>

#include "runtime.hpp"
#include "vsock.hpp"

extern "C" {
int __real_socket(int, int, int);
int __real_close(int);
int __real_connect(int, const sockaddr*, socklen_t);
int __real_bind(int, const sockaddr*, socklen_t);
int __real_listen(int, int);
int __real_accept(int, sockaddr*, socklen_t*);
ssize_t __real_send(int, const void*, size_t, int);
ssize_t __real_sendto(int, const void*, size_t, int, const sockaddr*, socklen_t);
ssize_t __real_sendmsg(int, const msghdr*, int);
ssize_t __real_recv(int, void*, size_t, int);
ssize_t __real_recvfrom(int, void*, size_t, int, sockaddr*, socklen_t*);
ssize_t __real_recvmsg(int, msghdr*, int);
int __real_poll(pollfd*, nfds_t, int);
int __real_select(int, fd_set*, fd_set*, fd_set*, timeval*);
int __real_shutdown(int, int);
int __real_getsockname(int, sockaddr*, socklen_t*);
int __real_getpeername(int, sockaddr*, socklen_t*);
int __real_getsockopt(int, int, int, void*, socklen_t*);
int __real_setsockopt(int, int, int, const void*, socklen_t);
ssize_t __real_read(int, void*, size_t);
ssize_t __real_write(int, const void*, size_t);
int __real_fcntl(int, int, ...);
int __real_ioctl(int, int, ...);
int __real_getaddrinfo(const char*, const char*, const addrinfo*, addrinfo**);
void __real_freeaddrinfo(addrinfo*);
}

namespace {

class RealSockets final : public tsnx::Backend {
  public:
    tsnx::Result Socket(int d, int t, int p) override { return R(__real_socket(d, t, p)); }
    tsnx::Result Close(int fd) override { return R(__real_close(fd)); }
    tsnx::Result Connect(int fd, const sockaddr* a, socklen_t l) override { return R(__real_connect(fd, a, l)); }
    tsnx::Result Bind(int fd, const sockaddr* a, socklen_t l) override { return R(__real_bind(fd, a, l)); }
    tsnx::Result Listen(int fd, int b) override { return R(__real_listen(fd, b)); }
    tsnx::Result Accept(int fd, sockaddr* a, socklen_t* l) override { return R(__real_accept(fd, a, l)); }
    tsnx::Result Send(int fd, const void* b, size_t n, int f) override { return R(__real_send(fd, b, n, f)); }
    tsnx::Result SendTo(int fd, const void* b, size_t n, int f, const sockaddr* a, socklen_t l) override {
        return R(__real_sendto(fd, b, n, f, a, l));
    }
    tsnx::Result Recv(int fd, void* b, size_t n, int f) override { return R(__real_recv(fd, b, n, f)); }
    tsnx::Result RecvFrom(int fd, void* b, size_t n, int f, sockaddr* a, socklen_t* l) override {
        return R(__real_recvfrom(fd, b, n, f, a, l));
    }
    tsnx::Result Poll(pollfd* fds, nfds_t n, int t) override { return R(__real_poll(fds, n, t)); }
    tsnx::Result Shutdown(int fd, int h) override { return R(__real_shutdown(fd, h)); }
    tsnx::Result GetSockName(int fd, sockaddr* a, socklen_t* l) override { return R(__real_getsockname(fd, a, l)); }
    tsnx::Result GetPeerName(int fd, sockaddr* a, socklen_t* l) override { return R(__real_getpeername(fd, a, l)); }
    tsnx::Result GetSockOpt(int fd, int lv, int n, void* v, socklen_t* l) override {
        return R(__real_getsockopt(fd, lv, n, v, l));
    }
    tsnx::Result SetSockOpt(int fd, int lv, int n, const void* v, socklen_t l) override {
        return R(__real_setsockopt(fd, lv, n, v, l));
    }
    tsnx::Result Fcntl(int fd, int cmd, int arg) override { return R(__real_fcntl(fd, cmd, arg)); }
    int Errno(tsnx::Err e) override {
        switch (e) {
            case tsnx::Err::Again: return EAGAIN;
            case tsnx::Err::InProgress: return EINPROGRESS;
            case tsnx::Err::ConnRefused: return ECONNREFUSED;
            case tsnx::Err::ConnReset: return ECONNRESET;
            case tsnx::Err::NotConn: return ENOTCONN;
            case tsnx::Err::BadF: return EBADF;
            case tsnx::Err::Inval: return EINVAL;
            case tsnx::Err::AddrInUse: return EADDRINUSE;
            case tsnx::Err::IsConn: return EISCONN;
            case tsnx::Err::TimedOut: return ETIMEDOUT;
            case tsnx::Err::Pipe: return EPIPE;
            case tsnx::Err::AfNoSupport: return EAFNOSUPPORT;
            case tsnx::Err::NoBufs: return ENOBUFS;
        }
        return EINVAL;
    }
    int DontWaitFlag() override { return MSG_DONTWAIT; }
    int NonBlockFlag() override { return O_NONBLOCK; }

  private:
    static tsnx::Result R(int64_t r) { return {r, r < 0 ? errno : 0}; }
};

// The layer for one wrapped call, counted in tailscale::inFlight while held
// so stop frees it only once no call is inside. Null: straight to libnx (not
// running, or the engine's own call), uncounted. A call on a socket with no
// tailnet side leaves it before the real call, which can block for long.
struct Layer {
    tsnx::VSock* v;
    Layer() {
        tailscale::inFlight++;
        v = tailscale::layer.load();
        if (!v || tsnx::Runtime::InInternal()) {
            v = nullptr;
            tailscale::inFlight--;
        }
    }
    ~Layer() { leave(); }
    void leave() {
        if (v)
            tailscale::inFlight--;
        v = nullptr;
    }
    // Leaves unless fd has a tailnet side.
    tsnx::VSock* forFd(int fd) {
        if (v && !v->IsVirtual(fd))
            leave();
        return v;
    }
    Layer(const Layer&) = delete;
    Layer& operator=(const Layer&) = delete;
};

template <class T> T ret(const tsnx::Result& r) {
    if (r.ret < 0)
        errno = r.err;
    return static_cast<T>(r.ret);
}

bool toTailnet(const sockaddr* to) { return to && tsnx::VSock::IsTailnet(to); }

// Names answered from the tailnet's own list: freed here, not by libnx.
std::mutex g_ownMutex;
std::set<addrinfo*> g_own;
struct OwnAnswer {
    addrinfo info;
    sockaddr_in addr;
};

} // namespace

tsnx::Backend& tailscale::realSockets() {
    static RealSockets real;
    return real;
}

#define WRAP(type, name, params, args, call)    \
    extern "C" type __wrap_##name params {      \
        const Layer use;                        \
        tsnx::VSock* v = use.v;                 \
        if (!v)                                 \
            return __real_##name args;          \
        return ret<type>(call);                 \
    }

// Calls on one socket that the layer only passes to libnx when it has no
// tailnet side.
#define WRAP_FD(type, name, params, args, call) \
    extern "C" type __wrap_##name params {      \
        Layer use;                              \
        tsnx::VSock* v = use.forFd(fd);         \
        if (!v)                                 \
            return __real_##name args;          \
        return ret<type>(call);                 \
    }

WRAP(int, socket, (int d, int t, int p), (d, t, p), v->Socket(d, t, p))
WRAP(int, close, (int fd), (fd), v->Close(fd))
WRAP(int, connect, (int fd, const sockaddr* a, socklen_t l), (fd, a, l), v->Connect(fd, a, l))
WRAP(int, bind, (int fd, const sockaddr* a, socklen_t l), (fd, a, l), v->Bind(fd, a, l))
WRAP(int, listen, (int fd, int b), (fd, b), v->Listen(fd, b))
WRAP_FD(int, accept, (int fd, sockaddr* a, socklen_t* l), (fd, a, l), v->Accept(fd, a, l))
WRAP_FD(ssize_t, send, (int fd, const void* b, size_t n, int f), (fd, b, n, f), v->Send(fd, b, n, f))
WRAP(ssize_t, sendto, (int fd, const void* b, size_t n, int f, const sockaddr* a, socklen_t l), (fd, b, n, f, a, l),
     v->SendTo(fd, b, n, f, a, l))
WRAP_FD(ssize_t, recv, (int fd, void* b, size_t n, int f), (fd, b, n, f), v->Recv(fd, b, n, f))
WRAP_FD(ssize_t, recvfrom, (int fd, void* b, size_t n, int f, sockaddr* a, socklen_t* l), (fd, b, n, f, a, l),
        v->RecvFrom(fd, b, n, f, a, l))
WRAP_FD(int, shutdown, (int fd, int h), (fd, h), v->Shutdown(fd, h))
WRAP_FD(int, getsockname, (int fd, sockaddr* a, socklen_t* l), (fd, a, l), v->GetSockName(fd, a, l))
WRAP_FD(int, getpeername, (int fd, sockaddr* a, socklen_t* l), (fd, a, l), v->GetPeerName(fd, a, l))
WRAP_FD(int, getsockopt, (int fd, int lv, int n, void* val, socklen_t* l), (fd, lv, n, val, l),
        v->GetSockOpt(fd, lv, n, val, l))

// A set with a tailnet socket waits in the layer (on both sides, in slices);
// one without goes to libnx uncounted.
extern "C" int __wrap_poll(pollfd* fds, nfds_t n, int t) {
    Layer use;
    bool any = false;
    for (nfds_t i = 0; use.v && i < n && !any; i++)
        any = use.v->IsVirtual(fds[i].fd);
    if (!any) {
        use.leave();
        return __real_poll(fds, n, t);
    }
    return ret<int>(use.v->Poll(fds, n, t));
}
WRAP(int, setsockopt, (int fd, int lv, int n, const void* val, socklen_t l), (fd, lv, n, val, l),
     v->SetSockOpt(fd, lv, n, val, l))

// enet sends and receives with sendmsg/recvmsg: over the tailnet, as one
// buffer through sendto/recvfrom (no control data there).
extern "C" ssize_t __wrap_sendmsg(int fd, const msghdr* m, int flags) {
    Layer use;
    tsnx::VSock* v = use.v;
    const auto* to = static_cast<const sockaddr*>(m->msg_name);
    if (!v || !(toTailnet(to) || (!to && v->IsVirtual(fd)))) {
        use.leave();
        return __real_sendmsg(fd, m, flags);
    }
    std::vector<char> buf;
    for (size_t i = 0; i < (size_t)m->msg_iovlen; i++) {
        const auto* base = static_cast<const char*>(m->msg_iov[i].iov_base);
        buf.insert(buf.end(), base, base + m->msg_iov[i].iov_len);
    }
    return ret<ssize_t>(v->SendTo(fd, buf.data(), buf.size(), flags, to, m->msg_namelen));
}

extern "C" ssize_t __wrap_recvmsg(int fd, msghdr* m, int flags) {
    Layer use;
    tsnx::VSock* v = use.forFd(fd);
    if (!v)
        return __real_recvmsg(fd, m, flags);
    size_t total = 0;
    for (size_t i = 0; i < (size_t)m->msg_iovlen; i++)
        total += m->msg_iov[i].iov_len;
    std::vector<char> buf(total);
    socklen_t namelen = m->msg_namelen;
    const tsnx::Result r = v->RecvFrom(fd, buf.data(), total, flags, static_cast<sockaddr*>(m->msg_name),
                                       m->msg_name ? &namelen : nullptr);
    if (r.ret >= 0) {
        m->msg_namelen = namelen;
        m->msg_controllen = 0;
        m->msg_flags = 0;
        for (size_t i = 0, off = 0; off < (size_t)r.ret; i++) {
            const size_t n = std::min(m->msg_iov[i].iov_len, (size_t)r.ret - off);
            memcpy(m->msg_iov[i].iov_base, buf.data() + off, n);
            off += n;
        }
    }
    return ret<ssize_t>(r);
}

extern "C" ssize_t __wrap_read(int fd, void* b, size_t n) {
    Layer use;
    tsnx::VSock* v = use.forFd(fd);
    if (!v)
        return __real_read(fd, b, n);
    return ret<ssize_t>(v->Recv(fd, b, n, 0));
}

extern "C" ssize_t __wrap_write(int fd, const void* b, size_t n) {
    Layer use;
    tsnx::VSock* v = use.forFd(fd);
    if (!v)
        return __real_write(fd, b, n);
    return ret<ssize_t>(v->Send(fd, b, n, 0));
}

extern "C" int __wrap_fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    const int arg = va_arg(ap, int); // every command used on sockets takes an int
    va_end(ap);
    const Layer use;
    tsnx::VSock* v = use.v;
    if (!v)
        return __real_fcntl(fd, cmd, arg);
    return ret<int>(v->Fcntl(fd, cmd, arg));
}

extern "C" int __wrap_ioctl(int fd, int req, ...) {
    va_list ap;
    va_start(ap, req);
    void* arg = va_arg(ap, void*);
    va_end(ap);
    const Layer use;
    tsnx::VSock* v = use.v;
    if (v && req == (int)FIONBIO && arg)
        v->NoteNonBlocking(fd, *static_cast<int*>(arg) != 0);
    return __real_ioctl(fd, req, arg);
}

extern "C" int __wrap_select(int nfds, fd_set* r, fd_set* w, fd_set* e, timeval* tv) {
    Layer use;
    tsnx::VSock* v = use.v;
    bool any = false;
    for (int fd = 0; v && fd < nfds && !any; fd++)
        any = ((r && FD_ISSET(fd, r)) || (w && FD_ISSET(fd, w))) && v->IsVirtual(fd);
    if (!any) {
        use.leave();
        return __real_select(nfds, r, w, e, tv);
    }
    std::vector<pollfd> p;
    for (int fd = 0; fd < nfds; fd++) {
        short ev = 0;
        if (r && FD_ISSET(fd, r))
            ev |= POLLIN;
        if (w && FD_ISSET(fd, w))
            ev |= POLLOUT;
        if (ev)
            p.push_back({fd, ev, 0});
    }
    const int timeout = tv ? (int)(tv->tv_sec * 1000 + tv->tv_usec / 1000) : -1;
    const tsnx::Result res = v->Poll(p.data(), p.size(), timeout);
    if (res.ret < 0)
        return ret<int>(res);
    if (r)
        FD_ZERO(r);
    if (w)
        FD_ZERO(w);
    if (e)
        FD_ZERO(e);
    int count = 0;
    for (const pollfd& x : p) {
        if (r && (x.revents & (POLLIN | POLLHUP | POLLERR))) {
            FD_SET(x.fd, r);
            count++;
        }
        if (w && (x.revents & (POLLOUT | POLLERR))) {
            FD_SET(x.fd, w);
            count++;
        }
    }
    return count;
}

// A tailnet name (MagicDNS, such as "gaming-pc") is answered from the
// engine's list of peers; anything else goes to the console's DNS.
extern "C" int __wrap_getaddrinfo(const char* node, const char* service, const addrinfo* hints, addrinfo** res) {
    uint32_t ip = 0;
    const bool v4 = !hints || hints->ai_family == AF_UNSPEC || hints->ai_family == AF_INET;
    if (!node || !v4 || !Layer().v || !tailscale::resolve(node, &ip))
        return __real_getaddrinfo(node, service, hints, res);
    auto* answer = static_cast<OwnAnswer*>(calloc(1, sizeof(OwnAnswer)));
    if (!answer)
        return EAI_MEMORY;
    answer->addr.sin_family = AF_INET;
    answer->addr.sin_port = htons(service ? (uint16_t)atoi(service) : 0);
    answer->addr.sin_addr.s_addr = htonl(ip);
    answer->info.ai_family = AF_INET;
    answer->info.ai_socktype = hints ? hints->ai_socktype : 0;
    answer->info.ai_protocol = hints ? hints->ai_protocol : 0;
    answer->info.ai_addrlen = sizeof(sockaddr_in);
    answer->info.ai_addr = reinterpret_cast<sockaddr*>(&answer->addr);
    {
        std::lock_guard<std::mutex> lock(g_ownMutex);
        g_own.insert(&answer->info);
    }
    *res = &answer->info;
    return 0;
}

extern "C" void __wrap_freeaddrinfo(addrinfo* ai) {
    {
        std::lock_guard<std::mutex> lock(g_ownMutex);
        if (g_own.erase(ai)) {
            free(ai); // the OwnAnswer it starts
            return;
        }
    }
    __real_freeaddrinfo(ai);
}
