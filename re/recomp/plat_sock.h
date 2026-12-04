/* plat_sock.h: the BSD-socket differences between Winsock and POSIX (header-only). Include it instead of
 * <winsock2.h>/<ws2tcpip.h> (on Windows before <windows.h>, as those had to be). The socket calls themselves
 * (socket, bind, connect, sendto, recvfrom, select, setsockopt, getaddrinfo, inet_pton ...) are the same on both. */
#ifndef PLAT_SOCK_H
#define PLAT_SOCK_H
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET plat_sock_t;
#define PLAT_SOCK_INVALID INVALID_SOCKET
static inline int plat_sock_init(void) { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }   /* WSAStartup; 1 ok (repeat calls fine) */
static inline int plat_sock_close(plat_sock_t s) { return closesocket(s); }                          /* closesocket: 0 ok */
static inline int plat_sock_nonblock(plat_sock_t s, int on) { u_long nb = on != 0; return ioctlsocket(s, FIONBIO, &nb); }   /* FIONBIO: 0 ok */
/* last socket error as a BSD (FreeBSD / PS3) errno number: 0 none, -1 not a BSD error. Winsock WSAExxx = 10000 + BSD.
 * A non-blocking connect reports EWOULDBLOCK (35) on Windows and EINPROGRESS (36) on POSIX: accept both. */
static inline int plat_sock_err_bsd(void) { int w = WSAGetLastError(); return w == 0 ? 0 : w >= 10000 && w < 11000 ? w - 10000 : -1; }
static inline void plat_sock_udp_noreset(plat_sock_t s) {   /* SIO_UDP_CONNRESET off: an ICMP port-unreachable must not fail the next recvfrom (POSIX: already so) */
    BOOL off = FALSE; DWORD br = 0; WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &br, NULL, NULL);
}
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
typedef int plat_sock_t;
#define PLAT_SOCK_INVALID (-1)
static inline int plat_sock_init(void) { return 1; }
static inline int plat_sock_close(plat_sock_t s) { return close(s); }
static inline int plat_sock_nonblock(plat_sock_t s, int on) {
    int f = fcntl(s, F_GETFL, 0);
    return f < 0 ? -1 : fcntl(s, F_SETFL, on ? f | O_NONBLOCK : f & ~O_NONBLOCK) < 0 ? -1 : 0;
}
static inline int plat_sock_err_bsd(void) {
    switch (errno) {
    case 0: return 0;
    case EAGAIN: return 35; case EINPROGRESS: return 36; case EALREADY: return 37; case ENOTSOCK: return 38;
    case EDESTADDRREQ: return 39; case EMSGSIZE: return 40; case EPROTOTYPE: return 41; case ENOPROTOOPT: return 42;
    case EPROTONOSUPPORT: return 43; case ESOCKTNOSUPPORT: return 44; case EOPNOTSUPP: return 45; case EPFNOSUPPORT: return 46;
    case EAFNOSUPPORT: return 47; case EADDRINUSE: return 48; case EADDRNOTAVAIL: return 49; case ENETDOWN: return 50;
    case ENETUNREACH: return 51; case ENETRESET: return 52; case ECONNABORTED: return 53; case ECONNRESET: return 54;
    case ENOBUFS: return 55; case EISCONN: return 56; case ENOTCONN: return 57; case ESHUTDOWN: return 58;
    case ETOOMANYREFS: return 59; case ETIMEDOUT: return 60; case ECONNREFUSED: return 61; case ELOOP: return 62;
    case ENAMETOOLONG: return 63; case EHOSTDOWN: return 64; case EHOSTUNREACH: return 65;
    default: return errno > 0 && errno < 35 ? errno : -1;   /* EPERM..ERANGE: the same numbers */
    }
}
static inline void plat_sock_udp_noreset(plat_sock_t s) { (void)s; }
#endif
#define PLAT_SOCK_ERROR (-1)   /* SOCKET_ERROR: what a failed send/recv/select/connect... returns */
#endif
