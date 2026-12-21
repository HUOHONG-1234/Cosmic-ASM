/* ChaCha20 (RFC 8439), HChaCha20, Poly1305, ChaCha20-Poly1305 and
 * XChaCha20-Poly1305. All operations are branchless with respect to
 * secret data; no lookup tables indexed by secrets. */
#include "crypto.h"
#include <string.h>

static uint32_t load_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void store_le32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}
static uint32_t rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

#define CHACHA_QR(a, b, c, d) do { \
    a += b; d ^= a; d = rotl32(d, 16); \
    c += d; b ^= c; b = rotl32(b, 12); \
    a += b; d ^= a; d = rotl32(d, 8);  \
    c += d; b ^= c; b = rotl32(b, 7);  \
} while (0)

static void chacha_rounds(uint32_t x[16]) {
    for (int i = 0; i < 10; i++) {
        CHACHA_QR(x[0], x[4], x[8], x[12]);
        CHACHA_QR(x[1], x[5], x[9], x[13]);
        CHACHA_QR(x[2], x[6], x[10], x[14]);
        CHACHA_QR(x[3], x[7], x[11], x[15]);
        CHACHA_QR(x[0], x[5], x[10], x[15]);
        CHACHA_QR(x[1], x[6], x[11], x[12]);
        CHACHA_QR(x[2], x[7], x[8], x[13]);
        CHACHA_QR(x[3], x[4], x[9], x[14]);
    }
}

static void chacha_init(uint32_t st[16], const unsigned char key[32],
                        const unsigned char nonce[12], uint32_t counter) {
    st[0] = 0x61707865u; st[1] = 0x3320646eu; st[2] = 0x79622d32u; st[3] = 0x6b206574u;
    for (int i = 0; i < 8; i++) st[4 + i] = load_le32(key + 4 * i);
    st[12] = counter;
    st[13] = load_le32(nonce + 0);
    st[14] = load_le32(nonce + 4);
    st[15] = load_le32(nonce + 8);
}

static void chacha_block(const uint32_t st[16], unsigned char out[64]) {
    uint32_t x[16];
    memcpy(x, st, sizeof x);
    chacha_rounds(x);
    for (int i = 0; i < 16; i++) store_le32(out + 4 * i, x[i] + st[i]);
    cosmic_secure_zero(x, sizeof x);
}

static void chacha20_xor(const unsigned char key[32], const unsigned char nonce[12],
                         uint32_t counter, const unsigned char *in, unsigned char *out, size_t len) {
    unsigned char block[64];
    while (len > 0) {
        uint32_t st[16];
        chacha_init(st, key, nonce, counter);
        chacha_block(st, block);
        size_t take = len < 64 ? len : 64;
        for (size_t i = 0; i < take; i++) out[i] = (unsigned char)(in[i] ^ block[i]);
        in += take; out += take; len -= take; counter++;
    }
    cosmic_secure_zero(block, sizeof block);
}

static void hchacha20(const unsigned char key[32], const unsigned char nonce16[16], unsigned char out[32]) {
    uint32_t x[16];
    x[0] = 0x61707865u; x[1] = 0x3320646eu; x[2] = 0x79622d32u; x[3] = 0x6b206574u;
    for (int i = 0; i < 8; i++) x[4 + i] = load_le32(key + 4 * i);
    for (int i = 0; i < 4; i++) x[12 + i] = load_le32(nonce16 + 4 * i);
    chacha_rounds(x);
    for (int i = 0; i < 4; i++) store_le32(out + 4 * i, x[i]);
    for (int i = 0; i < 4; i++) store_le32(out + 16 + 4 * i, x[12 + i]);
    cosmic_secure_zero(x, sizeof x);
}

/* ---------- Poly1305 (poly1305-donna 32-bit limbs, streaming) ---------- */
typedef struct {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    unsigned char buf[16];
    size_t buflen;
} Poly1305Ctx;

static void poly1305_init(Poly1305Ctx *c, const unsigned char key[32]) {
    c->r[0] = load_le32(key + 0) & 0x3ffffffu;
    c->r[1] = (load_le32(key + 3) >> 2) & 0x3ffff03u;
    c->r[2] = (load_le32(key + 6) >> 4) & 0x3ffc0ffu;
    c->r[3] = (load_le32(key + 9) >> 6) & 0x3f03fffu;
    c->r[4] = (load_le32(key + 12) >> 8) & 0x00fffffu;
    c->pad[0] = load_le32(key + 16);
    c->pad[1] = load_le32(key + 20);
    c->pad[2] = load_le32(key + 24);
    c->pad[3] = load_le32(key + 28);
    c->h[0] = c->h[1] = c->h[2] = c->h[3] = c->h[4] = 0;
    c->buflen = 0;
}

static void poly1305_block(Poly1305Ctx *c, const unsigned char blk[16], uint32_t hibit) {
    uint32_t r0 = c->r[0], r1 = c->r[1], r2 = c->r[2], r3 = c->r[3], r4 = c->r[4];
    uint32_t s1 = r1 * 5u, s2 = r2 * 5u, s3 = r3 * 5u, s4 = r4 * 5u;
    uint32_t h0 = c->h[0] + (load_le32(blk + 0) & 0x3ffffffu);
    uint32_t h1 = c->h[1] + ((load_le32(blk + 3) >> 2) & 0x3ffffffu);
    uint32_t h2 = c->h[2] + ((load_le32(blk + 6) >> 4) & 0x3ffffffu);
    uint32_t h3 = c->h[3] + ((load_le32(blk + 9) >> 6) & 0x3ffffffu);
    uint32_t h4 = c->h[4] + ((load_le32(blk + 12) >> 8) | hibit);
    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
    uint32_t carry;
    carry = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu;
    d1 += carry; carry = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu;
    d2 += carry; carry = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu;
    d3 += carry; carry = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu;
    d4 += carry; carry = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu;
    h0 += carry * 5u; carry = h0 >> 26; h0 &= 0x3ffffffu;
    h1 += carry;
    c->h[0] = h0; c->h[1] = h1; c->h[2] = h2; c->h[3] = h3; c->h[4] = h4;
}

static void poly1305_update(Poly1305Ctx *c, const unsigned char *m, size_t len) {
    if (c->buflen) {
        size_t take = 16 - c->buflen;
        if (take > len) take = len;
        memcpy(c->buf + c->buflen, m, take);
        c->buflen += take;
        m += take; len -= take;
        if (c->buflen == 16) {
            poly1305_block(c, c->buf, 1u << 24);
            c->buflen = 0;
        }
    }
    while (len >= 16) {
        poly1305_block(c, m, 1u << 24);
        m += 16; len -= 16;
    }
    if (len) {
        memcpy(c->buf, m, len);
        c->buflen = len;
    }
}

static void poly1305_final(Poly1305Ctx *c, unsigned char out[16]) {
    if (c->buflen) {
        unsigned char mp[16];
        memset(mp, 0, sizeof mp);
        memcpy(mp, c->buf, c->buflen);
        mp[c->buflen] = 1;
        poly1305_block(c, mp, 0);
        cosmic_secure_zero(mp, sizeof mp);
        c->buflen = 0;
    }
    uint32_t h0 = c->h[0], h1 = c->h[1], h2 = c->h[2], h3 = c->h[3], h4 = c->h[4];
    uint32_t g0, g1, g2, g3, g4, carry, mask;
    carry = h1 >> 26; h1 &= 0x3ffffffu;
    h2 += carry; carry = h2 >> 26; h2 &= 0x3ffffffu;
    h3 += carry; carry = h3 >> 26; h3 &= 0x3ffffffu;
    h4 += carry; carry = h4 >> 26; h4 &= 0x3ffffffu;
    h0 += carry * 5u; carry = h0 >> 26; h0 &= 0x3ffffffu;
    h1 += carry;
    g0 = h0 + 5u; carry = g0 >> 26; g0 &= 0x3ffffffu;
    g1 = h1 + carry; carry = g1 >> 26; g1 &= 0x3ffffffu;
    g2 = h2 + carry; carry = g2 >> 26; g2 &= 0x3ffffffu;
    g3 = h3 + carry; carry = g3 >> 26; g3 &= 0x3ffffffu;
    g4 = h4 + carry - (1u << 26);
    mask = (g4 >> 31) - 1u;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4;
    h0 = (h0 | (h1 << 26)) & 0xffffffffu;
    h1 = ((h1 >> 6) | (h2 << 20)) & 0xffffffffu;
    h2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffu;
    h3 = ((h3 >> 18) | (h4 << 8)) & 0xffffffffu;
    uint64_t f;
    f = (uint64_t)h0 + c->pad[0]; h0 = (uint32_t)f;
    f = (uint64_t)h1 + c->pad[1] + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + c->pad[2] + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + c->pad[3] + (f >> 32); h3 = (uint32_t)f;
    store_le32(out + 0, h0);
    store_le32(out + 4, h1);
    store_le32(out + 8, h2);
    store_le32(out + 12, h3);
}

/* ---------- AEAD construction (RFC 8439 §2.8) ---------- */
static void aead_tag(const unsigned char poly_key[32], const unsigned char *aad, size_t aadlen,
                     const unsigned char *ct, size_t ctlen, unsigned char tag[16]) {
    static const unsigned char zeros[16] = {0};
    Poly1305Ctx pc;
    poly1305_init(&pc, poly_key);
    poly1305_update(&pc, aad, aadlen);
    if (aadlen & 15) poly1305_update(&pc, zeros, 16 - (aadlen & 15));
    poly1305_update(&pc, ct, ctlen);
    if (ctlen & 15) poly1305_update(&pc, zeros, 16 - (ctlen & 15));
    unsigned char lenblock[16];
    /* RFC 8439 §2.8: the length block holds byte counts, little-endian. */
    uint64_t al = (uint64_t)aadlen, cl = (uint64_t)ctlen;
    for (int i = 0; i < 8; i++) {
        lenblock[i] = (unsigned char)(al >> (8 * i));
        lenblock[8 + i] = (unsigned char)(cl >> (8 * i));
    }
    poly1305_update(&pc, lenblock, 16);
    poly1305_final(&pc, tag);
    cosmic_secure_zero(&pc, sizeof pc);
    cosmic_secure_zero(lenblock, sizeof lenblock);
}

static int aead_seal(const unsigned char key[32], const unsigned char nonce[12],
                     const unsigned char *aad, size_t aadlen,
                     const unsigned char *pt, size_t ptlen, unsigned char *out) {
    unsigned char block0[64], poly_key[32];
    uint32_t st[16];
    chacha_init(st, key, nonce, 0);
    chacha_block(st, block0);
    memcpy(poly_key, block0, 32);
    chacha20_xor(key, nonce, 1, pt, out, ptlen);
    aead_tag(poly_key, aad, aadlen, out, ptlen, out + ptlen);
    cosmic_secure_zero(block0, sizeof block0);
    cosmic_secure_zero(poly_key, sizeof poly_key);
    return 0;
}

static int aead_open(const unsigned char key[32], const unsigned char nonce[12],
                     const unsigned char *aad, size_t aadlen,
                     const unsigned char *ct, size_t ctlen, unsigned char *out) {
    if (ctlen < 16) return -1;
    size_t ptlen = ctlen - 16;
    unsigned char block0[64], poly_key[32], tag[16];
    uint32_t st[16];
    chacha_init(st, key, nonce, 0);
    chacha_block(st, block0);
    memcpy(poly_key, block0, 32);
    aead_tag(poly_key, aad, aadlen, ct, ptlen, tag);
    int ok = cosmic_ct_equal(tag, ct + ptlen, 16);
    if (ok) chacha20_xor(key, nonce, 1, ct, out, ptlen);
    cosmic_secure_zero(block0, sizeof block0);
    cosmic_secure_zero(poly_key, sizeof poly_key);
    cosmic_secure_zero(tag, sizeof tag);
    return ok ? 0 : -1;
}

int cosmic_chacha20_poly1305_encrypt(const unsigned char key[32], const unsigned char nonce[12],
                                     const unsigned char *aad, size_t aadlen,
                                     const unsigned char *pt, size_t ptlen, unsigned char *out) {
    return aead_seal(key, nonce, aad, aadlen, pt, ptlen, out);
}

int cosmic_chacha20_poly1305_decrypt(const unsigned char key[32], const unsigned char nonce[12],
                                     const unsigned char *aad, size_t aadlen,
                                     const unsigned char *ct, size_t ctlen, unsigned char *out) {
    return aead_open(key, nonce, aad, aadlen, ct, ctlen, out);
}

static void xchacha_setup(const unsigned char key[32], const unsigned char nonce[24],
                          unsigned char subkey[32], unsigned char subnonce[12]) {
    hchacha20(key, nonce, subkey);
    subnonce[0] = 0; subnonce[1] = 0; subnonce[2] = 0; subnonce[3] = 0;
    memcpy(subnonce + 4, nonce + 16, 8);
}

int cosmic_xchacha20_poly1305_encrypt(const unsigned char key[32], const unsigned char nonce[24],
                                      const unsigned char *aad, size_t aadlen,
                                      const unsigned char *pt, size_t ptlen, unsigned char *out) {
    unsigned char subkey[32], subnonce[12];
    xchacha_setup(key, nonce, subkey, subnonce);
    int r = aead_seal(subkey, subnonce, aad, aadlen, pt, ptlen, out);
    cosmic_secure_zero(subkey, sizeof subkey);
    return r;
}

int cosmic_xchacha20_poly1305_decrypt(const unsigned char key[32], const unsigned char nonce[24],
                                      const unsigned char *aad, size_t aadlen,
                                      const unsigned char *ct, size_t ctlen, unsigned char *out) {
    unsigned char subkey[32], subnonce[12];
    xchacha_setup(key, nonce, subkey, subnonce);
    int r = aead_open(subkey, subnonce, aad, aadlen, ct, ctlen, out);
    cosmic_secure_zero(subkey, sizeof subkey);
    return r;
}
