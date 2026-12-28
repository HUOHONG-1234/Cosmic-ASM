#include "cb.h"
#include <stdlib.h>

/* ---------- CRC32 ---------- */
static uint32_t crc32_table[256];
static int crc32_ready = 0;

static void crc32_init(void) {
    if (crc32_ready) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        crc32_table[i] = c;
    }
    crc32_ready = 1;
}

/* v23: PCLMULQDQ CRC-32 folding (CosmicCPUv2b).  The reflected register's bit
 * i is the coefficient of x^i, so a 16-byte load is already the polynomial of
 * that chunk and the divisor is Q = x^32 + (0xEDB88320 << 1) + 1 (bit 0 and
 * bit 32 set: 0x1DB710641).  Processing n bits maps the accumulated data D to
 * D * x^-n mod Q.  Four 128-bit lanes are folded 64 bytes at a time by x^-512
 * / x^-448 and finally merged by x^-128; the constants below are
 * x^-512, x^-448, x^-128, x^-64 mod Q (cross-checked against the table loop by
 * tests/test_v23_crc32.py via Python's zlib.crc32).  Fewer than 64 bytes and
 * CPUs without PCLMULQDQ keep the byte table.  COSMIC_NO_PCLMUL=1 forces the
 * table path. */
#if defined(__x86_64__) || defined(_M_X64)
#define COSMIC_CRC32_PCLMUL 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define CRC32_TARGET
#else
#define CRC32_TARGET __attribute__((target("pclmul")))
#endif
#define CRC32_Q 0x1DB710641ULL

static int crc32_pclmul_ok(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *e = getenv("COSMIC_NO_PCLMUL");
        int hw = 0;
        if (!(e && e[0])) {
#if defined(_MSC_VER)
            int info[4] = {0, 0, 0, 0};
            __cpuid(info, 1);
            hw = (info[2] >> 1) & 1;
#else
            hw = __builtin_cpu_supports("pclmul") ? 1 : 0;
#endif
        }
        cached = hw;
    }
    return cached;
}

static uint32_t crc32_reduce128(uint64_t lo, uint64_t hi) {
    for (int bit = 127; bit >= 32; bit--) {
        uint64_t w = bit >= 64 ? (hi >> (bit - 64)) : (lo >> bit);
        if (w & 1u) {
            int sh = bit - 32;
            if (sh == 0) {
                lo ^= CRC32_Q;
            } else if (sh < 64) {
                lo ^= CRC32_Q << sh;
                hi ^= CRC32_Q >> (64 - sh);
            } else {
                hi ^= CRC32_Q << (sh - 64);
            }
        }
    }
    return (uint32_t)lo;
}

CRC32_TARGET static uint32_t crc32_pclmul_blocks(const unsigned char *p, size_t blocks64) {
    const __m128i k512 = _mm_set_epi64x((long long)0x1d9513d7ULL, (long long)0x8f352d95ULL);
    const __m128i k128 = _mm_set_epi64x((long long)0xccaa009eULL, (long long)0xae689191ULL);
    __m128i x0 = _mm_loadu_si128((const __m128i *)(p + 0));
    __m128i x1 = _mm_loadu_si128((const __m128i *)(p + 16));
    __m128i x2 = _mm_loadu_si128((const __m128i *)(p + 32));
    __m128i x3 = _mm_loadu_si128((const __m128i *)(p + 48));
    x0 = _mm_xor_si128(x0, _mm_cvtsi32_si128(-1));
    p += 64;
    for (size_t b = 1; b < blocks64; b++, p += 64) {
        __m128i t0 = _mm_xor_si128(_mm_clmulepi64_si128(x0, k512, 0x00),
                                   _mm_clmulepi64_si128(x0, k512, 0x11));
        __m128i t1 = _mm_xor_si128(_mm_clmulepi64_si128(x1, k512, 0x00),
                                   _mm_clmulepi64_si128(x1, k512, 0x11));
        __m128i t2 = _mm_xor_si128(_mm_clmulepi64_si128(x2, k512, 0x00),
                                   _mm_clmulepi64_si128(x2, k512, 0x11));
        __m128i t3 = _mm_xor_si128(_mm_clmulepi64_si128(x3, k512, 0x00),
                                   _mm_clmulepi64_si128(x3, k512, 0x11));
        x0 = _mm_xor_si128(t0, _mm_loadu_si128((const __m128i *)(p + 0)));
        x1 = _mm_xor_si128(t1, _mm_loadu_si128((const __m128i *)(p + 16)));
        x2 = _mm_xor_si128(t2, _mm_loadu_si128((const __m128i *)(p + 32)));
        x3 = _mm_xor_si128(t3, _mm_loadu_si128((const __m128i *)(p + 48)));
    }
    __m128i a = x0;
    a = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(a, k128, 0x00),
                                    _mm_clmulepi64_si128(a, k128, 0x11)), x1);
    a = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(a, k128, 0x00),
                                    _mm_clmulepi64_si128(a, k128, 0x11)), x2);
    a = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(a, k128, 0x00),
                                    _mm_clmulepi64_si128(a, k128, 0x11)), x3);
    a = _mm_xor_si128(_mm_clmulepi64_si128(a, k128, 0x00),
                      _mm_clmulepi64_si128(a, k128, 0x11));
    uint64_t lo = (uint64_t)_mm_cvtsi128_si64(a);
    uint64_t hi = (uint64_t)_mm_cvtsi128_si64(_mm_unpackhi_epi64(a, a));
    return crc32_reduce128(lo, hi);
}
#endif

uint32_t crc32_compute(const void *data, size_t len) {
    crc32_init();
    const unsigned char *p = data;
    uint32_t c = 0xFFFFFFFFu;
#if COSMIC_CRC32_PCLMUL
    if (len >= 64 && crc32_pclmul_ok()) {
        size_t blocks = len / 64;
        c = crc32_pclmul_blocks(p, blocks);
        p += blocks * 64;
        len -= blocks * 64;
    }
#endif
    for (size_t i = 0; i < len; i++) c = crc32_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ---------- SHA-256 ---------- */
typedef Sha256Ctx Sha256;

static const uint32_t K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_transform(Sha256 *ctx, const unsigned char block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)block[4 * i] << 24 | (uint32_t)block[4 * i + 1] << 16 |
               (uint32_t)block[4 * i + 2] << 8 | (uint32_t)block[4 * i + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256 *ctx) {
    ctx->state[0] = 0x6a09e667; ctx->state[1] = 0xbb67ae85;
    ctx->state[2] = 0x3c6ef372; ctx->state[3] = 0xa54ff53a;
    ctx->state[4] = 0x510e527f; ctx->state[5] = 0x9b05688c;
    ctx->state[6] = 0x1f83d9ab; ctx->state[7] = 0x5be0cd19;
    ctx->bitlen = 0; ctx->buflen = 0;
}
static void sha256_update(Sha256 *ctx, const unsigned char *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->buffer[ctx->buflen++] = data[i];
        if (ctx->buflen == 64) {
            sha256_transform(ctx, ctx->buffer);
            ctx->bitlen += 512;
            ctx->buflen = 0;
        }
    }
}
static void sha256_final(Sha256 *ctx, unsigned char out[32]) {
    size_t i = ctx->buflen;
    if (i < 56) {
        ctx->buffer[i++] = 0x80;
        while (i < 56) ctx->buffer[i++] = 0;
    } else {
        ctx->buffer[i++] = 0x80;
        while (i < 64) ctx->buffer[i++] = 0;
        sha256_transform(ctx, ctx->buffer);
        memset(ctx->buffer, 0, 56);
    }
    ctx->bitlen += (uint64_t)ctx->buflen * 8;
    for (int k = 0; k < 8; k++) ctx->buffer[63 - k] = (unsigned char)(ctx->bitlen >> (8 * k));
    sha256_transform(ctx, ctx->buffer);
    for (int k = 0; k < 8; k++) {
        out[4 * k] = (unsigned char)(ctx->state[k] >> 24);
        out[4 * k + 1] = (unsigned char)(ctx->state[k] >> 16);
        out[4 * k + 2] = (unsigned char)(ctx->state[k] >> 8);
        out[4 * k + 3] = (unsigned char)(ctx->state[k]);
    }
}

static void sha256_hex_digest(Sha256 *ctx, char out[65]) {
    unsigned char digest[32];
    sha256_final(ctx, digest);
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[2 * i] = hex[digest[i] >> 4];
        out[2 * i + 1] = hex[digest[i] & 0xF];
    }
    out[64] = 0;
}

void sha256_hex(const void *data, size_t len, char out[65]) {
    Sha256 ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, (const unsigned char *)data, len);
    sha256_hex_digest(&ctx, out);
}

void sha256_begin(Sha256Ctx *ctx) { sha256_init(ctx); }
void sha256_add(Sha256Ctx *ctx, const void *data, size_t len) {
    sha256_update(ctx, (const unsigned char *)data, len);
}
void sha256_end_hex(Sha256Ctx *ctx, char out[65]) { sha256_hex_digest(ctx, out); }
void sha256_end(Sha256Ctx *ctx, unsigned char out[32]) { sha256_final(ctx, out); }
