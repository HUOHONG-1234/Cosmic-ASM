/* Cosmic ASM v22.3 — minimal TCP client used by the built-in HTTPS client.
 * Blocking sockets with explicit select() timeouts, no dependency beyond the
 * platform socket library. */
#include "tls_net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define CLOSESOCK closesocket
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define CLOSESOCK close
#endif

static int net_init(void) {
#ifdef _WIN32
    static int done = 0;
    if (!done) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -1;
        done = 1;
    }
#endif
    return 0;
}

static int sock_wait(sock_t s, int want_write, int timeout_ms) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int rc = select((int)s + 1, want_write ? NULL : &fds, want_write ? &fds : NULL, NULL, &tv);
    return rc > 0 ? 1 : (rc == 0 ? 0 : -1);
}

/* Waits for a pending non-blocking connect. Returns 1 when connected, 0 on
 * timeout, -1 when the attempt failed. Windows reports a failed connect in the
 * exception set only, so both sets must be watched. */
static int sock_wait_connect(sock_t s, int timeout_ms) {
    fd_set wfds, efds;
    FD_ZERO(&wfds);
    FD_ZERO(&efds);
    FD_SET(s, &wfds);
    FD_SET(s, &efds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int rc = select((int)s + 1, NULL, &wfds, &efds, &tv);
    if (rc <= 0) return rc == 0 ? 0 : -1;
    if (FD_ISSET(s, &efds)) return -1;
    int soerr = 0;
    socklen_t sl = sizeof(soerr);
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &sl) != 0 || soerr != 0) return -1;
    return 1;
}

int cosmic_net_connect(const char *host, const char *port, int timeout_ms, char *err, size_t errlen) {
    if (net_init() != 0) { snprintf(err, errlen, "socket subsystem unavailable"); return -1; }
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(host, port, &hints, &res);

    if (rc != 0 || !res) { snprintf(err, errlen, "cannot resolve host '%s'", host); return -1; }
    sock_t s = BAD_SOCK;
    const char *last = "connect failed";
    /* Prefer IPv4: a refused IPv6 loopback connect makes Windows retry for a
     * couple of seconds before reporting the failure. */
    for (int pass = 0; pass < 2 && s == BAD_SOCK; pass++) {
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (pass == 0 && ai->ai_family != AF_INET) continue;
        if (pass == 1 && ai->ai_family == AF_INET) continue;
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == BAD_SOCK) continue;
#ifdef _WIN32
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
#else
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
        int cr = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (cr != 0) {
            int w = sock_wait_connect(s, timeout_ms);
            if (w == 1) cr = 0;
            else last = (w == 0) ? "connection timed out" : "connection refused";
        }
        if (cr == 0) break;
        CLOSESOCK(s);
        s = BAD_SOCK;
    }
    }
    freeaddrinfo(res);
    if (s == BAD_SOCK) { snprintf(err, errlen, "%s", last); return -1; }
#ifdef _WIN32
    u_long blk = 0;
    ioctlsocket(s, FIONBIO, &blk);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) & ~O_NONBLOCK);
#endif
    return (int)s;
}

int cosmic_net_write(int fd, const void *buf, size_t len, int timeout_ms) {
    const unsigned char *p = (const unsigned char *)buf;
    size_t sent = 0;
    while (sent < len) {
        if (sock_wait((sock_t)fd, 1, timeout_ms) != 1) return 0;
        int n = send((sock_t)fd, (const char *)p + sent, (int)(len - sent), 0);
        if (n <= 0) return 0;
        sent += (size_t)n;
    }
    return 1;
}

int cosmic_net_read(int fd, void *buf, size_t len, int timeout_ms) {
    int w = sock_wait((sock_t)fd, 0, timeout_ms);
    if (w == 0) return -2;
    if (w < 0) return -1;
    int n = recv((sock_t)fd, (char *)buf, (int)len, 0);
    if (n > 0) return n;
    if (n == 0) return 0;
    return -1;
}

void cosmic_net_close(int fd) {
    if (fd >= 0) CLOSESOCK((sock_t)fd);
}
