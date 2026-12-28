/* X25519 (RFC 7748) and Ed25519 (RFC 8032).
 *
 * Field GF(2^255-19) uses 16 limbs of 16 bits in int64_t (no 128-bit types).
 * Scalar arithmetic mod L uses 8 limbs of 32 bits with bit-by-bit,
 * branchless modular reduction. Scalar multiplication for Ed25519 uses a
 * constant-time double-and-add-always ladder with masked conditional move.
 */
#include "crypto.h"
#include "cb.h"
#include <stdlib.h>
#include <string.h>

/* ================= GF(2^255 - 19) ================= */
/* v23: 5 x 51-bit limbs in uint64 (was 16 x 16-bit in int64). A multiply is
 * now 25 widening products instead of 256; the 128-bit accumulators map to
 * MULX/ADCX-style chains on v2b hosts. */
typedef struct { uint64_t v[5]; } fe;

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

#define FE_M 0x7ffffffffffffULL

static void fe_zero(fe *h) { memset(h, 0, sizeof *h); }
static void fe_one(fe *h) { fe_zero(h); h->v[0] = 1; }
static void fe_from_u64(fe *h, uint64_t x) {
    fe_zero(h);
    h->v[0] = x & FE_M;
    h->v[1] = x >> 51;
}

static void fe_carry(fe *h) {
    uint64_t c;
    c = h->v[0] >> 51; h->v[0] &= FE_M; h->v[1] += c;
    c = h->v[1] >> 51; h->v[1] &= FE_M; h->v[2] += c;
    c = h->v[2] >> 51; h->v[2] &= FE_M; h->v[3] += c;
    c = h->v[3] >> 51; h->v[3] &= FE_M; h->v[4] += c;
    c = h->v[4] >> 51; h->v[4] &= FE_M; h->v[0] += c * 19;
    c = h->v[0] >> 51; h->v[0] &= FE_M; h->v[1] += c;
}

static void fe_add(fe *h, const fe *f, const fe *g) {
    for (int i = 0; i < 5; i++) h->v[i] = f->v[i] + g->v[i];
    fe_carry(h);
}

static void fe_sub(fe *h, const fe *f, const fe *g) {
    /* add 2p so no limb goes negative; p limbs are (2^51-19, 2^51-1 x4) */
    h->v[0] = f->v[0] + 2 * (FE_M - 18) - g->v[0];
    h->v[1] = f->v[1] + 2 * FE_M - g->v[1];
    h->v[2] = f->v[2] + 2 * FE_M - g->v[2];
    h->v[3] = f->v[3] + 2 * FE_M - g->v[3];
    h->v[4] = f->v[4] + 2 * FE_M - g->v[4];
    fe_carry(h);
}

static void fe_neg(fe *h, const fe *f) {
    fe z;
    fe_zero(&z);
    fe_sub(h, &z, f);
}

static void fe_reduce128(fe *h, u128 t0, u128 t1, u128 t2, u128 t3, u128 t4) {
    uint64_t r0 = low128(t0) & FE_M; t1 = add128_64(t1, shr128(t0, 51));
    uint64_t r1 = low128(t1) & FE_M; t2 = add128_64(t2, shr128(t1, 51));
    uint64_t r2 = low128(t2) & FE_M; t3 = add128_64(t3, shr128(t2, 51));
    uint64_t r3 = low128(t3) & FE_M; t4 = add128_64(t4, shr128(t3, 51));
    uint64_t r4 = low128(t4) & FE_M;
    uint64_t c = shr128(t4, 51);
    r0 += c * 19;
    r1 += r0 >> 51; r0 &= FE_M;
    h->v[0] = r0; h->v[1] = r1; h->v[2] = r2; h->v[3] = r3; h->v[4] = r4;
}

static void fe_mul(fe *h, const fe *f, const fe *g) {
    uint64_t f0 = f->v[0], f1 = f->v[1], f2 = f->v[2], f3 = f->v[3], f4 = f->v[4];
    uint64_t g0 = g->v[0], g1 = g->v[1], g2 = g->v[2], g3 = g->v[3], g4 = g->v[4];
    u128 t0 = add128(mul128(f0, g0), mul128(f1 * 19, g4));
    t0 = add128(t0, mul128(f2 * 19, g3));
    t0 = add128(t0, mul128(f3 * 19, g2));
    t0 = add128(t0, mul128(f4 * 19, g1));
    u128 t1 = add128(mul128(f0, g1), mul128(f1, g0));
    t1 = add128(t1, mul128(f2 * 19, g4));
    t1 = add128(t1, mul128(f3 * 19, g3));
    t1 = add128(t1, mul128(f4 * 19, g2));
    u128 t2 = add128(mul128(f0, g2), mul128(f1, g1));
    t2 = add128(t2, mul128(f2, g0));
    t2 = add128(t2, mul128(f3 * 19, g4));
    t2 = add128(t2, mul128(f4 * 19, g3));
    u128 t3 = add128(mul128(f0, g3), mul128(f1, g2));
    t3 = add128(t3, mul128(f2, g1));
    t3 = add128(t3, mul128(f3, g0));
    t3 = add128(t3, mul128(f4 * 19, g4));
    u128 t4 = add128(mul128(f0, g4), mul128(f1, g3));
    t4 = add128(t4, mul128(f2, g2));
    t4 = add128(t4, mul128(f3, g1));
    t4 = add128(t4, mul128(f4, g0));
    fe_reduce128(h, t0, t1, t2, t3, t4);
}

static void fe_sq(fe *h, const fe *f) {
    uint64_t f0 = f->v[0], f1 = f->v[1], f2 = f->v[2], f3 = f->v[3], f4 = f->v[4];
    u128 t0 = add128(mul128(f0, f0), mul128(f1 * 38, f4));
    t0 = add128(t0, mul128(f2 * 38, f3));
    u128 t1 = add128(mul128(f0 * 2, f1), mul128(f2 * 38, f4));
    t1 = add128(t1, mul128(f3 * 19, f3));
    u128 t2 = add128(mul128(f0 * 2, f2), mul128(f1, f1));
    t2 = add128(t2, mul128(f3 * 38, f4));
    u128 t3 = add128(mul128(f0 * 2, f3), mul128(f1 * 2, f2));
    t3 = add128(t3, mul128(f4 * 19, f4));
    u128 t4 = add128(mul128(f0 * 2, f4), mul128(f1 * 2, f3));
    t4 = add128(t4, mul128(f2, f2));
    fe_reduce128(h, t0, t1, t2, t3, t4);
}

static uint64_t fe_load64(const unsigned char *p) {
    uint64_t r = 0;
    for (int i = 7; i >= 0; i--) r = (r << 8) | p[i];
    return r;
}

static void fe_store64(unsigned char *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)(v >> (8 * i));
}

static void fe_frombytes(fe *h, const unsigned char s[32]) {
    h->v[0] = fe_load64(s + 0) & FE_M;
    h->v[1] = (fe_load64(s + 6) >> 3) & FE_M;
    h->v[2] = (fe_load64(s + 12) >> 6) & FE_M;
    h->v[3] = (fe_load64(s + 19) >> 1) & FE_M;
    h->v[4] = (fe_load64(s + 24) >> 12) & FE_M; /* also clears bit 255 */
}

static void fe_tobytes(unsigned char s[32], const fe *h) {
    uint64_t t[5];
    for (int i = 0; i < 5; i++) t[i] = h->v[i];
    uint64_t c;
    c = t[0] >> 51; t[0] &= FE_M; t[1] += c;
    c = t[1] >> 51; t[1] &= FE_M; t[2] += c;
    c = t[2] >> 51; t[2] &= FE_M; t[3] += c;
    c = t[3] >> 51; t[3] &= FE_M; t[4] += c;
    c = t[4] >> 51; t[4] &= FE_M; t[0] += c * 19;
    c = t[0] >> 51; t[0] &= FE_M; t[1] += c;
    /* conditional subtract p: q = 1 iff t + 19 >= 2^255 */
    uint64_t q = (t[0] + 19) >> 51;
    q = (t[1] + q) >> 51;
    q = (t[2] + q) >> 51;
    q = (t[3] + q) >> 51;
    q = (t[4] + q) >> 51;
    t[0] += 19 * q;
    c = t[0] >> 51; t[0] &= FE_M; t[1] += c;
    c = t[1] >> 51; t[1] &= FE_M; t[2] += c;
    c = t[2] >> 51; t[2] &= FE_M; t[3] += c;
    c = t[3] >> 51; t[3] &= FE_M; t[4] += c;
    t[4] &= FE_M;
    fe_store64(s + 0, t[0] | (t[1] << 51));
    fe_store64(s + 8, (t[1] >> 13) | (t[2] << 38));
    fe_store64(s + 16, (t[2] >> 26) | (t[3] << 25));
    fe_store64(s + 24, (t[3] >> 39) | (t[4] << 12));
}

static int fe_equal(const fe *a, const fe *b) {
    unsigned char sa[32], sb[32];
    fe_tobytes(sa, a);
    fe_tobytes(sb, b);
    unsigned char d = 0;
    for (int i = 0; i < 32; i++) d |= (unsigned char)(sa[i] ^ sb[i]);
    return d == 0;
}

static int fe_iszero(const fe *f) {
    unsigned char s[32];
    fe_tobytes(s, f);
    unsigned char acc = 0;
    for (int i = 0; i < 32; i++) acc |= s[i];
    return acc == 0;
}

static int fe_isnegative(const fe *f) {
    unsigned char s[32];
    fe_tobytes(s, f);
    return s[0] & 1;
}

static void fe_cswap(fe *a, fe *b, int swap) {
    uint64_t mask = 0 - (uint64_t)swap;
    for (int i = 0; i < 5; i++) {
        uint64_t t = mask & (a->v[i] ^ b->v[i]);
        a->v[i] ^= t;
        b->v[i] ^= t;
    }
}

/* a^exp where exp is a public 32-byte little-endian exponent (constant-time). */
static void fe_pow(fe *out, const fe *a, const unsigned char exp[32]) {
    fe r, b, prod;
    fe_one(&r);
    b = *a;
    for (int bit = 255; bit >= 0; bit--) {
        fe_sq(&r, &r);
        fe_mul(&prod, &r, &b);
        int e = (exp[bit >> 3] >> (bit & 7)) & 1;
        uint64_t mask = 0 - (uint64_t)e;
        for (int i = 0; i < 5; i++) r.v[i] = (r.v[i] & ~mask) | (prod.v[i] & mask);
    }
    *out = r;
}

/* z^(p-2); p-2 = 2^255 - 21: bits 8..254 set, low byte 0xEB. */
static void fe_invert(fe *out, const fe *z) {
    fe r, b;
    fe_one(&r);
    b = *z;
    for (int bit = 254; bit >= 0; bit--) {
        fe_sq(&r, &r);
        int set = bit >= 8 ? 1 : ((0xEB >> bit) & 1);
        if (set) fe_mul(&r, &r, &b);
    }
    *out = r;
}

/* ================= X25519 ================= */
static void x25519_scalarmult(unsigned char out[32], const unsigned char scalar[32],
                              const unsigned char point[32]) {
    unsigned char e[32];
    memcpy(e, scalar, 32);
    e[0] &= 248;
    e[31] &= 127;
    e[31] |= 64;
    fe x1, x2, z2, x3, z3, a24;
    fe_frombytes(&x1, point);
    fe_one(&x2);
    fe_zero(&z2);
    x3 = x1;
    fe_one(&z3);
    fe_from_u64(&a24, 121665);
    int swap = 0;
    for (int t = 254; t >= 0; t--) {
        int kt = (e[t >> 3] >> (t & 7)) & 1;
        swap ^= kt;
        fe_cswap(&x2, &x3, swap);
        fe_cswap(&z2, &z3, swap);
        swap = kt;
        {
            fe A, AA, B, BB, E, C, D, DA, CB, t1, t2;
            fe_add(&A, &x2, &z2);
            fe_sq(&AA, &A);
            fe_sub(&B, &x2, &z2);
            fe_sq(&BB, &B);
            fe_sub(&E, &AA, &BB);
            fe_add(&C, &x3, &z3);
            fe_sub(&D, &x3, &z3);
            fe_mul(&DA, &D, &A);
            fe_mul(&CB, &C, &B);
            fe_add(&t1, &DA, &CB);
            fe_sq(&x3, &t1);
            fe_sub(&t2, &DA, &CB);
            fe_sq(&t2, &t2);
            fe_mul(&z3, &x1, &t2);
            fe_mul(&x2, &AA, &BB);
            fe_mul(&t1, &a24, &E);
            fe_add(&t1, &AA, &t1);
            fe_mul(&z2, &E, &t1);
            cosmic_secure_zero(&A, sizeof A); cosmic_secure_zero(&AA, sizeof AA);
            cosmic_secure_zero(&B, sizeof B); cosmic_secure_zero(&BB, sizeof BB);
            cosmic_secure_zero(&E, sizeof E); cosmic_secure_zero(&DA, sizeof DA);
            cosmic_secure_zero(&CB, sizeof CB); cosmic_secure_zero(&t1, sizeof t1);
            cosmic_secure_zero(&t2, sizeof t2);
        }
    }
    fe_cswap(&x2, &x3, swap);
    fe_cswap(&z2, &z3, swap);
    fe_invert(&z2, &z2);
    fe_mul(&x2, &x2, &z2);
    fe_tobytes(out, &x2);
    cosmic_secure_zero(e, sizeof e);
    cosmic_secure_zero(&x2, sizeof x2);
    cosmic_secure_zero(&z2, sizeof z2);
    cosmic_secure_zero(&x3, sizeof x3);
    cosmic_secure_zero(&z3, sizeof z3);
    cosmic_secure_zero(&a24, sizeof a24);
}

int cosmic_x25519(const unsigned char scalar[32], const unsigned char point[32], unsigned char out[32]) {
    x25519_scalarmult(out, scalar, point);
    return 0;
}

void cosmic_x25519_base(const unsigned char scalar[32], unsigned char out[32]) {
    static const unsigned char basepoint[32] = {9};
    x25519_scalarmult(out, scalar, basepoint);
}

/* ================= Ed25519 ================= */
typedef struct { fe X, Y, Z, T; } edpoint;

static const unsigned char ED_EXP_P5_8[32] = {
    0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x0f
};
static const unsigned char ED_EXP_M1_4[32] = {
    0xfb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x1f
};
static const unsigned char ED_BASE[32] = {
    0x58, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66
};

static fe g_ed_d, g_ed_d2, g_ed_sqrtm1;
static int g_ed_ready = 0;

static void ed_init(void) {
    if (g_ed_ready) return;
    fe t, u, n2;
    fe_from_u64(&t, 121666);
    fe_invert(&t, &t);
    fe_from_u64(&u, 121665);
    fe_mul(&g_ed_d, &t, &u);
    fe_neg(&g_ed_d, &g_ed_d);
    fe_add(&g_ed_d2, &g_ed_d, &g_ed_d);
    fe_from_u64(&n2, 2);
    fe_pow(&g_ed_sqrtm1, &n2, ED_EXP_M1_4);
    g_ed_ready = 1;
}

static void ed_identity(edpoint *P) {
    fe_zero(&P->X); fe_one(&P->Y); fe_one(&P->Z); fe_zero(&P->T);
}

static void ed_add(edpoint *R, const edpoint *P, const edpoint *Q) {
    fe A, B, C, D, E, F, G, H, t1, t2, X3, Y3, Z3, T3;
    fe_sub(&t1, &P->Y, &P->X);
    fe_sub(&t2, &Q->Y, &Q->X);
    fe_mul(&A, &t1, &t2);
    fe_add(&t1, &P->Y, &P->X);
    fe_add(&t2, &Q->Y, &Q->X);
    fe_mul(&B, &t1, &t2);
    fe_mul(&C, &P->T, &g_ed_d2);
    fe_mul(&C, &C, &Q->T);
    fe_mul(&D, &P->Z, &Q->Z);
    fe_add(&D, &D, &D);
    fe_sub(&E, &B, &A);
    fe_sub(&F, &D, &C);
    fe_add(&G, &D, &C);
    fe_add(&H, &B, &A);
    fe_mul(&X3, &E, &F);
    fe_mul(&Y3, &G, &H);
    fe_mul(&T3, &E, &H);
    fe_mul(&Z3, &F, &G);
    R->X = X3; R->Y = Y3; R->Z = Z3; R->T = T3;
}

static void ed_double(edpoint *R, const edpoint *P) {
    fe A, B, C, H, E, G, F, t1, X3, Y3, Z3, T3;
    fe_sq(&A, &P->X);
    fe_sq(&B, &P->Y);
    fe_sq(&C, &P->Z);
    fe_add(&C, &C, &C);
    fe_add(&H, &A, &B);
    fe_add(&t1, &P->X, &P->Y);
    fe_sq(&t1, &t1);
    fe_sub(&E, &H, &t1);
    fe_sub(&G, &A, &B);
    fe_add(&F, &C, &G);
    fe_mul(&X3, &E, &F);
    fe_mul(&Y3, &G, &H);
    fe_mul(&T3, &E, &H);
    fe_mul(&Z3, &F, &G);
    R->X = X3; R->Y = Y3; R->Z = Z3; R->T = T3;
}

static void ed_cmov(edpoint *R, const edpoint *P, int flag) {
    uint64_t mask = 0 - (uint64_t)flag;
    for (int i = 0; i < 5; i++) {
        R->X.v[i] = (R->X.v[i] & ~mask) | (P->X.v[i] & mask);
        R->Y.v[i] = (R->Y.v[i] & ~mask) | (P->Y.v[i] & mask);
        R->Z.v[i] = (R->Z.v[i] & ~mask) | (P->Z.v[i] & mask);
        R->T.v[i] = (R->T.v[i] & ~mask) | (P->T.v[i] & mask);
    }
}

/* Constant-time double-and-add-always ladder. */
static void ed_scalarmult(edpoint *R, const edpoint *P, const unsigned char scalar[32]) {
    edpoint A, sum;
    ed_identity(&A);
    for (int i = 255; i >= 0; i--) {
        ed_double(&A, &A);
        ed_add(&sum, &A, P);
        int bit = (scalar[i >> 3] >> (i & 7)) & 1;
        ed_cmov(&A, &sum, bit);
    }
    *R = A;
}

static int ed_frombytes(edpoint *P, const unsigned char s[32]) {
    ed_init();
    fe y, y2, u, v, v2, v3, v4, v7, uv7, x, t, chk, one, negu;
    fe_frombytes(&y, s);
    fe_one(&one);
    fe_sq(&y2, &y);
    fe_sub(&u, &y2, &one);
    fe_mul(&v, &g_ed_d, &y2);
    fe_add(&v, &v, &one);
    fe_sq(&v2, &v);
    fe_mul(&v3, &v2, &v);
    fe_sq(&v4, &v2);
    fe_mul(&v7, &v4, &v3);
    fe_mul(&uv7, &u, &v7);
    fe_pow(&t, &uv7, ED_EXP_P5_8);
    fe_mul(&x, &u, &v3);
    fe_mul(&x, &x, &t);
    fe_sq(&chk, &x);
    fe_mul(&chk, &chk, &v);
    int ok = fe_equal(&chk, &u);
    if (!ok) {
        fe_neg(&negu, &u);
        if (fe_equal(&chk, &negu)) {
            fe_mul(&x, &x, &g_ed_sqrtm1);
            ok = 1;
        }
    }
    if (!ok) return 0;
    int sign = (s[31] >> 7) & 1;
    if (fe_iszero(&x) && sign) return 0;
    if (fe_isnegative(&x) != sign) fe_neg(&x, &x);
    /* require canonical y < p */
    unsigned char yc[32], sn[32];
    fe_tobytes(yc, &y);
    memcpy(sn, s, 32);
    sn[31] &= 0x7f;
    for (int i = 0; i < 32; i++) if (yc[i] != sn[i]) return 0;
    P->X = x;
    P->Y = y;
    fe_one(&P->Z);
    fe_mul(&P->T, &x, &y);
    return 1;
}

static void ed_tobytes(unsigned char s[32], const edpoint *P) {
    fe zinv, x, y;
    fe_invert(&zinv, &P->Z);
    fe_mul(&x, &P->X, &zinv);
    fe_mul(&y, &P->Y, &zinv);
    fe_tobytes(s, &y);
    s[31] |= (unsigned char)(fe_isnegative(&x) << 7);
}

static void ed_basepoint(edpoint *B) {
    ed_frombytes(B, ED_BASE);
}

/* ================= scalars mod L ================= */
static const uint32_t SC_L[8] = {
    0x5cf5d3edu, 0x5812631au, 0xa2f79cd6u, 0x14def9deu,
    0x00000000u, 0x00000000u, 0x00000000u, 0x10000000u
};

static void sc_from_bytes(uint32_t v[8], const unsigned char s[32]) {
    for (int i = 0; i < 8; i++)
        v[i] = (uint32_t)s[4 * i] | ((uint32_t)s[4 * i + 1] << 8) |
               ((uint32_t)s[4 * i + 2] << 16) | ((uint32_t)s[4 * i + 3] << 24);
}

static void sc_to_bytes(unsigned char s[32], const uint32_t v[8]) {
    for (int i = 0; i < 8; i++) {
        s[4 * i] = (unsigned char)v[i];
        s[4 * i + 1] = (unsigned char)(v[i] >> 8);
        s[4 * i + 2] = (unsigned char)(v[i] >> 16);
        s[4 * i + 3] = (unsigned char)(v[i] >> 24);
    }
}

/* Constant-time conditional subtract of L from a 256-bit remainder. */
static void sc_cond_sub(uint32_t rem[8]) {
    uint64_t borrow = 0;
    uint32_t diff[8];
    for (int i = 0; i < 8; i++) {
        uint64_t d = (uint64_t)rem[i] - (uint64_t)SC_L[i] - borrow;
        diff[i] = (uint32_t)d;
        borrow = (d >> 63) & 1u;
    }
    uint32_t mask = (uint32_t)(borrow - 1u); /* no borrow -> take diff */
    for (int i = 0; i < 8; i++) rem[i] = (rem[i] & ~mask) | (diff[i] & mask);
}

/* Reduce an inlen-byte little-endian integer modulo L. inlen <= 64. */
static void sc_reduce_bytes(uint32_t out[8], const unsigned char *in, size_t inlen) {
    uint32_t rem[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    for (int bit = (int)inlen * 8 - 1; bit >= 0; bit--) {
        uint32_t carry = (in[bit >> 3] >> (bit & 7)) & 1u;
        for (int i = 0; i < 8; i++) {
            uint32_t next = rem[i] >> 31;
            rem[i] = (rem[i] << 1) | carry;
            carry = next;
        }
        sc_cond_sub(rem);
    }
    memcpy(out, rem, sizeof rem);
}

static int sc_is_canonical(const unsigned char s[32]) {
    uint32_t v[8];
    sc_from_bytes(v, s);
    uint64_t borrow = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t d = (uint64_t)v[i] - (uint64_t)SC_L[i] - borrow;
        borrow = (d >> 63) & 1u;
    }
    return borrow == 1; /* v < L */
}

/* out = (a*b + c) mod L, all operands < L. */
static void sc_muladd(uint32_t out[8], const uint32_t a[8], const uint32_t b[8], const uint32_t c[8]) {
    uint32_t prod[16];
    for (int i = 0; i < 16; i++) prod[i] = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < 8; j++) {
            uint64_t t = (uint64_t)a[i] * (uint64_t)b[j] + (uint64_t)prod[i + j] + carry;
            prod[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        prod[i + 8] = (uint32_t)carry;
    }
    uint64_t carry = 0;
    for (int i = 0; i < 16; i++) {
        uint64_t t = (uint64_t)prod[i] + carry + (i < 8 ? (uint64_t)c[i] : 0u);
        prod[i] = (uint32_t)t;
        carry = t >> 32;
    }
    uint32_t rem[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    for (int bit = 511; bit >= 0; bit--) {
        uint32_t bitv = (prod[bit >> 5] >> (bit & 31)) & 1u;
        for (int i = 0; i < 8; i++) {
            uint32_t next = rem[i] >> 31;
            rem[i] = (rem[i] << 1) | bitv;
            bitv = next;
        }
        sc_cond_sub(rem);
    }
    memcpy(out, rem, sizeof rem);
}

static void ed25519_expand_seed(const unsigned char seed[32], unsigned char a[32], unsigned char prefix[32]) {
    unsigned char h[64];
    cosmic_sha512(seed, 32, h);
    memcpy(a, h, 32);
    a[0] &= 248;
    a[31] &= 63;
    a[31] |= 64;
    memcpy(prefix, h + 32, 32);
    cosmic_secure_zero(h, sizeof h);
}

void cosmic_ed25519_public(const unsigned char seed[32], unsigned char out[32]) {
    ed_init();
    unsigned char a[32], prefix[32];
    ed25519_expand_seed(seed, a, prefix);
    edpoint B, A;
    ed_basepoint(&B);
    ed_scalarmult(&A, &B, a);
    ed_tobytes(out, &A);
    cosmic_secure_zero(a, sizeof a);
    cosmic_secure_zero(prefix, sizeof prefix);
}

void cosmic_ed25519_sign(const unsigned char seed[32], const unsigned char *msg, size_t msglen,
                         unsigned char sig[64]) {
    ed_init();
    unsigned char a[32], prefix[32], pub[32], h[64];
    ed25519_expand_seed(seed, a, prefix);
    cosmic_ed25519_public(seed, pub);
    unsigned char *buf = (unsigned char *)malloc(msglen + 64);
    if (!buf) {
        memset(sig, 0, 64);
        cosmic_secure_zero(a, sizeof a);
        cosmic_secure_zero(prefix, sizeof prefix);
        return;
    }
    /* r = SHA-512(prefix || msg) mod L */
    memcpy(buf, prefix, 32);
    if (msglen) memcpy(buf + 32, msg, msglen);
    cosmic_sha512(buf, msglen + 32, h);
    uint32_t r[8], k[8], av[8], S[8];
    sc_reduce_bytes(r, h, 64);
    unsigned char rbytes[32];
    sc_to_bytes(rbytes, r);
    edpoint B, R;
    ed_basepoint(&B);
    ed_scalarmult(&R, &B, rbytes);
    ed_tobytes(sig, &R);
    /* k = SHA-512(R || A || msg) mod L */
    memcpy(buf, sig, 32);
    memcpy(buf + 32, pub, 32);
    if (msglen) memcpy(buf + 64, msg, msglen);
    cosmic_sha512(buf, msglen + 64, h);
    cosmic_secure_zero(buf, msglen + 64);
    free(buf);
    sc_reduce_bytes(k, h, 64);
    sc_from_bytes(av, a);
    sc_muladd(S, k, av, r);
    sc_to_bytes(sig + 32, S);
    cosmic_secure_zero(a, sizeof a);
    cosmic_secure_zero(prefix, sizeof prefix);
    cosmic_secure_zero(h, sizeof h);
    cosmic_secure_zero(r, sizeof r);
    cosmic_secure_zero(k, sizeof k);
    cosmic_secure_zero(av, sizeof av);
    cosmic_secure_zero(S, sizeof S);
}

int cosmic_ed25519_verify(const unsigned char pub[32], const unsigned char *msg, size_t msglen,
                          const unsigned char sig[64]) {
    ed_init();
    if (!sc_is_canonical(sig + 32)) return 0;
    edpoint A, Rp, B, lhs, kA, rhs;
    if (!ed_frombytes(&A, pub)) return 0;
    if (!ed_frombytes(&Rp, sig)) return 0;
    unsigned char *buf = (unsigned char *)malloc(msglen + 64);
    if (!buf) return 0;
    memcpy(buf, sig, 32);
    memcpy(buf + 32, pub, 32);
    if (msglen) memcpy(buf + 64, msg, msglen);
    unsigned char h[64];
    cosmic_sha512(buf, msglen + 64, h);
    free(buf);
    uint32_t k[8];
    sc_reduce_bytes(k, h, 64);
    unsigned char kbytes[32];
    sc_to_bytes(kbytes, k);
    ed_basepoint(&B);
    ed_scalarmult(&lhs, &B, sig + 32);
    ed_scalarmult(&kA, &A, kbytes);
    ed_add(&rhs, &Rp, &kA);
    unsigned char c1[32], c2[32];
    ed_tobytes(c1, &lhs);
    ed_tobytes(c2, &rhs);
    return cosmic_ct_equal(c1, c2, 32);
}
