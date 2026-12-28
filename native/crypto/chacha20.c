/* ChaCha20 (RFC 8439), HChaCha20, Poly1305, ChaCha20-Poly1305 and
 * XChaCha20-Poly1305. All operations are branchless with respect to
 * secret data; no lookup tables indexed by secrets. */
#include "crypto.h"
#include "../arch/cpu.h"
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define COSMIC_X86_CC 1
#include <immintrin.h>
#else
#define COSMIC_X86_CC 0
#endif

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

#if COSMIC_X86_CC
#if defined(__GNUC__) || defined(__clang__)
#define CC_AVX2 __attribute__((target("avx2")))
#else
#define CC_AVX2
#endif

#define CC_ROTL(x, n) _mm256_or_si256(_mm256_slli_epi32((x), (n)), _mm256_srli_epi32((x), 32 - (n)))
#define CC_QR(a, b, c, d) do { \
    a = _mm256_add_epi32(a, b); d = _mm256_xor_si256(d, a); d = _mm256_shuffle_epi8(d, rot16); \
    c = _mm256_add_epi32(c, d); b = _mm256_xor_si256(b, c); b = CC_ROTL(b, 12); \
    a = _mm256_add_epi32(a, b); d = _mm256_xor_si256(d, a); d = _mm256_shuffle_epi8(d, rot8); \
    c = _mm256_add_epi32(c, d); b = _mm256_xor_si256(b, c); b = CC_ROTL(b, 7); \
} while (0)

/* 8 blocks (512 bytes) in parallel: 16 ymm state words, 8 lanes = block index. */
CC_AVX2 static size_t chacha20_xor_avx2(const unsigned char key[32], const unsigned char nonce[12],
                                        uint32_t counter, const unsigned char *in, unsigned char *out,
                                        size_t len) {
    const __m256i rot16 = _mm256_setr_epi8(2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13,
                                           2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13);
    const __m256i rot8 = _mm256_setr_epi8(3, 0, 1, 2, 7, 4, 5, 6, 11, 8, 9, 10, 15, 12, 13, 14,
                                          3, 0, 1, 2, 7, 4, 5, 6, 11, 8, 9, 10, 15, 12, 13, 14);
    const uint32_t c0 = 0x61707865u, c1 = 0x3320646eu, c2 = 0x79622d32u, c3 = 0x6b206574u;
    uint32_t kw[8];
    for (int i = 0; i < 8; i++) kw[i] = load_le32(key + 4 * i);
    uint32_t nw[3] = { load_le32(nonce), load_le32(nonce + 4), load_le32(nonce + 8) };
    size_t off = 0;
    while (off + 512 <= len) {
        __m256i x[16];
        x[0] = _mm256_set1_epi32((int)c0);
        x[1] = _mm256_set1_epi32((int)c1);
        x[2] = _mm256_set1_epi32((int)c2);
        x[3] = _mm256_set1_epi32((int)c3);
        for (int i = 0; i < 8; i++) x[4 + i] = _mm256_set1_epi32((int)kw[i]);
        __m256i ctrv = _mm256_setr_epi32((int)counter, (int)(counter + 1), (int)(counter + 2), (int)(counter + 3),
                                         (int)(counter + 4), (int)(counter + 5), (int)(counter + 6), (int)(counter + 7));
        x[12] = ctrv;
        x[13] = _mm256_set1_epi32((int)nw[0]);
        x[14] = _mm256_set1_epi32((int)nw[1]);
        x[15] = _mm256_set1_epi32((int)nw[2]);
        for (int r = 0; r < 10; r++) {
            CC_QR(x[0], x[4], x[8], x[12]);
            CC_QR(x[1], x[5], x[9], x[13]);
            CC_QR(x[2], x[6], x[10], x[14]);
            CC_QR(x[3], x[7], x[11], x[15]);
            /* diagonal round: the row rotation is just a different argument order
             * in this transposed layout (one vector per state word) */
            CC_QR(x[0], x[5], x[10], x[15]);
            CC_QR(x[1], x[6], x[11], x[12]);
            CC_QR(x[2], x[7], x[8], x[13]);
            CC_QR(x[3], x[4], x[9], x[14]);
        }
        x[0] = _mm256_add_epi32(x[0], _mm256_set1_epi32((int)c0));
        x[1] = _mm256_add_epi32(x[1], _mm256_set1_epi32((int)c1));
        x[2] = _mm256_add_epi32(x[2], _mm256_set1_epi32((int)c2));
        x[3] = _mm256_add_epi32(x[3], _mm256_set1_epi32((int)c3));
        for (int i = 0; i < 8; i++) x[4 + i] = _mm256_add_epi32(x[4 + i], _mm256_set1_epi32((int)kw[i]));
        x[12] = _mm256_add_epi32(x[12], ctrv);
        x[13] = _mm256_add_epi32(x[13], _mm256_set1_epi32((int)nw[0]));
        x[14] = _mm256_add_epi32(x[14], _mm256_set1_epi32((int)nw[1]));
        x[15] = _mm256_add_epi32(x[15], _mm256_set1_epi32((int)nw[2]));
        uint32_t w[16][8];
        for (int i = 0; i < 16; i++) _mm256_storeu_si256((__m256i *)w[i], x[i]);
        for (int j = 0; j < 8; j++) {
            unsigned char *p = out + off + 64 * (size_t)j;
            const unsigned char *q = in + off + 64 * (size_t)j;
            for (int i = 0; i < 16; i++) {
                uint32_t qv;
                memcpy(&qv, q + 4 * i, 4);
                qv ^= w[i][j];
                memcpy(p + 4 * i, &qv, 4);
            }
        }
        counter += 8;
        off += 512;
    }
    return off;
}
#endif

static void chacha20_xor(const unsigned char key[32], const unsigned char nonce[12],
                         uint32_t counter, const unsigned char *in, unsigned char *out, size_t len) {
    unsigned char block[64];
#if COSMIC_X86_CC
    if (len >= 512 && (cosmic_cpu_detect()->caps & CPU_CAP_AVX2) != 0) {
        size_t done = chacha20_xor_avx2(key, nonce, counter, in, out, len);
        counter += (uint32_t)(done / 64);
        in += done; out += done; len -= done;
    }
#endif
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

/* ---------- Poly1305 (radix 2^44, 3 limbs; v23) ----------
 * 9 widening products per block (was 25) and 4-block aggregation with
 * precomputed r^2..r^4: (((h+m0)r + m1)r + m2)r + m3)r. */
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
typedef struct { uint64_t lo, hi; } u128;
static u128 mul128(uint64_t a, uint64_t b) { u128 r; r.lo = _umul128(a, b, &r.hi); return r; }
static u128 add128(u128 a, u128 b) { u128 r; r.lo = a.lo + b.lo; r.hi = a.hi + b.hi + (r.lo < a.lo); return r; }
static u128 add128_64(u128 a, uint64_t b) { u128 r; r.lo = a.lo + b; r.hi = a.hi + (r.lo < b); return r; }
static uint64_t shr128(u128 a, int n) { return (a.lo >> n) | (a.hi << (64 - n)); }
static uint64_t low128(u128 a) { return a.lo; }
#else
typedef unsigned __int128 u128;
static u128 mul128(uint64_t a, uint64_t b) { return (u128)a * b; }
static u128 add128(u128 a, u128 b) { return a + b; }
static u128 add128_64(u128 a, uint64_t b) { return a + (u128)b; }
static uint64_t shr128(u128 a, int n) { return (uint64_t)(a >> n); }
static uint64_t low128(u128 a) { return (uint64_t)a; }
#endif

#define PM44 0xfffffffffffULL
#define PM42 0x3ffffffffffULL

typedef struct {
    uint64_t r[3], r2[3], r3[3], r4[3];
    uint64_t h[3];
    uint64_t pad0, pad1;
    unsigned char buf[16];
    size_t buflen;
} Poly1305Ctx;

static uint64_t pm_le64(const unsigned char *p) {
    uint64_t r = 0;
    for (int i = 7; i >= 0; i--) r = (r << 8) | p[i];
    return r;
}

static void pm_store64(unsigned char *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)(v >> (8 * i));
}

static void poly_mul3(uint64_t out[3], const uint64_t a[3], const uint64_t b[3]) {
    u128 c0 = add128(mul128(a[0], b[0]), mul128(a[1] * 20, b[2]));
    c0 = add128(c0, mul128(a[2] * 20, b[1]));
    u128 c1 = add128(mul128(a[0], b[1]), mul128(a[1], b[0]));
    c1 = add128(c1, mul128(a[2] * 20, b[2]));
    u128 c2 = add128(mul128(a[0], b[2]), mul128(a[1], b[1]));
    c2 = add128(c2, mul128(a[2], b[0]));
    uint64_t r0 = low128(c0) & PM44; c1 = add128_64(c1, shr128(c0, 44));
    uint64_t r1 = low128(c1) & PM44; c2 = add128_64(c2, shr128(c1, 44));
    uint64_t r2 = low128(c2) & PM44;
    uint64_t c = shr128(c2, 44);
    r0 += c * 20; r1 += r0 >> 44; r0 &= PM44;
    out[0] = r0; out[1] = r1; out[2] = r2;
}

static void poly_load3(uint64_t out[3], const unsigned char blk[16], uint64_t hibit) {
    out[0] = pm_le64(blk) & PM44;
    out[1] = (pm_le64(blk + 5) >> 4) & PM44;
    out[2] = ((pm_le64(blk + 8) >> 24) & 0xffffffffffULL) | hibit;
}

static void poly1305_init(Poly1305Ctx *c, const unsigned char key[32]) {
    unsigned char rb[16];
    memcpy(rb, key, 16);
    rb[3] &= 15; rb[7] &= 15; rb[11] &= 15; rb[15] &= 15;
    rb[4] &= 252; rb[8] &= 252; rb[12] &= 252;
    c->r[0] = pm_le64(rb) & PM44;
    c->r[1] = (pm_le64(rb + 5) >> 4) & PM44;
    c->r[2] = (pm_le64(rb + 8) >> 24) & PM42;
    poly_mul3(c->r2, c->r, c->r);
    poly_mul3(c->r3, c->r2, c->r);
    poly_mul3(c->r4, c->r3, c->r);
    c->pad0 = pm_le64(key + 16);
    c->pad1 = pm_le64(key + 24);
    c->h[0] = c->h[1] = c->h[2] = 0;
    c->buflen = 0;
}

static void poly1305_block(Poly1305Ctx *c, const unsigned char blk[16], uint64_t hibit) {
    uint64_t m[3], a[3];
    poly_load3(m, blk, hibit);
    a[0] = c->h[0] + m[0]; a[1] = c->h[1] + m[1]; a[2] = c->h[2] + m[2];
    poly_mul3(c->h, a, c->r);
}

#define PACC(A, R) do { \
    c0 = add128(c0, mul128((A)[0], (R)[0])); \
    c0 = add128(c0, mul128((A)[1] * 20, (R)[2])); \
    c0 = add128(c0, mul128((A)[2] * 20, (R)[1])); \
    c1 = add128(c1, mul128((A)[0], (R)[1])); \
    c1 = add128(c1, mul128((A)[1], (R)[0])); \
    c1 = add128(c1, mul128((A)[2] * 20, (R)[2])); \
    c2 = add128(c2, mul128((A)[0], (R)[2])); \
    c2 = add128(c2, mul128((A)[1], (R)[1])); \
    c2 = add128(c2, mul128((A)[2], (R)[0])); \
} while (0)

static void poly1305_blocks4(Poly1305Ctx *c, const unsigned char *m, size_t chunks) {
    uint64_t h0 = c->h[0], h1 = c->h[1], h2 = c->h[2];
    while (chunks--) {
        uint64_t a[3];
        u128 c0 = 0, c1 = 0, c2 = 0;
        poly_load3(a, m, 1ULL << 40);
        a[0] += h0; a[1] += h1; a[2] += h2;
        PACC(a, c->r4);
        poly_load3(a, m + 16, 1ULL << 40); PACC(a, c->r3);
        poly_load3(a, m + 32, 1ULL << 40); PACC(a, c->r2);
        poly_load3(a, m + 48, 1ULL << 40); PACC(a, c->r);
        uint64_t r0 = low128(c0) & PM44; c1 = add128_64(c1, shr128(c0, 44));
        uint64_t r1 = low128(c1) & PM44; c2 = add128_64(c2, shr128(c1, 44));
        uint64_t r2 = low128(c2) & PM44;
        uint64_t cc = shr128(c2, 44);
        r0 += cc * 20; r1 += r0 >> 44; r0 &= PM44;
        h0 = r0; h1 = r1; h2 = r2;
        m += 64;
    }
    c->h[0] = h0; c->h[1] = h1; c->h[2] = h2;
}
#undef PACC

static void poly1305_update(Poly1305Ctx *c, const unsigned char *m, size_t len) {
    if (c->buflen) {
        size_t take = 16 - c->buflen;
        if (take > len) take = len;
        memcpy(c->buf + c->buflen, m, take);
        c->buflen += take;
        m += take; len -= take;
        if (c->buflen == 16) {
            poly1305_block(c, c->buf, 1ULL << 40);
            c->buflen = 0;
        }
    }
    if (len >= 64) {
        size_t chunks = len >> 6;
        poly1305_blocks4(c, m, chunks);
        m += chunks << 6;
        len -= chunks << 6;
    }
    while (len >= 16) {
        poly1305_block(c, m, 1ULL << 40);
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
    uint64_t h0 = c->h[0], h1 = c->h[1], h2 = c->h[2];
    uint64_t cc;
    for (int i = 0; i < 4; i++) {
        cc = h0 >> 44; h0 &= PM44; h1 += cc;
        cc = h1 >> 44; h1 &= PM44; h2 += cc;
        cc = h2 >> 42; h2 &= PM42; h0 += cc * 5;
    }
    /* branchless conditional subtract p: g = h + 5; sel if it overflows 2^130 */
    uint64_t g0 = h0 + 5, g1 = h1, g2 = h2;
    cc = g0 >> 44; g0 &= PM44; g1 += cc;
    cc = g1 >> 44; g1 &= PM44; g2 += cc;
    uint64_t sel = 0 - (g2 >> 42);
    g2 &= PM42;
    h0 = (h0 & ~sel) | (g0 & sel);
    h1 = (h1 & ~sel) | (g1 & sel);
    h2 = (h2 & ~sel) | (g2 & sel);
    uint64_t w0 = h0 | (h1 << 44);
    uint64_t w1 = (h1 >> 20) | (h2 << 24);
    uint64_t f0 = w0 + c->pad0;
    uint64_t f1 = w1 + c->pad1 + (f0 < w0 ? 1 : 0);
    pm_store64(out, f0);
    pm_store64(out + 8, f1);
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

void cosmic_chacha20_xor(const unsigned char key[32], const unsigned char nonce[12],
                         uint32_t counter, const unsigned char *in, unsigned char *out, size_t len) {
    chacha20_xor(key, nonce, counter, in, out, len);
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
