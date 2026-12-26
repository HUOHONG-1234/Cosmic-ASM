/* Cosmic ASM v22.3 — self-contained TLS 1.3 (RFC 8446) HTTP client. */
#ifndef COSMIC_TLS13_H
#define COSMIC_TLS13_H

#include <stddef.h>

typedef struct {
    int ok;
    int status;
    char *headers;
    size_t headers_len;
    unsigned char *body;
    size_t body_len;
    char error[256];
} HttpsResponse;

/* Performs one HTTPS request. url must start with "https://". Returns 1 on a
 * completed HTTP exchange (out->ok = 1, out->status set), 0 on transport or
 * verification failure (out->error filled). */
int cosmic_https_request(const char *url, const char *method, const char *extra_headers,
                         const unsigned char *body, size_t body_len, int timeout_ms,
                         HttpsResponse *out);
void cosmic_https_response_free(HttpsResponse *r);

/* Raw TLS 1.3 client (exposed for testing): connect + handshake + verify. */
int cosmic_tls13_open(const char *host, const char *port, int timeout_ms, void **handle,
                      char *err, size_t errlen);
int cosmic_tls13_write(void *handle, const void *data, size_t len, int timeout_ms);
int cosmic_tls13_read(void *handle, void *buf, size_t len, int timeout_ms, char *err, size_t errlen);
void cosmic_tls13_close(void *handle);

#endif
