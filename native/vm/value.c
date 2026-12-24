#include "vm.h"
#include <ctype.h>
#include <math.h>

/* ============================================================
 * BigInt (base 1e9)
 * ============================================================ */
#define BI_BASE 1000000000u

static BigInt *bi_alloc(int len) {
    BigInt *b = xcalloc(1, sizeof(BigInt));
    b->len = len > 0 ? len : 1;
    b->d = xcalloc((size_t)b->len, sizeof(uint32_t));
    b->sign = 0;
    return b;
}
static void bi_trim(BigInt *b) {
    while (b->len > 1 && b->d[b->len - 1] == 0) b->len--;
    if (b->len == 1 && b->d[0] == 0) b->sign = 0;
}

BigInt *bi_from_i64(int64_t v) {
    BigInt *b = bi_alloc(3);
    if (v == 0) { b->sign = 0; return b; }
    uint64_t u;
    if (v < 0) { b->sign = -1; u = (uint64_t)(-(v + 1)) + 1; }
    else { b->sign = 1; u = (uint64_t)v; }
    int n = 0;
    while (u > 0) { b->d[n++] = (uint32_t)(u % BI_BASE); u /= BI_BASE; }
    b->len = n > 0 ? n : 1;
    if (n == 0) b->sign = 0;
    return b;
}

BigInt *bi_from_text(const char *text) {
    int sign = 1;
    const char *p = text;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '-') { sign = -1; p++; }
    else if (*p == '+') p++;
    BigInt *b = bi_alloc(1);
    b->d[0] = 0; b->len = 1; b->sign = 0;
    while (*p && *p != '.' && *p != 'e' && *p != 'E') {
        if (*p < '0' || *p > '9') { p++; continue; }
        b = bi_mul_small(b, 10);
        b = bi_add_small(b, (uint32_t)(*p - '0'));
        p++;
    }
    b->sign = (b->len == 1 && b->d[0] == 0) ? 0 : sign;
    return b;
}

char *bi_to_text(const BigInt *b) {
    StrBuf sb; sb_init(&sb);
    if (b->sign < 0) sb_addc(&sb, '-');
    int len = b->len;
    if (len <= 0) { sb_addc(&sb, '0'); return sb_detach(&sb); }
    sb_addf(&sb, "%u", b->d[len - 1]);
    for (int i = len - 2; i >= 0; i--) sb_addf(&sb, "%09u", b->d[i]);
    return sb_detach(&sb);
}

int bi_is_zero(const BigInt *a) { return a->sign == 0; }

static int bi_cmp_abs(const BigInt *a, const BigInt *b) {
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    for (int i = a->len - 1; i >= 0; i--) {
        if (a->d[i] != b->d[i]) return a->d[i] < b->d[i] ? -1 : 1;
    }
    return 0;
}

int bi_cmp(const BigInt *a, const BigInt *b) {
    if (a->sign != b->sign) return a->sign < b->sign ? -1 : 1;
    if (a->sign == 0) return 0;
    int c = bi_cmp_abs(a, b);
    return a->sign > 0 ? c : -c;
}

static BigInt *bi_add_abs(const BigInt *a, const BigInt *b) {
    int n = (a->len > b->len ? a->len : b->len) + 1;
    BigInt *r = bi_alloc(n);
    uint64_t carry = 0;
    for (int i = 0; i < n; i++) {
        uint64_t cur = carry;
        if (i < a->len) cur += a->d[i];
        if (i < b->len) cur += b->d[i];
        r->d[i] = (uint32_t)(cur % BI_BASE);
        carry = cur / BI_BASE;
    }
    r->len = n;
    r->sign = 1;
    bi_trim(r);
    return r;
}

/* requires |a| >= |b| */
static BigInt *bi_sub_abs(const BigInt *a, const BigInt *b) {
    BigInt *r = bi_alloc(a->len);
    int64_t borrow = 0;
    for (int i = 0; i < a->len; i++) {
        int64_t cur = (int64_t)a->d[i] - borrow - (i < b->len ? (int64_t)b->d[i] : 0);
        if (cur < 0) { cur += BI_BASE; borrow = 1; } else borrow = 0;
        r->d[i] = (uint32_t)cur;
    }
    r->len = a->len;
    r->sign = 1;
    bi_trim(r);
    return r;
}

static BigInt *bi_copy(const BigInt *a);

BigInt *bi_add(const BigInt *a, const BigInt *b) {
    if (a->sign == 0) return bi_copy(b);
    if (b->sign == 0) return bi_copy(a);
    if (a->sign == b->sign) {
        BigInt *r = bi_add_abs(a, b);
        r->sign = a->sign;
        if (r->len == 1 && r->d[0] == 0) r->sign = 0;
        return r;
    }
    int c = bi_cmp_abs(a, b);
    if (c == 0) return bi_from_i64(0);
    if (c > 0) {
        BigInt *r = bi_sub_abs(a, b);
        r->sign = a->sign;
        if (r->len == 1 && r->d[0] == 0) r->sign = 0;
        return r;
    }
    BigInt *r = bi_sub_abs(b, a);
    r->sign = b->sign;
    if (r->len == 1 && r->d[0] == 0) r->sign = 0;
    return r;
}

BigInt *bi_sub(const BigInt *a, const BigInt *b) {
    BigInt nb = *b;
    nb.sign = -b->sign;
    return bi_add(a, &nb);
}

BigInt *bi_mul(const BigInt *a, const BigInt *b) {
    if (a->sign == 0 || b->sign == 0) return bi_from_i64(0);
    int n = a->len + b->len;
    BigInt *r = bi_alloc(n + 1);
    for (int i = 0; i < a->len; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < b->len; j++) {
            uint64_t cur = (uint64_t)r->d[i + j] + (uint64_t)a->d[i] * b->d[j] + carry;
            r->d[i + j] = (uint32_t)(cur % BI_BASE);
            carry = cur / BI_BASE;
        }
        int k = i + b->len;
        while (carry > 0) {
            uint64_t cur = (uint64_t)r->d[k] + carry;
            r->d[k] = (uint32_t)(cur % BI_BASE);
            carry = cur / BI_BASE;
            k++;
        }
    }
    r->len = n + 1;
    r->sign = a->sign * b->sign;
    bi_trim(r);
    return r;
}

BigInt *bi_mul_small(const BigInt *a, uint32_t m) {
    if (a->sign == 0 || m == 0) return bi_from_i64(0);
    BigInt *r = bi_alloc(a->len + 1);
    uint64_t carry = 0;
    for (int i = 0; i < a->len; i++) {
        uint64_t cur = (uint64_t)a->d[i] * m + carry;
        r->d[i] = (uint32_t)(cur % BI_BASE);
        carry = cur / BI_BASE;
    }
    r->d[a->len] = (uint32_t)(carry % BI_BASE);
    int extra = (int)(carry / BI_BASE);
    if (extra) { r->d[a->len] = (uint32_t)carry; }
    r->len = a->len + 1;
    r->sign = a->sign;
    bi_trim(r);
    return r;
}

BigInt *bi_div_small(const BigInt *a, uint32_t m, uint32_t *rem_out) {
    BigInt *r = bi_alloc(a->len);
    uint64_t rem = 0;
    for (int i = a->len - 1; i >= 0; i--) {
        uint64_t cur = rem * BI_BASE + a->d[i];
        r->d[i] = (uint32_t)(cur / m);
        rem = cur % m;
    }
    r->len = a->len;
    r->sign = a->sign;
    bi_trim(r);
    if (r->len == 1 && r->d[0] == 0) r->sign = 0;
    if (rem_out) *rem_out = (uint32_t)rem;
    return r;
}

BigInt *bi_add_small(const BigInt *a, uint32_t v) {
    BigInt vb;
    uint32_t limbs[1] = { v };
    memset(&vb, 0, sizeof(vb));
    vb.sign = v ? 1 : 0;
    vb.len = 1;
    vb.d = limbs;
    return bi_add(a, &vb);
}

static BigInt *bi_copy(const BigInt *a) {
    BigInt *r = bi_alloc(a->len);
    memcpy(r->d, a->d, (size_t)a->len * sizeof(uint32_t));
    r->len = a->len;
    r->sign = a->sign;
    return r;
}

BigInt *bi_divmod(const BigInt *a, const BigInt *b, BigInt **rem_out, int floor_div) {
    if (b->sign == 0) { if (rem_out) *rem_out = NULL; return NULL; }
    if (a->sign == 0) {
        if (rem_out) *rem_out = bi_from_i64(0);
        return bi_from_i64(0);
    }
    int cmp = bi_cmp_abs(a, b);
    if (cmp < 0) {
        if (rem_out) *rem_out = bi_copy(a);
        BigInt *q = bi_from_i64(0);
        if (floor_div && a->sign != b->sign) {
            q = bi_from_i64(-1);
            if (rem_out) *rem_out = bi_add(a, b);
        }
        return q;
    }
    if (b->len == 1) {
        uint32_t rem = 0;
        BigInt *q = bi_div_small(a, b->d[0], &rem);
        q->sign = (q->len == 1 && q->d[0] == 0) ? 0 : a->sign * b->sign;
        BigInt *r = bi_from_i64(rem);
        if (a->sign < 0) r->sign = -r->sign;
        if (floor_div && r->sign != 0 && a->sign != b->sign) {
            q = bi_sub(q, bi_from_i64(1));
            r = bi_add(r, b);
        }
        if (rem_out) *rem_out = r;
        return q;
    }
    BigInt *q = bi_alloc(a->len);
    BigInt *r = bi_from_i64(0);
    for (int i = a->len - 1; i >= 0; i--) {
        /* r = r * BASE + d[i] : shift limbs (note r is base 1e9, so insert at bottom) */
        BigInt *shifted = bi_alloc(r->len + 1);
        shifted->d[0] = a->d[i];
        for (int k = 0; k < r->len; k++) shifted->d[k + 1] = r->d[k];
        shifted->len = r->len + 1;
        shifted->sign = 1;
        bi_trim(shifted);
        r = shifted;
        uint32_t lo = 0, hi = BI_BASE - 1;
        int lo_ok = 0;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo + 1) / 2;
            BigInt *tryv = bi_mul_small(b, mid);
            tryv->sign = 1;
            int c = bi_cmp_abs(tryv, r);
            if (c <= 0) { lo = mid; lo_ok = 1; }
            else hi = mid - 1;
        }
        (void)lo_ok;
        q->d[i] = lo;
        if (lo > 0) {
            BigInt *prod = bi_mul_small(b, lo);
            prod->sign = 1;
            r = bi_sub_abs(r, prod);
        }
    }
    q->len = a->len;
    q->sign = a->sign * b->sign;
    bi_trim(q);
    if (q->len == 1 && q->d[0] == 0) q->sign = 0;
    r->sign = a->sign;
    bi_trim(r);
    if (r->len == 1 && r->d[0] == 0) r->sign = 0;
    if (floor_div && r->sign != 0 && a->sign != b->sign) {
        q = bi_sub(q, bi_from_i64(1));
        r = bi_add(r, b);
    }
    if (rem_out) *rem_out = r;
    return q;
}

BigInt *bi_pow(const BigInt *a, int64_t exp, int *ok) {
    if (ok) *ok = 0;
    if (exp < 0) return NULL;
    if (exp > 10000) return NULL;
    BigInt *result = bi_from_i64(1);
    BigInt *base = bi_copy(a);
    int64_t e = exp;
    while (e > 0) {
        if (e & 1) result = bi_mul(result, base);
        e >>= 1;
        if (e) base = bi_mul(base, base);
        if (result->len > 120000) return NULL;
    }
    if (ok) *ok = 1;
    return result;
}

char *bi_to_hex(const BigInt *b) {
    if (b->sign == 0) return xstrdup("0");
    BigInt *cur = bi_copy(b);
    cur->sign = 1;
    StrBuf sb; sb_init(&sb);
    while (!(cur->len == 1 && cur->d[0] == 0)) {
        uint32_t rem = 0;
        cur = bi_div_small(cur, 16, &rem);
        cur->sign = (cur->len == 1 && cur->d[0] == 0) ? 0 : 1;
        sb_addc(&sb, "0123456789abcdef"[rem & 0xF]);
    }
    if (b->sign < 0) sb_addc(&sb, '-');
    /* reverse */
    char *s = sb_detach(&sb);
    size_t n = strlen(s);
    for (size_t i = 0; i < n / 2; i++) { char t = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = t; }
    return s;
}

BigInt *bi_from_hex(const char *hex, int *ok) {
    if (ok) *ok = 1;
    const char *p = hex;
    while (*p == ' ') p++;
    int sign = 1;
    if (*p == '-') { sign = -1; p++; }
    else if (*p == '+') p++;
    if (str_starts_ci(p, "0x")) p += 2;
    BigInt *r = bi_from_i64(0);
    for (; *p; p++) {
        int digit;
        if (*p >= '0' && *p <= '9') digit = *p - '0';
        else if (*p >= 'a' && *p <= 'f') digit = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') digit = *p - 'A' + 10;
        else { if (ok) *ok = 0; break; }
        r = bi_mul_small(r, 16);
        r = bi_add_small(r, (uint32_t)digit);
    }
    if (r->sign != 0) r->sign = sign;
    return r;
}

/* ============================================================
 * v21: BigInt bitwise / shift (base 1e9 <-> base 2^32 words)
 * ============================================================ */
static uint32_t *bi_to_words(const BigInt *a, size_t *outn) {
    size_t cap = (size_t)a->len * 2 + 4;
    uint32_t *w = (uint32_t *)xcalloc(cap, sizeof(uint32_t));
    size_t n = 0;
    if (a->sign != 0) {
        BigInt *cur = bi_copy(a);
        cur->sign = 1;
        while (!(cur->len == 1 && cur->d[0] == 0)) {
            uint64_t rem = 0;
            for (int i = cur->len - 1; i >= 0; i--) {
                uint64_t v = rem * (uint64_t)BI_BASE + (uint64_t)cur->d[i];
                cur->d[i] = (uint32_t)(v >> 32);
                rem = v & 0xFFFFFFFFu;
            }
            bi_trim(cur);
            if (cur->len == 1 && cur->d[0] == 0) cur->sign = 0;
            if (n >= cap) {
                cap *= 2;
                w = (uint32_t *)xrealloc(w, cap * sizeof(uint32_t));
            }
            w[n++] = (uint32_t)rem;
        }
    }
    *outn = n;
    return w;
}

static BigInt *bi_from_words(const uint32_t *w, size_t n, int sign) {
    while (n > 0 && w[n - 1] == 0) n--;
    if (n == 0) return bi_from_i64(0);
    BigInt *r = bi_from_i64(0);
    for (size_t i = n; i-- > 0; ) {
        BigInt *nr = bi_alloc(r->len + 3);
        uint64_t carry = w[i];
        for (int k = 0; k < r->len; k++) {
            uint64_t cur = (uint64_t)r->d[k] * 4294967296ULL + carry;
            nr->d[k] = (uint32_t)(cur % BI_BASE);
            carry = cur / BI_BASE;
        }
        int k = r->len;
        while (carry > 0) {
            nr->d[k++] = (uint32_t)(carry % BI_BASE);
            carry /= BI_BASE;
        }
        nr->len = k;
        nr->sign = (k == 1 && nr->d[0] == 0) ? 0 : 1;
        bi_trim(nr);
        r = nr;
    }
    if (r->sign != 0) r->sign = sign < 0 ? -1 : 1;
    else r->sign = 0;
    return r;
}

static void twos_from_mag(const uint32_t *mag, size_t n, uint32_t *w, size_t W, int neg) {
    for (size_t i = 0; i < W; i++) w[i] = 0;
    for (size_t i = 0; i < n && i < W; i++) w[i] = mag[i];
    if (!neg) return;
    for (size_t i = 0; i < W; i++) w[i] = ~w[i];
    uint64_t carry = 1;
    for (size_t i = 0; i < W; i++) {
        uint64_t s = (uint64_t)w[i] + carry;
        w[i] = (uint32_t)s;
        carry = s >> 32;
    }
}

static BigInt *bi_from_twos(uint32_t *w, size_t W) {
    while (W > 0 && w[W - 1] == 0) W--;
    if (W == 0) return bi_from_i64(0);
    int neg = (w[W - 1] & 0x80000000u) != 0;
    if (!neg) return bi_from_words(w, W, 1);
    uint64_t carry = 1;
    for (size_t i = 0; i < W; i++) {
        uint64_t s = (uint64_t)(uint32_t)~w[i] + carry;
        w[i] = (uint32_t)s;
        carry = s >> 32;
    }
    return bi_from_words(w, W, -1);
}

static BigInt *bi_bitop(const BigInt *a, const BigInt *b, int op) {
    size_t na = 0, nb = 0;
    uint32_t *ma = bi_to_words(a, &na);
    uint32_t *mb = bi_to_words(b, &nb);
    size_t W = (na > nb ? na : nb) + 2;
    uint32_t *ta = (uint32_t *)xcalloc(W, sizeof(uint32_t));
    uint32_t *tb = (uint32_t *)xcalloc(W, sizeof(uint32_t));
    twos_from_mag(ma, na, ta, W, a->sign < 0);
    twos_from_mag(mb, nb, tb, W, b->sign < 0);
    for (size_t i = 0; i < W; i++) {
        if (op == 0) ta[i] &= tb[i];
        else if (op == 1) ta[i] |= tb[i];
        else ta[i] ^= tb[i];
    }
    BigInt *r = bi_from_twos(ta, W);
    free(ma); free(mb); free(ta); free(tb);
    return r;
}

BigInt *bi_bitand(const BigInt *a, const BigInt *b) { return bi_bitop(a, b, 0); }
BigInt *bi_bitor(const BigInt *a, const BigInt *b) { return bi_bitop(a, b, 1); }
BigInt *bi_bitxor(const BigInt *a, const BigInt *b) { return bi_bitop(a, b, 2); }
BigInt *bi_bitnot(const BigInt *a) { return bi_sub(bi_from_i64(-1), a); }

BigInt *bi_shl(const BigInt *a, uint64_t shift) {
    if (a->sign == 0 || shift == 0) return bi_copy(a);
    if (shift > 1000000ull) return NULL;
    size_t na = 0;
    uint32_t *ma = bi_to_words(a, &na);
    size_t ws = (size_t)(shift >> 5);
    unsigned b = (unsigned)(shift & 31);
    if (na + ws > 120002) { free(ma); return NULL; }
    size_t W = ws + na + 2;
    uint32_t *o = (uint32_t *)xcalloc(W, sizeof(uint32_t));
    if (b == 0) {
        memcpy(o + ws, ma, na * sizeof(uint32_t));
    } else {
        for (size_t i = 0; i < na; i++) {
            uint64_t v = ((uint64_t)ma[i]) << b;
            o[ws + i] |= (uint32_t)v;
            o[ws + i + 1] |= (uint32_t)(v >> 32);
        }
    }
    BigInt *r = bi_from_words(o, W, a->sign);
    free(ma); free(o);
    return r;
}

BigInt *bi_shr(const BigInt *a, uint64_t shift) {
    if (a->sign == 0 || shift == 0) return bi_copy(a);
    size_t na = 0;
    uint32_t *ma = bi_to_words(a, &na);
    size_t ws = (size_t)(shift >> 5);
    unsigned b = (unsigned)(shift & 31);
    int neg = a->sign < 0;
    if (ws >= na) {
        free(ma);
        return neg ? bi_from_i64(-1) : bi_from_i64(0);
    }
    size_t outn = na - ws;
    uint32_t *o = (uint32_t *)xcalloc(outn, sizeof(uint32_t));
    int rem = 0;
    for (size_t i = 0; i < ws; i++) if (ma[i]) rem = 1;
    if (b && (ma[ws] & ((1u << b) - 1u))) rem = 1;
    for (size_t i = 0; i < outn; i++) {
        uint32_t lo = ma[i + ws] >> b;
        uint32_t hi = (b && i + ws + 1 < na) ? (ma[i + ws + 1] << (32 - b)) : 0;
        o[i] = lo | hi;
    }
    BigInt *q = bi_from_words(o, outn, 1);
    free(ma); free(o);
    if (!neg) return q;
    if (rem) q = bi_add(q, bi_from_i64(1));
    return bi_sub(bi_from_i64(0), q);
}

int bi_fits_i64(const BigInt *a, int64_t *out) {
    if (a->sign == 0) { if (out) *out = 0; return 1; }
    if (a->len > 3) return 0;
    __int128 v = 0;
    for (int i = a->len - 1; i >= 0; i--) v = v * 1000000000 + a->d[i];
    if (a->sign < 0) v = -v;
    if (v < (__int128)INT64_MIN || v > (__int128)INT64_MAX) return 0;
    if (out) *out = (int64_t)v;
    return 1;
}

/* Exact comparison: |b| vs m * 2^e (both non-negative). */
static int cmp_mag_pow2(const BigInt *b, uint64_t m, int e) {
    BigInt *ab = bi_copy(b);
    ab->sign = ab->sign ? 1 : 0;
    BigInt *mb = bi_from_i64((int64_t)m);
    mb->sign = mb->sign ? 1 : 0;
    BigInt *lhs;
    BigInt *rhs;
    if (e >= 0) {
        lhs = ab;
        rhs = bi_shl(mb, (uint64_t)e);
    } else {
        lhs = bi_shl(ab, (uint64_t)(-e));
        rhs = mb;
    }
    if (!lhs || !rhs) return bi_cmp(ab, mb);
    return bi_cmp(lhs, rhs);
}

/* Compare a finite/infinite double with a BigInt.  *ok = 0 for NaN. */
static int compare_bigint_double(const BigInt *b, double d, int *ok) {
    if (ok) *ok = 1;
    if (isnan(d)) { if (ok) *ok = 0; return 0; }
    if (isinf(d)) return d > 0 ? -1 : 1;
    int bneg = b->sign < 0;
    int bzero = b->sign == 0;
    int dneg = signbit(d) != 0 && d != 0.0;
    int dzero = d == 0.0;
    if (bzero && dzero) return 0;
    if (bzero) return dneg ? 1 : -1;
    if (dzero) return bneg ? -1 : 1;
    if (bneg != dneg) return bneg ? -1 : 1;
    uint64_t bits;
    memcpy(&bits, &d, sizeof(bits));
    int bexp = (int)((bits >> 52) & 0x7FF);
    uint64_t frac = bits & ((1ULL << 52) - 1);
    uint64_t m;
    int e;
    if (bexp == 0) { m = frac; e = -1074; }
    else { m = (1ULL << 52) | frac; e = bexp - 1023 - 52; }
    int c = cmp_mag_pow2(b, m, e);
    return dneg ? -c : c;
}

double bi_to_double(const BigInt *a) {
    int sign = a->sign;
    BigInt *b = bi_copy(a);
    b->sign = 1;
    char *s = bi_to_text(b);
    double d = strtod(s, NULL);
    free(s);
    return sign < 0 ? -d : d;
}

/* ============================================================
 * Value helpers
 * ============================================================ */
Value v_none(void) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_NONE; return v; }
Value v_int(int64_t i) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_INT; v.u.i = i; return v; }
Value v_float(double f) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_FLOAT; v.u.f = f; return v; }
Value v_text(const char *s) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_TEXT; v.u.s = xstrdup(s ? s : ""); return v; }
Value v_complex(double re, double im) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_COMPLEX; v.u.c.re = re; v.u.c.im = im; return v; }
Value v_bigint(BigInt *b) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_BIGINT; v.u.big = b; return v; }
Value v_array(ArrayVal *a) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_ARRAY; v.u.arr = a; return v; }
Value v_record(RecordVal *r) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_RECORD; v.u.rec = r; return v; }
Value v_bytes(BytesVal *b) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_BYTES; v.u.bytes = b; return v; }
Value v_copy(Value v) { return v; }

int v_is_number(const Value *v) {
    return v->tag == V_INT || v->tag == V_FLOAT || v->tag == V_BIGINT || v->tag == V_COMPLEX;
}

double v_as_double(const Value *v, int *ok) {
    if (ok) *ok = 1;
    switch (v->tag) {
        case V_INT: return (double)v->u.i;
        case V_FLOAT: return v->u.f;
        case V_BIGINT: return bi_to_double(v->u.big);
        case V_COMPLEX: if (v->u.c.im != 0) { if (ok) *ok = 0; } return v->u.c.re;
        case V_TEXT: {
            char *end = NULL;
            double d = strtod(v->u.s, &end);
            if (end == v->u.s || *end) { if (ok) *ok = 0; }
            return d;
        }
        default: if (ok) *ok = 0; return 0;
    }
}

int v_truthy(const Value *v) {
    switch (v->tag) {
        case V_NONE: return 0;
        case V_INT: return v->u.i != 0;
        case V_FLOAT: return v->u.f != 0.0;
        case V_BIGINT: return !bi_is_zero(v->u.big);
        case V_COMPLEX: return v->u.c.re != 0 || v->u.c.im != 0;
        case V_TEXT: return v->u.s && v->u.s[0] != 0;
        default: return 1;
    }
}

char *v_format_double(double d, int precision) {
    if (precision < 1) precision = 1;
    if (precision > 17) precision = 17;
    char buf[64];
    snprintf(buf, sizeof(buf), "%.*g", precision, d);
    /* Python prints -0.0 as "-0"; C also prints "-0". ok */
    return xstrdup(buf);
}

char *v_format(const Value *v, int precision) {
    switch (v->tag) {
        case V_NONE: return xstrdup("");
        case V_INT: { char buf[32]; snprintf(buf, sizeof(buf), "%lld", (long long)v->u.i); return xstrdup(buf); }
        case V_FLOAT: return v_format_double(v->u.f, precision);
        case V_TEXT: return xstrdup(v->u.s ? v->u.s : "");
        case V_BIGINT: return bi_to_text(v->u.big);
        case V_COMPLEX: {
            StrBuf sb; sb_init(&sb);
            char *re = v_format_double(v->u.c.re, precision);
            sb_adds(&sb, re);
            free(re);
            char *im = v_format_double(fabs(v->u.c.im), precision);
            if (signbit(v->u.c.im)) sb_addc(&sb, '-');
            else sb_addc(&sb, '+');
            /* format_double of -fabs could produce "-0"; handle sign explicitly */
            sb_adds(&sb, im);
            sb_addc(&sb, 'i');
            free(im);
            return sb_detach(&sb);
        }
        default: return xstrdup("");
    }
}

char *v_to_string(const Value *v, int precision) {
    if (v->tag == V_ARRAY || v->tag == V_RECORD || v->tag == V_BYTES) {
        if (v->tag == V_ARRAY && !v->u.arr->is_matrix) {
            StrBuf sb; sb_init(&sb);
            sb_addc(&sb, '[');
            for (size_t i = 0; i < v->u.arr->len; i++) {
                if (i) sb_adds(&sb, ", ");
                char *s = v_format_double(v->u.arr->data[i], precision);
                sb_adds(&sb, s);
                free(s);
            }
            sb_addc(&sb, ']');
            return sb_detach(&sb);
        }
        return xstrdup("");
    }
    return v_format(v, precision);
}

int v_equals_text(const Value *v, const char *text, int precision) {
    char *s = v_format(v, precision);
    int eq = str_ieq(s, text);
    free(s);
    /* numeric equality fallback: 3.0 vs "3" */
    if (!eq && v_is_number(v)) {
        char *end = NULL;
        double d = strtod(text, &end);
        if (end && *end == 0 && end != text) {
            int ok = 1;
            double a = v_as_double(v, &ok);
            if (ok && a == d) eq = 1;
        }
    }
    return eq;
}

int v_equal(const Value *a, const Value *b, int precision) {
    if (v_is_number(a) && v_is_number(b)) {
        int ok1 = 1, ok2 = 1;
        if (a->tag == V_BIGINT || b->tag == V_BIGINT) {
            if (a->tag == V_INT || b->tag == V_INT || (a->tag == V_BIGINT && b->tag == V_BIGINT)) {
                int64_t ai = a->tag == V_INT ? a->u.i : 0;
                int64_t bi = b->tag == V_INT ? b->u.i : 0;
                BigInt *x = a->tag == V_BIGINT ? a->u.big : bi_from_i64(ai);
                BigInt *y = b->tag == V_BIGINT ? b->u.big : bi_from_i64(bi);
                return bi_cmp(x, y) == 0;
            }
        }
        /* v21: exact int/bigint vs float equality (no double rounding loss) */
        if (a->tag == V_FLOAT && (b->tag == V_INT || b->tag == V_BIGINT)) {
            BigInt *tmp = b->tag == V_INT ? bi_from_i64(b->u.i) : NULL;
            const BigInt *bi = b->tag == V_BIGINT ? b->u.big : tmp;
            int ok = 1;
            int c = compare_bigint_double(bi, a->u.f, &ok);
            return ok && c == 0;
        }
        if (b->tag == V_FLOAT && (a->tag == V_INT || a->tag == V_BIGINT)) {
            BigInt *tmp = a->tag == V_INT ? bi_from_i64(a->u.i) : NULL;
            const BigInt *bi = a->tag == V_BIGINT ? a->u.big : tmp;
            int ok = 1;
            int c = compare_bigint_double(bi, b->u.f, &ok);
            return ok && c == 0;
        }
        double x = v_as_double(a, &ok1), y = v_as_double(b, &ok2);
        if (ok1 && ok2) return x == y;
    }
    if (a->tag == V_TEXT && b->tag == V_TEXT) {
        if (a->u.s == b->u.s) return 1; /* v18: interned pointers are canonical */
        return strcmp(a->u.s, b->u.s) == 0;
    }
    if (a->tag == V_NONE && b->tag == V_NONE) return 1;
    char *sa = v_format(a, precision), *sb = v_format(b, precision);
    int eq = strcmp(sa, sb) == 0;
    free(sa); free(sb);
    return eq;
}

int v_compare(const Value *a, const Value *b, int *ok) {
    if (ok) *ok = 1;
    if (v_is_number(a) && v_is_number(b)) {
        if (a->tag == V_BIGINT && b->tag == V_BIGINT) return bi_cmp(a->u.big, b->u.big);
        if ((a->tag == V_BIGINT || b->tag == V_BIGINT) &&
            (a->tag == V_INT || a->tag == V_BIGINT) && (b->tag == V_INT || b->tag == V_BIGINT)) {
            BigInt *x = a->tag == V_BIGINT ? a->u.big : bi_from_i64(a->u.i);
            BigInt *y = b->tag == V_BIGINT ? b->u.big : bi_from_i64(b->u.i);
            return bi_cmp(x, y);
        }
        /* v21: exact int/bigint vs float ordering */
        if (a->tag == V_FLOAT && (b->tag == V_INT || b->tag == V_BIGINT)) {
            BigInt *tmp = b->tag == V_INT ? bi_from_i64(b->u.i) : NULL;
            const BigInt *bi = b->tag == V_BIGINT ? b->u.big : tmp;
            int ok2 = 1;
            int c = compare_bigint_double(bi, a->u.f, &ok2);
            if (!ok2) { if (ok) *ok = 0; return 0; }
            return -c;
        }
        if (b->tag == V_FLOAT && (a->tag == V_INT || a->tag == V_BIGINT)) {
            BigInt *tmp = a->tag == V_INT ? bi_from_i64(a->u.i) : NULL;
            const BigInt *bi = a->tag == V_BIGINT ? a->u.big : tmp;
            int ok2 = 1;
            int c = compare_bigint_double(bi, b->u.f, &ok2);
            if (!ok2) { if (ok) *ok = 0; return 0; }
            return c;
        }
        int ok1 = 1, ok2 = 1;
        double x = v_as_double(a, &ok1), y = v_as_double(b, &ok2);
        if (ok1 && ok2) return x < y ? -1 : x > y ? 1 : 0;
        if (ok) *ok = 0;
        return 0;
    }
    if (a->tag == V_TEXT && b->tag == V_TEXT) {
        if (a->u.s == b->u.s) return 0; /* v18: interned pointers are canonical */
        int c = strcmp(a->u.s, b->u.s);
        return c < 0 ? -1 : c > 0 ? 1 : 0;
    }
    if (ok) *ok = 0;
    return 0;
}
