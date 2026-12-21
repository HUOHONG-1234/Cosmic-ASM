/* Constant-time helpers and secure wiping (v13). */
#include "crypto.h"

void cosmic_secure_zero(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

int cosmic_ct_equal(const unsigned char *a, const unsigned char *b, size_t n) {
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
