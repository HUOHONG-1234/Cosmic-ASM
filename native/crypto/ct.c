/* Constant-time helpers and secure wiping (v13; v23 AVX2 fast paths). */
#include "crypto.h"
#include "../arch/cpu.h"

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define COSMIC_X86_CT 1
#include <immintrin.h>
#else
#define COSMIC_X86_CT 0
#endif

#if COSMIC_X86_CT
#if defined(__GNUC__) || defined(__clang__)
#define CT_AVX2 __attribute__((target("avx2")))
#else
#define CT_AVX2
#endif

CT_AVX2 static int ct_equal_avx2(const unsigned char *a, const unsigned char *b, size_t n) {
    size_t i = 0;
    __m256i acc = _mm256_setzero_si256();
    for (; i + 32 <= n; i += 32) {
        __m256i x = _mm256_xor_si256(_mm256_loadu_si256((const __m256i *)(a + i)),
                                     _mm256_loadu_si256((const __m256i *)(b + i)));
        acc = _mm256_or_si256(acc, x);
    }
    uint32_t diff = _mm256_testz_si256(acc, acc) ? 0u : 1u;
    for (; i < n; i++) diff |= (uint32_t)(a[i] ^ b[i]);
    return (int)((diff - 1u) >> 31);
}

CT_AVX2 static void secure_zero_avx2(void *p, size_t n) {
    unsigned char *q = (unsigned char *)p;
    size_t i = 0;
    __m256i z = _mm256_setzero_si256();
    for (; i + 32 <= n; i += 32) _mm256_storeu_si256((__m256i *)(q + i), z);
    for (; i < n; i++) q[i] = 0;
#if defined(__GNUC__) || defined(__clang__)
    __asm__ __volatile__("" : : "r"(p) : "memory");
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#endif
}

static int ct_has_avx2(void) {
    return (cosmic_cpu_detect()->caps & CPU_CAP_AVX2) != 0;
}
#endif

void cosmic_secure_zero(void *p, size_t n) {
#if COSMIC_X86_CT
    if (n >= 64 && ct_has_avx2()) {
        secure_zero_avx2(p, n);
        return;
    }
#endif
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

int cosmic_ct_equal(const unsigned char *a, const unsigned char *b, size_t n) {
#if COSMIC_X86_CT
    if (n >= 32 && ct_has_avx2()) return ct_equal_avx2(a, b, n);
#endif
    uint32_t diff = 0;
    for (size_t i = 0; i < n; i++) diff |= (uint32_t)(a[i] ^ b[i]);
    return (int)((diff - 1u) >> 31);
}

int cosmic_ct_equal_bytes(const unsigned char *a, size_t alen,
                          const unsigned char *b, size_t blen) {
    /* Length is treated as public (it is visible from the object headers). */
    if (alen != blen) return 0;
    return cosmic_ct_equal(a, b, alen);
}

int cosmic_ct_compare(const unsigned char *a, const unsigned char *b, size_t n) {
    uint32_t lt = 0, gt = 0, eq = 1;
    for (size_t i = 0; i < n; i++) {
        uint32_t x = a[i], y = b[i];
        uint32_t lt_i = (x - y) >> 31;
        uint32_t gt_i = (y - x) >> 31;
        lt |= eq & lt_i;
        gt |= eq & gt_i;
        eq &= 1u - (lt_i | gt_i);
    }
    return (int)gt - (int)lt;
}

int64_t cosmic_ct_select(int64_t cond, int64_t a, int64_t b) {
    uint64_t nz = (uint64_t)cond;
    uint64_t bit = (nz | (0u - nz)) >> 63;
    uint64_t mask = 0u - bit;
    return (int64_t)(((uint64_t)a & mask) | ((uint64_t)b & ~mask));
}
