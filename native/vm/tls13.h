/* Cosmic ASM v22.3 — self-contained TLS 1.3 (RFC 8446) HTTP client.
 * v23 adds redirects, gzip/deflate decoding, keep-alive sessions and download. */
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
    int connection_close;   /* v23: peer closed / HTTP 1.0 without keep-alive */
    char location[1024];    /* v23: Location header of a 3xx response */
} HttpsResponse;

/* Performs one HTTPS request (follows redirects, decodes gzip/deflate).
 * Returns 1 on a completed HTTP exchange (out->ok = 1, out->status set), 0 on
 * transport or verification failure (out->error filled). */
int cosmic_https_request(const char *url, const char *method, const char *extra_headers,
                         const unsigned char *body, size_t body_len, int timeout_ms,
                         HttpsResponse *out);
void cosmic_https_response_free(HttpsResponse *r);

/* v23: extended request.  sid = 0 one-shot; sid > 0 reuses a keep-alive
 * session created by cosmic_https_session_new(). */
int cosmic_https_request_full(int sid, const char *url, const char *method, const char *extra_headers,
                              const unsigned char *body, size_t body_len, int timeout_ms,
                              int follow_redirects, HttpsResponse *out);
int cosmic_https_session_new(void);
int cosmic_https_session_request(int sid, const char *url, const char *method, const char *extra_headers,
                                 const unsigned char *body, size_t body_len, int timeout_ms,
                                 HttpsResponse *out);
void cosmic_https_session_free(int sid);
int cosmic_https_download(const char *url, const char *path, int timeout_ms, int *status_out,
                          size_t *bytes_out, char *err, size_t errlen);

/* Raw TLS 1.3 client (exposed for testing): connect + handshake + verify. */
int cosmic_tls13_open(const char *host, const char *port, int timeout_ms, void **handle,
                      char *err, size_t errlen);
int cosmic_tls13_write(void *handle, const void *data, size_t len, int timeout_ms);
int cosmic_tls13_read(void *handle, void *buf, size_t len, int timeout_ms, char *err, size_t errlen);
void cosmic_tls13_close(void *handle);

#endif
