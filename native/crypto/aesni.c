/* v23 (Reisen): AES-NI + PCLMULQDQ accelerated AES-GCM (x86-64).
 *
 * Dispatched at runtime from aes.c when both CPU_CAP_AESNI and CPU_CAP_PCLMUL
 * are present (CosmicCPUv2b).  The bitsliced implementation in aes.c stays as
 * the portable fallback.  aesenc/aeskeygenassist/pclmulqdq have data-independent
 * latency on Intel/AMD, so the constant-time contract is preserved.
 */
#include "crypto.h"
#include "../arch/cpu.h"
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define COSMIC_X86_AESNI 1
#include <immintrin.h>
#else
#define COSMIC_X86_AESNI 0
#endif

unsigned cosmic_crypto_caps(void) {
    return cosmic_cpu_detect()->caps;
}

int cosmic_crypto_v2b(void) {
    return cosmic_cpu_detect()->tier >= COSMIC_CPU_V2B;
}

int cosmic_aesni_available(void) {
#if COSMIC_X86_AESNI
    const char *no = getenv("COSMIC_NO_AESNI");
    if (no && *no) return 0;
    uint32_t c = cosmic_cpu_detect()->caps;
    return (c & (CPU_CAP_AESNI | CPU_CAP_PCLMUL)) == (CPU_CAP_AESNI | CPU_CAP_PCLMUL);
#else
    return 0;
#endif
}

#if COSMIC_X86_AESNI

#if defined(__GNUC__) || defined(__clang__)
#define NI_TARGET __attribute__((target("aes,pclmul,ssse3,sse4.1")))
#else
#define NI_TARGET
#endif

/* Full byte reversal of a 128-bit block (reflected <-> normal for GHASH). */
NI_TARGET static __m128i ni_bswap128(__m128i x) {
    const __m128i mask = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    return _mm_shuffle_epi8(x, mask);
}

/* GF(2^128) carry-less multiply in GHASH's reflected representation,
 * reduction polynomial x^128 + x^7 + x^2 + x + 1 (Intel whitepaper). */
NI_TARGET static __m128i ni_gfmul(__m128i a, __m128i b) {
    __m128i tmp3, tmp4, tmp5, tmp6, tmp7, tmp8, tmp9;
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00);
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11);
    tmp4 = _mm_xor_si128(tmp4, tmp5);
    tmp5 = _mm_slli_si128(tmp4, 8);
    tmp4 = _mm_srli_si128(tmp4, 8);
    tmp3 = _mm_xor_si128(tmp3, tmp5);
    tmp6 = _mm_xor_si128(tmp6, tmp4);
    tmp7 = _mm_srli_epi32(tmp3, 31);
    tmp8 = _mm_srli_epi32(tmp6, 31);
    tmp3 = _mm_slli_epi32(tmp3, 1);
    tmp6 = _mm_slli_epi32(tmp6, 1);
    tmp9 = _mm_srli_si128(tmp7, 12);
    tmp8 = _mm_slli_si128(tmp8, 4);
    tmp7 = _mm_slli_si128(tmp7, 4);
    tmp3 = _mm_or_si128(tmp3, tmp7);
    tmp6 = _mm_or_si128(tmp6, tmp8);
    tmp6 = _mm_or_si128(tmp6, tmp9);
    tmp7 = _mm_slli_epi32(tmp3, 31);
    tmp8 = _mm_slli_epi32(tmp3, 30);
    tmp9 = _mm_slli_epi32(tmp3, 25);
    tmp7 = _mm_xor_si128(tmp7, tmp8);
    tmp7 = _mm_xor_si128(tmp7, tmp9);
    tmp8 = _mm_srli_si128(tmp7, 4);
    tmp7 = _mm_slli_si128(tmp7, 12);
    tmp3 = _mm_xor_si128(tmp3, tmp7);
    tmp4 = _mm_srli_epi32(tmp3, 1);
    tmp5 = _mm_srli_epi32(tmp3, 2);
    tmp7 = _mm_srli_epi32(tmp3, 7);
    tmp4 = _mm_xor_si128(tmp4, tmp5);
    tmp4 = _mm_xor_si128(tmp4, tmp7);
    tmp4 = _mm_xor_si128(tmp4, tmp8);
    tmp3 = _mm_xor_si128(tmp3, tmp4);
    tmp6 = _mm_xor_si128(tmp6, tmp3);
    return tmp6;
}

/* ---------- key schedule ---------- */
NI_TARGET static __m128i ni_expand_128(__m128i key, __m128i kg) {
    kg = _mm_shuffle_epi32(kg, 0xff);
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    return _mm_xor_si128(key, kg);
}

NI_TARGET static void ni_assist_256_1(__m128i *t1, __m128i *t2) {
    __m128i t4;
    *t2 = _mm_shuffle_epi32(*t2, 0xff);
    t4 = _mm_slli_si128(*t1, 4);
    *t1 = _mm_xor_si128(*t1, t4);
    t4 = _mm_slli_si128(t4, 4);
    *t1 = _mm_xor_si128(*t1, t4);
    t4 = _mm_slli_si128(t4, 4);
    *t1 = _mm_xor_si128(*t1, t4);
    *t1 = _mm_xor_si128(*t1, *t2);
}

NI_TARGET static void ni_assist_256_2(__m128i *t1, __m128i *t3) {
    __m128i t2, t4;
    t4 = _mm_aeskeygenassist_si128(*t1, 0x00);
    t2 = _mm_shuffle_epi32(t4, 0xaa);
    t4 = _mm_slli_si128(*t3, 4);
    *t3 = _mm_xor_si128(*t3, t4);
    t4 = _mm_slli_si128(t4, 4);
    *t3 = _mm_xor_si128(*t3, t4);
    t4 = _mm_slli_si128(t4, 4);
    *t3 = _mm_xor_si128(*t3, t4);
    *t3 = _mm_xor_si128(*t3, t2);
}

typedef struct {
    __m128i rk[15];
    int rounds;
} AesNiKey;

NI_TARGET static void ni_expand(const unsigned char *key, int keylen, AesNiKey *k) {
    if (keylen == 16) {
        k->rounds = 10;
        k->rk[0] = _mm_loadu_si128((const __m128i *)key);
        k->rk[1] = ni_expand_128(k->rk[0], _mm_aeskeygenassist_si128(k->rk[0], 0x01));
        k->rk[2] = ni_expand_128(k->rk[1], _mm_aeskeygenassist_si128(k->rk[1], 0x02));
        k->rk[3] = ni_expand_128(k->rk[2], _mm_aeskeygenassist_si128(k->rk[2], 0x04));
        k->rk[4] = ni_expand_128(k->rk[3], _mm_aeskeygenassist_si128(k->rk[3], 0x08));
        k->rk[5] = ni_expand_128(k->rk[4], _mm_aeskeygenassist_si128(k->rk[4], 0x10));
        k->rk[6] = ni_expand_128(k->rk[5], _mm_aeskeygenassist_si128(k->rk[5], 0x20));
        k->rk[7] = ni_expand_128(k->rk[6], _mm_aeskeygenassist_si128(k->rk[6], 0x40));
        k->rk[8] = ni_expand_128(k->rk[7], _mm_aeskeygenassist_si128(k->rk[7], 0x80));
        k->rk[9] = ni_expand_128(k->rk[8], _mm_aeskeygenassist_si128(k->rk[8], 0x1b));
        k->rk[10] = ni_expand_128(k->rk[9], _mm_aeskeygenassist_si128(k->rk[9], 0x36));
    } else {
        k->rounds = 14;
        __m128i t1 = _mm_loadu_si128((const __m128i *)key);
        __m128i t3 = _mm_loadu_si128((const __m128i *)(key + 16));
        __m128i t2;
        k->rk[0] = t1;
        k->rk[1] = t3;
        t2 = _mm_aeskeygenassist_si128(t3, 0x01); ni_assist_256_1(&t1, &t2); k->rk[2] = t1;
        ni_assist_256_2(&t1, &t3); k->rk[3] = t3;
        t2 = _mm_aeskeygenassist_si128(t3, 0x02); ni_assist_256_1(&t1, &t2); k->rk[4] = t1;
        ni_assist_256_2(&t1, &t3); k->rk[5] = t3;
        t2 = _mm_aeskeygenassist_si128(t3, 0x04); ni_assist_256_1(&t1, &t2); k->rk[6] = t1;
        ni_assist_256_2(&t1, &t3); k->rk[7] = t3;
        t2 = _mm_aeskeygenassist_si128(t3, 0x08); ni_assist_256_1(&t1, &t2); k->rk[8] = t1;
        ni_assist_256_2(&t1, &t3); k->rk[9] = t3;
        t2 = _mm_aeskeygenassist_si128(t3, 0x10); ni_assist_256_1(&t1, &t2); k->rk[10] = t1;
        ni_assist_256_2(&t1, &t3); k->rk[11] = t3;
        t2 = _mm_aeskeygenassist_si128(t3, 0x20); ni_assist_256_1(&t1, &t2); k->rk[12] = t1;
        ni_assist_256_2(&t1, &t3); k->rk[13] = t3;
        t2 = _mm_aeskeygenassist_si128(t3, 0x40); ni_assist_256_1(&t1, &t2); k->rk[14] = t1;
    }
}

NI_TARGET static __m128i ni_enc_block(const __m128i *rk, int rounds, __m128i b) {
    b = _mm_xor_si128(b, rk[0]);
    for (int r = 1; r < rounds; r++) b = _mm_aesenc_si128(b, rk[r]);
    return _mm_aesenclast_si128(b, rk[rounds]);
}

/* ---------- CTR mode (GCM inc32), 4 blocks in flight ---------- */
NI_TARGET static void ni_ctr_xor(const __m128i *rk, int rounds, const unsigned char nonce[12],
                                 uint32_t ctr, const unsigned char *in, unsigned char *out, size_t len) {
    size_t off = 0;
    unsigned char cbuf[64];
    memcpy(cbuf, nonce, 12);
    memcpy(cbuf + 16, nonce, 12);
    memcpy(cbuf + 32, nonce, 12);
    memcpy(cbuf + 48, nonce, 12);
    while (off + 64 <= len) {
        for (int j = 0; j < 4; j++) {
            uint32_t c = ctr + (uint32_t)j;
            unsigned char *p = cbuf + 16 * j + 12;
            p[0] = (unsigned char)(c >> 24); p[1] = (unsigned char)(c >> 16);
            p[2] = (unsigned char)(c >> 8); p[3] = (unsigned char)c;
        }
        __m128i b0 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(cbuf + 0)), rk[0]);
        __m128i b1 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(cbuf + 16)), rk[0]);
        __m128i b2 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(cbuf + 32)), rk[0]);
        __m128i b3 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(cbuf + 48)), rk[0]);
        for (int r = 1; r < rounds; r++) {
            b0 = _mm_aesenc_si128(b0, rk[r]);
            b1 = _mm_aesenc_si128(b1, rk[r]);
            b2 = _mm_aesenc_si128(b2, rk[r]);
            b3 = _mm_aesenc_si128(b3, rk[r]);
        }
        b0 = _mm_aesenclast_si128(b0, rk[rounds]);
        b1 = _mm_aesenclast_si128(b1, rk[rounds]);
        b2 = _mm_aesenclast_si128(b2, rk[rounds]);
        b3 = _mm_aesenclast_si128(b3, rk[rounds]);
        _mm_storeu_si128((__m128i *)(out + off + 0),
                         _mm_xor_si128(_mm_loadu_si128((const __m128i *)(in + off + 0)), b0));
        _mm_storeu_si128((__m128i *)(out + off + 16),
                         _mm_xor_si128(_mm_loadu_si128((const __m128i *)(in + off + 16)), b1));
        _mm_storeu_si128((__m128i *)(out + off + 32),
                         _mm_xor_si128(_mm_loadu_si128((const __m128i *)(in + off + 32)), b2));
        _mm_storeu_si128((__m128i *)(out + off + 48),
                         _mm_xor_si128(_mm_loadu_si128((const __m128i *)(in + off + 48)), b3));
        ctr += 4;
        off += 64;
    }
    while (off < len) {
        unsigned char cb[16], ks[16];
        memcpy(cb, nonce, 12);
        cb[12] = (unsigned char)(ctr >> 24); cb[13] = (unsigned char)(ctr >> 16);
        cb[14] = (unsigned char)(ctr >> 8); cb[15] = (unsigned char)ctr;
        _mm_storeu_si128((__m128i *)ks,
                         ni_enc_block(rk, rounds, _mm_loadu_si128((const __m128i *)cb)));
        size_t take = len - off < 16 ? len - off : 16;
        for (size_t i = 0; i < take; i++) out[off + i] = (unsigned char)(in[off + i] ^ ks[i]);
        off += take;
        ctr++;
    }
}

/* ---------- GHASH over bytes; state `x` is in reflected form ---------- */
NI_TARGET static __m128i ni_ghash(__m128i x, __m128i h, __m128i h2, __m128i h3, __m128i h4,
                                  const unsigned char *data, size_t len) {
    size_t off = 0;
    while (off + 64 <= len) {
        __m128i b0 = ni_bswap128(_mm_loadu_si128((const __m128i *)(data + off + 0)));
        __m128i b1 = ni_bswap128(_mm_loadu_si128((const __m128i *)(data + off + 16)));
        __m128i b2 = ni_bswap128(_mm_loadu_si128((const __m128i *)(data + off + 32)));
        __m128i b3 = ni_bswap128(_mm_loadu_si128((const __m128i *)(data + off + 48)));
        __m128i t = ni_gfmul(_mm_xor_si128(x, b0), h4);
        t = _mm_xor_si128(t, ni_gfmul(b1, h3));
        t = _mm_xor_si128(t, ni_gfmul(b2, h2));
        t = _mm_xor_si128(t, ni_gfmul(b3, h));
        x = t;
        off += 64;
    }
    while (off + 16 <= len) {
        __m128i b = ni_bswap128(_mm_loadu_si128((const __m128i *)(data + off)));
        x = ni_gfmul(_mm_xor_si128(x, b), h);
        off += 16;
    }
    if (off < len) {
        unsigned char tail[16];
        memset(tail, 0, 16);
        memcpy(tail, data + off, len - off);
        __m128i b = ni_bswap128(_mm_loadu_si128((const __m128i *)tail));
        x = ni_gfmul(_mm_xor_si128(x, b), h);
    }
    return x;
}

static void ni_store_be64(unsigned char *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)(v >> (56 - 8 * i));
}

NI_TARGET static int ni_gcm_encrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                                    const unsigned char *aad, size_t aadlen,
                                    const unsigned char *pt, size_t ptlen, unsigned char *out) {
    AesNiKey k;
    ni_expand(key, keylen, &k);
    __m128i h = ni_bswap128(ni_enc_block(k.rk, k.rounds, _mm_setzero_si128()));
    __m128i h2 = ni_gfmul(h, h);
    __m128i h3 = ni_gfmul(h2, h);
    __m128i h4 = ni_gfmul(h3, h);
    if (ptlen) ni_ctr_xor(k.rk, k.rounds, nonce, 2u, pt, out, ptlen);
    __m128i x = _mm_setzero_si128();
    if (aadlen) x = ni_ghash(x, h, h2, h3, h4, aad, aadlen);
    if (ptlen) x = ni_ghash(x, h, h2, h3, h4, out, ptlen);
    unsigned char lenblk[16], j0[16];
    ni_store_be64(lenblk, (uint64_t)aadlen * 8u);
    ni_store_be64(lenblk + 8, (uint64_t)ptlen * 8u);
    x = ni_gfmul(_mm_xor_si128(x, ni_bswap128(_mm_loadu_si128((const __m128i *)lenblk))), h);
    memcpy(j0, nonce, 12);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    __m128i ej0 = ni_enc_block(k.rk, k.rounds, _mm_loadu_si128((const __m128i *)j0));
    _mm_storeu_si128((__m128i *)(out + ptlen), _mm_xor_si128(ni_bswap128(x), ej0));
    cosmic_secure_zero(&k, sizeof k);
    return 0;
}

NI_TARGET static int ni_gcm_decrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                                    const unsigned char *aad, size_t aadlen,
                                    const unsigned char *ct, size_t ctlen, unsigned char *out) {
    if (ctlen < 16) return -1;
    size_t ptlen = ctlen - 16;
    AesNiKey k;
    ni_expand(key, keylen, &k);
    __m128i h = ni_bswap128(ni_enc_block(k.rk, k.rounds, _mm_setzero_si128()));
    __m128i h2 = ni_gfmul(h, h);
    __m128i h3 = ni_gfmul(h2, h);
    __m128i h4 = ni_gfmul(h3, h);
    __m128i x = _mm_setzero_si128();
    if (aadlen) x = ni_ghash(x, h, h2, h3, h4, aad, aadlen);
    if (ptlen) x = ni_ghash(x, h, h2, h3, h4, ct, ptlen);
    unsigned char lenblk[16], j0[16], tagb[16];
    ni_store_be64(lenblk, (uint64_t)aadlen * 8u);
    ni_store_be64(lenblk + 8, (uint64_t)ptlen * 8u);
    x = ni_gfmul(_mm_xor_si128(x, ni_bswap128(_mm_loadu_si128((const __m128i *)lenblk))), h);
    memcpy(j0, nonce, 12);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    __m128i ej0 = ni_enc_block(k.rk, k.rounds, _mm_loadu_si128((const __m128i *)j0));
    _mm_storeu_si128((__m128i *)tagb, _mm_xor_si128(ni_bswap128(x), ej0));
    int ok = cosmic_ct_equal(tagb, ct + ptlen, 16);
    if (ok && ptlen) ni_ctr_xor(k.rk, k.rounds, nonce, 2u, ct, out, ptlen);
    cosmic_secure_zero(&k, sizeof k);
    return ok ? 0 : -1;
}

int cosmic_aesni_gcm_encrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                             const unsigned char *aad, size_t aadlen,
                             const unsigned char *pt, size_t ptlen, unsigned char *out) {
    if (keylen != 16 && keylen != 32) return -1;
    return ni_gcm_encrypt(key, keylen, nonce, aad, aadlen, pt, ptlen, out);
}

int cosmic_aesni_gcm_decrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                             const unsigned char *aad, size_t aadlen,
                             const unsigned char *ct, size_t ctlen, unsigned char *out) {
    if (keylen != 16 && keylen != 32) return -1;
    return ni_gcm_decrypt(key, keylen, nonce, aad, aadlen, ct, ctlen, out);
}

#else /* !COSMIC_X86_AESNI */

int cosmic_aesni_gcm_encrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                             const unsigned char *aad, size_t aadlen,
                             const unsigned char *pt, size_t ptlen, unsigned char *out) {
    (void)key; (void)keylen; (void)nonce; (void)aad; (void)aadlen; (void)pt; (void)ptlen; (void)out;
    return -1;
}

int cosmic_aesni_gcm_decrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                             const unsigned char *aad, size_t aadlen,
                             const unsigned char *ct, size_t ctlen, unsigned char *out) {
    (void)key; (void)keylen; (void)nonce; (void)aad; (void)aadlen; (void)ct; (void)ctlen; (void)out;
    return -1;
}

#endif
