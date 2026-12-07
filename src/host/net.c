/*
 * Host sockets (see net.h). One code path; the differences between Winsock
 * and BSD sockets are the macros and the option/error mapping below.
 */
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t;
#define CLOSESOCK closesocket
#define LAST_ERR() WSAGetLastError()
#define SEND_FLAGS 0
#else
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>
#define CLOSESOCK close
#define LAST_ERR() errno
#define SEND_FLAGS MSG_NOSIGNAL
#endif

#include "net.h"

static _Thread_local int t_err;

#ifdef _WIN32
static int map_err(int e) { return e; }
#else
static int map_err(int e)
{
    switch (e) {
    case EINTR: return WSAEINTR;
    case EBADF: return WSAEBADF;
    case EACCES: case EPERM: return WSAEACCES;
    case EFAULT: return WSAEFAULT;
    case EINVAL: return WSAEINVAL;
    case EMFILE: case ENFILE: return WSAEMFILE;
#if EAGAIN != EWOULDBLOCK
    case EAGAIN:
#endif
    case EWOULDBLOCK: return WSAEWOULDBLOCK;
    case EINPROGRESS: return WSAEWOULDBLOCK;     /* Winsock: a non-blocking connect says WOULDBLOCK */
    case EALREADY: return WSAEALREADY;
    case ENOTSOCK: return WSAENOTSOCK;
    case EMSGSIZE: return WSAEMSGSIZE;
    case ENOPROTOOPT: return WSAENOPROTOOPT;
    case EAFNOSUPPORT: return WSAEAFNOSUPPORT;
    case EADDRINUSE: return WSAEADDRINUSE;
    case EADDRNOTAVAIL: return WSAEADDRNOTAVAIL;
    case ENETDOWN: return WSAENETDOWN;
    case ENETUNREACH: return WSAENETUNREACH;
    case ECONNABORTED: return WSAECONNABORTED;
    case ECONNRESET: case EPIPE: return WSAECONNRESET;
    case ENOBUFS: case ENOMEM: return WSAENOBUFS;
    case EISCONN: return WSAEISCONN;
    case ENOTCONN: return WSAENOTCONN;
    case ESHUTDOWN: return WSAESHUTDOWN;
    case ETIMEDOUT: return WSAETIMEDOUT;
    case ECONNREFUSED: return WSAECONNREFUSED;
    case EHOSTUNREACH: return WSAEHOSTUNREACH;
    default: return WSAENETDOWN;
    }
}
#endif

static int fail(void) { t_err = map_err(LAST_ERR()); return -1; }
int net_error(void) { return t_err; }

int net_init(void)
{
#ifdef _WIN32
    static int done;
    WSADATA d;
    if (done) return 1;
    if (WSAStartup(MAKEWORD(2, 2), &d)) return 0;
    done = 1;
#endif
    return 1;
}

static void sin_make(struct sockaddr_in *a, uint32_t ip, uint16_t port)
{
    memset(a, 0, sizeof(*a));
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = ip;
    a->sin_port = port;
}

hsock net_socket(int type, int proto)
{
    hsock s = (hsock)socket(AF_INET, type == 1 ? SOCK_STREAM : SOCK_DGRAM, proto);
#ifdef _WIN32
    if ((SOCKET)s == INVALID_SOCKET) { fail(); return HSOCK_NONE; }
#else
    if (s < 0) { fail(); return HSOCK_NONE; }
#endif
    return s;
}

int net_close(hsock s) { return CLOSESOCK(s) ? fail() : 0; }

int net_nonblock(hsock s, int on)
{
#ifdef _WIN32
    u_long v = on ? 1 : 0;
    return ioctlsocket((SOCKET)s, FIONBIO, &v) ? fail() : 0;
#else
    int f = fcntl((int)s, F_GETFL, 0);
    if (f < 0) return fail();
    return fcntl((int)s, F_SETFL, on ? (f | O_NONBLOCK) : (f & ~O_NONBLOCK)) < 0 ? fail() : 0;
#endif
}

int net_bind(hsock s, uint32_t ip, uint16_t port)
{
    struct sockaddr_in a;
    sin_make(&a, ip, port);
    return bind(s, (struct sockaddr *)&a, sizeof(a)) ? fail() : 0;
}

int net_listen(hsock s, int backlog) { return listen(s, backlog) ? fail() : 0; }

int net_connect(hsock s, uint32_t ip, uint16_t port)
{
    struct sockaddr_in a;
    sin_make(&a, ip, port);
    return connect(s, (struct sockaddr *)&a, sizeof(a)) ? fail() : 0;
}

hsock net_accept(hsock s, uint32_t *ip, uint16_t *port)
{
    struct sockaddr_in a;
    socklen_t L = sizeof(a);
    hsock c = (hsock)accept(s, (struct sockaddr *)&a, &L);
#ifdef _WIN32
    if ((SOCKET)c == INVALID_SOCKET) { fail(); return HSOCK_NONE; }
#else
    if (c < 0) { fail(); return HSOCK_NONE; }
#endif
    if (ip) *ip = a.sin_addr.s_addr;
    if (port) *port = a.sin_port;
    return c;
}

static int host_msg_flags(int f)
{
    int r = 0;
    if (f & 1) r |= MSG_OOB;
    if (f & 2) r |= MSG_PEEK;
    return r;
}

int net_send(hsock s, const void *buf, int n, int flags)
{
    int r = (int)send(s, (const char *)buf, n, host_msg_flags(flags) | SEND_FLAGS);
    return r < 0 ? fail() : r;
}

int net_sendto(hsock s, const void *buf, int n, int flags, uint32_t ip, uint16_t port)
{
    struct sockaddr_in a;
    int r;
    sin_make(&a, ip, port);
    r = (int)sendto(s, (const char *)buf, n, host_msg_flags(flags) | SEND_FLAGS, (struct sockaddr *)&a, sizeof(a));
    return r < 0 ? fail() : r;
}

int net_recv(hsock s, void *buf, int n, int flags)
{
    int r = (int)recv(s, (char *)buf, n, host_msg_flags(flags));
    return r < 0 ? fail() : r;
}

int net_recvfrom(hsock s, void *buf, int n, int flags, uint32_t *ip, uint16_t *port)
{
    struct sockaddr_in a;
    socklen_t L = sizeof(a);
    int r;
    memset(&a, 0, sizeof(a));
    r = (int)recvfrom(s, (char *)buf, n, host_msg_flags(flags), (struct sockaddr *)&a, &L);
    if (r < 0) return fail();
    if (ip) *ip = a.sin_addr.s_addr;
    if (port) *port = a.sin_port;
    return r;
}

int net_shutdown(hsock s, int how) { return shutdown(s, how) ? fail() : 0; }

/* Windows option values -> host. Returns 0 for an option we do not map. */
static int map_opt(int level, int opt, int *hl, int *ho)
{
    if (level == 0xFFFF) {                          /* SOL_SOCKET */
        *hl = SOL_SOCKET;
        switch (opt) {
        case 0x0004: *ho = SO_REUSEADDR; return 1;
        case 0x0008: *ho = SO_KEEPALIVE; return 1;
        case 0x0020: *ho = SO_BROADCAST; return 1;
        case 0x0080: *ho = SO_LINGER; return 1;
        case 0x0100: *ho = SO_OOBINLINE; return 1;
        case 0x1001: *ho = SO_SNDBUF; return 1;
        case 0x1002: *ho = SO_RCVBUF; return 1;
        case 0x1007: *ho = SO_ERROR; return 1;
        case 0x1008: *ho = SO_TYPE; return 1;
        case 0x0002: *ho = SO_ACCEPTCONN; return 1;
        default: return 0;
        }
    }
    if (level == 6 && opt == 1) { *hl = IPPROTO_TCP; *ho = TCP_NODELAY; return 1; }
    return 0;
}

int net_setopt(hsock s, int level, int opt, const void *val, int len)
{
    int hl, ho;
    if (!map_opt(level, opt, &hl, &ho)) { t_err = WSAENOPROTOOPT; return -1; }
#ifndef _WIN32
    if (ho == SO_LINGER) {                          /* Windows LINGER is two u_shorts */
        struct linger l;
        const uint16_t *w = (const uint16_t *)val;
        if (len < 4) { t_err = WSAEFAULT; return -1; }
        l.l_onoff = w[0];
        l.l_linger = w[1];
        return setsockopt((int)s, hl, ho, &l, sizeof(l)) ? fail() : 0;
    }
#endif
    return setsockopt(s, hl, ho, (const char *)val, len) ? fail() : 0;
}

int net_getopt(hsock s, int level, int opt, void *val, int *len)
{
    int hl, ho;
    socklen_t L = (socklen_t)*len;
    if (!map_opt(level, opt, &hl, &ho)) { t_err = WSAENOPROTOOPT; return -1; }
    if (getsockopt(s, hl, ho, (char *)val, &L)) return fail();
    *len = (int)L;
#ifndef _WIN32
    if (ho == SO_ERROR && *len >= 4) *(int *)val = *(int *)val ? map_err(*(int *)val) : 0;
#endif
    return 0;
}

int net_pending(hsock s)
{
#ifdef _WIN32
    u_long n = 0;
    if (ioctlsocket((SOCKET)s, FIONREAD, &n)) return fail();
    return (int)n;
#else
    int n = 0;
    if (ioctl((int)s, FIONREAD, &n)) return fail();
    return n;
#endif
}

int net_so_error(hsock s)
{
    int e = 0;
    socklen_t L = sizeof(e);
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &L)) return map_err(LAST_ERR());
    return e ? map_err(e) : 0;
}

int net_sockname(hsock s, uint32_t *ip, uint16_t *port)
{
    struct sockaddr_in a;
    socklen_t L = sizeof(a);
    if (getsockname(s, (struct sockaddr *)&a, &L)) return fail();
    *ip = a.sin_addr.s_addr;
    *port = a.sin_port;
    return 0;
}

int net_peername(hsock s, uint32_t *ip, uint16_t *port)
{
    struct sockaddr_in a;
    socklen_t L = sizeof(a);
    if (getpeername(s, (struct sockaddr *)&a, &L)) return fail();
    *ip = a.sin_addr.s_addr;
    *port = a.sin_port;
    return 0;
}

int net_poll(const hsock *s, const int *want, int *got, int n, int timeout_ms)
{
#ifdef _WIN32
    WSAPOLLFD p[256];
#else
    struct pollfd p[256];
#endif
    int i, r;
    if (n > 256) n = 256;
    for (i = 0; i < n; i++) {
        p[i].fd = s[i];
        p[i].events = (short)(((want[i] & NET_READ) ? POLLIN : 0) | ((want[i] & NET_WRITE) ? POLLOUT : 0));
        p[i].revents = 0;
    }
#ifdef _WIN32
    r = n ? WSAPoll(p, (ULONG)n, timeout_ms) : (Sleep((DWORD)timeout_ms), 0);
#else
    r = poll(p, (nfds_t)n, timeout_ms);
#endif
    if (r < 0) return fail();
    for (i = 0; i < n; i++) {
        short e = p[i].revents;
        got[i] = ((e & (POLLIN | POLLHUP)) ? NET_READ : 0) | ((e & POLLOUT) ? NET_WRITE : 0) |
                 ((e & (POLLERR | POLLHUP | POLLNVAL)) ? NET_ERR : 0);
    }
    return r;
}

int net_hostname(char *buf, int n) { return gethostname(buf, n) ? fail() : 0; }

int net_resolve(const char *name, uint32_t *ips, int max)
{
    struct addrinfo hints, *res = NULL, *a;
    int n = 0, i;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    if (getaddrinfo(name, NULL, &hints, &res) || !res) { t_err = WSAHOST_NOT_FOUND; return 0; }
    for (a = res; a && n < max; a = a->ai_next) {
        uint32_t ip = ((struct sockaddr_in *)a->ai_addr)->sin_addr.s_addr;
        for (i = 0; i < n && ips[i] != ip; i++) {}
        if (i == n) ips[n++] = ip;
    }
    freeaddrinfo(res);
    return n;
}

int net_local_ips(uint32_t *ips, int max)
{
    int n = 0;
#ifdef _WIN32
    char name[256];
    if (gethostname(name, sizeof(name)) == 0) n = net_resolve(name, ips, max);
#else
    struct ifaddrs *list = NULL, *i;
    if (getifaddrs(&list) == 0) {
        for (i = list; i && n < max; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
            if (((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) continue;
            ips[n++] = ((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr;
        }
        freeifaddrs(list);
    }
#endif
    if (n < max) {                                  /* loopback last, so there is always one */
        int k;
        uint32_t lo = htonl(INADDR_LOOPBACK);
        for (k = 0; k < n && ips[k] != lo; k++) {}
        if (k == n) ips[n++] = lo;
    }
    return n;
}
