/* v22.3: the cosmicrt AOT image has no TLS/network stack (the PE/ELF layout is
 * fixed and stays free of Winsock/crypt32 imports), so https_request degrades to
 * an error record inside AOT images. */
#include "tls13.h"
#include <stdio.h>
#include <string.h>

int cosmic_https_request(const char *url, const char *method, const char *extra_headers,
                         const unsigned char *body, size_t body_len, int timeout_ms,
                         HttpsResponse *out) {
    (void)url;
    (void)method;
    (void)extra_headers;
    (void)body;
    (void)body_len;
    (void)timeout_ms;
    memset(out, 0, sizeof(*out));
    snprintf(out->error, sizeof(out->error), "https_request is not available in this runtime image");
    return 0;
}

void cosmic_https_response_free(HttpsResponse *r) { (void)r; }
