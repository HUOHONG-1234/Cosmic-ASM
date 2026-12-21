/* HMAC-SHA256 (RFC 2104), HKDF-SHA256 (RFC 5869), PBKDF2-HMAC-SHA256 (RFC 8018). */
#include "crypto.h"
#include "cb.h"
#include <string.h>

typedef struct {
    Sha256Ctx inner;
    unsigned char opad[64];
} HmacSha256;

static void hmac_begin(HmacSha256 *h, const unsigned char *key, size_t keylen) {
    unsigned char k[64];
    memset(k, 0, sizeof k);
    if (keylen > 64) {
        cosmic_sha256(key, keylen, k);
    } else if (keylen) {
        memcpy(k, key, keylen);
    }
    unsigned char ipad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = (unsigned char)(k[i] ^ 0x36);
        h->opad[i] = (unsigned char)(k[i] ^ 0x5c);
    }
    sha256_begin(&h->inner);
    sha256_add(&h->inner, ipad, 64);
    cosmic_secure_zero(k, sizeof k);
    cosmic_secure_zero(ipad, sizeof ipad);
}

static void hmac_add(HmacSha256 *h, const unsigned char *data, size_t len) {
    if (len) sha256_add(&h->inner, data, len);
}

static void hmac_end(HmacSha256 *h, unsigned char out[32]) {
    unsigned char inner_digest[32];
    sha256_end(&h->inner, inner_digest);
    Sha256Ctx outer;
    sha256_begin(&outer);
    sha256_add(&outer, h->opad, 64);
    sha256_add(&outer, inner_digest, 32);
    sha256_end(&outer, out);
    cosmic_secure_zero(inner_digest, sizeof inner_digest);
    cosmic_secure_zero(&outer, sizeof outer);
    cosmic_secure_zero(h->opad, sizeof h->opad);
}

void cosmic_hmac_sha256(const unsigned char *key, size_t keylen,
                        const unsigned char *msg, size_t msglen,
                        unsigned char out[32]) {
    HmacSha256 h;
    hmac_begin(&h, key, keylen);
    hmac_add(&h, msg, msglen);
    hmac_end(&h, out);
}

int cosmic_hkdf_sha256(const unsigned char *ikm, size_t ikmlen,
                       const unsigned char *salt, size_t saltlen,
                       const unsigned char *info, size_t infolen,
                       unsigned char *out, size_t outlen) {
    if (outlen > 255u * 32u) return -1;
    unsigned char prk[32];
    static const unsigned char zero_salt[32] = {0};
    cosmic_hmac_sha256(saltlen ? salt : zero_salt, saltlen ? saltlen : 32, ikm, ikmlen, prk);
    unsigned char t[32];
    size_t tlen = 0, done = 0;
    unsigned int counter = 1;
    while (done < outlen) {
        HmacSha256 h;
        hmac_begin(&h, prk, 32);
        if (tlen) hmac_add(&h, t, tlen);
        if (infolen) hmac_add(&h, info, infolen);
        unsigned char c = (unsigned char)counter;
        hmac_add(&h, &c, 1);
        hmac_end(&h, t);
        tlen = 32;
        size_t take = outlen - done < 32 ? outlen - done : 32;
        memcpy(out + done, t, take);
        done += take;
        counter++;
    }
    cosmic_secure_zero(prk, sizeof prk);
    cosmic_secure_zero(t, sizeof t);
    return 0;
}

void cosmic_pbkdf2_sha256(const unsigned char *pw, size_t pwlen,
                          const unsigned char *salt, size_t saltlen,
                          uint32_t iterations, unsigned char *out, size_t outlen) {
    HmacSha256 base;
    hmac_begin(&base, pw, pwlen);
    size_t done = 0;
    uint32_t block = 1;
    while (done < outlen) {
        HmacSha256 c = base;
        if (saltlen) hmac_add(&c, salt, saltlen);
        unsigned char be[4];
        be[0] = (unsigned char)(block >> 24);
        be[1] = (unsigned char)(block >> 16);
        be[2] = (unsigned char)(block >> 8);
        be[3] = (unsigned char)block;
        hmac_add(&c, be, 4);
        unsigned char u[32], t[32];
        hmac_end(&c, u);
        memcpy(t, u, 32);
        for (uint32_t it = 1; it < iterations; it++) {
            HmacSha256 ci = base;
            hmac_add(&ci, u, 32);
            hmac_end(&ci, u);
            for (int i = 0; i < 32; i++) t[i] ^= (unsigned char)(u[i]);
        }
        size_t take = outlen - done < 32 ? outlen - done : 32;
        memcpy(out + done, t, take);
        done += take;
        block++;
        cosmic_secure_zero(u, sizeof u);
        cosmic_secure_zero(t, sizeof t);
    }
    cosmic_secure_zero(&base, sizeof base);
}


/* ---------- SHA-512 variants (v14) ---------- */
typedef struct {
    CosmicSha512Ctx inner;
    unsigned char opad[128];
} HmacSha512;

static void hmac512_begin(HmacSha512 *h, const unsigned char *key, size_t keylen) {
    unsigned char k[128];
    memset(k, 0, sizeof k);
    if (keylen > 128) cosmic_sha512(key, keylen, k);
    else if (keylen) memcpy(k, key, keylen);
    unsigned char ipad[128];
    for (int i = 0; i < 128; i++) {
        ipad[i] = (unsigned char)(k[i] ^ 0x36);
        h->opad[i] = (unsigned char)(k[i] ^ 0x5c);
    }
    cosmic_sha512_begin(&h->inner);
    cosmic_sha512_add(&h->inner, ipad, 128);
    cosmic_secure_zero(k, sizeof k);
    cosmic_secure_zero(ipad, sizeof ipad);
}

static void hmac512_add(HmacSha512 *h, const unsigned char *data, size_t len) {
    if (len) cosmic_sha512_add(&h->inner, data, len);
}

static void hmac512_end(HmacSha512 *h, unsigned char out[64]) {
    unsigned char inner_digest[64];
    cosmic_sha512_end(&h->inner, inner_digest);
    CosmicSha512Ctx outer;
    cosmic_sha512_begin(&outer);
    cosmic_sha512_add(&outer, h->opad, 128);
    cosmic_sha512_add(&outer, inner_digest, 64);
    cosmic_sha512_end(&outer, out);
    cosmic_secure_zero(inner_digest, sizeof inner_digest);
    cosmic_secure_zero(&outer, sizeof outer);
    cosmic_secure_zero(h->opad, sizeof h->opad);
}

void cosmic_hmac_sha512(const unsigned char *key, size_t keylen,
                        const unsigned char *msg, size_t msglen,
                        unsigned char out[64]) {
    HmacSha512 h;
    hmac512_begin(&h, key, keylen);
    hmac512_add(&h, msg, msglen);
    hmac512_end(&h, out);
}

int cosmic_hkdf_sha512(const unsigned char *ikm, size_t ikmlen,
                       const unsigned char *salt, size_t saltlen,
                       const unsigned char *info, size_t infolen,
                       unsigned char *out, size_t outlen) {
    if (outlen > 255u * 64u) return -1;
    unsigned char prk[64];
    static const unsigned char zero_salt[64] = {0};
    cosmic_hmac_sha512(saltlen ? salt : zero_salt, saltlen ? saltlen : 64, ikm, ikmlen, prk);
    unsigned char t[64];
    size_t tlen = 0, done = 0;
    unsigned int counter = 1;
    while (done < outlen) {
        HmacSha512 h;
        hmac512_begin(&h, prk, 64);
        if (tlen) hmac512_add(&h, t, tlen);
        if (infolen) hmac512_add(&h, info, infolen);
        unsigned char c = (unsigned char)counter;
        hmac512_add(&h, &c, 1);
        hmac512_end(&h, t);
        tlen = 64;
        size_t take = outlen - done < 64 ? outlen - done : 64;
        memcpy(out + done, t, take);
        done += take;
        counter++;
    }
    cosmic_secure_zero(prk, sizeof prk);
    cosmic_secure_zero(t, sizeof t);
    return 0;
}

void cosmic_pbkdf2_sha512(const unsigned char *pw, size_t pwlen,
                          const unsigned char *salt, size_t saltlen,
                          uint32_t iterations, unsigned char *out, size_t outlen) {
    HmacSha512 base;
    hmac512_begin(&base, pw, pwlen);
    size_t done = 0;
    uint32_t block = 1;
    while (done < outlen) {
        HmacSha512 c = base;
        if (saltlen) hmac512_add(&c, salt, saltlen);
        unsigned char be[4];
        be[0] = (unsigned char)(block >> 24);
        be[1] = (unsigned char)(block >> 16);
        be[2] = (unsigned char)(block >> 8);
        be[3] = (unsigned char)block;
        hmac512_add(&c, be, 4);
        unsigned char u[64], t[64];
        hmac512_end(&c, u);
        memcpy(t, u, 64);
        for (uint32_t it = 1; it < iterations; it++) {
            HmacSha512 ci = base;
            hmac512_add(&ci, u, 64);
            hmac512_end(&ci, u);
            for (int i = 0; i < 64; i++) t[i] ^= (unsigned char)(u[i]);
        }
        size_t take = outlen - done < 64 ? outlen - done : 64;
        memcpy(out + done, t, take);
        done += take;
        block++;
        cosmic_secure_zero(u, sizeof u);
        cosmic_secure_zero(t, sizeof t);
    }
    cosmic_secure_zero(&base, sizeof base);
}
