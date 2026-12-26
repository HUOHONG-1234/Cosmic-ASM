/* Cosmic ASM v22.3 — minimal blocking-with-timeout TCP client (WinSock / BSD). */
#ifndef COSMIC_TLS_NET_H
#define COSMIC_TLS_NET_H

#include <stddef.h>

/* Connects to host:port. Returns the socket handle, or -1 (err filled). */
int cosmic_net_connect(const char *host, const char *port, int timeout_ms, char *err, size_t errlen);
/* 1 = all bytes written, 0 = error/timeout. */
int cosmic_net_write(int fd, const void *buf, size_t len, int timeout_ms);
/* >0 = bytes read, 0 = orderly close, -1 = error, -2 = timeout. */
int cosmic_net_read(int fd, void *buf, size_t len, int timeout_ms);
void cosmic_net_close(int fd);

#endif
