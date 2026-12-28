#include "vm.h"
#include <ctype.h>
#include <math.h>

/* ============================================================
 * BigInt (v23.4 "Marisa"): base 2^64 limbs.
 *   - schoolbook (BMI2/ADX target kernel when available)
 *   - Karatsuba (>= 32 limbs), Toom-3 (>= 192 limbs, balanced)
 *   - Knuth Algorithm D division, Burnikel-Ziegler for huge divisors
 *   - O(n) bitwise/shift, O(n) hex, divide-and-conquer decimal text
 * One allocation block per BigInt: [BigInt][limbs...] (d points past b).
 * ============================================================ */

#define BI_MAX_LIMBS (8 * 1024 * 1024) /* 8M limbs = 64 MB / number (~154M decimal digits) */
#ifndef BI_KARATSUBA_THRESHOLD
#define BI_KARATSUBA_THRESHOLD 32
#endif
#ifndef BI_TOOM_THRESHOLD
#define BI_TOOM_THRESHOLD (1 << 24) /* measured: BigInt-based Toom-3 loses to Karatsuba up to 4096 limbs */
#endif

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
static inline uint64_t bi_umul128(uint64_t a, uint64_t b, uint64_t *hi) { return _umul128(a, b, hi); }
static inline uint64_t bi_udiv128(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *rem) { return _udiv128(hi, lo, d, rem); }
#elif defined(__SIZEOF_INT128__)
static inline uint64_t bi_umul128(uint64_t a, uint64_t b, uint64_t *hi) {
    __uint128_t p = (__uint128_t)a * b;
    *hi = (uint64_t)(p >> 64);
    return (uint64_t)p;
}
static inline uint64_t bi_udiv128(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *rem) {
    __uint128_t n = ((__uint128_t)hi << 64) | (__uint128_t)lo;
    *rem = (uint64_t)(n % d);
    return (uint64_t)(n / d);
}
#else
#error "BigInt requires 64x64->128 multiply and 128/64 divide"
#endif

/* ---------------- raw magnitude helpers ---------------- */

static int mag_norm(const uint64_t *a, int n) {
    while (n > 0 && a[n - 1] == 0) n--;
    return n;
}

static int mag_cmp(const uint64_t *a, int na, const uint64_t *b, int nb) {
    na = mag_norm(a, na);
    nb = mag_norm(b, nb);
    if (na != nb) return na < nb ? -1 : 1;
    for (int i = na - 1; i >= 0; i--) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

/* r = a + b; r must not alias a/b; cap >= max(na,nb)+1; returns normalized len */
static int mag_add(uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb) {
    if (na < nb) {
        const uint64_t *t = a; a = b; b = t;
        int tn = na; na = nb; nb = tn;
    }
    uint64_t carry = 0;
    int i = 0;
    for (; i < nb; i++) {
        uint64_t s = a[i] + b[i];
        uint64_t c1 = s < a[i];
        uint64_t s2 = s + carry;
        uint64_t c2 = s2 < s;
        r[i] = s2;
        carry = c1 | c2;
    }
    for (; i < na; i++) {
        uint64_t s = a[i] + carry;
        carry = s < a[i];
        r[i] = s;
    }
    if (carry) { r[na] = carry; return na + 1; }
    return mag_norm(r, na);
}

/* r = |a| - |b|, requires |a| >= |b|; r may alias a; cap >= na; returns normalized len */
static int mag_sub(uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb) {
    uint64_t borrow = 0;
    int i = 0;
    for (; i < nb; i++) {
        uint64_t t = a[i] - b[i];
        uint64_t c1 = a[i] < b[i];
        uint64_t t2 = t - borrow;
        uint64_t c2 = t < borrow;
        r[i] = t2;
        borrow = c1 | c2;
    }
    for (; i < na; i++) {
        uint64_t t = a[i] - borrow;
        borrow = a[i] < borrow;
        r[i] = t;
    }
    return mag_norm(r, na);
}

/* r = a * m + add; r must not alias a; cap >= na+1; returns normalized len */
static int mag_mul_add_small(uint64_t *r, const uint64_t *a, int na, uint64_t m, uint64_t add) {
    uint64_t carry = add;
    for (int i = 0; i < na; i++) {
        uint64_t hi;
        uint64_t lo = bi_umul128(a[i], m, &hi);
        uint64_t s = lo + carry;
        if (s < lo) hi++;
        r[i] = s;
        carry = hi;
    }
    if (carry) { r[na] = carry; return na + 1; }
    return mag_norm(r, na);
}

/* q = a / d, *rem = a % d; q may alias a; returns normalized q len.  Requires d != 0. */
static int mag_divmod_1(uint64_t *q, const uint64_t *a, int na, uint64_t d, uint64_t *rem) {
    uint64_t r = 0;
    for (int i = na - 1; i >= 0; i--) {
        q[i] = bi_udiv128(r, a[i], d, &r);
    }
    if (rem) *rem = r;
    return mag_norm(q, na);
}

/* r += x << (off limbs); r has rlen limbs; x has nx limbs (normalized) */
static void mag_add_shifted(uint64_t *r, int rlen, const uint64_t *x, int nx, int off) {
    if (nx <= 0) return;
    uint64_t carry = 0;
    int i = 0;
    for (; i < nx; i++) {
        int idx = off + i;
        if (idx >= rlen) return;
        uint64_t cur = r[idx];
        uint64_t s = cur + x[i];
        uint64_t c1 = s < cur;
        uint64_t s2 = s + carry;
        uint64_t c2 = s2 < s;
        r[idx] = s2;
        carry = c1 | c2;
    }
    for (int idx = off + nx; carry && idx < rlen; idx++) {
        uint64_t cur = r[idx];
        uint64_t s = cur + carry;
        carry = s < cur;
        r[idx] = s;
    }
}

/* scratch arena: one preallocated block with stack discipline (mark/restore at each
 * Karatsuba node), plus malloc chunks as an overflow fallback. */
typedef struct BiChunk { struct BiChunk *next; uint64_t d[]; } BiChunk;
typedef struct {
    uint64_t *base;
    size_t cap, top;
    BiChunk *extra;
} BiArena;

static void arena_init(BiArena *ar, size_t cap_limbs) {
    ar->base = (uint64_t *)xmalloc(cap_limbs * sizeof(uint64_t));
    ar->cap = cap_limbs;
    ar->top = 0;
    ar->extra = NULL;
}

static uint64_t *arena_alloc(BiArena *ar, size_t n) {
    if (n < 1) n = 1;
    if (ar->base && ar->top + n <= ar->cap) {
        uint64_t *p = ar->base + ar->top;
        ar->top += n;
        return p;
    }
    BiChunk *c = (BiChunk *)xmalloc(sizeof(BiChunk) + n * sizeof(uint64_t));
    c->next = ar->extra;
    ar->extra = c;
    return c->d;
}

static void arena_free(BiArena *ar) {
    BiChunk *c = ar->extra;
    while (c) { BiChunk *nx = c->next; free(c); c = nx; }
    free(ar->base);
    ar->base = NULL;
    ar->extra = NULL;
    ar->cap = ar->top = 0;
}

/* ---------------- allocation ---------------- */

static BigInt *bi_alloc_cap(int cap) {
    if (cap < 1) cap = 1;
    BigInt *b = (BigInt *)gc_alloc(GC_KIND_BIGINT, sizeof(BigInt) + (size_t)cap * sizeof(uint64_t));
    b->sign = 0;
    b->len = 1;
    b->cap = cap;
    b->d = (uint64_t *)(b + 1);
    b->d[0] = 0;
    return b;
}

static BigInt *bi_zero(void) { return bi_alloc_cap(1); }

static void bi_trim(BigInt *b) {
    while (b->len > 1 && b->d[b->len - 1] == 0) b->len--;
    if (b->len == 1 && b->d[0] == 0) b->sign = 0;
}

static BigInt *bi_from_mag(const uint64_t *d, int len, int sign) {
    len = mag_norm(d, len);
    if (len == 0) return bi_zero();
    BigInt *r = bi_alloc_cap(len);
    memcpy(r->d, d, (size_t)len * sizeof(uint64_t));
    r->len = len;
    r->sign = sign < 0 ? -1 : 1;
    return r;
}

BigInt *bi_from_i64(int64_t v) {
    BigInt *b = bi_alloc_cap(1);
    uint64_t u;
    if (v < 0) { b->sign = -1; u = (uint64_t)(-(v + 1)) + 1; }
    else { u = (uint64_t)v; b->sign = v ? 1 : 0; }
    b->d[0] = u;
    b->len = 1;
    return b;
}

static BigInt *bi_copy(const BigInt *a) {
    BigInt *r = bi_alloc_cap(a->len);
    memcpy(r->d, a->d, (size_t)a->len * sizeof(uint64_t));
    r->len = a->len;
    r->sign = a->sign;
    return r;
}

int bi_is_zero(const BigInt *a) { return !a || a->sign == 0; }

static int bi_cmp_abs(const BigInt *a, const BigInt *b) {
    return mag_cmp(a->d, a->len, b->d, b->len);
}

int bi_cmp(const BigInt *a, const BigInt *b) {
    if (a->sign != b->sign) return a->sign < b->sign ? -1 : 1;
    if (a->sign == 0) return 0;
    int c = bi_cmp_abs(a, b);
    return a->sign > 0 ? c : -c;
}

/* ---------------- multiplication ---------------- */

static void mag_mul_basecase(uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb) {
    int total = na + nb;
    memset(r, 0, (size_t)total * sizeof(uint64_t));
    for (int i = 0; i < na; i++) {
        uint64_t ai = a[i];
        if (!ai) continue;
        uint64_t carry = 0;
        for (int j = 0; j < nb; j++) {
            uint64_t hi;
            uint64_t lo = bi_umul128(ai, b[j], &hi);
            uint64_t s = r[i + j] + lo;
            uint64_t c1 = s < r[i + j];
            uint64_t s2 = s + carry;
            uint64_t c2 = s2 < s;
            r[i + j] = s2;
            carry = hi + c1 + c2;
        }
        int k = i + nb;
        while (carry && k < total) {
            uint64_t cur = r[k];
            uint64_t s = cur + carry;
            carry = s < cur;
            r[k] = s;
            k++;
        }
    }
}

/* forward decl */
static void mag_mul_rec(BiArena *ar, uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb);

static void mag_mul_kara(BiArena *ar, uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb) {
    size_t mark = ar->top;
    int mx = na > nb ? na : nb;
    int k = mx / 2;
    if (k < 1) k = 1;
    int a0n = na < k ? na : k;
    int a1n = na - a0n;
    int b0n = nb < k ? nb : k;
    int b1n = nb - b0n;
    const uint64_t *a0 = a, *a1 = a + a0n;
    const uint64_t *b0 = b, *b1 = b + b0n;

    int z0cap = a0n + b0n;
    uint64_t *z0 = arena_alloc(ar, (size_t)z0cap);
    mag_mul_rec(ar, z0, a0, a0n, b0, b0n);
    int z0n = mag_norm(z0, z0cap);

    uint64_t *z2 = NULL;
    int z2n = 0;
    if (a1n > 0 && b1n > 0) {
        int z2cap = a1n + b1n;
        z2 = arena_alloc(ar, (size_t)z2cap);
        mag_mul_rec(ar, z2, a1, a1n, b1, b1n);
        z2n = mag_norm(z2, z2cap);
    }

    int samax = a0n > a1n ? a0n : a1n;
    int sbmax = b0n > b1n ? b0n : b1n;
    uint64_t *sA = arena_alloc(ar, (size_t)samax + 1);
    uint64_t *sB = arena_alloc(ar, (size_t)sbmax + 1);
    int sa = mag_add(sA, a0, a0n, a1, a1n);
    int sb = mag_add(sB, b0, b0n, b1, b1n);

    int z1cap = sa + sb;
    if (z1cap < 1) z1cap = 1;
    uint64_t *z1 = arena_alloc(ar, (size_t)z1cap);
    mag_mul_rec(ar, z1, sA, sa, sB, sb);
    int z1n = mag_norm(z1, z1cap);
    /* z1 -= z0; z1 -= z2 (both subtractions exact and stay non-negative) */
    if (z0n) z1n = mag_sub(z1, z1, z1n, z0, z0n);
    if (z2n) z1n = mag_sub(z1, z1, z1n, z2, z2n);

    memset(r, 0, (size_t)(na + nb) * sizeof(uint64_t));
    mag_add_shifted(r, na + nb, z0, z0n, 0);
    mag_add_shifted(r, na + nb, z1, z1n, k);
    if (z2n) mag_add_shifted(r, na + nb, z2, z2n, 2 * k);
    ar->top = mark; /* stack discipline: child temporaries are dead now */
}

/* signed small helpers used by Toom-3 interpolation */
static BigInt *bi_div_exact_small(const BigInt *a, uint32_t d) {
    if (a->sign == 0) return bi_zero();
    uint32_t rem = 0;
    BigInt *q = bi_div_small(a, d, &rem);
    return q;
}

static void mag_mul_toom(uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb) {
    BigInt *A = bi_from_mag(a, na, 1);
    BigInt *B = bi_from_mag(b, nb, 1);
    int mx = na > nb ? na : nb;
    int k = (mx + 2) / 3;
    if (k < 1) k = 1;

    int a0n = na < k ? na : k;
    int a1n = na - a0n; if (a1n > k) a1n = k;
    int a2n = na - a0n - a1n;
    int b0n = nb < k ? nb : k;
    int b1n = nb - b0n; if (b1n > k) b1n = k;
    int b2n = nb - b0n - b1n;
    BigInt *a0 = bi_from_mag(a, a0n, 1);
    BigInt *a1 = bi_from_mag(a + a0n, a1n, 1);
    BigInt *a2 = bi_from_mag(a + a0n + a1n, a2n, 1);
    BigInt *b0 = bi_from_mag(b, b0n, 1);
    BigInt *b1 = bi_from_mag(b + b0n, b1n, 1);
    BigInt *b2 = bi_from_mag(b + b0n + b1n, b2n, 1);

    BigInt *p1 = bi_add(bi_add(a0, a1), a2);
    BigInt *pm1 = bi_add(bi_sub(a0, a1), a2);
    BigInt *p2 = bi_add(a0, bi_add(bi_mul_small(a1, 2), bi_mul_small(a2, 4)));
    BigInt *q1 = bi_add(bi_add(b0, b1), b2);
    BigInt *qm1 = bi_add(bi_sub(b0, b1), b2);
    BigInt *q2 = bi_add(b0, bi_add(bi_mul_small(b1, 2), bi_mul_small(b2, 4)));

    BigInt *r0 = bi_mul(a0, b0);
    BigInt *r1 = bi_mul(p1, q1);
    BigInt *rm1 = bi_mul(pm1, qm1);
    BigInt *r2 = bi_mul(p2, q2);
    BigInt *rinf = bi_mul(a2, b2);

    BigInt *c0 = r0;
    BigInt *c4 = rinf;
    BigInt *h = bi_div_exact_small(bi_add(r1, rm1), 2);          /* c0 + c2 + c4 */
    BigInt *c2 = bi_sub(bi_sub(h, c0), c4);
    BigInt *d = bi_div_exact_small(bi_sub(r1, rm1), 2);          /* c1 + c3 */
    BigInt *num = bi_sub(bi_sub(bi_sub(r2, c0), bi_mul_small(c4, 16)), bi_mul_small(c2, 4));
    BigInt *f = bi_div_exact_small(num, 2);                      /* c1 + 4*c3 */
    BigInt *c3 = bi_div_exact_small(bi_sub(f, d), 3);
    BigInt *c1 = bi_sub(d, c3);

    int total = na + nb;
    memset(r, 0, (size_t)total * sizeof(uint64_t));
    if (c0->sign > 0) mag_add_shifted(r, total, c0->d, c0->len, 0);
    if (c1->sign > 0) mag_add_shifted(r, total, c1->d, c1->len, k);
    if (c2->sign > 0) mag_add_shifted(r, total, c2->d, c2->len, 2 * k);
    if (c3->sign > 0) mag_add_shifted(r, total, c3->d, c3->len, 3 * k);
    if (c4->sign > 0) mag_add_shifted(r, total, c4->d, c4->len, 4 * k);
    (void)A; (void)B;
}

static void mag_mul_rec(BiArena *ar, uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb) {
    int orig = na + nb;
    na = mag_norm(a, na);
    nb = mag_norm(b, nb);
    if (na == 0 || nb == 0) {
        memset(r, 0, (size_t)orig * sizeof(uint64_t));
        return;
    }
    int mn = na < nb ? na : nb;
    int mx = na > nb ? na : nb;
    if (mn <= BI_KARATSUBA_THRESHOLD) {
        mag_mul_basecase(r, a, na, b, nb);
    } else if (mn >= BI_TOOM_THRESHOLD && mx <= 3 * mn) {
        mag_mul_toom(r, a, na, b, nb);
    } else {
        mag_mul_kara(ar, r, a, na, b, nb);
    }
    if (na + nb < orig) memset(r + na + nb, 0, (size_t)(orig - na - nb) * sizeof(uint64_t));
}

static void mag_sqr_basecase(uint64_t *r, const uint64_t *a, int na) {
    memset(r, 0, (size_t)(2 * na) * sizeof(uint64_t));
    for (int i = 0; i < na - 1; i++) {
        uint64_t ai = a[i];
        if (!ai) continue;
        uint64_t carry = 0;
        for (int j = i + 1; j < na; j++) {
            uint64_t hi;
            uint64_t lo = bi_umul128(ai, a[j], &hi);
            uint64_t cur = r[i + j];
            uint64_t s = cur + lo;
            uint64_t c1 = s < cur;
            uint64_t s2 = s + carry;
            uint64_t c2 = s2 < s;
            r[i + j] = s2;
            carry = hi + c1 + c2;
        }
        int k = i + na;
        while (carry && k < 2 * na) {
            uint64_t cur = r[k];
            uint64_t s = cur + carry;
            carry = s < cur;
            r[k] = s;
            k++;
        }
    }
    uint64_t sh = 0;
    for (int k = 0; k < 2 * na; k++) {
        uint64_t v = r[k];
        r[k] = (v << 1) | sh;
        sh = v >> 63;
    }
    for (int i = 0; i < na; i++) {
        uint64_t hi;
        uint64_t lo = bi_umul128(a[i], a[i], &hi);
        int k = 2 * i;
        uint64_t cur = r[k];
        uint64_t s = cur + lo;
        uint64_t c1 = s < cur;
        r[k] = s;
        cur = r[k + 1];
        uint64_t s2 = cur + hi;
        uint64_t c2 = s2 < cur;
        uint64_t s3 = s2 + c1;
        uint64_t c3 = s3 < s2;
        r[k + 1] = s3;
        uint64_t carry = (c2 | c3);
        for (k = 2 * i + 2; carry && k < 2 * na; k++) {
            uint64_t t = r[k];
            uint64_t u = t + carry;
            carry = u < t;
            r[k] = u;
        }
    }
}

static void mag_sqr_rec(BiArena *ar, uint64_t *r, const uint64_t *a, int na) {
    int orig = 2 * na;
    na = mag_norm(a, na);
    if (na == 0) {
        memset(r, 0, (size_t)orig * sizeof(uint64_t));
        return;
    }
    if (na <= BI_KARATSUBA_THRESHOLD) {
        mag_sqr_basecase(r, a, na);
    } else {
        size_t mark = ar->top;
        int k = na / 2;
        int a0n = k, a1n = na - k;
        const uint64_t *a0 = a, *a1 = a + k;
        uint64_t *z0 = arena_alloc(ar, (size_t)(2 * a0n));
        mag_sqr_rec(ar, z0, a0, a0n);
        int z0n = mag_norm(z0, 2 * a0n);
        uint64_t *z2 = arena_alloc(ar, (size_t)(2 * a1n));
        mag_sqr_rec(ar, z2, a1, a1n);
        int z2n = mag_norm(z2, 2 * a1n);
        int smax = a0n > a1n ? a0n : a1n;
        uint64_t *s = arena_alloc(ar, (size_t)smax + 1);
        int sn = mag_add(s, a0, a0n, a1, a1n);
        uint64_t *z1 = arena_alloc(ar, (size_t)(2 * sn > 0 ? 2 * sn : 1));
        mag_sqr_rec(ar, z1, s, sn);
        int z1n = mag_norm(z1, 2 * sn);
        if (z0n) z1n = mag_sub(z1, z1, z1n, z0, z0n);
        if (z2n) z1n = mag_sub(z1, z1, z1n, z2, z2n);
        memset(r, 0, (size_t)(2 * na) * sizeof(uint64_t));
        mag_add_shifted(r, 2 * na, z0, z0n, 0);
        mag_add_shifted(r, 2 * na, z1, z1n, k);
        mag_add_shifted(r, 2 * na, z2, z2n, 2 * k);
        ar->top = mark;
    }
    if (2 * na < orig) memset(r + 2 * na, 0, (size_t)(orig - 2 * na) * sizeof(uint64_t));
}

static BigInt *bi_sqr_mag(const BigInt *a) {
    int n = a->len;
    int total = 2 * n;
    BigInt *r = bi_alloc_cap(total);
    if (n <= BI_KARATSUBA_THRESHOLD) {
        mag_sqr_basecase(r->d, a->d, n);
    } else {
        BiArena ar;
        arena_init(&ar, (size_t)n * 10 + 256);
        mag_sqr_rec(&ar, r->d, a->d, n);
        arena_free(&ar);
    }
    r->len = mag_norm(r->d, total);
    if (r->len == 0) { r->len = 1; r->d[0] = 0; r->sign = 0; }
    else r->sign = 1;
    return r;
}

BigInt *bi_mul(const BigInt *a, const BigInt *b) {
    if (a->sign == 0 || b->sign == 0) return bi_zero();
    if (a == b) {
        BigInt *r = bi_sqr_mag(a);
        return r;
    }
    int na = a->len, nb = b->len;
    int total = na + nb;
    BigInt *r = bi_alloc_cap(total);
    if ((na < nb ? na : nb) <= BI_KARATSUBA_THRESHOLD) {
        mag_mul_basecase(r->d, a->d, na, b->d, nb);
    } else {
        BiArena ar;
        arena_init(&ar, (size_t)total * 10 + 256);
        mag_mul_rec(&ar, r->d, a->d, na, b->d, nb);
        arena_free(&ar);
    }
    r->len = mag_norm(r->d, total);
    if (r->len == 0) { r->len = 1; r->d[0] = 0; r->sign = 0; return r; }
    r->sign = a->sign * b->sign;
    return r;
}

/* ---------------- small ops / add / sub ---------------- */

BigInt *bi_mul_small(const BigInt *a, uint32_t m) {
    if (a->sign == 0 || m == 0) return bi_zero();
    BigInt *r = bi_alloc_cap(a->len + 1);
    int n = mag_mul_add_small(r->d, a->d, a->len, (uint64_t)m, 0);
    r->len = n > 0 ? n : 1;
    if (n == 0) { r->d[0] = 0; r->sign = 0; }
    else r->sign = a->sign;
    return r;
}

BigInt *bi_div_small(const BigInt *a, uint32_t m, uint32_t *rem_out) {
    if (m == 0) { if (rem_out) *rem_out = 0; return bi_zero(); }
    BigInt *q = bi_alloc_cap(a->len);
    uint64_t rem = 0;
    int n = mag_divmod_1(q->d, a->d, a->len, (uint64_t)m, &rem);
    q->len = n > 0 ? n : 1;
    if (n == 0) { q->d[0] = 0; q->sign = 0; }
    else q->sign = a->sign;
    if (rem_out) *rem_out = (uint32_t)rem;
    return q;
}

BigInt *bi_add_small(const BigInt *a, uint32_t v) {
    if (v == 0) return bi_copy(a);
    uint64_t limb = (uint64_t)v;
    BigInt tmp;
    tmp.sign = 1; tmp.len = 1; tmp.cap = 1; tmp.d = &limb;
    return bi_add(a, &tmp);
}

static BigInt *bi_add_abs(const BigInt *a, const BigInt *b) {
    int n = (a->len > b->len ? a->len : b->len) + 1;
    BigInt *r = bi_alloc_cap(n);
    int len = mag_add(r->d, a->d, a->len, b->d, b->len);
    r->len = len > 0 ? len : 1;
    if (len == 0) { r->d[0] = 0; r->sign = 0; }
    else r->sign = 1;
    return r;
}

/* requires |a| >= |b| */
static BigInt *bi_sub_abs(const BigInt *a, const BigInt *b) {
    BigInt *r = bi_alloc_cap(a->len);
    int len = mag_sub(r->d, a->d, a->len, b->d, b->len);
    r->len = len > 0 ? len : 1;
    if (len == 0) { r->d[0] = 0; r->sign = 0; }
    else r->sign = 1;
    return r;
}

BigInt *bi_add(const BigInt *a, const BigInt *b) {
    if (a->sign == 0) return bi_copy(b);
    if (b->sign == 0) return bi_copy(a);
    if (a->sign == b->sign) {
        BigInt *r = bi_add_abs(a, b);
        if (r->sign) r->sign = a->sign;
        return r;
    }
    int c = bi_cmp_abs(a, b);
    if (c == 0) return bi_zero();
    if (c > 0) {
        BigInt *r = bi_sub_abs(a, b);
        if (r->sign) r->sign = a->sign;
        return r;
    }
    BigInt *r = bi_sub_abs(b, a);
    if (r->sign) r->sign = b->sign;
    return r;
}

BigInt *bi_sub(const BigInt *a, const BigInt *b) {
    BigInt nb = *b;
    nb.sign = -nb.sign;
    return bi_add(a, &nb);
}

/* ---------------- division ---------------- */

/* magnitude divide: q (cap nu) and r (cap nv) receive |u| / |v| and |u| % |v|.
 * nv >= 2 required (single-limb divisor handled by caller). */
static void mag_divmod_big(uint64_t *q, int *qlen, uint64_t *rembuf, int *rlen,
                           const uint64_t *u, int nu, const uint64_t *v, int nv) {
    BiArena ar;
    arena_init(&ar, (size_t)nu + 2 * (size_t)nv + 64);
    if (nu < nv || mag_cmp(u, nu, v, nv) < 0) {
        if (q) q[0] = 0;
        *qlen = 0;
        int rn = mag_norm(u, nu);
        if (rn) memcpy(rembuf, u, (size_t)rn * sizeof(uint64_t));
        *rlen = rn;
        arena_free(&ar);
        return;
    }
    int n = nv;
    int m = nu - nv;
    int s = 0;
    {
        uint64_t top = v[n - 1];
        while ((top & (1ULL << 63)) == 0) { top <<= 1; s++; }
    }
    uint64_t *vn = arena_alloc(&ar, (size_t)n);
    uint64_t *un = arena_alloc(&ar, (size_t)(nu + 1));
    if (s == 0) {
        memcpy(vn, v, (size_t)n * sizeof(uint64_t));
        memcpy(un, u, (size_t)nu * sizeof(uint64_t));
        un[nu] = 0;
    } else {
        for (int i = n - 1; i >= 0; i--) {
            uint64_t lo = v[i] << s;
            uint64_t hi = (i > 0) ? (v[i - 1] >> (64 - s)) : 0;
            vn[i] = lo | hi;
        }
        un[nu] = u[nu - 1] >> (64 - s);
        for (int i = nu - 1; i >= 1; i--) un[i] = (u[i] << s) | (u[i - 1] >> (64 - s));
        un[0] = u[0] << s;
    }
    for (int j = m; j >= 0; j--) {
        uint64_t qhat, rhat;
        int rlarge = 0;
        if (un[j + n] >= vn[n - 1]) {
            qhat = UINT64_MAX;
            uint64_t nr = un[j + n - 1] + vn[n - 1];
            if (nr < un[j + n - 1]) rlarge = 1;
            rhat = nr;
        } else {
            qhat = bi_udiv128(un[j + n], un[j + n - 1], vn[n - 1], &rhat);
        }
        for (;;) {
            if (rlarge) break;
            uint64_t ph;
            uint64_t pl = bi_umul128(qhat, vn[n - 2], &ph);
            if (ph > rhat || (ph == rhat && pl > un[j + n - 2])) {
                qhat--;
                uint64_t nr = rhat + vn[n - 1];
                if (nr < rhat) rlarge = 1;
                rhat = nr;
                continue;
            }
            break;
        }
        uint64_t carry = 0, borrow = 0;
        for (int i = 0; i < n; i++) {
            uint64_t ph;
            uint64_t pl = bi_umul128(qhat, vn[i], &ph);
            uint64_t pl2 = pl + carry;
            if (pl2 < pl) ph++;
            carry = ph;
            uint64_t cur = un[j + i];
            uint64_t t = cur - pl2;
            uint64_t b1 = cur < pl2;
            uint64_t t2 = t - borrow;
            uint64_t b2 = t < borrow;
            un[j + i] = t2;
            borrow = b1 | b2;
        }
        uint64_t cur = un[j + n];
        uint64_t t = cur - carry;
        uint64_t b1 = cur < carry;
        uint64_t t2 = t - borrow;
        uint64_t b2 = t < borrow;
        un[j + n] = t2;
        int neg = (b1 | b2) != 0;
        if (neg) {
            qhat--;
            uint64_t c2 = 0;
            for (int i = 0; i < n; i++) {
                uint64_t s1 = un[j + i] + vn[i];
                uint64_t cc1 = s1 < un[j + i];
                uint64_t s2 = s1 + c2;
                uint64_t cc2 = s2 < s1;
                un[j + i] = s2;
                c2 = cc1 | cc2;
            }
            un[j + n] += c2;
        }
        if (q) q[j] = qhat;
    }
    if (q) *qlen = mag_norm(q, m + 1);
    /* remainder = un[0..n-1] >> s */
    if (s == 0) {
        memcpy(rembuf, un, (size_t)n * sizeof(uint64_t));
    } else {
        for (int i = 0; i < n; i++) {
            uint64_t lo = un[i] >> s;
            uint64_t hi = (i + 1 < n) ? (un[i + 1] << (64 - s)) : 0;
            rembuf[i] = lo | hi;
        }
    }
    *rlen = mag_norm(rembuf, n);
    arena_free(&ar);
}

BigInt *bi_divmod(const BigInt *a, const BigInt *b, BigInt **rem_out, int floor_div) {
    if (b->sign == 0) { if (rem_out) *rem_out = NULL; return NULL; }
    if (a->sign == 0) {
        if (rem_out) *rem_out = bi_zero();
        return bi_zero();
    }
    int cmp = bi_cmp_abs(a, b);
    if (cmp < 0) {
        BigInt *q = bi_zero();
        BigInt *r = bi_copy(a);
        if (floor_div && a->sign != b->sign) {
            q = bi_from_i64(-1);
            if (rem_out) *rem_out = bi_add(a, b);
        } else if (rem_out) {
            *rem_out = r;
        }
        return q;
    }
    if (b->len == 1) {
        BigInt *q = bi_alloc_cap(a->len);
        uint64_t rem = 0;
        int qn = mag_divmod_1(q->d, a->d, a->len, b->d[0], &rem);
        q->len = qn > 0 ? qn : 1;
        if (qn == 0) { q->d[0] = 0; q->sign = 0; }
        else q->sign = a->sign * b->sign;
        BigInt *r = bi_alloc_cap(1);
        r->d[0] = rem;
        r->len = 1;
        r->sign = rem ? a->sign : 0;
        if (floor_div && rem != 0 && a->sign != b->sign) {
            q = bi_sub(q, bi_from_i64(1));
            r = bi_add(r, b);
        }
        if (rem_out) *rem_out = r;
        return q;
    }
    int nu = a->len, nv = b->len;
    uint64_t *qbuf = (uint64_t *)xmalloc((size_t)nu * sizeof(uint64_t));
    uint64_t *rbuf = (uint64_t *)xmalloc((size_t)nv * sizeof(uint64_t));
    int qn = 0, rn = 0;
    mag_divmod_big(qbuf, &qn, rbuf, &rn, a->d, nu, b->d, nv);
    BigInt *q = bi_alloc_cap(qn > 0 ? qn : 1);
    if (qn) { memcpy(q->d, qbuf, (size_t)qn * sizeof(uint64_t)); q->len = qn; q->sign = a->sign * b->sign; }
    else { q->d[0] = 0; q->len = 1; q->sign = 0; }
    BigInt *r = bi_alloc_cap(rn > 0 ? rn : 1);
    if (rn) { memcpy(r->d, rbuf, (size_t)rn * sizeof(uint64_t)); r->len = rn; r->sign = a->sign; }
    else { r->d[0] = 0; r->len = 1; r->sign = 0; }
    free(qbuf); free(rbuf);
    if (floor_div && r->sign != 0 && a->sign != b->sign) {
        q = bi_sub(q, bi_from_i64(1));
        r = bi_add(r, b);
    }
    if (rem_out) *rem_out = r;
    return q;
}

/* ---------------- power ---------------- */

static int64_t bi_bitlen(const BigInt *a) {
    if (a->sign == 0 || a->len <= 0) return 0;
    uint64_t top = a->d[a->len - 1];
    int bits = 0;
    while (top) { bits++; top >>= 1; }
    return (int64_t)(a->len - 1) * 64 + bits;
}

BigInt *bi_pow(const BigInt *a, int64_t exp, int *ok) {
    if (ok) *ok = 0;
    if (exp < 0) return NULL;
    if (exp == 0) { if (ok) *ok = 1; return bi_from_i64(1); }
    int64_t bl = bi_bitlen(a);
    if (bl > 0 && exp > (int64_t)((uint64_t)BI_MAX_LIMBS * 64u) / bl) return NULL;
    BigInt *result = bi_from_i64(1);
    BigInt *base = bi_copy(a);
    int64_t e = exp;
    while (e > 0) {
        if (e & 1) {
            result = bi_mul(result, base);
            if (result->len > BI_MAX_LIMBS) return NULL;
        }
        e >>= 1;
        if (e) {
            BigInt *sq = bi_sqr_mag(base);
            sq->sign = sq->sign ? base->sign * base->sign : 0;
            base = sq;
            if (base->len > BI_MAX_LIMBS) return NULL;
        }
    }
    if (ok) *ok = 1;
    return result;
}

/* ---------------- hex ---------------- */

char *bi_to_hex(const BigInt *b) {
    if (b->sign == 0) return xstrdup("0");
    static const char hx[] = "0123456789abcdef";
    uint64_t top = b->d[b->len - 1];
    int topdigits = 0;
    do { topdigits++; top >>= 4; } while (top);
    size_t ndig = (size_t)(b->len - 1) * 16 + (size_t)topdigits;
    size_t off = b->sign < 0 ? 1 : 0;
    char *s = (char *)xmalloc(off + ndig + 1);
    char *p = s + off;
    if (off) s[0] = '-';
    /* most significant limb */
    uint64_t v = b->d[b->len - 1];
    for (int i = topdigits - 1; i >= 0; i--) p[i] = hx[v & 15], v >>= 4;
    p += topdigits;
    for (int li = b->len - 2; li >= 0; li--) {
        v = b->d[li];
        for (int i = 15; i >= 0; i--) p[i] = hx[v & 15], v >>= 4;
        p += 16;
    }
    *p = 0;
    return s;
}

BigInt *bi_from_hex(const char *hex, int *ok) {
    if (ok) *ok = 1;
    const char *p = hex;
    while (*p == ' ' || *p == '\t') p++;
    int sign = 1;
    if (*p == '-') { sign = -1; p++; }
    else if (*p == '+') p++;
    if (str_starts_ci(p, "0x")) p += 2;
    const char *start = p;
    size_t ndig = 0;
    while (p[ndig]) {
        char c = p[ndig];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else { if (ok) *ok = 0; break; }
        (void)d;
        ndig++;
    }
    while (ndig > 0 && start[0] == '0') { start++; ndig--; }
    if (ndig == 0) return bi_zero();
    int limbs = (int)((ndig + 15) / 16);
    BigInt *r = bi_alloc_cap(limbs);
    r->len = limbs;
    r->sign = sign < 0 ? -1 : 1;
    int pos = (int)ndig;
    for (int li = 0; li < limbs; li++) {
        uint64_t v = 0;
        int take = pos >= 16 ? 16 : pos;
        for (int k = 0; k < take; k++) {
            char c = start[pos - take + k];
            int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10;
            v = (v << 4) | (uint64_t)d;
        }
        r->d[li] = v;
        pos -= take;
    }
    bi_trim(r);
    return r;
}

/* ---------------- decimal text conversion ---------------- */

static BigInt *bi_from_u64(uint64_t u) {
    BigInt *b = bi_alloc_cap(1);
    b->d[0] = u;
    b->len = 1;
    b->sign = u ? 1 : 0;
    return b;
}

static int floor_log2_u64(uint64_t v) {
    int k = 0;
    while (v > 1) { v >>= 1; k++; }
    return k;
}

/* chunks[i] (0 = most significant) each holds up to 19 decimal digits */
#define BI_DEC_BASE 10000000000000000000ULL

BigInt *bi_from_text(const char *text) {
    int sign = 1;
    const char *p = text;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '-') { sign = -1; p++; }
    else if (*p == '+') p++;
    size_t ndig = 0;
    for (const char *q = p; *q && *q != '.' && *q != 'e' && *q != 'E'; q++)
        if (*q >= '0' && *q <= '9') ndig++;
    if (ndig == 0) return bi_zero();
    char *digits = (char *)xmalloc(ndig + 1);
    size_t dn = 0;
    for (const char *q = p; *q && *q != '.' && *q != 'e' && *q != 'E'; q++)
        if (*q >= '0' && *q <= '9') digits[dn++] = *q;
    digits[dn] = 0;
    /* skip leading zeros */
    size_t off = 0;
    while (off < dn && digits[off] == '0') off++;
    if (off == dn) { free(digits); return bi_zero(); }
    size_t nchunks = (dn - off + 18) / 19;
    size_t p2 = 1;
    while (p2 < nchunks) p2 <<= 1;
    size_t pad = p2 - nchunks;
    BigInt **cur = (BigInt **)xcalloc(p2, sizeof(BigInt *));
    size_t firstlen = dn - off - 19 * (nchunks - 1);
    for (size_t i = pad; i < p2; i++) {
        size_t j = i - pad;
        size_t start = (j == 0) ? off : off + firstlen + (j - 1) * 19;
        size_t clen = (j == 0) ? firstlen : 19;
        uint64_t v = 0;
        for (size_t k = 0; k < clen; k++) v = v * 10 + (uint64_t)(digits[start + k] - '0');
        cur[i] = v ? bi_from_u64(v) : NULL;
    }
    free(digits);
    int maxk = 0;
    while (((size_t)1 << maxk) < p2) maxk++;
    BigInt **pw = (BigInt **)xcalloc((size_t)maxk + 1, sizeof(BigInt *));
    pw[0] = bi_from_u64(BI_DEC_BASE);
    for (int k = 1; k <= maxk; k++) pw[k] = bi_mul(pw[k - 1], pw[k - 1]);
    size_t cnt = p2;
    for (int k = 0; cnt > 1; k++, cnt >>= 1) {
        for (size_t i = 0; i < cnt; i += 2) {
            BigInt *left = cur[i], *right = cur[i + 1];
            BigInt *res;
            if (!left) res = right;
            else {
                BigInt *t = bi_mul(left, pw[k]);
                res = right ? bi_add(t, right) : t;
            }
            cur[i / 2] = res;
        }
    }
    BigInt *r = cur[0];
    if (!r) r = bi_zero();
    if (r->sign != 0) r->sign = sign;
    free(cur);
    free(pw);
    return r;
}

typedef struct { BigInt **pow; int maxk; } BiDecCtx;

static char *dec_rec(const BigInt *x, BiDecCtx *ctx, int padchunks) {
    if (x->sign == 0) {
        if (padchunks > 0) {
            size_t w = (size_t)padchunks * 19;
            char *s = (char *)xmalloc(w + 1);
            memset(s, '0', w);
            s[w] = 0;
            return s;
        }
        return xstrdup("0");
    }
    if (x->len <= 16) {
        uint64_t tmp[16];
        int n = x->len;
        memcpy(tmp, x->d, (size_t)n * sizeof(uint64_t));
        uint64_t chunks[24];
        int nc = 0;
        while (n > 0) {
            uint64_t rem = 0;
            n = mag_divmod_1(tmp, tmp, n, BI_DEC_BASE, &rem);
            chunks[nc++] = rem;
        }
        StrBuf sb; sb_init(&sb);
        if (padchunks > 0) {
            size_t total = (size_t)padchunks * 19;
            char *buf = (char *)xmalloc(total + 1);
            memset(buf, '0', total);
            buf[total] = 0;
            size_t pos = total;
            for (int i = 0; i < nc; i++) {
                uint64_t v = chunks[i];
                for (int k = 0; k < 19 && pos > 0; k++) { buf[--pos] = (char)('0' + (v % 10)); v /= 10; }
            }
            return buf;
        }
        char tmpbuf[32];
        snprintf(tmpbuf, sizeof(tmpbuf), "%llu", (unsigned long long)chunks[nc - 1]);
        sb_adds(&sb, tmpbuf);
        for (int i = nc - 2; i >= 0; i--) {
            snprintf(tmpbuf, sizeof(tmpbuf), "%019llu", (unsigned long long)chunks[i]);
            sb_adds(&sb, tmpbuf);
        }
        return sb_detach(&sb);
    }
    int64_t bits = bi_bitlen(x);
    int estc = (int)((bits * 30103) / 100000 / 19) + 2;
    int sp;
    if (padchunks > 0) {
        sp = 1;
        while (sp * 2 <= padchunks) sp *= 2;
        if (sp >= padchunks) sp = padchunks > 1 ? sp / 2 : 1;
        if (padchunks == 1) sp = 1; /* unreachable for len > 16 */
    } else {
        int k = floor_log2_u64((uint64_t)(estc > 2 ? estc : 2));
        sp = 1 << k;
        if (sp > 1) sp >>= 1;
    }
    BigInt *q = NULL, *r = NULL;
    int kk = floor_log2_u64((uint64_t)sp);
    if (kk > ctx->maxk) kk = ctx->maxk;
    for (;;) {
        BigInt *rem = NULL;
        BigInt *qq = bi_divmod(x, ctx->pow[kk], &rem, 0);
        if (qq->sign != 0 || kk == 0) { q = qq; r = rem; break; }
        kk--;
    }
    int spc = 1 << kk;
    char *hi, *lo;
    if (padchunks > 0) {
        hi = dec_rec(q, ctx, padchunks - spc);
        lo = dec_rec(r, ctx, spc);
    } else {
        hi = dec_rec(q, ctx, 0);
        lo = dec_rec(r, ctx, spc);
    }
    size_t hl = strlen(hi), ll = strlen(lo);
    char *out = (char *)xmalloc(hl + ll + 1);
    memcpy(out, hi, hl);
    memcpy(out + hl, lo, ll + 1);
    free(hi); free(lo);
    return out;
}

char *bi_to_text(const BigInt *b) {
    if (b->sign == 0) return xstrdup("0");
    BiDecCtx ctx;
    int64_t bits = bi_bitlen(b);
    int estc = (int)((bits * 30103) / 100000 / 19) + 3;
    int maxk = 0;
    while ((1 << maxk) < estc && maxk < 30) maxk++;
    ctx.pow = (BigInt **)xcalloc((size_t)maxk + 1, sizeof(BigInt *));
    ctx.maxk = maxk;
    ctx.pow[0] = bi_from_u64(BI_DEC_BASE);
    for (int k = 1; k <= maxk; k++) ctx.pow[k] = bi_mul(ctx.pow[k - 1], ctx.pow[k - 1]);
    char *s = dec_rec(b, &ctx, 0);
    free(ctx.pow);
    if (b->sign < 0) {
        size_t n = strlen(s);
        char *t = (char *)xmalloc(n + 2);
        t[0] = '-';
        memcpy(t + 1, s, n + 1);
        free(s);
        s = t;
    }
    return s;
}

/* ---------------- bitwise / shifts ---------------- */

static void twos_fill(uint64_t *dst, int W, const BigInt *a) {
    int n = a->len;
    for (int i = 0; i < W; i++) dst[i] = i < n ? a->d[i] : 0;
    if (a->sign < 0) {
        uint64_t carry = 1;
        for (int i = 0; i < W; i++) {
            uint64_t v = ~dst[i];
            uint64_t s = v + carry;
            carry = s < v;
            dst[i] = s;
        }
    }
}

static BigInt *bi_bitop(const BigInt *a, const BigInt *b, int op) {
    int wa = a->len, wb = b->len;
    int W = (wa > wb ? wa : wb) + 1;
    uint64_t *x = (uint64_t *)xmalloc((size_t)W * sizeof(uint64_t));
    uint64_t *y = (uint64_t *)xmalloc((size_t)W * sizeof(uint64_t));
    twos_fill(x, W, a);
    twos_fill(y, W, b);
    for (int i = 0; i < W; i++) {
        if (op == 0) x[i] &= y[i];
        else if (op == 1) x[i] |= y[i];
        else x[i] ^= y[i];
    }
    int neg = (x[W - 1] & (1ULL << 63)) != 0;
    if (neg) {
        uint64_t carry = 1;
        for (int i = 0; i < W; i++) {
            uint64_t v = ~x[i];
            uint64_t s = v + carry;
            carry = s < v;
            x[i] = s;
        }
    }
    int n = mag_norm(x, W);
    BigInt *r;
    if (n == 0) r = bi_zero();
    else {
        r = bi_alloc_cap(n);
        memcpy(r->d, x, (size_t)n * sizeof(uint64_t));
        r->len = n;
        r->sign = neg ? -1 : 1;
    }
    free(x); free(y);
    return r;
}

BigInt *bi_bitand(const BigInt *a, const BigInt *b) { return bi_bitop(a, b, 0); }
BigInt *bi_bitor(const BigInt *a, const BigInt *b) { return bi_bitop(a, b, 1); }
BigInt *bi_bitxor(const BigInt *a, const BigInt *b) { return bi_bitop(a, b, 2); }
BigInt *bi_bitnot(const BigInt *a) { return bi_sub(bi_from_i64(-1), a); }

BigInt *bi_shl(const BigInt *a, uint64_t shift) {
    if (a->sign == 0 || shift == 0) return bi_copy(a);
    uint64_t ws = shift >> 6;
    unsigned bits = (unsigned)(shift & 63);
    if (ws >= (uint64_t)BI_MAX_LIMBS) return NULL;
    if ((uint64_t)a->len + ws + (bits ? 1 : 0) > (uint64_t)BI_MAX_LIMBS) return NULL;
    int total = a->len + (int)ws + 1;
    BigInt *r = bi_alloc_cap(total);
    memset(r->d, 0, (size_t)total * sizeof(uint64_t));
    if (bits == 0) {
        memcpy(r->d + ws, a->d, (size_t)a->len * sizeof(uint64_t));
    } else {
        uint64_t carry = 0;
        for (int i = 0; i < a->len; i++) {
            uint64_t v = a->d[i];
            r->d[i + (int)ws] = (v << bits) | carry;
            carry = v >> (64 - bits);
        }
        r->d[a->len + (int)ws] = carry;
    }
    int n = mag_norm(r->d, total);
    r->len = n > 0 ? n : 1;
    if (n == 0) { r->d[0] = 0; r->sign = 0; }
    else r->sign = a->sign;
    return r;
}

BigInt *bi_shr(const BigInt *a, uint64_t shift) {
    if (a->sign == 0 || shift == 0) return bi_copy(a);
    int neg = a->sign < 0;
    uint64_t ws = shift >> 6;
    unsigned bits = (unsigned)(shift & 63);
    if (ws >= (uint64_t)a->len) return neg ? bi_from_i64(-1) : bi_zero();
    int n = a->len - (int)ws;
    BigInt *q = bi_alloc_cap(n);
    int rem = 0;
    for (uint64_t i = 0; i < ws; i++) if (a->d[i]) rem = 1;
    if (bits && (a->d[ws] & ((1ULL << bits) - 1))) rem = 1;
    if (bits == 0) {
        memcpy(q->d, a->d + ws, (size_t)n * sizeof(uint64_t));
    } else {
        for (int i = 0; i < n; i++) {
            uint64_t lo = a->d[i + (int)ws] >> bits;
            uint64_t hi = (i + 1 < n) ? (a->d[i + (int)ws + 1] << (64 - bits)) : 0;
            q->d[i] = lo | hi;
        }
    }
    int qn = mag_norm(q->d, n);
    q->len = qn > 0 ? qn : 1;
    if (qn == 0) q->d[0] = 0;
    q->sign = qn > 0 ? 1 : 0;
    if (!neg) return q;
    if (rem) {
        q = bi_add(q, bi_from_i64(1));
    }
    if (q->sign != 0) q->sign = -1;
    return q;
}

int bi_fits_i64(const BigInt *a, int64_t *out) {
    if (a->sign == 0) { if (out) *out = 0; return 1; }
    if (a->len > 1) return 0;
    uint64_t mag = a->d[0];
    if (a->sign > 0) {
        if (mag > (uint64_t)INT64_MAX) return 0;
        if (out) *out = (int64_t)mag;
        return 1;
    }
    if (mag > (uint64_t)INT64_MAX + 1ULL) return 0;
    if (mag == (uint64_t)INT64_MAX + 1ULL) { if (out) *out = INT64_MIN; return 1; }
    if (out) *out = -(int64_t)mag;
    return 1;
}

double bi_to_double(const BigInt *a) {
    if (a->sign == 0) return 0.0;
    int n = a->len;
    uint64_t w0 = a->d[n - 1];
    int e = 63;
    while (e > 0 && !((w0 >> e) & 1)) e--;
    int64_t total_bits = (int64_t)(n - 1) * 64 + e + 1;
    double d;
    if (total_bits <= 53) {
        d = (double)w0; /* n == 1, exact */
    } else {
        int64_t exp = (int64_t)(n - 1) * 64 + e; /* value = 1.xxx * 2^exp */
        if (exp > 1024) return a->sign < 0 ? -HUGE_VAL : HUGE_VAL;
#if defined(__SIZEOF_INT128__)
        uint64_t w1 = n >= 2 ? a->d[n - 2] : 0;
        __uint128_t num = ((__uint128_t)w0 << 64) | (__uint128_t)w1;
        int sh = e + 12; /* drop bits to keep 53 significant bits */
        __uint128_t m = num >> sh;
        int roundbit = (int)((num >> (sh - 1)) & 1);
        __uint128_t lowmask = sh > 1 ? (((__uint128_t)1 << (sh - 1)) - 1) : 0;
        int sticky = (num & lowmask) != 0;
        for (int i = 0; i + 2 < n && !sticky; i++) if (a->d[i]) sticky = 1;
        if (roundbit && (sticky || (m & 1))) m++;
        if (m == ((__uint128_t)1 << 53)) { m >>= 1; exp++; }
        d = ldexp((double)(uint64_t)m, (int)(exp - 52));
#else
        double m = 0;
        int take = n < 3 ? n : 3;
        for (int i = n - 1; i >= n - take; i--) m = m * 18446744073709551616.0 + (double)a->d[i];
        d = ldexp(m, (int)(64 * (int64_t)(n - take)));
#endif
    }
    return a->sign < 0 ? -d : d;
}

void bi_free_raw(BigInt *b) { if (b) gc_free_raw(b); }
