#include "vm.h"
#include <ctype.h>
#include <math.h>

/* Exact comparison: |b| vs m * 2^e (both non-negative). */
static int cmp_mag_pow2(const BigInt *b, uint64_t m, int e) {
    BigInt ab = *b;
    ab.sign = b->sign ? 1 : 0;
    BigInt *mb = bi_from_i64((int64_t)m);
    mb->sign = mb->sign ? 1 : 0;
    BigInt *lhs;
    BigInt *rhs;
    if (e >= 0) {
        lhs = &ab;
        rhs = bi_shl(mb, (uint64_t)e);
    } else {
        lhs = bi_shl(&ab, (uint64_t)(-e));
        rhs = mb;
    }
    if (!lhs || !rhs) return bi_cmp(&ab, mb);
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


/* ============================================================
 * Value helpers
 * ============================================================ */
Value v_none(void) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_NONE; return v; }
Value v_int(int64_t i) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_INT; v.u.i = i; return v; }
Value v_float(double f) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_FLOAT; v.u.f = f; return v; }
Value v_text(const char *s) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_TEXT; v.u.s = xstrdup(s ? s : ""); return v; }
Value v_text_borrowed(const char *s) { Value v; memset(&v, 0, sizeof(v)); v.tag = V_TEXT; v.u.s = (char *)(s ? s : ""); return v; }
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
