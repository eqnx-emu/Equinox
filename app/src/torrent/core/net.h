/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). Equinox adds the Winsock branch for the desktop test build and
 * the net_would_block/net_in_progress helpers that hide errno from callers.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  define poll WSAPoll
#else
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <poll.h>
#  include <fcntl.h>
#  include <errno.h>
#  include <unistd.h>
#endif

typedef int socket_t;
#define INVALID_SOCK (-1)
/* Kernel receive buffer asked for once a peer handshake succeeds. PiPEnx asks
   for 256 KiB; the Switch socket pool is shared with the stream, so Equinox
   stays small. */
#define NET_TCP_RECEIVE_BUFFER_SIZE (64 * 1024)
#define NET_TCP_RECEIVE_BUFFER_FALLBACK_SIZE (32 * 1024)

/* Once per process before the first socket (Winsock start-up; no-op elsewhere). */
void net_init(void);

/* Resolve hostname to IPv4 address; returns 1 on success */
int net_resolve(const char *host, uint16_t port, struct sockaddr_in *out);

/* Create nonblocking TCP socket and start connecting */
socket_t net_tcp_connect(const struct sockaddr_in *addr);

/* Request the TCP receive buffer on a new peer socket, before it connects,
   so a dial does not hold the larger system default. If the full request exhausts the socket-buffer pool, retry once with the
   fallback size. Best-effort: failure leaves the socket usable as-is. */
int net_set_tcp_receive_buffer(socket_t fd);

/* Create nonblocking UDP socket bound to local_port (0 = any) */
socket_t net_udp_socket(uint16_t local_port);

/* Create nonblocking listening TCP socket bound to port (0 = ephemeral).
   Returns INVALID_SOCK on failure. */
socket_t net_tcp_listen(uint16_t port, int backlog);

/* Accept one pending connection from a nonblocking listener.
   Returns a nonblocking socket, or INVALID_SOCK when none pending
   (EAGAIN) or on error. peer may be NULL. */
socket_t net_accept(socket_t listener, struct sockaddr_in *peer);

/* Local port a socket is bound to, 0 on error (for port-0 listeners). */
uint16_t net_local_port(socket_t fd);

/* Set socket nonblocking */
int net_set_nonblock(socket_t fd);

/* Close a socket */
void net_close(socket_t fd);

/* The last socket call on this thread failed only because it would block. */
int net_would_block(void);

/* Pending error of a socket (SO_ERROR), 0 when there is none. */
int net_socket_error(socket_t fd);

/* The error of the last socket call on this thread (errno or WSA). */
int net_last_error(void);

/* The error is a refused connection (an RST to the SYN). */
int net_refused(int err);

/* Equinox: the socket is gone for good (EPIPE on every send after the
   console slept, the network went down): only a new socket helps. A refused
   or reset datagram is not this. */
int net_socket_broken(int err);

/* Equinox: the socket buffer pool ran out (ENOBUFS): no new socket until
   others close. On the Switch the pool is shared by every socket. */
int net_no_buffers(int err);

/* Portable send/recv wrappers (handle EINTR).
   net_send writes as much as the socket accepts without blocking:
   returns bytes sent (possibly 0 if the socket buffer is full),
   or -1 on a hard error.  The caller must queue the unsent tail.
   net_recv returns -1 with net_would_block() set when nothing is pending. */
ssize_t net_send(socket_t fd, const uint8_t *buf, size_t len);
int net_recv(socket_t fd, uint8_t *buf, size_t len);
