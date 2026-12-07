/*
 * WSOCK32 / WS2_32 over host sockets (src/host/net.c). Guest SOCKETs are small
 * numbers into a table. WA never calls select: every socket event reaches it as
 * a window message from WSAAsyncSelect, so a poller thread watches the
 * async-selected sockets and posts FD_* messages with Winsock's re-enabling
 * rules: FD_READ again only after recv, FD_ACCEPT after accept, FD_WRITE once
 * on connection and then only after a send that would block, FD_CONNECT and
 * FD_CLOSE once. WA_TRACE_NET=1 logs every call.
 */
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "user.h"
#include "../host/net.h"

#define FD_READ    0x01u
#define FD_WRITE   0x02u
#define FD_OOB     0x04u
#define FD_ACCEPT  0x08u
#define FD_CONNECT 0x10u
#define FD_CLOSE   0x20u

#define SOCK_BASE  0x100u
#define SOCK_MAX   256
#define SOCKET_ERROR 0xFFFFFFFFu

typedef struct {
    int used;
    hsock h;
    int type;                       /* 1 stream, 2 datagram */
    uint32_t hwnd, msg, events;     /* WSAAsyncSelect */
    int nonblock;
    int listening, connected, connecting, close_sent;
    int read_armed, accept_armed, write_armed;
} GSock;

static GSock g_sock[SOCK_MAX];
static SDL_Mutex *g_sock_lock;
static SDL_Thread *g_poller;
static hsock g_wake = HSOCK_NONE;
static uint16_t g_wake_port;
static int g_trace_net;
static RECOMP_TLS uint32_t t_wsa_error;

#define TRACE(...) do { if (g_trace_net) port_log(__VA_ARGS__); } while (0)

static uint32_t bswap32(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24); }
static uint32_t bswap16(uint32_t v) { return ((v >> 8) & 0xFFu) | ((v & 0xFFu) << 8); }

static const char *ip_str(uint32_t ip)          /* network order -> dotted (one at a time) */
{
    static char b[4][16];
    static int k;
    k = (k + 1) & 3;
    snprintf(b[k], 16, "%u.%u.%u.%u", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24);
    return b[k];
}

static void set_err(uint32_t e) { t_wsa_error = e; set_last_error(e); }
static uint32_t fail(void) { set_err((uint32_t)net_error()); return SOCKET_ERROR; }

static void wake_poller(void)
{
    static const char b = 1;
    if (g_wake != HSOCK_NONE) net_sendto(g_wake, &b, 1, 0, bswap32(0x7F000001u), g_wake_port);
}

static GSock *sock_get(uint32_t s)
{
    uint32_t i = s - SOCK_BASE;
    return i < SOCK_MAX && g_sock[i].used ? &g_sock[i] : NULL;
}

static uint32_t sock_new(hsock h, int type)
{
    int i;
    SDL_LockMutex(g_sock_lock);
    for (i = 0; i < SOCK_MAX; i++) {
        if (!g_sock[i].used) {
            memset(&g_sock[i], 0, sizeof(g_sock[i]));
            g_sock[i].used = 1;
            g_sock[i].h = h;
            g_sock[i].type = type;
            SDL_UnlockMutex(g_sock_lock);
            return SOCK_BASE + (uint32_t)i;
        }
    }
    SDL_UnlockMutex(g_sock_lock);
    return 0;
}

#define GET_SOCK(nargs)                                                   \
    GSock *gs = sock_get(ARG(0));                                         \
    if (!gs) { set_err(WSAENOTSOCK); RET(nargs, SOCKET_ERROR); }

/* sockaddr_in in guest memory <-> (ip, port), both network order. */
static int sa_read(uint32_t sa, uint32_t len, uint32_t *ip, uint16_t *port)
{
    if (!sa || len < 8 || MEM16(sa) != 2) return 0;
    *port = MEM16(sa + 2);
    *ip = MEM32(sa + 4);
    return 1;
}

static void sa_write(uint32_t sa, uint32_t lenp, uint32_t ip, uint16_t port)
{
    if (!sa) return;
    if (lenp && MEM32(lenp) < 16) { MEM32(lenp) = 16; return; }
    memset(G2H(sa), 0, 16);
    MEM16(sa) = 2;
    MEM16(sa + 2) = port;
    MEM32(sa + 4) = ip;
    if (lenp) MEM32(lenp) = 16;
}

/* ---- the poller ---- */

static void post_event(GSock *g, uint32_t s, uint32_t ev, uint32_t err)
{
    if (!g->hwnd || !(g->events & ev)) return;
    TRACE("[WSOCK] event %02X err %u -> socket %X (hwnd %08X msg %04X)\n", ev, err, s, g->hwnd, g->msg);
    post_message(g->hwnd, g->msg, s, ev | (err << 16));
}

static int SDLCALL poller_main(void *arg)
{
    hsock hs[SOCK_MAX + 1];
    int want[SOCK_MAX + 1], got[SOCK_MAX + 1], idx[SOCK_MAX + 1];
    (void)arg;
    for (;;) {
        int n = 0, i, k;
        SDL_LockMutex(g_sock_lock);
        hs[n] = g_wake; want[n] = NET_READ; idx[n] = -1; n++;
        for (i = 0; i < SOCK_MAX; i++) {
            GSock *g = &g_sock[i];
            int w = 0;
            if (!g->used || !g->events || !g->hwnd) continue;
            if (g->listening) {
                if ((g->events & FD_ACCEPT) && g->accept_armed) w = NET_READ;
            } else if (g->connecting) {
                w = NET_WRITE;
            } else if (g->type == 2) {
                if ((g->events & FD_READ) && g->read_armed) w |= NET_READ;
                if ((g->events & FD_WRITE) && g->write_armed) w |= NET_WRITE;
            } else if (g->connected) {
                if (((g->events & FD_READ) && g->read_armed) ||
                    ((g->events & FD_CLOSE) && !g->close_sent && !(g->events & FD_READ))) w |= NET_READ;
                if ((g->events & FD_WRITE) && g->write_armed) w |= NET_WRITE;
            }
            if (!w) continue;
            hs[n] = g->h; want[n] = w; idx[n] = i; n++;
        }
        SDL_UnlockMutex(g_sock_lock);

        if (net_poll(hs, want, got, n, 100) <= 0) continue;

        if (got[0] & NET_READ) {
            char b[64];
            while (net_recv(g_wake, b, sizeof(b), 0) > 0) {}
        }
        SDL_LockMutex(g_sock_lock);
        for (k = 1; k < n; k++) {
            GSock *g = &g_sock[idx[k]];
            uint32_t s = SOCK_BASE + (uint32_t)idx[k];
            if (!got[k] || !g->used || g->h != hs[k]) continue;
            if (g->listening) {
                if (got[k] & (NET_READ | NET_ERR)) { g->accept_armed = 0; post_event(g, s, FD_ACCEPT, 0); }
            } else if (g->connecting) {
                int err = net_so_error(g->h);
                g->connecting = 0;
                g->connected = err == 0;
                post_event(g, s, FD_CONNECT, (uint32_t)err);
                if (!err && (g->events & FD_WRITE)) { g->write_armed = 0; post_event(g, s, FD_WRITE, 0); }
            } else {
                if (got[k] & (NET_READ | NET_ERR)) {
                    if (g->type == 2) {
                        if (g->read_armed) { g->read_armed = 0; post_event(g, s, FD_READ, 0); }
                    } else {
                        char c;
                        int r = net_recv(g->h, &c, 1, 2);      /* MSG_PEEK */
                        if (r > 0) {
                            if (g->read_armed) { g->read_armed = 0; post_event(g, s, FD_READ, 0); }
                        } else if (r == 0 || net_error() != WSAEWOULDBLOCK) {
                            uint32_t err = r == 0 ? 0u : (uint32_t)net_error();
                            if (!g->close_sent) { g->close_sent = 1; post_event(g, s, FD_CLOSE, err); }
                            g->read_armed = 0;
                        }
                    }
                }
                if ((got[k] & NET_WRITE) && g->write_armed) { g->write_armed = 0; post_event(g, s, FD_WRITE, 0); }
            }
        }
        SDL_UnlockMutex(g_sock_lock);
    }
    return 0;
}

static void poller_start(void)
{
    uint32_t ip;
    if (g_poller) return;
    g_wake = net_socket(2, 0);
    if (g_wake == HSOCK_NONE || net_bind(g_wake, bswap32(0x7F000001u), 0) || net_sockname(g_wake, &ip, &g_wake_port) ||
        net_nonblock(g_wake, 1))
        port_fatal("[WSOCK] cannot make the poller's wake socket (%d)\n", net_error());
    g_poller = SDL_CreateThread(poller_main, "wa_net", NULL);
    if (!g_poller) port_fatal("[WSOCK] poller thread: %s\n", SDL_GetError());
}

/* ---- WSOCK32 ---- */

/* WSADATA: version, high version, description[257], status[129], max sockets, max UDP, vendor. */
W32(WSAStartup)
{
    uint32_t d = ARG(1);
    if (!g_sock_lock) {
        g_sock_lock = SDL_CreateMutex();
        g_trace_net = getenv("WA_TRACE_NET") != NULL;
    }
    if (!net_init()) RET(2, WSAENETDOWN);
    memset(G2H(d), 0, 400);
    MEM16(d) = (uint16_t)(ARG(0) < 0x0202 ? ARG(0) : 0x0202);
    MEM16(d + 2) = 0x0202;
    snprintf((char *)G2H(d + 4), 257, "WinSock 2.0");
    snprintf((char *)G2H(d + 261), 129, "Running");
    MEM16(d + 390) = 0x7FFF;
    MEM16(d + 392) = 65467;
    TRACE("[WSOCK] WSAStartup(%04X)\n", ARG(0));
    RET(2, 0);
}
W32(WSACleanup) { RET(0, 0); }
W32(WSAGetLastError) { RET(0, t_wsa_error); }
W32(WSASetLastError) { set_err(ARG(0)); RET(1, 0); }

W32(socket)
{
    hsock h;
    uint32_t s;
    int type = (int)ARG(1);
    if (ARG(0) != 2) { set_err(WSAEAFNOSUPPORT); RET(3, SOCKET_ERROR); }   /* IPv4 only (no IPX) */
    if (type != 1 && type != 2) { set_err(10044); RET(3, SOCKET_ERROR); }  /* WSAESOCKTNOSUPPORT */
    h = net_socket(type, (int)ARG(2));
    if (h == HSOCK_NONE) RET(3, fail());
    s = sock_new(h, type);
    if (!s) { net_close(h); set_err(WSAEMFILE); RET(3, SOCKET_ERROR); }
    TRACE("[WSOCK] socket(type %u, proto %u) -> %X\n", ARG(1), ARG(2), s);
    RET(3, s);
}

W32(closesocket)
{
    hsock h;
    GET_SOCK(1)
    SDL_LockMutex(g_sock_lock);
    h = gs->h;
    gs->used = 0;
    gs->h = HSOCK_NONE;
    SDL_UnlockMutex(g_sock_lock);
    net_close(h);
    wake_poller();
    TRACE("[WSOCK] closesocket(%X)\n", ARG(0));
    RET(1, 0);
}

W32(bind)
{
    uint32_t ip;
    uint16_t port;
    GET_SOCK(3)
    if (!sa_read(ARG(1), ARG(2), &ip, &port)) { set_err(WSAEFAULT); RET(3, SOCKET_ERROR); }
    if (net_bind(gs->h, ip, port)) {
        uint32_t r = fail();
        TRACE("[WSOCK] bind(%X, %s:%u) failed %u\n", ARG(0), ip_str(ip), bswap16(port), t_wsa_error);
        RET(3, r);
    }
    TRACE("[WSOCK] bind(%X, %s:%u)\n", ARG(0), ip_str(ip), bswap16(port));
    RET(3, 0);
}

W32(listen)
{
    GET_SOCK(2)
    if (net_listen(gs->h, (int)ARG(1))) RET(2, fail());
    SDL_LockMutex(g_sock_lock);
    gs->listening = 1;
    gs->accept_armed = 1;
    SDL_UnlockMutex(g_sock_lock);
    wake_poller();
    TRACE("[WSOCK] listen(%X)\n", ARG(0));
    RET(2, 0);
}

W32(connect)
{
    uint32_t ip;
    uint16_t port;
    int r;
    GET_SOCK(3)
    if (!sa_read(ARG(1), ARG(2), &ip, &port)) { set_err(WSAEFAULT); RET(3, SOCKET_ERROR); }
    r = net_connect(gs->h, ip, port);
    TRACE("[WSOCK] connect(%X, %s:%u) -> %d (%d)\n", ARG(0), ip_str(ip), bswap16(port), r, r ? net_error() : 0);
    if (gs->type == 2) {                                    /* datagram: just sets the peer */
        if (r) RET(3, fail());
        RET(3, 0);
    }
    if (r && net_error() != WSAEWOULDBLOCK) RET(3, fail());
    SDL_LockMutex(g_sock_lock);
    if (gs->events) gs->connecting = 1;                     /* FD_CONNECT once it completes */
    else if (!r) gs->connected = 1;
    SDL_UnlockMutex(g_sock_lock);
    wake_poller();
    if (r) RET(3, fail());
    RET(3, 0);
}

/* accept proper; cond = WSAAccept's condition function, or 0. */
static uint32_t do_accept(uint32_t ls, uint32_t sa, uint32_t lenp, uint32_t cond, uint32_t cbdata)
{
    GSock *gs = sock_get(ls), *ng;
    uint32_t ip, s, lip;
    uint16_t port, lport;
    hsock h;
    if (!gs) { set_err(WSAENOTSOCK); return SOCKET_ERROR; }
    h = net_accept(gs->h, &ip, &port);
    SDL_LockMutex(g_sock_lock);
    gs->accept_armed = 1;                                   /* accept re-enables FD_ACCEPT */
    SDL_UnlockMutex(g_sock_lock);
    wake_poller();
    if (h == HSOCK_NONE) return fail();
    if (cond) {
        /* WSABUF {len, buf}: caller id = its address, callee id = ours; no data, no QoS. */
        uint32_t m = guest_malloc(64, 1), r, a[8];
        net_sockname(h, &lip, &lport);
        sa_write(m + 32, 0, ip, port);
        sa_write(m + 48, 0, lip, lport);
        MEM32(m) = 16; MEM32(m + 4) = m + 32;               /* caller id */
        MEM32(m + 8) = 16; MEM32(m + 12) = m + 48;          /* callee id */
        a[0] = m; a[1] = 0; a[2] = 0; a[3] = 0; a[4] = m + 8; a[5] = 0; a[6] = 0; a[7] = cbdata;
        r = guest_call(cond, 8, a);
        guest_free(m);
        if (r != 0) {                                       /* CF_REJECT / CF_DEFER */
            TRACE("[WSOCK] accept from %s:%u rejected by the game (%u)\n", ip_str(ip), bswap16(port), r);
            net_close(h);
            set_err(WSAECONNREFUSED);
            return SOCKET_ERROR;
        }
    }
    s = sock_new(h, 1);
    if (!s) { net_close(h); set_err(WSAEMFILE); return SOCKET_ERROR; }
    ng = sock_get(s);
    SDL_LockMutex(g_sock_lock);
    ng->connected = 1;
    /* An accepted socket has the listener's WSAAsyncSelect. */
    ng->hwnd = gs->hwnd; ng->msg = gs->msg; ng->events = gs->events;
    ng->read_armed = 1; ng->write_armed = 1;
    if (gs->nonblock || gs->events) { net_nonblock(h, 1); ng->nonblock = 1; }
    SDL_UnlockMutex(g_sock_lock);
    wake_poller();
    sa_write(sa, lenp, ip, port);
    TRACE("[WSOCK] accept(%X) -> %X from %s:%u\n", ls, s, ip_str(ip), bswap16(port));
    return s;
}

W32(accept) { RET(3, do_accept(ARG(0), ARG(1), ARG(2), 0, 0)); }
W32(WSAAccept) { RET(5, do_accept(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4))); }

static void rearm_read(GSock *g)
{
    SDL_LockMutex(g_sock_lock);
    if (!g->read_armed) { g->read_armed = 1; SDL_UnlockMutex(g_sock_lock); wake_poller(); return; }
    SDL_UnlockMutex(g_sock_lock);
}

static void arm_write_if_blocked(GSock *g)
{
    if (net_error() != WSAEWOULDBLOCK) return;
    SDL_LockMutex(g_sock_lock);
    g->write_armed = 1;
    SDL_UnlockMutex(g_sock_lock);
    wake_poller();
}

W32(send)
{
    int r;
    GET_SOCK(4)
    r = net_send(gs->h, ARGP(1), (int)ARG(2), (int)ARG(3));
    TRACE("[WSOCK] send(%X, %u) -> %d\n", ARG(0), ARG(2), r < 0 ? -net_error() : r);
    if (r < 0) { arm_write_if_blocked(gs); RET(4, fail()); }
    RET(4, (uint32_t)r);
}

W32(sendto)
{
    uint32_t ip;
    uint16_t port;
    int r;
    GET_SOCK(6)
    if (!ARG(4)) r = net_send(gs->h, ARGP(1), (int)ARG(2), (int)ARG(3));
    else if (!sa_read(ARG(4), ARG(5), &ip, &port)) { set_err(WSAEFAULT); RET(6, SOCKET_ERROR); }
    else r = net_sendto(gs->h, ARGP(1), (int)ARG(2), (int)ARG(3), ip, port);
    TRACE("[WSOCK] sendto(%X, %u, %s:%u) -> %d\n", ARG(0), ARG(2), ARG(4) ? ip_str(ip) : "-", ARG(4) ? bswap16(port) : 0,
          r < 0 ? -net_error() : r);
    if (r < 0) { arm_write_if_blocked(gs); RET(6, fail()); }
    RET(6, (uint32_t)r);
}

W32(recv)
{
    int r;
    GET_SOCK(4)
    r = net_recv(gs->h, ARGP(1), (int)ARG(2), (int)ARG(3));
    rearm_read(gs);
    if (g_trace_net && !(r < 0 && net_error() == WSAEWOULDBLOCK))
        port_log("[WSOCK] recv(%X, %u) -> %d\n", ARG(0), ARG(2), r < 0 ? -net_error() : r);
    if (r < 0) RET(4, fail());
    RET(4, (uint32_t)r);
}

W32(recvfrom)
{
    uint32_t ip = 0;
    uint16_t port = 0;
    int r;
    GET_SOCK(6)
    r = net_recvfrom(gs->h, ARGP(1), (int)ARG(2), (int)ARG(3), &ip, &port);
    rearm_read(gs);
    if (g_trace_net && !(r < 0 && net_error() == WSAEWOULDBLOCK))
        port_log("[WSOCK] recvfrom(%X, %u) -> %d from %s:%u\n", ARG(0), ARG(2), r < 0 ? -net_error() : r, ip_str(ip),
                 bswap16(port));
    if (r < 0) RET(6, fail());
    sa_write(ARG(4), ARG(5), ip, port);
    RET(6, (uint32_t)r);
}

W32(setsockopt)
{
    GET_SOCK(5)
    if (net_setopt(gs->h, (int)ARG(1), (int)ARG(2), ARGP(3), (int)ARG(4))) {
        uint32_t r = fail();
        TRACE("[WSOCK] setsockopt(%X, %X, %X) failed %u\n", ARG(0), ARG(1), ARG(2), t_wsa_error);
        RET(5, r);
    }
    TRACE("[WSOCK] setsockopt(%X, %X, %X, %u)\n", ARG(0), ARG(1), ARG(2), ARG(4) >= 4 ? MEM32(ARG(3)) : 0);
    RET(5, 0);
}

W32(getsockopt)
{
    int len;
    GET_SOCK(5)
    len = (int)MEM32(ARG(4));
    if (net_getopt(gs->h, (int)ARG(1), (int)ARG(2), ARGP(3), &len)) RET(5, fail());
    MEM32(ARG(4)) = (uint32_t)len;
    RET(5, 0);
}

W32(ioctlsocket)
{
    uint32_t cmd = ARG(1), p = ARG(2);
    GET_SOCK(3)
    if (cmd == 0x8004667Eu) {                               /* FIONBIO */
        if (gs->events && !MEM32(p)) { set_err(WSAEINVAL); RET(3, SOCKET_ERROR); }
        if (net_nonblock(gs->h, MEM32(p) != 0)) RET(3, fail());
        gs->nonblock = MEM32(p) != 0;
        RET(3, 0);
    }
    if (cmd == 0x4004667Fu) {                               /* FIONREAD */
        int n = net_pending(gs->h);
        if (n < 0) RET(3, fail());
        MEM32(p) = (uint32_t)n;
        RET(3, 0);
    }
    port_log("[WSOCK] ioctlsocket(%X, cmd %08X) not supported\n", ARG(0), cmd);
    set_err(WSAEINVAL);
    RET(3, SOCKET_ERROR);
}

W32(shutdown) { GET_SOCK(2) if (net_shutdown(gs->h, (int)ARG(1))) RET(2, fail()); RET(2, 0); }

W32(getsockname)
{
    uint32_t ip;
    uint16_t port;
    GET_SOCK(3)
    if (net_sockname(gs->h, &ip, &port)) RET(3, fail());
    sa_write(ARG(1), ARG(2), ip, port);
    RET(3, 0);
}

W32(getpeername)
{
    uint32_t ip;
    uint16_t port;
    GET_SOCK(3)
    if (net_peername(gs->h, &ip, &port)) RET(3, fail());
    sa_write(ARG(1), ARG(2), ip, port);
    RET(3, 0);
}

/* WSAAsyncSelect(s, hwnd, msg, events): non-blocking from now on; events = 0 cancels. */
W32(WSAAsyncSelect)
{
    GET_SOCK(4)
    if (net_nonblock(gs->h, 1)) RET(4, fail());
    SDL_LockMutex(g_sock_lock);
    gs->nonblock = 1;
    gs->hwnd = ARG(1);
    gs->msg = ARG(2);
    gs->events = ARG(3);
    gs->read_armed = 1;
    gs->accept_armed = 1;
    gs->write_armed = gs->type == 2 || gs->connected;
    SDL_UnlockMutex(g_sock_lock);
    if (ARG(3) && ARG(1)) poller_start();
    wake_poller();
    TRACE("[WSOCK] WSAAsyncSelect(%X, hwnd %08X, msg %04X, events %X)\n", ARG(0), ARG(1), ARG(2), ARG(3));
    RET(4, 0);
}

W32(htonl) { RET(1, bswap32(ARG(0))); }
W32(ntohl) { RET(1, bswap32(ARG(0))); }
W32(htons) { RET(1, bswap16(ARG(0) & 0xFFFF)); }
W32(ntohs) { RET(1, bswap16(ARG(0) & 0xFFFF)); }

W32(inet_addr)
{
    unsigned a, b, c, d;
    char tail;
    if (sscanf(ARGS(0), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        RET(1, 0xFFFFFFFFu);
    RET(1, a | (b << 8) | (c << 16) | (d << 24));
}

W32(inet_ntoa)
{
    static RECOMP_TLS uint32_t buf;
    uint32_t v = ARG(0);
    if (!buf) buf = guest_static_alloc(16);
    snprintf((char *)G2H(buf), 16, "%u.%u.%u.%u", v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24);
    RET(1, buf);
}

W32(gethostname)
{
    char name[256];
    if (net_hostname(name, sizeof(name))) snprintf(name, sizeof(name), "wa-port");
    if (strlen(name) + 1 > ARG(1)) { set_err(WSAEFAULT); RET(2, SOCKET_ERROR); }
    memcpy(ARGP(0), name, strlen(name) + 1);
    RET(2, 0);
}

/* HOSTENT {name, aliases, addrtype, length, addr_list}, one per thread as on Windows.
 * Our own host name gives the interface addresses (LAN first, loopback last). */
#define HE_ADDRS 16
W32(gethostbyname)
{
    static RECOMP_TLS uint32_t he;
    uint32_t ips[HE_ADDRS], list, i;
    char self[256];
    const char *name = ARG(0) ? ARGS(0) : "";
    int n;
    if (!he) he = guest_static_alloc(16 + 4 + 4 * (HE_ADDRS + 1) + 4 * HE_ADDRS + 256);
    if (!*name || (net_hostname(self, sizeof(self)) == 0 && !SDL_strcasecmp(name, self)))
        n = net_local_ips(ips, HE_ADDRS);
    else
        n = net_resolve(name, ips, HE_ADDRS);
    if (!n) {
        TRACE("[WSOCK] gethostbyname(%s): not found\n", name);
        set_err(WSAHOST_NOT_FOUND);
        RET(1, 0);
    }
    list = he + 20;
    for (i = 0; i < (uint32_t)n; i++) {
        uint32_t a = list + 4 * (HE_ADDRS + 1) + 4 * i;
        MEM32(a) = ips[i];
        MEM32(list + 4 * i) = a;
    }
    MEM32(list + 4 * (uint32_t)n) = 0;
    MEM32(he + 16) = 0;                                     /* empty alias list */
    snprintf((char *)G2H(he + 20 + 4 * (HE_ADDRS + 1) + 4 * HE_ADDRS), 256, "%s", name);
    MEM32(he) = he + 20 + 4 * (HE_ADDRS + 1) + 4 * HE_ADDRS;
    MEM32(he + 4) = he + 16;
    MEM16(he + 8) = 2;
    MEM16(he + 10) = 4;
    MEM32(he + 12) = list;
    TRACE("[WSOCK] gethostbyname(%s) -> %s (%d addresses)\n", name, ip_str(ips[0]), n);
    RET(1, he);
}

const W32Export w32_wsock32_exports[] = {
    XO(accept, 1, 3), XO(bind, 2, 3), XO(closesocket, 3, 1), XO(connect, 4, 3), XO(getpeername, 5, 3),
    XO(getsockname, 6, 3), XO(getsockopt, 7, 5), XO(htonl, 8, 1), XO(htons, 9, 1), XO(inet_addr, 10, 1),
    XO(inet_ntoa, 11, 1), XO(ioctlsocket, 12, 3), XO(listen, 13, 2), XO(ntohl, 14, 1),
    XO(ntohs, 15, 1), XO(recv, 16, 4), XO(recvfrom, 17, 6), XO(send, 19, 4), XO(sendto, 20, 6),
    XO(setsockopt, 21, 5), XO(shutdown, 22, 2), XO(socket, 23, 3), XO(gethostbyname, 52, 1),
    XO(gethostname, 57, 2), XO(WSAAsyncSelect, 101, 4), XO(WSAGetLastError, 111, 0),
    XO(WSASetLastError, 112, 1), XO(WSAStartup, 115, 2), XO(WSACleanup, 116, 0),
    XEND
};

const W32Export w32_ws2_32_exports[] = {
    X(WSAAccept, 5),
    XEND
};
