/* Cosmic ASM v22.3 — portable fixed-width big integer + P-256 ECDSA + RSA verify.
 * This file only ever handles public data (certificates and signatures), so the
 * arithmetic is not required to be constant time; the TLS record layer keeps
 * its own side-channel hardening (see crypto/crypto.h ct_* helpers). */
#include "tls_sig.h"
#include "crypto.h"
#include "cb.h"
#include <string.h>

typedef unsigned __int128 u128;

#define BI_LIMBS 68
#define BI_PROD (2 * BI_LIMBS)

typedef struct { int n; uint64_t w[BI_LIMBS]; } Big;

static void bi_trim(Big *a) { while (a->n > 0 && a->w[a->n - 1] == 0) a->n--; }
static int bi_is_zero(const Big *a) { return a->n == 0; }

static int bi_cmp(const Big *a, const Big *b) {
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (int i = a->n - 1; i >= 0; i--)
        if (a->w[i] != b->w[i]) return a->w[i] < b->w[i] ? -1 : 1;
    return 0;
}

static void bi_add(Big *r, const Big *a, const Big *b) {
    int n = a->n > b->n ? a->n : b->n;
    u128 c = 0;
    Big t;
    memset(t.w, 0, sizeof(t.w));
    for (int i = 0; i < n; i++) {
        u128 s = c;
        if (i < a->n) s += a->w[i];
        if (i < b->n) s += b->w[i];
        t.w[i] = (uint64_t)s;
        c = s >> 64;
    }
    t.n = n;
    if (c && n < BI_LIMBS) t.w[t.n++] = (uint64_t)c;
    bi_trim(&t);
    *r = t;
}

static void bi_sub(Big *r, const Big *a, const Big *b) {
    uint64_t borrow = 0;
    Big t;
    memset(t.w, 0, sizeof(t.w));
    for (int i = 0; i < a->n; i++) {
        u128 sub = (u128)(i < b->n ? b->w[i] : 0) + borrow;
        u128 av = a->w[i];
        t.w[i] = (uint64_t)(av - sub);
        borrow = av < sub;
    }
    t.n = a->n;
    bi_trim(&t);
    *r = t;
}

static void bi_from_be(Big *r, const unsigned char *b, size_t len) {
    memset(r, 0, sizeof(*r));
    size_t i = 0;
    while (i < len && b[i] == 0) i++;
    size_t n = len - i;
    if (n == 0) return;
    int limbs = (int)((n + 7) / 8);
    if (limbs > BI_LIMBS) limbs = BI_LIMBS;
    for (size_t k = 0; k < n; k++) {
        size_t idx = n - 1 - k;
        r->w[k / 8] |= (uint64_t)b[i + idx] << ((k % 8) * 8);
    }
    r->n = limbs;
    bi_trim(r);
}

static void bi_to_be(unsigned char *out, size_t outlen, const Big *a) {
    memset(out, 0, outlen);
    for (size_t k = 0; k < outlen; k++) {
        int limb = (int)(k / 8);
        if (limb >= a->n) break;
        out[outlen - 1 - k] = (unsigned char)(a->w[limb] >> ((k % 8) * 8));
    }
}

static void bi_from_hex(Big *r, const char *hex) {
    unsigned char buf[80];
    size_t n = strlen(hex) / 2, o = 0;
    for (size_t i = 0; i < n && o < sizeof(buf); i++) {
        int hi = hex[2 * i], lo = hex[2 * i + 1];
        hi = hi >= 'a' ? hi - 'a' + 10 : (hi >= 'A' ? hi - 'A' + 10 : hi - '0');
        lo = lo >= 'a' ? lo - 'a' + 10 : (lo >= 'A' ? lo - 'A' + 10 : lo - '0');
        buf[o++] = (unsigned char)((hi << 4) | lo);
    }
    bi_from_be(r, buf, o);
}

static void bi_mul_raw(uint64_t *p, int *pn, const Big *a, const Big *b) {
    int n = a->n + b->n;
    for (int i = 0; i < n && i < BI_PROD; i++) p[i] = 0;
    for (int i = 0; i < a->n; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < b->n; j++) {
            u128 cur = (u128)a->w[i] * b->w[j] + p[i + j] + carry;
            p[i + j] = (uint64_t)cur;
            carry = (uint64_t)(cur >> 64);
        }
        int k = i + b->n;
        while (carry && k < BI_PROD) {
            u128 cur = (u128)p[k] + carry;
            p[k] = (uint64_t)cur;
            carry = (uint64_t)(cur >> 64);
            k++;
        }
    }
    while (n > 0 && p[n - 1] == 0) n--;
    *pn = n;
}

/* Binary long division reduction of an pn*64-bit value modulo m. */
static void bi_mod_reduce(Big *r, const uint64_t *p, int pn, const Big *m) {
    uint64_t rem[BI_LIMBS];
    int rn = m->n + 1;
    if (rn > BI_LIMBS) rn = BI_LIMBS;
    memset(rem, 0, sizeof(rem));
    for (int bit = pn * 64 - 1; bit >= 0; bit--) {
        uint64_t carry = (p[bit >> 6] >> (bit & 63)) & 1;
        for (int i = 0; i < rn; i++) {
            uint64_t nc = rem[i] >> 63;
            rem[i] = (rem[i] << 1) | carry;
            carry = nc;
        }
        int ge = 0;
        if (rem[m->n] != 0) ge = 1;
        else {
            ge = 1;
            for (int i = m->n - 1; i >= 0; i--) {
                if (rem[i] != m->w[i]) { ge = rem[i] > m->w[i]; break; }
            }
        }
        if (ge) {
            u128 borrow = 0;
            for (int i = 0; i < rn; i++) {
                u128 sub = (u128)(i < m->n ? m->w[i] : 0) + borrow;
                u128 av = rem[i];
                rem[i] = (uint64_t)(av - sub);
                borrow = av < sub;
            }
        }
    }
    memset(r, 0, sizeof(*r));
    r->n = m->n;
    for (int i = 0; i < m->n && i < BI_LIMBS; i++) r->w[i] = rem[i];
    bi_trim(r);
}

static void bi_modmul(Big *r, const Big *a, const Big *b, const Big *m) {
    uint64_t p[BI_PROD];
    int pn = 0;
    bi_mul_raw(p, &pn, a, b);
    bi_mod_reduce(r, p, pn, m);
}

static void bi_mod_reduce_big(Big *r, const Big *a, const Big *m) {
    if (bi_cmp(a, m) < 0) { *r = *a; return; }
    uint64_t p[BI_PROD];
    int pn = a->n;
    if (pn > BI_PROD) pn = BI_PROD;
    for (int i = 0; i < pn; i++) p[i] = a->w[i];
    bi_mod_reduce(r, p, pn, m);
}

static void bi_mod_add(Big *r, const Big *a, const Big *b, const Big *m) {
    Big t;
    bi_add(&t, a, b);
    if (bi_cmp(&t, m) >= 0) bi_sub(&t, &t, m);
    *r = t;
}

static void bi_mod_sub(Big *r, const Big *a, const Big *b, const Big *m) {
    if (bi_cmp(a, b) >= 0) { bi_sub(r, a, b); return; }
    Big t;
    bi_add(&t, a, m);
    bi_sub(r, &t, b);
}

static void bi_modpow(Big *r, const Big *base, const Big *exp, const Big *m) {
    Big acc, b;
    memset(&acc, 0, sizeof(acc));
    acc.n = 1;
    acc.w[0] = 1;
    bi_mod_reduce_big(&b, base, m);
    int top = exp->n * 64 - 1;
    for (int bit = top; bit >= 0; bit--) {
        bi_modmul(&acc, &acc, &acc, m);
        if ((exp->w[bit >> 6] >> (bit & 63)) & 1) bi_modmul(&acc, &acc, &b, m);
    }
    *r = acc;
}

static void bi_mod_inv(Big *r, const Big *a, const Big *m) {
    Big e, two;
    memset(&two, 0, sizeof(two));
    two.n = 1;
    two.w[0] = 2;
    bi_sub(&e, m, &two);
    bi_modpow(r, a, &e, m);
}

/* ---------- P-256 (secp256r1) ---------- */
static const char *P256_P_HEX = "FFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF";
static const char *P256_N_HEX = "FFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551";
static const char *P256_GX_HEX = "6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296";
static const char *P256_GY_HEX = "4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5";

typedef struct { Big X, Y, Z; int inf; } JPt;

/* dbl-2001-b (a = -3) */
static void jdouble(JPt *out, const JPt *a, const Big *p) {
    if (a->inf || bi_is_zero(&a->Y)) { out->inf = 1; return; }
    Big delta, gamma, beta, alpha, t1, t2, X3, Y3, Z3;
    bi_modmul(&delta, &a->Z, &a->Z, p);
    bi_modmul(&gamma, &a->Y, &a->Y, p);
    bi_modmul(&beta, &a->X, &gamma, p);
    bi_mod_sub(&t1, &a->X, &delta, p);
    bi_mod_add(&t2, &a->X, &delta, p);
    bi_modmul(&alpha, &t1, &t2, p);
    bi_mod_add(&t1, &alpha, &alpha, p);
    bi_mod_add(&alpha, &t1, &alpha, p);
    bi_modmul(&t1, &alpha, &alpha, p);
    bi_mod_add(&t2, &beta, &beta, p);
    bi_mod_add(&t2, &t2, &t2, p);
    bi_mod_add(&X3, &t2, &t2, p);
    bi_mod_sub(&X3, &t1, &X3, p);
    bi_mod_add(&t1, &a->Y, &a->Z, p);
    bi_modmul(&t1, &t1, &t1, p);
    bi_mod_sub(&t1, &t1, &gamma, p);
    bi_mod_sub(&Z3, &t1, &delta, p);
    bi_mod_sub(&t1, &t2, &X3, p);
    bi_modmul(&t1, &alpha, &t1, p);
    bi_modmul(&t2, &gamma, &gamma, p);
    bi_mod_add(&t2, &t2, &t2, p);
    bi_mod_add(&t2, &t2, &t2, p);
    bi_mod_add(&t2, &t2, &t2, p);
    bi_mod_sub(&Y3, &t1, &t2, p);
    out->X = X3; out->Y = Y3; out->Z = Z3;
    out->inf = bi_is_zero(&Z3);
}

/* General Jacobian addition (add-2007-bl). */
static void jadd(JPt *out, const JPt *a, const JPt *b, const Big *p) {
    if (a->inf) { *out = *b; return; }
    if (b->inf) { *out = *a; return; }
    Big Z1Z1, Z2Z2, U1, U2, S1, S2, H, I, J, R, V, t1, t2, X3, Y3, Z3;
    bi_modmul(&Z1Z1, &a->Z, &a->Z, p);
    bi_modmul(&Z2Z2, &b->Z, &b->Z, p);
    bi_modmul(&U1, &a->X, &Z2Z2, p);
    bi_modmul(&U2, &b->X, &Z1Z1, p);
    bi_modmul(&t1, &b->Z, &Z2Z2, p);
    bi_modmul(&S1, &a->Y, &t1, p);
    bi_modmul(&t2, &a->Z, &Z1Z1, p);
    bi_modmul(&S2, &b->Y, &t2, p);
    if (bi_cmp(&U1, &U2) == 0) {
        if (bi_cmp(&S1, &S2) == 0) { jdouble(out, a, p); return; }
        out->inf = 1;
        return;
    }
    bi_mod_sub(&H, &U2, &U1, p);
    bi_mod_add(&t1, &H, &H, p);
    bi_modmul(&I, &t1, &t1, p);
    bi_modmul(&J, &H, &I, p);
    bi_mod_sub(&t1, &S2, &S1, p);
    bi_mod_add(&R, &t1, &t1, p);
    bi_modmul(&V, &U1, &I, p);
    bi_modmul(&t1, &R, &R, p);
    bi_mod_sub(&X3, &t1, &J, p);
    bi_mod_add(&t2, &V, &V, p);
    bi_mod_sub(&X3, &X3, &t2, p);
    bi_mod_sub(&t1, &V, &X3, p);
    bi_modmul(&t1, &R, &t1, p);
    bi_modmul(&t2, &S1, &J, p);
    bi_mod_add(&t2, &t2, &t2, p);
    bi_mod_sub(&Y3, &t1, &t2, p);
    bi_mod_add(&t1, &a->Z, &b->Z, p);
    bi_modmul(&t1, &t1, &t1, p);
    bi_mod_sub(&t1, &t1, &Z1Z1, p);
    bi_mod_sub(&t1, &t1, &Z2Z2, p);
    bi_modmul(&Z3, &t1, &H, p);
    out->X = X3; out->Y = Y3; out->Z = Z3;
    out->inf = bi_is_zero(&Z3);
}

/* Mixed addition: Jacobian a + affine (bx, by). */
static void jadd_affine(JPt *out, const JPt *a, const Big *bx, const Big *by, const Big *p) {
    JPt b;
    b.X = *bx; b.Y = *by; b.inf = 0;
    memset(&b.Z, 0, sizeof(b.Z));
    b.Z.n = 1;
    b.Z.w[0] = 1;
    jadd(out, a, &b, p);
}

static void scalar_mul(JPt *out, const Big *k, const Big *px, const Big *py, const Big *p) {
    JPt acc, base;
    acc.inf = 1;
    memset(&acc.X, 0, sizeof(Big));
    memset(&acc.Y, 0, sizeof(Big));
    memset(&acc.Z, 0, sizeof(Big));
    base.X = *px; base.Y = *py; base.inf = 0;
    memset(&base.Z, 0, sizeof(base.Z));
    base.Z.n = 1;
    base.Z.w[0] = 1;
    int top = k->n * 64 - 1;
    for (int bit = top; bit >= 0; bit--) {
        jdouble(&acc, &acc, p);
        if ((k->w[bit >> 6] >> (bit & 63)) & 1) jadd(&acc, &acc, &base, p);
    }
    *out = acc;
}

static void jac_to_affine(Big *x, Big *y, const JPt *a, const Big *p) {
    Big zi, zi2, zi3;
    bi_mod_inv(&zi, &a->Z, p);
    bi_modmul(&zi2, &zi, &zi, p);
    bi_modmul(&zi3, &zi2, &zi, p);
    bi_modmul(x, &a->X, &zi2, p);
    bi_modmul(y, &a->Y, &zi3, p);
}

/* Minimal DER: read one TLV, return 1 on success. */
static int der_tlv(const unsigned char *p, size_t len, size_t *pos,
                   unsigned char *tag, const unsigned char **val, size_t *vlen) {
    if (*pos + 2 > len) return 0;
    unsigned char t = p[*pos];
    size_t i = *pos + 1;
    if (p[i] & 0x80) {
        int nbytes = p[i] & 0x7f;
        if (nbytes == 0 || nbytes > 4 || i + 1 + (size_t)nbytes > len) return 0;
        size_t l = 0;
        for (int k = 0; k < nbytes; k++) l = (l << 8) | p[i + 1 + k];
        i += 1 + (size_t)nbytes;
        if (l > len - i) return 0;
        *tag = t; *val = p + i; *vlen = l; *pos = i + l;
        return 1;
    }
    size_t l = p[i];
    i += 1;
    if (l > len - i) return 0;
    *tag = t; *val = p + i; *vlen = l; *pos = i + l;
    return 1;
}

int cosmic_tls_ecdsa_p256_verify(const unsigned char pub_xy[64],
                                 const unsigned char *msg, size_t msglen,
                                 const unsigned char *der, size_t derlen) {
    Big p, n, gx, gy, rx, ry, r, s, e, w, u1, u2, x, y;
    bi_from_hex(&p, P256_P_HEX);
    bi_from_hex(&n, P256_N_HEX);
    bi_from_hex(&gx, P256_GX_HEX);
    bi_from_hex(&gy, P256_GY_HEX);
    bi_from_be(&rx, pub_xy, 32);
    bi_from_be(&ry, pub_xy + 32, 32);
    if (bi_cmp(&rx, &p) >= 0 || bi_cmp(&ry, &p) >= 0) return 0;

    /* signature ::= SEQUENCE { r INTEGER, s INTEGER } */
    size_t pos = 0, seqlen = 0;
    unsigned char tag;
    const unsigned char *seq;
    if (!der_tlv(der, derlen, &pos, &tag, &seq, &seqlen) || tag != 0x30) return 0;
    size_t ipos = 0;
    const unsigned char *v1, *v2;
    size_t l1 = 0, l2 = 0;
    if (!der_tlv(seq, seqlen, &ipos, &tag, &v1, &l1) || tag != 0x02) return 0;
    if (!der_tlv(seq, seqlen, &ipos, &tag, &v2, &l2) || tag != 0x02) return 0;
    if (l1 == 0 || l1 > 33 || l2 == 0 || l2 > 33) return 0;
    bi_from_be(&r, v1, l1);
    bi_from_be(&s, v2, l2);

    if (bi_is_zero(&r) || bi_is_zero(&s)) return 0;
    if (bi_cmp(&r, &n) >= 0 || bi_cmp(&s, &n) >= 0) return 0;

    unsigned char hash[32];
    cosmic_sha256(msg, msglen, hash);
    bi_from_be(&e, hash, 32);
    if (bi_cmp(&e, &n) >= 0) { uint64_t tmp[BI_PROD]; for (int i = 0; i < e.n; i++) tmp[i] = e.w[i]; bi_mod_reduce(&e, tmp, e.n, &n); }

    bi_mod_inv(&w, &s, &n);
    bi_modmul(&u1, &e, &w, &n);
    bi_modmul(&u2, &r, &w, &n);

    JPt P1, P2, R;
    scalar_mul(&P1, &u1, &gx, &gy, &p);
    scalar_mul(&P2, &u2, &rx, &ry, &p);
    jadd(&R, &P1, &P2, &p);
    if (R.inf) return 0;
    jac_to_affine(&x, &y, &R, &p);
    (void)y;
    if (bi_cmp(&x, &n) >= 0) bi_sub(&x, &x, &n);
    return bi_cmp(&x, &r) == 0;
}

/* ---------- RSA ---------- */
static void digest_info_sha256(unsigned char out[19 + 32], const unsigned char hash[32]) {
    static const unsigned char prefix[19] = {
        0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
        0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20
    };
    memcpy(out, prefix, 19);
    memcpy(out + 19, hash, 32);
}

int cosmic_tls_rsa_pkcs1_sha256_verify(const unsigned char *mod_be, size_t modlen,
                                       const unsigned char *exp_be, size_t explen,
                                       const unsigned char *msg, size_t msglen,
                                       const unsigned char *sig, size_t siglen) {
    if (siglen != modlen || modlen < 64 || modlen > 512) return 0;
    Big n, e, s, m;
    bi_from_be(&n, mod_be, modlen);
    bi_from_be(&e, exp_be, explen);
    bi_from_be(&s, sig, siglen);
    if (bi_cmp(&s, &n) >= 0) return 0;
    bi_modpow(&m, &s, &e, &n);
    unsigned char em[512];
    bi_to_be(em, modlen, &m);

    unsigned char hash[32], di[51];
    cosmic_sha256(msg, msglen, hash);
    digest_info_sha256(di, hash);
    size_t ps = modlen - 3 - sizeof(di);
    if (modlen < 3 + sizeof(di) + 8) return 0;
    unsigned char expect[512];
    size_t o = 0;
    expect[o++] = 0x00;
    expect[o++] = 0x01;
    for (size_t i = 0; i < ps; i++) expect[o++] = 0xff;
    expect[o++] = 0x00;
    memcpy(expect + o, di, sizeof(di));
    o += sizeof(di);
    return cosmic_ct_equal(em, expect, modlen) == 1;
}

static void mgf1_sha256(const unsigned char *seed, size_t seedlen,
                        unsigned char *out, size_t outlen) {
    unsigned char counter[4];
    uint32_t c = 0;
    size_t done = 0;
    Sha256Ctx ctx;
    while (done < outlen) {
        counter[0] = (unsigned char)(c >> 24);
        counter[1] = (unsigned char)(c >> 16);
        counter[2] = (unsigned char)(c >> 8);
        counter[3] = (unsigned char)c;
        unsigned char h[32];
        sha256_begin(&ctx);
        sha256_add(&ctx, seed, seedlen);
        sha256_add(&ctx, counter, 4);
        sha256_end(&ctx, h);
        size_t take = outlen - done;
        if (take > 32) take = 32;
        memcpy(out + done, h, take);
        done += take;
        c++;
    }
}

int cosmic_tls_rsa_pss_sha256_verify(const unsigned char *mod_be, size_t modlen,
                                     const unsigned char *exp_be, size_t explen,
                                     const unsigned char *msg, size_t msglen,
                                     const unsigned char *sig, size_t siglen) {
    if (siglen != modlen || modlen < 64 || modlen > 512) return 0;
    Big n, e, s, m;
    bi_from_be(&n, mod_be, modlen);
    bi_from_be(&e, exp_be, explen);
    bi_from_be(&s, sig, siglen);
    bi_modpow(&m, &s, &e, &n);
    unsigned char em[512];
    bi_to_be(em, modlen, &m);

    size_t modbits = 0;
    for (size_t i = 0; i < modlen; i++) {
        if (mod_be[i]) {
            unsigned char b = mod_be[i];
            int bits = 0;
            while (b) { bits++; b >>= 1; }
            modbits = (modlen - i - 1) * 8 + (size_t)bits;
            break;
        }
    }
    if (modbits < 512) return 0;
    size_t emlen = (modbits - 1 + 7) / 8;
    if (emlen > modlen) return 0;
    /* the leading (modlen - emlen) bytes must be zero */
    for (size_t i = 0; i + emlen < modlen; i++) if (em[i]) return 0;
    const unsigned char *E = em + (modlen - emlen);
    size_t hlen = 32;
    size_t dblen = emlen - hlen - 1;
    const unsigned char *H = E + dblen;
    unsigned char mask[512], db[512];
    /* RFC 8017 9.1.2 step 12: the unused bits of maskedDB must be zero */
    size_t unused = 8 * emlen - (modbits - 1);
    unsigned char top_mask = (unsigned char)((0xff << (8 - unused)) & 0xff);
    if (unused && (E[0] & top_mask)) {
        return 0;
    }
    mgf1_sha256(H, hlen, mask, dblen);
    for (size_t i = 0; i < dblen; i++) db[i] = (unsigned char)(E[i] ^ mask[i]);
    db[0] &= (unsigned char)(0xff >> unused);
    /* DB = PS(zeros) || 0x01 || salt */
    size_t i = 0;
    while (i < dblen && db[i] == 0) i++;
    i++;
    size_t saltlen = dblen - i;
    unsigned char mhash[32], h2[32];
    cosmic_sha256(msg, msglen, mhash);
    Sha256Ctx ctx;
    sha256_begin(&ctx);
    unsigned char zero8[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    sha256_add(&ctx, zero8, 8);
    sha256_add(&ctx, mhash, 32);
    sha256_add(&ctx, db + i, saltlen);
    sha256_end(&ctx, h2);
    if (cosmic_ct_equal(H, h2, hlen) != 1) {
        return 0;
    }
    return 1;
}