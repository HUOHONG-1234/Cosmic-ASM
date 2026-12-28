#include "vm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* v23.4 BigInt: independent reference checks (schoolbook over 64-bit limbs),
 * division identities, conversions, bitops, caps. */
static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint64_t rng_state = 0x243F6A8885A308D3ULL;
static uint64_t rnd64(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

static BigInt *rand_bits(int limbs) {
    char *hex = (char *)malloc((size_t)limbs * 16 + 2);
    hex[0] = (char)('1' + (rnd64() % 9));
    for (int i = 1; i < limbs * 16; i++) hex[i] = "0123456789abcdef"[rnd64() & 15];
    hex[limbs * 16] = 0;
    int ok = 0;
    BigInt *b = bi_from_hex(hex, &ok);
    free(hex);
    return b;
}

/* independent schoolbook reference over limb arrays */
static void ref_mul(uint64_t *r, const uint64_t *a, int na, const uint64_t *b, int nb) {
    memset(r, 0, (size_t)(na + nb) * sizeof(uint64_t));
    for (int i = 0; i < na; i++) {
        unsigned __int128 carry = 0;
        for (int j = 0; j < nb; j++) {
            unsigned __int128 cur = (unsigned __int128)a[i] * b[j] + r[i + j] + carry;
            r[i + j] = (uint64_t)cur;
            carry = cur >> 64;
        }
        int k = i + nb;
        while (carry) {
            unsigned __int128 cur = (unsigned __int128)r[k] + carry;
            r[k] = (uint64_t)cur;
            carry = cur >> 64;
            k++;
        }
    }
}

static int mag_eq(const BigInt *b, const uint64_t *ref, int n) {
    while (n > 0 && ref[n - 1] == 0) n--;
    if (n == 0) return b->sign == 0;
    if (b->len != n) return 0;
    for (int i = 0; i < n; i++) if (b->d[i] != ref[i]) return 0;
    return 1;
}

static void test_mul_shapes(void) {
    int sizes[] = {1, 2, 5, 16, 31, 32, 33, 48, 63, 64, 65, 96, 127, 128, 129, 200, 257, 300};
    int ns = (int)(sizeof(sizes) / sizeof(sizes[0]));
    uint64_t *ref = (uint64_t *)malloc(1024 * sizeof(uint64_t));
    for (int i = 0; i < ns; i++) {
        for (int j = 0; j < ns; j++) {
            int na = sizes[i], nb = sizes[j];
            if (na + nb + 2 > 1024) continue;
            if ((i * 7 + j * 13) % 5 != 0) continue; /* sparse sweep keeps it fast */
            BigInt *a = rand_bits(na), *b = rand_bits(nb);
            BigInt *p = bi_mul(a, b);
            ref_mul(ref, a->d, a->len, b->d, b->len);
            CHECK(mag_eq(p, ref, a->len + b->len));
            /* squaring path (a == b triggers symmetric squaring) */
            BigInt *sq = bi_mul(a, a);
            ref_mul(ref, a->d, a->len, a->d, a->len);
            CHECK(mag_eq(sq, ref, 2 * a->len));
            /* sign handling */
            BigInt nb2 = *b;
            nb2.sign = -nb2.sign;
            BigInt *pn = bi_mul(a, &nb2);
            CHECK(pn && pn->sign == -p->sign);
            bi_free_raw(a); bi_free_raw(b); bi_free_raw(p); bi_free_raw(sq); bi_free_raw(pn);
        }
    }
    free(ref);
}

static void test_divmod(void) {
    int sizes[] = {2, 3, 5, 17, 33, 70, 130, 200};
    int ns = (int)(sizeof(sizes) / sizeof(sizes[0]));
    for (int i = 0; i < ns; i++) {
        for (int j = 0; j < ns; j++) {
            int na = sizes[i], nb = sizes[j];
            if (nb > na) continue;
            BigInt *a = rand_bits(na), *b = rand_bits(nb);
            if (j % 3 == 0) { /* also test divisors with low top limb (no normalization shift) */
                b->d[b->len - 1] = 1;
            }
            for (int sa = 0; sa < 2; sa++) {
                for (int sb = 0; sb < 2; sb++) {
                    for (int floor_div = 0; floor_div < 2; floor_div++) {
                        BigInt aa = *a, bb = *b;
                        aa.sign = sa ? -1 : 1;
                        bb.sign = sb ? -1 : 1;
                        BigInt *rem = NULL;
                        BigInt *q = bi_divmod(&aa, &bb, &rem, floor_div);
                        CHECK(q != NULL && rem != NULL);
                        if (!q || !rem) continue;
                        /* a == q*b + r */
                        BigInt *qb = bi_mul(q, &bb);
                        BigInt *back = bi_add(qb, rem);
                        CHECK(bi_cmp(back, &aa) == 0);
                        /* |r| < |b| */
                        BigInt ar = *rem; ar.sign = ar.sign ? 1 : 0;
                        BigInt br = bb; br.sign = br.sign ? 1 : 0;
                        CHECK(bi_cmp(&ar, &br) < 0);
                        if (floor_div) {
                            /* remainder has the divisor's sign (or is zero) */
                            CHECK(rem->sign == 0 || rem->sign == bb.sign);
                        } else {
                            CHECK(rem->sign == 0 || rem->sign == aa.sign);
                        }
                        bi_free_raw(q); bi_free_raw(rem); bi_free_raw(qb); bi_free_raw(back);
                    }
                }
            }
            bi_free_raw(a); bi_free_raw(b);
        }
    }
    /* division by small path via bi_div_small */
    BigInt *a = rand_bits(50);
    uint32_t rem = 0;
    BigInt *q = bi_div_small(a, 1000000007u, &rem);
    BigInt *m = bi_from_i64(1000000007);
    BigInt *r2 = NULL;
    BigInt *q2 = bi_divmod(a, m, &r2, 0);
    CHECK(bi_cmp(q, q2) == 0);
    int64_t rv = 0;
    CHECK(bi_fits_i64(r2, &rv) && (uint64_t)rv == rem);
    bi_free_raw(a); bi_free_raw(q); bi_free_raw(q2); bi_free_raw(r2); bi_free_raw(m);
}

static void test_text_hex_roundtrip(void) {
    int sizes[] = {1, 2, 3, 20, 21, 22, 300, 650};
    int ns = (int)(sizeof(sizes) / sizeof(sizes[0]));
    for (int i = 0; i < ns; i++) {
        BigInt *a = rand_bits(sizes[i]);
        char *t = bi_to_text(a);
        BigInt *back = bi_from_text(t);
        CHECK(bi_cmp(a, back) == 0);
        char *h = bi_to_hex(a);
        int ok = 0;
        BigInt *hb = bi_from_hex(h, &ok);
        CHECK(ok && bi_cmp(a, hb) == 0);
        /* negative roundtrip */
        BigInt na = *a; na.sign = -1;
        char *tn = bi_to_text(&na);
        CHECK(tn[0] == '-');
        BigInt *bn = bi_from_text(tn);
        CHECK(bi_cmp(&na, bn) == 0);
        char *hn = bi_to_hex(&na);
        CHECK(hn[0] == '-');
        BigInt *hbn = bi_from_hex(hn, &ok);
        CHECK(ok && bi_cmp(&na, hbn) == 0);
        free(t); free(h); free(tn); free(hn);
        bi_free_raw(a); bi_free_raw(back); bi_free_raw(hb); bi_free_raw(bn); bi_free_raw(hbn);
    }
    /* decimal string with separators / scientific tail is parsed same as before */
    BigInt *x = bi_from_text("1,234,567");
    int64_t xv = 0;
    CHECK(bi_fits_i64(x, &xv) && xv == 1234567);
    bi_free_raw(x);
}

static void test_bitops_shifts(void) {
    struct { int64_t a, b; } cases[] = {
        {5, 3}, {-5, 3}, {-5, -3}, {123456789, -987654321}, {0, -1}, {-1, 0}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        BigInt *a = bi_from_i64(cases[i].a), *b = bi_from_i64(cases[i].b);
        int64_t v = 0;
        BigInt *r;
        r = bi_bitand(a, b); CHECK(bi_fits_i64(r, &v) && v == (cases[i].a & cases[i].b)); bi_free_raw(r);
        r = bi_bitor(a, b);  CHECK(bi_fits_i64(r, &v) && v == (cases[i].a | cases[i].b)); bi_free_raw(r);
        r = bi_bitxor(a, b); CHECK(bi_fits_i64(r, &v) && v == (cases[i].a ^ cases[i].b)); bi_free_raw(r);
        r = bi_bitnot(a);    CHECK(bi_fits_i64(r, &v) && v == ~cases[i].a); bi_free_raw(r);
        for (uint64_t sh = 0; sh <= 70; sh += 7) {
            r = bi_shl(a, sh);
            CHECK(r != NULL);
            if (r) {
                BigInt *back = bi_shr(r, sh);
                CHECK(bi_cmp(back, a) == 0);
                bi_free_raw(back);
                bi_free_raw(r);
            }
            r = bi_shr(a, sh);
            CHECK(r != NULL);
            if (r) {
                /* arithmetic shift = floor division by 2^sh (reference via 128-bit shift) */
                int64_t expect = (int64_t)(((__int128)cases[i].a) >> sh);
                CHECK(bi_fits_i64(r, &v) && v == expect);
                bi_free_raw(r);
            }
        }
        bi_free_raw(a); bi_free_raw(b);
    }
    /* huge left shift: 1 << 100000 fits and round-trips */
    BigInt *one = bi_from_i64(1);
    BigInt *big = bi_shl(one, 100000);
    CHECK(big != NULL && big->len == 100000 / 64 + 1);
    BigInt *back = bi_shr(big, 100000);
    CHECK(bi_cmp(back, one) == 0);
    bi_free_raw(one); bi_free_raw(big); bi_free_raw(back);
}

static void test_pow_and_caps(void) {
    int ok = 0;
    BigInt *two = bi_from_i64(2);
    BigInt *p = bi_pow(two, 1000, &ok);
    CHECK(ok && p->len == 16 && p->d[15] == (1ULL << 40)); /* 2^1000: bit 1000 -> limb 15 bit 40 */
    bi_free_raw(p);
    /* absurd exponent must fail cleanly via the result-size guard */
    BigInt *bad = bi_pow(two, (int64_t)1 << 40, &ok);
    CHECK(!ok && bad == NULL);
    /* 0^0 == 1, 0^5 == 0 */
    BigInt *z = bi_from_i64(0);
    BigInt *r = bi_pow(z, 0, &ok);
    int64_t rv = 0;
    CHECK(ok && bi_fits_i64(r, &rv) && rv == 1);
    bi_free_raw(r);
    r = bi_pow(z, 5, &ok);
    CHECK(ok && bi_is_zero(r));
    bi_free_raw(r);
    /* pow with big base & exponent across squaring sizes */
    BigInt *a = rand_bits(40);
    BigInt *p7 = bi_pow(a, 7, &ok);
    CHECK(ok);
    BigInt *a2 = bi_mul(a, a), *a4 = bi_mul(a2, a2), *a3 = bi_mul(a2, a);
    BigInt *a7 = bi_mul(a4, a3);
    CHECK(bi_cmp(p7, a7) == 0);
    bi_free_raw(a); bi_free_raw(p7); bi_free_raw(a2); bi_free_raw(a3); bi_free_raw(a4); bi_free_raw(a7); bi_free_raw(z); bi_free_raw(two);
}

static void test_to_double(void) {
    BigInt *x = bi_from_i64((int64_t)9007199254740993LL); /* 2^53 + 1 -> rounds to 2^53 */
    CHECK(bi_to_double(x) == 9007199254740992.0);
    bi_free_raw(x);
    BigInt *h = bi_shl(bi_from_i64(1), 1023);
    CHECK(bi_to_double(h) == 8.98846567431158e307);
    bi_free_raw(h);
    BigInt *neg = bi_from_i64(-12345);
    CHECK(bi_to_double(neg) == -12345.0);
    bi_free_raw(neg);
}

int main(void) {
    test_mul_shapes();
    test_divmod();
    test_text_hex_roundtrip();
    test_bitops_shifts();
    test_pow_and_caps();
    test_to_double();
    if (failures) { fprintf(stderr, "test_bigint: %d failure(s)\n", failures); return 1; }
    printf("test_bigint: ok\n");
    return 0;
}
