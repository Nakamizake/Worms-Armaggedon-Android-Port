/*
 * WSOCK32 / WS2_32, startup only (phase 3): WA opens its sockets while the
 * frontend starts. Sockets exist but carry nothing yet; every call is logged.
 * The real implementation (host sockets, WSAAsyncSelect -> window messages)
 * comes with the network phase.
 */
#include <stdio.h>
#include <stdlib.h>

#include "user.h"

#define WSAEWOULDBLOCK 10035u
#define WSAENETDOWN    10050u

static RECOMP_TLS uint32_t t_wsa_error;
static uint32_t g_next_socket = 0x100;

static uint32_t bswap32(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24); }
static uint32_t bswap16(uint32_t v) { return ((v >> 8) & 0xFFu) | ((v & 0xFFu) << 8); }

static void stub_log(const char *fn, uint32_t s)
{
    port_log("[WSOCK] %s(socket %X): network not implemented yet\n", fn, s);
}

/* WSADATA: version, high version, description[257], status[129], max sockets, max UDP, vendor. */
W32(WSAStartup)
{
    uint32_t d = ARG(1);
    memset(G2H(d), 0, 400);
    MEM16(d) = 0x0101;
    MEM16(d + 2) = 0x0202;
    snprintf((char *)G2H(d + 4), 257, "WinSock 2.0");
    snprintf((char *)G2H(d + 261), 129, "Running");
    MEM16(d + 390) = 0x7FFF;
    MEM16(d + 392) = 65467;
    port_log("[WSOCK] WSAStartup(%04X)\n", ARG(0));
    RET(2, 0);
}
W32(WSACleanup) { RET(0, 0); }
W32(WSAGetLastError) { RET(0, t_wsa_error); }
W32(WSASetLastError) { t_wsa_error = ARG(0); RET(1, 0); }

W32(socket)
{
    uint32_t s;
    if (ARG(0) != 2) { t_wsa_error = 10047; RET(3, 0xFFFFFFFFu); }   /* WSAEAFNOSUPPORT: IPv4 only */
    s = g_next_socket++;
    port_log("[WSOCK] socket(af %u, type %u, proto %u) -> %X (inert)\n", ARG(0), ARG(1), ARG(2), s);
    RET(3, s);
}
W32(closesocket) { RET(1, 0); }
W32(bind)
{
    uint32_t sa = ARG(1);
    port_log("[WSOCK] bind(%X, port %u)\n", ARG(0), bswap16(MEM16(sa + 2)));
    RET(3, 0);
}
W32(listen) { RET(2, 0); }
W32(WSAAsyncSelect)
{
    port_log("[WSOCK] WSAAsyncSelect(%X, hwnd %08X, msg %04X, events %X)\n", ARG(0), ARG(1), ARG(2), ARG(3));
    RET(4, 0);
}
W32(setsockopt) { RET(5, 0); }
W32(ioctlsocket) { if (ARG(2)) MEM32(ARG(2)) = 0; RET(3, 0); }
W32(connect) { stub_log("connect", ARG(0)); t_wsa_error = WSAENETDOWN; RET(3, 0xFFFFFFFFu); }
W32(send) { stub_log("send", ARG(0)); RET(4, ARG(2)); }
W32(sendto) { stub_log("sendto", ARG(0)); RET(6, ARG(2)); }
W32(recv) { t_wsa_error = WSAEWOULDBLOCK; RET(4, 0xFFFFFFFFu); }
W32(recvfrom) { t_wsa_error = WSAEWOULDBLOCK; RET(6, 0xFFFFFFFFu); }
W32(WSAAccept) { t_wsa_error = WSAEWOULDBLOCK; RET(5, 0xFFFFFFFFu); }

/* sockaddr_in: family, port, 127.0.0.1. */
static void loopback_addr(uint32_t sa, uint32_t lenp)
{
    memset(G2H(sa), 0, 16);
    MEM16(sa) = 2;
    MEM32(sa + 4) = bswap32(0x7F000001u);
    if (lenp) MEM32(lenp) = 16;
}
W32(getsockname) { loopback_addr(ARG(1), ARG(2)); RET(3, 0); }
W32(getpeername) { loopback_addr(ARG(1), ARG(2)); RET(3, 0); }

W32(htonl) { RET(1, bswap32(ARG(0))); }
W32(ntohl) { RET(1, bswap32(ARG(0))); }
W32(htons) { RET(1, bswap16(ARG(0) & 0xFFFF)); }
W32(ntohs) { RET(1, bswap16(ARG(0) & 0xFFFF)); }

W32(inet_addr)
{
    unsigned a, b, c, d;
    if (sscanf(ARGS(0), "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        RET(1, 0xFFFFFFFFu);
    RET(1, a | (b << 8) | (c << 16) | (d << 24));
}

W32(inet_ntoa)
{
    static uint32_t buf;
    uint32_t v = ARG(0);
    if (!buf) buf = guest_static_alloc(16);
    snprintf((char *)G2H(buf), 16, "%u.%u.%u.%u", v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24);
    RET(1, buf);
}

W32(gethostname)
{
    snprintf((char *)G2H(ARG(0)), ARG(1), "wa-port");
    RET(2, 0);
}

/* HOSTENT {name, aliases, addrtype, length, addr_list}: the name, 127.0.0.1. */
W32(gethostbyname)
{
    static uint32_t he;
    if (!he) {
        uint32_t addr, list, aliases;
        he = guest_static_alloc(16);
        addr = guest_static_alloc(4);
        list = guest_static_alloc(8);
        aliases = guest_static_alloc(4);
        MEM32(addr) = bswap32(0x7F000001u);
        MEM32(list) = addr;
        MEM32(list + 4) = 0;
        MEM32(aliases) = 0;
        MEM32(he) = guest_strdup("wa-port");
        MEM32(he + 4) = aliases;
        MEM16(he + 8) = 2;
        MEM16(he + 10) = 4;
        MEM32(he + 12) = list;
    }
    port_log("[WSOCK] gethostbyname(%s) -> 127.0.0.1\n", ARG(0) ? ARGS(0) : "");
    RET(1, he);
}

const W32Export w32_wsock32_exports[] = {
    XO(bind, 2, 3), XO(closesocket, 3, 1), XO(connect, 4, 3), XO(getpeername, 5, 3),
    XO(getsockname, 6, 3), XO(htonl, 8, 1), XO(htons, 9, 1), XO(inet_addr, 10, 1),
    XO(inet_ntoa, 11, 1), XO(ioctlsocket, 12, 3), XO(listen, 13, 2), XO(ntohl, 14, 1),
    XO(ntohs, 15, 1), XO(recv, 16, 4), XO(recvfrom, 17, 6), XO(send, 19, 4), XO(sendto, 20, 6),
    XO(setsockopt, 21, 5), XO(socket, 23, 3), XO(gethostbyname, 52, 1), XO(gethostname, 57, 2),
    XO(WSAAsyncSelect, 101, 4), XO(WSAGetLastError, 111, 0), XO(WSASetLastError, 112, 1),
    XO(WSAStartup, 115, 2), XO(WSACleanup, 116, 0),
    XEND
};

const W32Export w32_ws2_32_exports[] = {
    X(WSAAccept, 5),
    XEND
};

/* ---- DSOUND: no sound device until the audio phase; WA then runs silent ---- */

W32(DirectSoundCreate)
{
    port_log("[DSOUND] DirectSoundCreate: no sound device yet (DSERR_NODRIVER)\n");
    if (ARG(1)) MEM32(ARG(1)) = 0;
    RET(3, 0x88780078u);
}

const W32Export w32_dsound_exports[] = {
    XO(DirectSoundCreate, 1, 3),
    XEND
};
