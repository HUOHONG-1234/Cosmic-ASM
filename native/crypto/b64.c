/* RFC 4648 encodings: base64 (standard/url-safe), base32 and hex. */
#include "crypto.h"

static const char B64_STD[64] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char B64_URL[64] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
static const char B32_ALPHA[32] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

size_t cosmic_base64_encode(const unsigned char *in, size_t len, int url_safe, int pad, char *out) {
    const char *alpha = url_safe ? B64_URL : B64_STD;
    size_t o = 0, i = 0;
    while (i + 3 <= len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = alpha[(v >> 18) & 63];
        out[o++] = alpha[(v >> 12) & 63];
        out[o++] = alpha[(v >> 6) & 63];
        out[o++] = alpha[v & 63];
        i += 3;
    }
    size_t rem = len - i;
    if (rem == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = alpha[(v >> 18) & 63];
        out[o++] = alpha[(v >> 12) & 63];
        if (pad) { out[o++] = '='; out[o++] = '='; }
    } else if (rem == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = alpha[(v >> 18) & 63];
        out[o++] = alpha[(v >> 12) & 63];
        out[o++] = alpha[(v >> 6) & 63];
        if (pad) out[o++] = '=';
    }
    out[o] = 0;
    return o;
}

static int b64_val(unsigned char c, int url_safe) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (url_safe) {
        if (c == '-') return 62;
        if (c == '_') return 63;
    } else {
        if (c == '+') return 62;
        if (c == '/') return 63;
    }
    return -1;
}

int cosmic_base64_decode(const char *in, size_t len, int url_safe, int require_pad,
                         unsigned char *out, size_t *outlen) {
    *outlen = 0;
    size_t pad = 0;
    if (len > 0 && in[len - 1] == '=') {
        pad = 1;
        if (len > 1 && in[len - 2] == '=') pad = 2;
    }
    if (require_pad && len % 4 != 0) return -1;
    if (pad && len % 4 != 0) return -1;
    size_t n = len - pad;
    if (n % 4 == 1) return -1;
    if (pad == 1 && n % 4 != 3) return -1;
    if (pad == 2 && n % 4 != 2) return -1;
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64_val((unsigned char)in[i], url_safe);
        if (v < 0) return -1;
        acc = ((acc << 6) | (uint32_t)v) & 0xFFFFFFu;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (unsigned char)((acc >> bits) & 0xffu);
            acc &= (1u << bits) - 1u;
        }
    }
    if (bits > 0 && acc != 0) return -1; /* non-canonical trailing bits */
    *outlen = o;
    return 0;
}

size_t cosmic_base32_encode(const unsigned char *in, size_t len, char *out) {
    size_t o = 0, i = 0;
    while (i < len) {
        size_t chunk = len - i < 5 ? len - i : 5;
        uint64_t acc = 0;
        for (size_t k = 0; k < chunk; k++) acc = (acc << 8) | in[i + k];
        int outchars = (int)((chunk * 8 + 4) / 5);
        int shift = outchars * 5 - (int)chunk * 8;
        uint64_t v = acc << shift;
        for (int k = 0; k < outchars; k++)
            out[o + k] = B32_ALPHA[(v >> (5 * (outchars - 1 - k))) & 31];
        o += (size_t)outchars;
        size_t padchars = (8 - (size_t)outchars % 8) % 8;
        for (size_t p = 0; p < padchars; p++) out[o++] = '=';
        i += chunk;
    }
    out[o] = 0;
    return o;
}

int cosmic_base32_decode(const char *in, size_t len, unsigned char *out, size_t *outlen) {
    *outlen = 0;
    if (len % 8 != 0) return -1;
    size_t o = 0;
    for (size_t block = 0; block < len; block += 8) {
        uint64_t acc = 0;
        int valid = 0, pads = 0;
        for (int k = 0; k < 8; k++) {
            unsigned char c = (unsigned char)in[block + (size_t)k];
            if (c == '=') { pads++; continue; }
            if (pads > 0) return -1;
            int v;
            if (c >= 'A' && c <= 'Z') v = c - 'A';
            else if (c >= '2' && c <= '7') v = 26 + (c - '2');
            else return -1;
            acc = (acc << 5) | (uint64_t)v;
            valid++;
        }
        if (!(valid == 8 || valid == 7 || valid == 5 || valid == 4 || valid == 2)) return -1;
        if (pads != 8 - valid) return -1;
        int bytes = valid * 5 / 8;
        int leftover = valid * 5 - bytes * 8;
        if (leftover && (acc & ((1ULL << leftover) - 1ULL)) != 0) return -1;
        for (int k = 0; k < bytes; k++)
            out[o + (size_t)k] = (unsigned char)((acc >> (leftover + 8 * (bytes - 1 - k))) & 0xffu);
        o += (size_t)bytes;
    }
    *outlen = o;
    return 0;
}

size_t cosmic_hex_encode(const unsigned char *in, size_t len, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[2 * i] = hx[in[i] >> 4];
        out[2 * i + 1] = hx[in[i] & 15];
    }
    out[2 * len] = 0;
    return 2 * len;
}

static int hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int cosmic_hex_decode(const char *in, size_t len, unsigned char *out, size_t *outlen) {
    *outlen = 0;
    if (len % 2 != 0) return -1;
    for (size_t i = 0; i < len / 2; i++) {
        int hi = hex_val((unsigned char)in[2 * i]);
        int lo = hex_val((unsigned char)in[2 * i + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    *outlen = len / 2;
    return 0;
}
