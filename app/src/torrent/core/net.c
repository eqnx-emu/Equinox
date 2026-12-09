/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). See net.h for what Equinox changed.
 */
#include "net.h"
#include "util.h"
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
static int last_error(void) { return WSAGetLastError(); }
#  define NET_EINTR       WSAEINTR
#  define NET_EWOULDBLOCK WSAEWOULDBLOCK
#  define NET_EINPROGRESS WSAEWOULDBLOCK
#  define NET_ENOBUFS     WSAENOBUFS
#  define close_socket    closesocket
#else
#  include <netinet/tcp.h>
static int last_error(void) { return errno; }
#  define NET_EINTR       EINTR
#  define NET_EWOULDBLOCK EWOULDBLOCK
#  define NET_EINPROGRESS EINPROGRESS
#  define NET_ENOBUFS     ENOBUFS
#  define close_socket    close
#endif

void net_init(void) {
#ifdef _WIN32
    static int started;
    if (!started) {
        WSADATA data;
        started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
#endif
}

int net_would_block(void) {
    int error = last_error();
#ifdef _WIN32
    return error == WSAEWOULDBLOCK;
#else
    return error == EAGAIN || error == EWOULDBLOCK;
#endif
}

int net_socket_error(socket_t fd) {
    int err = 0;
    socklen_t len = sizeof(err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (void*)&err, &len) < 0)
        return last_error();
    return err;
}

int net_last_error(void) { return last_error(); }

int net_refused(int err) {
#ifdef _WIN32
    return err == WSAECONNREFUSED;
#else
    return err == ECONNREFUSED;
#endif
}

int net_socket_broken(int err) {
#ifdef _WIN32
    return err == WSAENOTSOCK || err == WSAENETDOWN || err == WSAENETRESET ||
           err == WSAESHUTDOWN || err == WSAEBADF;
#else
    return err == EPIPE || err == EBADF || err == ENOTSOCK ||
           err == ENETDOWN || err == ENETRESET;
#endif
}

int net_no_buffers(int err) { return err == NET_ENOBUFS; }

int net_resolve(const char *host, uint16_t port, struct sockaddr_in *out) {
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
    int r = getaddrinfo(host, port_str, &hints, &res);
    if (r != 0 || !res) {
        log_msg("[net] resolve '%s' failed (%d)\n", host, r);
        return 0;
    }
    *out = *(struct sockaddr_in*)res->ai_addr;
    freeaddrinfo(res);
    return 1;
}

int net_set_nonblock(socket_t fd) {
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(fd, FIONBIO, &on) == 0;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return 0;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
#endif
}

static int set_int_option(socket_t fd, int level, int name, int value) {
    return setsockopt(fd, level, name, (const void*)&value, sizeof(value));
}

int net_set_tcp_receive_buffer(socket_t fd) {
    if (set_int_option(fd, SOL_SOCKET, SO_RCVBUF,
                       NET_TCP_RECEIVE_BUFFER_SIZE) == 0)
        return 1;
    int primary_error = last_error();
    if (primary_error == NET_ENOBUFS &&
        set_int_option(fd, SOL_SOCKET, SO_RCVBUF,
                       NET_TCP_RECEIVE_BUFFER_FALLBACK_SIZE) == 0) {
        log_msg("[net] TCP receive buffer: using the %d-byte fallback\n",
                NET_TCP_RECEIVE_BUFFER_FALLBACK_SIZE);
        return 1;
    }
    log_msg("[net] set TCP receive buffer failed (%d)\n", primary_error);
    return 0;
}

socket_t net_tcp_connect(const struct sockaddr_in *addr) {
    socket_t fd = (socket_t)socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return INVALID_SOCK;
    net_set_nonblock(fd);
    net_set_tcp_receive_buffer(fd);
    int r = connect(fd, (struct sockaddr*)addr, sizeof(*addr));
    if (r < 0 && last_error() != NET_EINPROGRESS) {
        close_socket(fd);
        return INVALID_SOCK;
    }
    return fd;
}

socket_t net_udp_socket(uint16_t local_port) {
    socket_t fd = (socket_t)socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return INVALID_SOCK;
    net_set_nonblock(fd);
    set_int_option(fd, SOL_SOCKET, SO_REUSEADDR, 1);
    if (local_port > 0) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family      = AF_INET;
        addr.sin_port        = htons(local_port);
        addr.sin_addr.s_addr = INADDR_ANY;
        if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
            log_msg("[net] bind UDP port %u failed (%d)\n", local_port,
                    last_error());
            close_socket(fd);
            return INVALID_SOCK;
        }
    }
    return fd;
}

socket_t net_tcp_listen(uint16_t port, int backlog) {
    socket_t fd = (socket_t)socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return INVALID_SOCK;
    net_set_nonblock(fd);
    set_int_option(fd, SOL_SOCKET, SO_REUSEADDR, 1);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        log_msg("[net] bind TCP port %u failed (%d)\n", port, last_error());
        close_socket(fd);
        return INVALID_SOCK;
    }
    if (listen(fd, backlog) < 0) {
        log_msg("[net] listen port %u failed (%d)\n", port, last_error());
        close_socket(fd);
        return INVALID_SOCK;
    }
    return fd;
}

socket_t net_accept(socket_t listener, struct sockaddr_in *peer) {
    struct sockaddr_in tmp;
    socklen_t len = sizeof(tmp);
    socket_t fd;
    do {
        fd = (socket_t)accept(listener, (struct sockaddr*)&tmp, &len);
    } while (fd < 0 && last_error() == NET_EINTR);
    if (fd < 0) return INVALID_SOCK;
    net_set_nonblock(fd);
    net_set_tcp_receive_buffer(fd);
    if (peer) *peer = tmp;
    return fd;
}

uint16_t net_local_port(socket_t fd) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    if (getsockname(fd, (struct sockaddr*)&addr, &len) < 0) return 0;
    return ntohs(addr.sin_port);
}

void net_close(socket_t fd) {
    if (fd >= 0) close_socket(fd);
}

ssize_t net_send(socket_t fd, const uint8_t *buf, size_t len) {
    /* Cap each send() call: libnx marshals the whole buffer through the bsd
       service transfer memory. */
    const size_t max_chunk = 32 * 1024;
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent;
        if (chunk > max_chunk)
            chunk = max_chunk;
        ssize_t n = send(fd, (const void*)(buf + sent), chunk,
#ifdef MSG_NOSIGNAL
                         MSG_NOSIGNAL
#else
                         0
#endif
                         );
        if (n < 0) {
            int error = last_error();
            if (error == NET_EINTR) continue;
            if (net_would_block() || error == NET_ENOBUFS)
                break;
            return -1;
        }
        if (n == 0) break;
        sent += (size_t)n;
    }
    return (ssize_t)sent;
}

int net_recv(socket_t fd, uint8_t *buf, size_t len) {
    ssize_t n;
    do {
        n = recv(fd, (void*)buf, len, 0);
    } while (n < 0 && last_error() == NET_EINTR);
    if (n < 0 && last_error() == NET_ENOBUFS) {
        /* The Switch bsd service buffers come from a shared pool; heavy
           peer churn plus per-peer SO_RCVBUF reservations exhaust it and
           recv() fails with ENOBUFS while the connection itself is fine.
           Surface it as "would block" so peer_recv parks the peer instead
           of tearing it down. */
#ifdef _WIN32
        WSASetLastError(WSAEWOULDBLOCK);
#else
        errno = EAGAIN;
#endif
    }
    return (int)n;
}
