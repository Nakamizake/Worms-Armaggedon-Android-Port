/*
 * Host sockets for the WSOCK32 / WinInet layers: Winsock on Windows, BSD
 * sockets elsewhere. IPv4 only. Addresses and ports are in network byte order,
 * as the guest keeps them. Errors come back as -1 with net_error() holding the
 * Winsock code (WSAE...), mapped from errno on other hosts.
 */
#ifndef WA_NET_H
#define WA_NET_H

#include <stdint.h>

typedef intptr_t hsock;
#define HSOCK_NONE ((hsock)-1)

/* Winsock codes the guest sees (winerror.h has the same ones on Windows). */
#ifndef WSAEWOULDBLOCK
#define WSAEINTR        10004
#define WSAEBADF        10009
#define WSAEACCES       10013
#define WSAEFAULT       10014
#define WSAEINVAL       10022
#define WSAEMFILE       10024
#define WSAEWOULDBLOCK  10035
#define WSAEINPROGRESS  10036
#define WSAEALREADY     10037
#define WSAENOTSOCK     10038
#define WSAEMSGSIZE     10040
#define WSAENOPROTOOPT  10042
#define WSAEAFNOSUPPORT 10047
#define WSAEADDRINUSE   10048
#define WSAEADDRNOTAVAIL 10049
#define WSAENETDOWN     10050
#define WSAENETUNREACH  10051
#define WSAECONNABORTED 10053
#define WSAECONNRESET   10054
#define WSAENOBUFS      10055
#define WSAEISCONN      10056
#define WSAENOTCONN     10057
#define WSAESHUTDOWN    10058
#define WSAETIMEDOUT    10060
#define WSAECONNREFUSED 10061
#define WSAEHOSTUNREACH 10065
#define WSAHOST_NOT_FOUND 11001
#endif

int net_init(void);
int net_error(void);

/* type: 1 stream, 2 datagram. */
hsock net_socket(int type, int proto);
int net_close(hsock s);
int net_nonblock(hsock s, int on);
int net_bind(hsock s, uint32_t ip, uint16_t port);
int net_listen(hsock s, int backlog);
int net_connect(hsock s, uint32_t ip, uint16_t port);
hsock net_accept(hsock s, uint32_t *ip, uint16_t *port);
/* flags: Windows MSG_ values (1 OOB, 2 PEEK). */
int net_send(hsock s, const void *buf, int n, int flags);
int net_sendto(hsock s, const void *buf, int n, int flags, uint32_t ip, uint16_t port);
int net_recv(hsock s, void *buf, int n, int flags);
int net_recvfrom(hsock s, void *buf, int n, int flags, uint32_t *ip, uint16_t *port);
int net_shutdown(hsock s, int how);
/* level/option: Windows values; mapped for the host. */
int net_setopt(hsock s, int level, int opt, const void *val, int len);
int net_getopt(hsock s, int level, int opt, void *val, int *len);
int net_pending(hsock s);                       /* bytes readable (FIONREAD) */
int net_so_error(hsock s);                      /* pending error as a WSAE code, 0 if none */
int net_sockname(hsock s, uint32_t *ip, uint16_t *port);
int net_peername(hsock s, uint32_t *ip, uint16_t *port);

/* Readiness. want/got bits: 1 readable, 2 writable; got also 4 error/hangup. */
#define NET_READ  1
#define NET_WRITE 2
#define NET_ERR   4
int net_poll(const hsock *s, const int *want, int *got, int n, int timeout_ms);

int net_hostname(char *buf, int n);
/* IPv4 addresses of a host name (or dotted quad): count found, 0 if none. */
int net_resolve(const char *name, uint32_t *ips, int max);
/* This machine's IPv4 addresses on its interfaces, loopback last. */
int net_local_ips(uint32_t *ips, int max);

#endif
