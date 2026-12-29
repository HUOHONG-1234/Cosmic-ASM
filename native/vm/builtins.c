#include "vm.h"
#include "cpu.h"
#include "task.h"
#include "d2d.h"
#include "gl.h"
#include "audio.h"
#include "gui.h"
#include "crypto.h"
#include "cbc.h"
#include "typeinfo.h"
#include "tls13.h"
#include <errno.h>
#include <ctype.h>
#include <complex.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

/* v23.5: SIMD helpers for scalar double loops (defined next to the matrix
 * section, used by the early array builtins too). */
static double kd_dot(const Vm *vm, const double *a, const double *b, size_t n);
static double kd_sum(const Vm *vm, const double *a, size_t n);

/* ============================================================
 * Argument helpers
 * ============================================================ */
static double arg_num(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    Value v = args[i];
    if (v.tag == V_INT) return (double)v.u.i;
    if (v.tag == V_FLOAT) return v.u.f;
    if (v.tag == V_BIGINT) return bi_to_double(v.u.big);
    if (v.tag == V_TEXT) {
        char *end = NULL;
        double d = strtod(v.u.s, &end);
        if (end == v.u.s || *end) vm_fail_or_warn(vm, "%s expects numeric arguments", who);
        return d;
    }
    vm_fail_or_warn(vm, "%s expects numeric arguments", who);
    return 0;
}
static int64_t arg_int(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    if (args[i].tag == V_INT) return args[i].u.i; /* exact: no double round-trip */
    if (args[i].tag == V_BIGINT) {
        int64_t iv = 0;
        if (!bi_fits_i64(args[i].u.big, &iv)) {
            vm_fail_or_warn(vm, "%s expects integer arguments", who);
            return 0;
        }
        return iv;
    }
    double d = arg_num(vm, args, argc, i, who);
    if (d != floor(d)) vm_fail_or_warn(vm, "%s expects integer arguments", who);
    return (int64_t)d;
}
static const char *arg_str(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    Value v = args[i];
    if (v.tag == V_TEXT) return v.u.s;
    if (v.tag == V_INT) { char buf[32]; snprintf(buf, sizeof(buf), "%lld", (long long)v.u.i); return xstrdup(buf); }
    if (v.tag == V_FLOAT) return v_format(&v, vm->precision);
    if (v.tag == V_BIGINT) return bi_to_text(v.u.big);
    vm_fail_or_warn(vm, "%s expects text arguments", who);
    return "";
}
static ArrayVal *arg_arr(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    if (args[i].tag != V_ARRAY) vm_fail_or_warn(vm, "%s expects an array argument", who);
    return args[i].u.arr;
}
static BytesVal *arg_bytes(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    if (args[i].tag != V_BYTES) vm_fail_or_warn(vm, "%s expects a bytes argument", who);
    return args[i].u.bytes;
}
/* Raw byte view for v13 binary APIs: bytes as-is, legacy `bytes X = [...]`
 * byte arrays (converted), and optionally text as its UTF-8 payload. */
typedef struct { const unsigned char *data; size_t len; unsigned char *owned; } BinArg;
static BinArg bin_arg(Vm *vm, Value *args, int argc, int i, const char *who, int allow_text) {
    BinArg out = {NULL, 0, NULL};
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    Value v = args[i];
    if (v.tag == V_BYTES) { out.data = v.u.bytes->data; out.len = v.u.bytes->len; return out; }
    if (allow_text && v.tag == V_TEXT) { out.data = (const unsigned char *)v.u.s; out.len = strlen(v.u.s); return out; }
    if (v.tag == V_ARRAY) {
        ArrayVal *a = v.u.arr;
        unsigned char *buf = (unsigned char *)xcalloc(a->len ? a->len : 1, 1);
        for (size_t k = 0; k < a->len; k++) {
            double d = a->data[k];
            if (!(d >= 0 && d <= 255) || d != floor(d)) {
                free(buf);
                vm_fail_or_warn(vm, "%s expects byte values in 0..255", who);
            }
            buf[k] = (unsigned char)d;
        }
        out.data = buf; out.len = a->len; out.owned = buf;
        return out;
    }
    if (allow_text) vm_fail_or_warn(vm, "%s expects bytes or text arguments", who);
    vm_fail_or_warn(vm, "%s expects bytes arguments", who);
    return out;
}
static void bin_release(BinArg *b) {
    if (b->owned) { cosmic_secure_zero(b->owned, b->len); free(b->owned); b->owned = NULL; }
    b->data = NULL; b->len = 0;
}
static Value bytes_new(const unsigned char *data, size_t len) {
    BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
    b->len = len;
    b->cap = len;
    b->data = (unsigned char *)gc_data_alloc(len ? len : 1, 1);
    if (len) memcpy(b->data, data, len);
    return v_bytes(b);
}
static Value bytes_hex_text(Vm *vm, const unsigned char *data, size_t len) {
    static const char hx[] = "0123456789abcdef";
    char *out = xcalloc(1, len * 2 + 1);
    for (size_t i = 0; i < len; i++) {
        out[2 * i] = hx[data[i] >> 4];
        out[2 * i + 1] = hx[data[i] & 15];
    }
    out[len * 2] = 0;
    Value v = vm_text(vm, out);
    free(out);
    return v;
}

/* ============================================================
 * Math builtins
 * ============================================================ */
static int arg_is_complex(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    if (args[i].tag == V_COMPLEX) return 1;
    if (vm->math_mode == MATH_COMPLEX) return 1;
    return 0;
}
static double complex arg_cplx(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    Value v = args[i];
    if (v.tag == V_COMPLEX) return v.u.c.re + v.u.c.im * I;
    return arg_num(vm, args, argc, i, who);
}
static Value cplx_result(double complex z) {
    double re = creal(z), im = cimag(z);
    if (fabs(im) < 1e-300 && !signbit(im)) im = 0.0;
    return v_complex(re, im);
}
#define UNARY_MATH(name, expr) \
    static Value bi_##name(Vm *vm, Value *args, int argc) { \
        if (argc != 1) vm_fail_or_warn(vm, #name " expects 1 argument"); \
        double x = arg_num(vm, args, argc, 0, #name); \
        return v_float(expr); \
    }
#define UNARY_MATH_C(name) \
    static Value bi_##name(Vm *vm, Value *args, int argc) { \
        if (argc != 1) vm_fail_or_warn(vm, #name " expects 1 argument"); \
        if (arg_is_complex(vm, args, argc, 0, #name)) { \
            double complex z = arg_cplx(vm, args, argc, 0, #name); \
            return cplx_result(c##name(z)); \
        } \
        double x = arg_num(vm, args, argc, 0, #name); \
        return v_float(name(x)); \
    }
UNARY_MATH_C(sqrt)
UNARY_MATH_C(sin)
UNARY_MATH_C(cos)
UNARY_MATH_C(tan)
UNARY_MATH_C(asin)
UNARY_MATH_C(acos)
UNARY_MATH_C(atan)
UNARY_MATH_C(sinh)
UNARY_MATH_C(cosh)
UNARY_MATH_C(tanh)
UNARY_MATH_C(exp)
UNARY_MATH_C(log)
static Value bi_exp2(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "exp2 expects 1 argument");
    return v_float(exp2(arg_num(vm, args, argc, 0, "exp2")));
}
static Value bi_fract(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "fract expects 1 argument");
    double x = arg_num(vm, args, argc, 0, "fract");
    return v_float(x - floor(x));
}
static Value bi_fma(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "fma expects 3 arguments");
    double a = arg_num(vm, args, argc, 0, "fma"), b = arg_num(vm, args, argc, 1, "fma");
    double c = arg_num(vm, args, argc, 2, "fma");
    return v_float(fma(a, b, c));
}
/* v18.1 CosmicCPU: report the detected tier (v1/v1b/v2/v2a) and capability mask. */
static Value bi_cpu_tier(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "cpu_tier expects no arguments");
    return vm_text(vm, cosmic_cpu_tier_name(cosmic_cpu_host_tier()));
}
static Value bi_cpu_tier_level(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "cpu_tier_level expects no arguments");
    return v_int((int64_t)cosmic_cpu_host_tier());
}
static Value bi_cpu_caps_mask(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "cpu_caps expects no arguments");
    return v_int((int64_t)cosmic_cpu_detect()->caps);
}
static Value bi_f32_round(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "f32_round expects 1 argument");
    return v_float((double)(float)arg_num(vm, args, argc, 0, "f32_round"));
}
static Value bi_f32_bits(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "f32_bits expects 1 argument");
    float f = (float)arg_num(vm, args, argc, 0, "f32_bits");
    uint32_t bits = 0;
    memcpy(&bits, &f, 4);
    return v_int((int64_t)bits);
}
static Value bi_bits_f32(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "bits_f32 expects 1 argument");
    uint32_t bits = (uint32_t)arg_int(vm, args, argc, 0, "bits_f32");
    float f = 0;
    memcpy(&f, &bits, 4);
    return v_float((double)f);
}
static Value bi_step(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "step expects 2 arguments");
    double edge = arg_num(vm, args, argc, 0, "step"), x = arg_num(vm, args, argc, 1, "step");
    return v_float(x < edge ? 0.0 : 1.0);
}
static Value bi_smoothstep(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "smoothstep expects 1 argument");
    double t = arg_num(vm, args, argc, 0, "smoothstep");
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return v_float(t * t * (3.0 - 2.0 * t));
}
static Value bi_log10(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "log10 expects 1 argument");
    if (arg_is_complex(vm, args, argc, 0, "log10")) {
        double complex z = arg_cplx(vm, args, argc, 0, "log10");
        return cplx_result(clog(z) / log(10.0));
    }
    return v_float(log10(arg_num(vm, args, argc, 0, "log10")));
}
static Value bi_log2(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "log2 expects 1 argument");
    if (arg_is_complex(vm, args, argc, 0, "log2")) {
        double complex z = arg_cplx(vm, args, argc, 0, "log2");
        return cplx_result(clog(z) / log(2.0));
    }
    return v_float(log2(arg_num(vm, args, argc, 0, "log2")));
}
UNARY_MATH(floor, floor(x))
UNARY_MATH(ceil, ceil(x))
UNARY_MATH(erf, erf(x))
UNARY_MATH(erfc, erfc(x))
UNARY_MATH(gamma, tgamma(x))
UNARY_MATH(lgamma, lgamma(x))

static Value bi_abs(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "abs expects 1 argument");
    if (args[0].tag == V_COMPLEX) return v_float(cabs(args[0].u.c.re + args[0].u.c.im * I));
    if (args[0].tag == V_INT) {
        if (args[0].u.i == INT64_MIN) return v_bigint(bi_from_text("9223372036854775808"));
        return v_int(args[0].u.i < 0 ? -args[0].u.i : args[0].u.i);
    }
    if (args[0].tag == V_BIGINT) return v_bigint(args[0].u.big->sign < 0 ? bi_sub(bi_from_i64(0), args[0].u.big) : args[0].u.big);
    double x = arg_num(vm, args, argc, 0, "abs");
    return v_float(fabs(x));
}
static Value bi_atan2(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "atan2 expects 2 arguments");
    return v_float(atan2(arg_num(vm, args, argc, 0, "atan2"), arg_num(vm, args, argc, 1, "atan2")));
}
static Value builtin_pow(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "pow expects 2 arguments");
    if (args[0].tag == V_COMPLEX || args[1].tag == V_COMPLEX) {
        double complex b = arg_cplx(vm, args, argc, 0, "pow"), e = arg_cplx(vm, args, argc, 1, "pow");
        return cplx_result(cpow(b, e));
    }
    int int_args = (args[0].tag == V_INT || args[0].tag == V_BIGINT) &&
                   (args[1].tag == V_INT || args[1].tag == V_BIGINT);
    if (int_args && (vm->math_mode == MATH_PYINT || vm->math_mode == MATH_BIGINT)) {
        BigInt *base = args[0].tag == V_BIGINT ? args[0].u.big : bi_from_i64(args[0].u.i);
        BigInt *expb = args[1].tag == V_BIGINT ? args[1].u.big : bi_from_i64(args[1].u.i);
        if (expb->sign < 0) {
            if (vm->math_mode == MATH_PYINT) {
                if (bi_is_zero(base)) {
                    if (vm_fail_or_warn(vm, "invalid math expression: division by zero"))
                        return v_float(INFINITY);
                }
                double bd = bi_to_double(base), ed = bi_to_double(expb);
                return v_float(pow(bd, ed));
            }
            vm_fail_or_warn(vm, "bigint mode requires integer-only expressions");
            return v_bigint(bi_from_i64(0));
        }
        int64_t e = 0;
        if (!bi_fits_i64(expb, &e)) {
            vm_fail_or_warn(vm, "pow: integer result is too large");
            return v_int(0);
        }
        int ok = 0;
        BigInt *r = bi_pow(base, e, &ok);
        if (!ok) {
            vm_fail_or_warn(vm, "pow: integer result is too large");
            return v_int(0);
        }
        if (vm->math_mode == MATH_PYINT) {
            int64_t iv = 0;
            if (bi_fits_i64(r, &iv)) return v_int(iv);
        }
        return v_bigint(r);
    }
    return v_float(pow(arg_num(vm, args, argc, 0, "pow"), arg_num(vm, args, argc, 1, "pow")));
}
static Value bi_fmod(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "fmod expects 2 arguments");
    return v_float(fmod(arg_num(vm, args, argc, 0, "fmod"), arg_num(vm, args, argc, 1, "fmod")));
}
static Value bi_hypot(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "hypot expects 2 arguments");
    return v_float(hypot(arg_num(vm, args, argc, 0, "hypot"), arg_num(vm, args, argc, 1, "hypot")));
}
static Value bi_beta(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "beta expects 2 arguments");
    double a = arg_num(vm, args, argc, 0, "beta"), b = arg_num(vm, args, argc, 1, "beta");
    return v_float(exp(lgamma(a) + lgamma(b) - lgamma(a + b)));
}
static Value bi_zeta(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "zeta expects 1 argument");
    double s = arg_num(vm, args, argc, 0, "zeta");
    if (!(s > 1.0)) vm_fail_or_warn(vm, "zeta requires s > 1");
    /* direct sum + Euler-Maclaurin tail */
    double sum = 0, n = 64;
    for (int k = 1; k < (int)n; k++) sum += pow(k, -s);
    double n1 = n;
    sum += pow(n1, 1 - s) / (s - 1) + 0.5 * pow(n1, -s);
    double f1 = s * pow(n1, -s - 1) / 12.0;
    double f2 = s * (s + 1) * (s + 2) * pow(n1, -s - 3) / 720.0;
    sum += f1 - f2;
    return v_float(sum);
}
static Value bi_complex(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "complex expects 2 arguments");
    return v_complex(arg_num(vm, args, argc, 0, "complex"), arg_num(vm, args, argc, 1, "complex"));
}
static Value bi_real(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "real expects 1 argument");
    if (args[0].tag == V_COMPLEX) return v_float(args[0].u.c.re);
    return v_float(arg_num(vm, args, argc, 0, "real"));
}
static Value bi_imag(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "imag expects 1 argument");
    if (args[0].tag == V_COMPLEX) return v_float(args[0].u.c.im);
    return v_float(0);
}
static Value bi_conj(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "conj expects 1 argument");
    if (args[0].tag == V_COMPLEX) return v_complex(args[0].u.c.re, -args[0].u.c.im);
    return v_complex(arg_num(vm, args, argc, 0, "conj"), 0);
}
static Value bi_cabs(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "cabs expects 1 argument");
    if (args[0].tag == V_COMPLEX) return v_float(hypot(args[0].u.c.re, args[0].u.c.im));
    return v_float(fabs(arg_num(vm, args, argc, 0, "cabs")));
}

/* ---- fixed-point constants ---- */
static BigInt *pow10_big(int n) {
    BigInt *r = bi_from_i64(1);
    for (int i = 0; i < n; i++) r = bi_mul_small(r, 10);
    return r;
}
static BigInt *atan_inv_scaled(int x, int digits) {
    BigInt *scale = pow10_big(digits);
    BigInt *x_big = bi_from_i64(x);
    BigInt *p = bi_divmod(scale, x_big, NULL, 0);
    BigInt *sum = bi_from_i64(0);
    BigInt *x2 = bi_from_i64((int64_t)x * x);
    int sign = 1, k = 0;
    while (!bi_is_zero(p) && k < 30000) {
        BigInt *denom = bi_from_i64(2 * k + 1);
        BigInt *term = bi_divmod(p, denom, NULL, 0);
        sum = sign > 0 ? bi_add(sum, term) : bi_sub(sum, term);
        p = bi_divmod(p, x2, NULL, 0);
        sign = -sign;
        k++;
    }
    return sum;
}
static BigInt *scale_truncate(BigInt *v, int guard) {
    if (guard <= 0) return v;
    return bi_divmod(v, pow10_big(guard), NULL, 0);
}
static BigInt *pi_scaled(int n) {
    int digits = n + 12;
    BigInt *a = atan_inv_scaled(5, digits);
    BigInt *b = atan_inv_scaled(239, digits);
    BigInt *pi = bi_sub(bi_mul_small(a, 16), bi_mul_small(b, 4));
    return scale_truncate(pi, 12);
}
static BigInt *e_scaled(int n) {
    int digits = n + 12;
    BigInt *scale = pow10_big(digits);
    BigInt *sum = scale;
    BigInt *term = scale;
    for (int k = 1; k < 20000; k++) {
        term = bi_divmod(term, bi_from_i64(k), NULL, 0);
        if (bi_is_zero(term)) break;
        sum = bi_add(sum, term);
    }
    return scale_truncate(sum, 12);
}
static BigInt *sqrt2_scaled(int n) {
    int digits = n + 12;
    /* floor(sqrt(2) * 10^digits): standard digit-by-digit on N = 2 * 10^(2*digits) */
    int pairs = digits + 1;
    BigInt *root = bi_from_i64(0);
    BigInt *rem = bi_from_i64(0);
    for (int i = 0; i < pairs; i++) {
        rem = bi_mul_small(rem, 100);
        if (i == 0) rem = bi_add_small(rem, 2);
        BigInt *twenty_root = bi_mul_small(root, 20);
        int chosen = 0;
        for (int d = 9; d >= 0; d--) {
            BigInt *cand = bi_add_small(twenty_root, (uint32_t)d);
            BigInt *prod = bi_mul_small(cand, (uint32_t)d);
            if (bi_cmp(prod, rem) <= 0) { chosen = d; rem = bi_sub(rem, prod); break; }
        }
        root = bi_mul_small(root, 10);
        root = bi_add_small(root, (uint32_t)chosen);
    }
    return scale_truncate(root, 12);
}
static char *fixed_str(BigInt *v, int n) {
    char *s = bi_to_text(v);
    StrBuf sb; sb_init(&sb);
    size_t len = strlen(s);
    if (n <= 0) { sb_adds(&sb, s); free(s); return sb_detach(&sb); }
    if (len <= (size_t)n) {
        sb_adds(&sb, "0.");
        for (size_t i = 0; i < (size_t)n - len; i++) sb_addc(&sb, '0');
        sb_adds(&sb, s);
    } else {
        size_t split = len - (size_t)n;
        sb_add(&sb, s, split);
        sb_addc(&sb, '.');
        sb_adds(&sb, s + split);
    }
    free(s);
    return sb_detach(&sb);
}
static int digits_arg(Vm *vm, Value *args, int argc, const char *who) {
    if (argc != 1) vm_fail_or_warn(vm, "%s expects 1 argument", who);
    int64_t n = arg_int(vm, args, argc, 0, who);
    if (n < 0 || n > 10000) vm_fail_or_warn(vm, "%s requires n in 0..10000", who);
    return (int)n;
}
static Value bi_pi_digits(Vm *vm, Value *args, int argc) { int n = digits_arg(vm, args, argc, "pi_digits"); return v_bigint(pi_scaled(n)); }
static Value bi_pi_str(Vm *vm, Value *args, int argc) { int n = digits_arg(vm, args, argc, "pi_str"); BigInt *v = pi_scaled(n); char *s = fixed_str(v, n); return vm_text(vm, s); }
static Value bi_e_digits(Vm *vm, Value *args, int argc) { int n = digits_arg(vm, args, argc, "e_digits"); return v_bigint(e_scaled(n)); }
static Value bi_e_str(Vm *vm, Value *args, int argc) { int n = digits_arg(vm, args, argc, "e_str"); BigInt *v = e_scaled(n); char *s = fixed_str(v, n); return vm_text(vm, s); }
static Value bi_sqrt2_digits(Vm *vm, Value *args, int argc) { int n = digits_arg(vm, args, argc, "sqrt2_digits"); return v_bigint(sqrt2_scaled(n)); }
static Value bi_sqrt2_str(Vm *vm, Value *args, int argc) { int n = digits_arg(vm, args, argc, "sqrt2_str"); BigInt *v = sqrt2_scaled(n); char *s = fixed_str(v, n); return vm_text(vm, s); }

static Value bi_hex(Vm *vm, Value *args, int argc) {
    if (argc < 1 || argc > 2) vm_fail_or_warn(vm, "hex expects 1 or 2 arguments");
    BigInt *b;
    if (args[0].tag == V_BIGINT) b = args[0].u.big;
    else if (args[0].tag == V_INT) b = bi_from_i64(args[0].u.i);
    else { double d = arg_num(vm, args, argc, 0, "hex"); b = bi_from_i64((int64_t)d); }
    int neg = b->sign < 0;
    char *h = bi_to_hex(b);
    const char *digits = neg ? h + 1 : h;
    int width = argc >= 2 ? (int)arg_int(vm, args, argc, 1, "hex") : 0;
    StrBuf sb; sb_init(&sb);
    int hl = (int)strlen(digits);
    int pad = width > hl ? width - hl : 0;
    if (neg) sb_addc(&sb, '-');
    for (int i = 0; i < pad; i++) sb_addc(&sb, '0');
    sb_adds(&sb, digits);
    free(h);
    return vm_text(vm, sb.data ? sb.data : "");
}
static Value bi_unhex(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "unhex expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "unhex");
    int ok = 0;
    BigInt *b = bi_from_hex(s, &ok);
    if (!ok) vm_fail_or_warn(vm, "unhex expects a hexadecimal string");
    return v_bigint(b);
}
static Value bi_err_count(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc;
    return v_int(vm->err_count);
}
static Value bi_rag_range(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "rag expects 2 arguments");
    int64_t max = arg_int(vm, args, argc, 0, "rag"), min = arg_int(vm, args, argc, 1, "rag");
    if (min > max) vm_fail_or_warn(vm, "rag min must not exceed max");
    if (max == min) return v_int(min);
    int64_t span = max - min + 1;
    return v_int(min + (rand() % span));
}
static Value bi_random_secure(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "random_secure expects 2 arguments");
    int64_t min = arg_int(vm, args, argc, 0, "random_secure"), max = arg_int(vm, args, argc, 1, "random_secure");
    if (min > max) vm_fail_or_warn(vm, "random_secure min must not exceed max");
    const int64_t limit = (int64_t)1 << 53;
    if (min <= -limit || min >= limit || max <= -limit || max >= limit)
        vm_fail_or_warn(vm, "random_secure bounds must be below 2^53 in magnitude");
    if (min == max) return v_int(min);
    uint64_t span = (uint64_t)(max - min) + 1u;
    uint64_t r = 0;
    if (cosmic_random_uniform(span, &r) != 0) vm_fail(vm, "random_secure: OS randomness unavailable");
    return v_int(min + (int64_t)r);
}
static Value bi_random_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "random_bytes expects 1 argument");
    int64_t n = arg_int(vm, args, argc, 0, "random_bytes");
    if (n < 0 || n > 1024 * 1024) vm_fail_or_warn(vm, "random_bytes size out of range");
    BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
    b->len = (size_t)n;
    b->data = (unsigned char *)gc_data_alloc((size_t)(n ? n : 1), 1);
    b->cap = b->len;
    if (n > 0 && cosmic_random_bytes(b->data, (size_t)n) != 0)
        vm_fail(vm, "random_bytes: OS randomness unavailable");
    return v_bytes(b);
}
static Value bi_ct_equal_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "ct_equal_bytes expects 2 arguments");
    BinArg a = bin_arg(vm, args, argc, 0, "ct_equal_bytes", 0);
    BinArg b = bin_arg(vm, args, argc, 1, "ct_equal_bytes", 0);
    int eq = cosmic_ct_equal_bytes(a.data, a.len, b.data, b.len);
    bin_release(&a);
    bin_release(&b);
    return v_int(eq);
}
static Value bi_ct_equal_text(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "ct_equal_text expects 2 arguments");
    if (args[0].tag != V_TEXT || args[1].tag != V_TEXT) vm_fail_or_warn(vm, "ct_equal_text expects text arguments");
    size_t alen = strlen(args[0].u.s), blen = strlen(args[1].u.s);
    return v_int(cosmic_ct_equal_bytes((const unsigned char *)args[0].u.s, alen,
                                       (const unsigned char *)args[1].u.s, blen));
}
static Value bi_ct_compare_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "ct_compare_bytes expects 2 arguments");
    BinArg a = bin_arg(vm, args, argc, 0, "ct_compare_bytes", 0);
    BinArg b = bin_arg(vm, args, argc, 1, "ct_compare_bytes", 0);
    size_t n = a.len < b.len ? a.len : b.len;
    int c = cosmic_ct_compare(a.data, b.data, n);
    if (c == 0) c = a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
    bin_release(&a);
    bin_release(&b);
    return v_int(c);
}
static Value bi_ct_select(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "ct_select expects 3 arguments");
    int64_t cond = arg_int(vm, args, argc, 0, "ct_select");
    int64_t a = arg_int(vm, args, argc, 1, "ct_select");
    int64_t b = arg_int(vm, args, argc, 2, "ct_select");
    return v_int(cosmic_ct_select(cond, a, b));
}
static Value bi_secure_zero(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "secure_zero expects 1 argument");
    if (args[0].tag == V_BYTES) {
        BytesVal *b = args[0].u.bytes;
        size_t n = b->cap > b->len ? b->cap : b->len;
        cosmic_secure_zero(b->data, n);
        return v_int((int64_t)b->len);
    }
    if (args[0].tag == V_ARRAY) {
        ArrayVal *a = args[0].u.arr;
        for (size_t k = 0; k < a->len; k++) a->data[k] = 0.0;
        return v_int((int64_t)a->len);
    }
    vm_fail_or_warn(vm, "secure_zero expects a bytes argument");
    return v_int(0);
}
static Value bi_now_ms(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc; (void)vm;
    return v_int((int64_t)time(NULL) * 1000);
}
static Value bi_tape(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "tape expects 1 argument");
    const char *name = arg_str(vm, args, argc, 0, "tape");
    TapeDef *t = vm_find_tape(vm->ctx, name);
    if (!t) vm_fail(vm, "tape '%s' is not declared", name);
    return v_int(t->cur ? t->cur->symbol : 0);
}

/* ============================================================
 * GUI builtins (.cgui forms, v11)
 * ============================================================ */
static GuiForm *g_gui_form;
static int g_gui_open;

static Value bi_gui_load(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "gui_load expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "gui_load");
    char *text = read_file_text(path, NULL);
    if (!text) vm_fail(vm, "cannot read GUI form '%s'", path);
    char *err = NULL;
    GuiForm *form = gui_form_parse(text, &err);
    free(text);
    if (!form) {
        char msg[300];
        snprintf(msg, sizeof(msg), "invalid GUI form '%s': %s", path, err ? err : "parse error");
        free(err);
        vm_fail(vm, "%s", msg);
    }
    if (g_gui_form) gui_form_free(g_gui_form);
    g_gui_form = form;
    g_gui_open = 0;
    return v_int(1);
}
static Value bi_gui_show(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc;
    if (!g_gui_form) vm_fail(vm, "gui_show requires gui_load first");
    if (g_gui_open) return v_int(1);
    char *err = NULL;
    if (gui_platform_open(g_gui_form, &err) != 0) {
        char msg[300];
        snprintf(msg, sizeof(msg), "%s", err ? err : "cannot open GUI window");
        free(err);
        vm_fail(vm, "%s", msg);
    }
    g_gui_open = 1;
    return v_int(1);
}
static Value bi_gui_run(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc;
    if (!g_gui_form) vm_fail(vm, "gui_run requires gui_load first");
    if (!g_gui_open) bi_gui_show(vm, NULL, 0);
    for (;;) {
        GuiEvent ev;
        memset(&ev, 0, sizeof(ev));
        int r = gui_platform_pump(&ev);
        if (r == 2) break;
        if (r == 0) { gui_platform_wait(); continue; }
        GuiControl *c = gui_form_find(g_gui_form, ev.id);
        if (!c) continue;
        const char *fn = ev.event == 0 ? c->on_click : c->on_change;
        if (fn && *fn) {
            Value out = v_none();
            vm_call_function(vm, fn, NULL, 0, &out);
            if (vm->exiting) break;
        }
    }
    gui_platform_close();
    g_gui_open = 0;
    return v_int(1);
}
static Value bi_gui_close(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc;
    if (g_gui_form) {
        gui_platform_close();
        g_gui_open = 0;
    }
    return v_int(1);
}
static Value bi_gui_get(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "gui_get expects 1 argument");
    if (!g_gui_form) vm_fail(vm, "gui_get requires gui_load first");
    const char *id = arg_str(vm, args, argc, 0, "gui_get");
    GuiControl *c = gui_form_find(g_gui_form, id);
    if (!c) vm_fail(vm, "unknown GUI control '%s'", id);
    if (g_gui_open) {
        const char *cur = gui_platform_get(id);
        if (cur && *cur) return vm_text(vm, cur);
    }
    return vm_text(vm, c->text ? c->text : "");
}
static Value bi_gui_set(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "gui_set expects 2 arguments");
    if (!g_gui_form) vm_fail_or_warn(vm, "gui_set requires gui_load first");
    const char *id = arg_str(vm, args, argc, 0, "gui_set");
    const char *val = arg_str(vm, args, argc, 1, "gui_set");
    GuiControl *c = gui_form_find(g_gui_form, id);
    if (!c) vm_fail(vm, "unknown GUI control '%s'", id);
    free(c->text);
    c->text = xstrdup(val ? val : "");
    if (g_gui_open) gui_platform_set(id, c->text);
    return vm_text(vm, c->text);
}

/* ============================================================
 * Text builtins
 * ============================================================ */
static Value bi_strlen(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "strlen expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "strlen");
    return v_int((int64_t)utf8_length(s));
}
static Value bi_char_at(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "char_at expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "char_at");
    int64_t idx = arg_int(vm, args, argc, 1, "char_at");
    size_t count = utf8_length(s);
    if (idx < 0 || (size_t)idx >= count) vm_fail_or_warn(vm, "char_at index out of range");
    /* 0-based codepoint index, return 1-char text */
    const char *p = s;
    for (int64_t i = 0; i < idx; i++) { unsigned char c = (unsigned char)*p; if (c < 0x80) p += 1; else if ((c & 0xE0) == 0xC0) p += 2; else if ((c & 0xF0) == 0xE0) p += 3; else p += 4; }
    unsigned char c = (unsigned char)*p;
    size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
    return vm_text(vm, xstrndup(p, len));
}
static Value bi_chr(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "chr expects 1 argument");
    int64_t cp = arg_int(vm, args, argc, 0, "chr");
    if (cp < 0 || cp > 0x10FFFF) vm_fail_or_warn(vm, "chr codepoint out of range");
    char buf[8]; int n = 0;
    if (cp < 0x80) buf[n++] = (char)cp;
    else if (cp < 0x800) { buf[n++] = (char)(0xC0 | (cp >> 6)); buf[n++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { buf[n++] = (char)(0xE0 | (cp >> 12)); buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); buf[n++] = (char)(0x80 | (cp & 0x3F)); }
    else { buf[n++] = (char)(0xF0 | (cp >> 18)); buf[n++] = (char)(0x80 | ((cp >> 12) & 0x3F)); buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); buf[n++] = (char)(0x80 | (cp & 0x3F)); }
    buf[n] = 0;
    return vm_text(vm, buf);
}
static Value bi_ord(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "ord expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "ord");
    if (!*s) vm_fail_or_warn(vm, "ord expects a single character");
    unsigned char c = (unsigned char)s[0];
    unsigned cp;
    if (c < 0x80) cp = c;
    else if ((c & 0xE0) == 0xC0) cp = ((c & 0x1F) << 6) | (s[1] & 0x3F);
    else if ((c & 0xF0) == 0xE0) cp = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    else cp = ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    return v_int((int64_t)cp);
}
static Value bi_upper(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "upper expects 1 argument");
    return vm_text(vm, utf8_upper(arg_str(vm, args, argc, 0, "upper")));
}
static Value bi_lower(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "lower expects 1 argument");
    return vm_text(vm, utf8_lower(arg_str(vm, args, argc, 0, "lower")));
}
static Value bi_trim(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "trim expects 1 argument");
    return vm_text(vm, str_trim(arg_str(vm, args, argc, 0, "trim")));
}
static Value bi_find(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "find expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "find");
    const char *sub = arg_str(vm, args, argc, 1, "find");
    const char *pos = strstr(s, sub);
    return v_int(pos ? (int64_t)(pos - s) : -1);
}
static Value bi_replace(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "replace expects 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "replace");
    const char *old = arg_str(vm, args, argc, 1, "replace");
    const char *nw = arg_str(vm, args, argc, 2, "replace");
    if (!*old) return vm_text(vm, s);
    StrBuf sb; sb_init(&sb);
    size_t ol = strlen(old);
    const char *p = s;
    while (*p) {
        const char *hit = strstr(p, old);
        if (!hit) { sb_adds(&sb, p); break; }
        sb_add(&sb, p, (size_t)(hit - p));
        sb_adds(&sb, nw);
        p = hit + ol;
    }
    return vm_text(vm, sb.data ? sb.data : "");
}
static Value bi_substr_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "substr_bytes expects 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "substr_bytes");
    int64_t start = arg_int(vm, args, argc, 1, "substr_bytes");
    int64_t len = arg_int(vm, args, argc, 2, "substr_bytes");
    return vm_text(vm, utf8_slice_bytes(s, (long)start, (long)len));
}
static int count_lines_of(const char *s) {
    int lines = 0;
    size_t n = strlen(s);
    if (n == 0) return 0;
    lines = 1;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n' && i + 1 < n && s[i + 1] != 0) lines++;
    }
    return lines;
}
static Value bi_line_count(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "line_count expects 1 argument");
    return v_int(count_lines_of(arg_str(vm, args, argc, 0, "line_count")));
}
static Value bi_line_at(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "line_at expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "line_at");
    int64_t idx = arg_int(vm, args, argc, 1, "line_at");
    if (idx < 1) vm_fail_or_warn(vm, "line_at index is 1-based");
    int cur = 1;
    const char *start = s;
    for (const char *p = s; ; p++) {
        if (*p == '\n' || *p == 0) {
            if (cur == idx) return vm_text(vm, xstrndup(start, (size_t)(p - start)));
            if (*p == 0) break;
            cur++;
            start = p + 1;
        }
    }
    vm_fail_or_warn(vm, "line_at index out of range");
    return v_none();
}
static int split_into(const char *s, const char *sep, char ***out) {
    char **v = NULL; int n = 0, cap = 0;
    size_t sl = strlen(sep);
    if (sl == 0) { v = xcalloc(1, sizeof(char *)); v[0] = xstrdup(s); *out = v; return 1; }
    const char *p = s;
    for (;;) {
        const char *hit = strstr(p, sep);
        size_t len = hit ? (size_t)(hit - p) : strlen(p);
        if (n == cap) { cap = cap ? cap * 2 : 8; v = xrealloc(v, (size_t)cap * sizeof(char *)); }
        v[n++] = xstrndup(p, len);
        if (!hit) break;
        p = hit + sl;
    }
    *out = v;
    return n;
}
static Value bi_split_count(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "split_count expects 2 arguments");
    char **parts = NULL;
    int n = split_into(arg_str(vm, args, argc, 0, "split_count"), arg_str(vm, args, argc, 1, "split_count"), &parts);
    for (int i = 0; i < n; i++) free(parts[i]);
    free(parts);
    return v_int(n);
}
static Value bi_field(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "field expects 3 arguments");
    char **parts = NULL;
    int n = split_into(arg_str(vm, args, argc, 0, "field"), arg_str(vm, args, argc, 1, "field"), &parts);
    int64_t idx = arg_int(vm, args, argc, 2, "field");
    Value result = vm_text(vm, "");
    if (idx < 1 || idx > n) { for (int i = 0; i < n; i++) free(parts[i]); free(parts); vm_fail_or_warn(vm, "field index out of range"); }
    result = vm_text(vm, parts[idx - 1]);
    for (int i = 0; i < n; i++) free(parts[i]);
    free(parts);
    return result;
}
static Value bi_to_number(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "to_number expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "to_number");
    char *t = str_trim(s);
    char *end = NULL;
    errno = 0;
    long long iv = strtoll(t, &end, 10);
    if (end && *end == 0 && end != t && errno != ERANGE) { free(t); return v_int((int64_t)iv); }
    if (end && *end == 0 && end != t && errno == ERANGE) {
        BigInt *b = bi_from_text(t);
        free(t);
        return v_bigint(b);
    }
    double dv = strtod(t, &end);
    if (end && *end == 0 && end != t) { free(t); return v_float(dv); }
    free(t);
    vm_fail_or_warn(vm, "to_number cannot parse '%s'", s);
    return v_none();
}
static Value bi_count_text(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "count_text expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "count_text");
    const char *sub = arg_str(vm, args, argc, 1, "count_text");
    size_t sl = strlen(sub);
    if (!sl) return v_int(0);
    int count = 0;
    const char *p = s;
    while ((p = strstr(p, sub))) { count++; p += sl; }
    return v_int(count);
}
static Value bi_contains_text(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "contains_text expects 2 arguments");
    return v_int(strstr(arg_str(vm, args, argc, 0, "contains_text"), arg_str(vm, args, argc, 1, "contains_text")) != NULL);
}
static Value bi_starts_with(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "starts_with expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "starts_with"), *pre = arg_str(vm, args, argc, 1, "starts_with");
    return v_int(strncmp(s, pre, strlen(pre)) == 0);
}
static Value bi_ends_with(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "ends_with expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "ends_with"), *suf = arg_str(vm, args, argc, 1, "ends_with");
    size_t ls = strlen(s), lf = strlen(suf);
    return v_int(lf <= ls && strcmp(s + ls - lf, suf) == 0);
}
static Value bi_repeat_text(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "repeat_text expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "repeat_text");
    int64_t n = arg_int(vm, args, argc, 1, "repeat_text");
    if (n < 0) vm_fail_or_warn(vm, "repeat_text count must be non-negative");
    StrBuf sb; sb_init(&sb);
    for (int64_t i = 0; i < n; i++) sb_adds(&sb, s);
    return vm_text(vm, sb.data ? sb.data : "");
}
static Value bi_pad_left(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "pad_left expects 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "pad_left");
    int64_t width = arg_int(vm, args, argc, 1, "pad_left");
    const char *fill = arg_str(vm, args, argc, 2, "pad_left");
    size_t len = utf8_length(s), flen = utf8_length(fill);
    if (flen == 0 || (int64_t)len >= width) return vm_text(vm, s);
    StrBuf sb; sb_init(&sb);
    int64_t need = width - (int64_t)len;
    while (need > 0) { sb_adds(&sb, fill); need -= (int64_t)flen; }
    /* pad with exact chars: rebuild by trimming leading extra */
    char *padded = sb_detach(&sb);
    size_t pc = utf8_length(padded);
    char *result = xmalloc(strlen(s) + strlen(padded) + 1);
    size_t used = 0;
    result[0] = '\0';
    /* take first (width-len) chars from padded */
    const char *pp = padded;
    int64_t take = width - (int64_t)len;
    for (int64_t i = 0; i < take && *pp; i++) {
        unsigned char c = (unsigned char)*pp;
        size_t bl = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        memcpy(result + used, pp, bl);
        used += bl;
        result[used] = '\0';
        pp += bl;
    }
    (void)pc;
    strcat(result, s);
    free(padded);
    return vm_text(vm, result);
}
static Value bi_pad_right(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "pad_right expects 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "pad_right");
    int64_t width = arg_int(vm, args, argc, 1, "pad_right");
    const char *fill = arg_str(vm, args, argc, 2, "pad_right");
    size_t len = utf8_length(s), flen = utf8_length(fill);
    if (flen == 0 || (int64_t)len >= width) return vm_text(vm, s);
    StrBuf sb; sb_init(&sb);
    sb_adds(&sb, s);
    int64_t need = width - (int64_t)len;
    while (need > 0) { sb_adds(&sb, fill); need -= (int64_t)flen; }
    /* strip trailing extras: simpler approach: recompute */
    char *tmp = sb_detach(&sb);
    /* Take at most width chars total */
    const char *p = tmp;
    int64_t count = 0;
    while (*p && count < width) {
        unsigned char c = (unsigned char)*p;
        size_t bl = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        p += bl; count++;
    }
    return vm_text(vm, xstrndup(tmp, (size_t)(p - tmp)));
}
static Value bi_text_concat(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "text_concat expects 2 arguments");
    char *a = v_to_string(&args[0], vm->precision);
    char *b = v_to_string(&args[1], vm->precision);
    StrBuf sb; sb_init(&sb);
    sb_adds(&sb, a); sb_adds(&sb, b);
    free(a); free(b);
    return vm_text(vm, sb.data ? sb.data : "");
}
static Value builtin_to_text(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "to_text expects 1 argument");
    return vm_text(vm, v_to_string(&args[0], vm->precision));
}
static Value bi_text_join(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "text_join expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "text_join");
    const char *sep = arg_str(vm, args, argc, 1, "text_join");
    StrBuf sb; sb_init(&sb);
    for (size_t i = 0; i < a->len; i++) {
        if (i) sb_adds(&sb, sep);
        char *s = v_format_double(a->data[i], vm->precision);
        sb_adds(&sb, s);
        free(s);
    }
    return vm_text(vm, sb.data ? sb.data : "");
}
static Value bi_read_text(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "read_text expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "read_text");
    char *text = read_file_text(path, NULL);
    if (!text) vm_fail(vm, "cannot read '%s'", path);
    return vm_text(vm, text);
}
static Value bi_write_text(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "write_text expects 2 arguments");
    const char *path = arg_str(vm, args, argc, 0, "write_text");
    const char *text = arg_str(vm, args, argc, 1, "write_text");
    if (write_file_text(path, text, strlen(text)) != 0) vm_fail(vm, "cannot write '%s'", path);
    return v_int((int64_t)utf8_length(text));
}

/* ============================================================
 * Array builtins
 * ============================================================ */
static ArrayVal *array_new(size_t len) {
    ArrayVal *a = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
    a->len = len;
    a->data = (double *)gc_data_alloc((size_t)(len ? len : 1) * sizeof(double), 1);
    return a;
}
static Value bi_array_len(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_len");
    if (a->is_matrix) return v_int((int64_t)a->rows);
    return v_int((int64_t)a->len);
}
static Value bi_array_at(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_at expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_at");
    int64_t i = arg_int(vm, args, argc, 1, "array_at");
    if (i < 0 || (size_t)i >= a->len) vm_fail_or_warn(vm, "array_at index out of range");
    return v_float(a->data[i]);
}
static Value bi_array_sum(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_sum");
    return v_float(kd_sum(vm, a->data, a->len));
}
static Value bi_array_push(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_push expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_push");
    double v = arg_num(vm, args, argc, 1, "array_push");
    a->data = (double *)gc_data_realloc(a->data, a->len * sizeof(double), (a->len + 1) * sizeof(double), 0);
    a->data[a->len++] = v;
    a->is_matrix = 0;
    return args[0];
}
static Value bi_array_set(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "array_set expects 3 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_set");
    int64_t i = arg_int(vm, args, argc, 1, "array_set");
    double v = arg_num(vm, args, argc, 2, "array_set");
    if (i < 0 || (size_t)i >= a->len) vm_fail_or_warn(vm, "array_set index out of range");
    a->data[i] = v;
    return args[0];
}
static Value bi_array_fill(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_fill expects 2 arguments");
    int64_t n = arg_int(vm, args, argc, 0, "array_fill");
    double v = arg_num(vm, args, argc, 1, "array_fill");
    if (n < 0 || n > 10000000) vm_fail_or_warn(vm, "array_fill size out of range");
    ArrayVal *a = array_new((size_t)n);
    for (int64_t i = 0; i < n; i++) a->data[i] = v;
    return v_array(a);
}
static Value bi_array_copy(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_copy");
    ArrayVal *c = array_new(a->len);
    memcpy(c->data, a->data, a->len * sizeof(double));
    c->rows = a->rows; c->cols = a->cols; c->is_matrix = a->is_matrix;
    return v_array(c);
}
static int cmp_double(const void *x, const void *y) {
    double a = *(const double *)x, b = *(const double *)y;
    return a < b ? -1 : a > b ? 1 : 0;
}
static Value bi_sort_array(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "sort_array");
    ArrayVal *c = array_new(a->len);
    memcpy(c->data, a->data, a->len * sizeof(double));
    qsort(c->data, c->len, sizeof(double), cmp_double);
    return v_array(c);
}
static Value bi_reverse_array(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "reverse_array");
    ArrayVal *c = array_new(a->len);
    for (size_t i = 0; i < a->len; i++) c->data[i] = a->data[a->len - 1 - i];
    return v_array(c);
}
static Value bi_array_index_of(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_index_of expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_index_of");
    double v = arg_num(vm, args, argc, 1, "array_index_of");
    for (size_t i = 0; i < a->len; i++) if (a->data[i] == v) return v_int((int64_t)i);
    return v_int(-1);
}
static Value bi_dot(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "dot expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "dot"), *b = arg_arr(vm, args, argc, 1, "dot");
    if (a->len != b->len) vm_fail_or_warn(vm, "dot requires arrays of equal length");
    return v_float(kd_dot(vm, a->data, b->data, a->len));
}
static Value bi_mean(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "mean");
    if (a->len == 0) vm_fail_or_warn(vm, "mean requires a non-empty array");
    double s = 0;
    for (size_t i = 0; i < a->len; i++) s += a->data[i];
    return v_float(s / (double)a->len);
}
static Value bi_std(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "std");
    if (a->len == 0) vm_fail_or_warn(vm, "std requires a non-empty array");
    double s = 0;
    for (size_t i = 0; i < a->len; i++) s += a->data[i];
    double m = s / (double)a->len;
    double v = 0;
    for (size_t i = 0; i < a->len; i++) { double d = a->data[i] - m; v += d * d; }
    return v_float(sqrt(v / (double)a->len));
}
static Value bi_min(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "min");
    if (a->len == 0) vm_fail_or_warn(vm, "min requires a non-empty array");
    double m = a->data[0];
    for (size_t i = 1; i < a->len; i++) if (a->data[i] < m) m = a->data[i];
    return v_float(m);
}
static Value bi_max(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "max");
    if (a->len == 0) vm_fail_or_warn(vm, "max requires a non-empty array");
    double m = a->data[0];
    for (size_t i = 1; i < a->len; i++) if (a->data[i] > m) m = a->data[i];
    return v_float(m);
}
static Value bi_median(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "median");
    if (a->len == 0) vm_fail_or_warn(vm, "median requires a non-empty array");
    double *tmp = xmalloc(a->len * sizeof(double));
    memcpy(tmp, a->data, a->len * sizeof(double));
    qsort(tmp, a->len, sizeof(double), cmp_double);
    double r;
    if (a->len % 2) r = tmp[a->len / 2];
    else r = (tmp[a->len / 2 - 1] + tmp[a->len / 2]) / 2.0;
    free(tmp);
    return v_float(r);
}
static Value bi_variance(Vm *vm, Value *args, int argc) {
    ArrayVal *a = arg_arr(vm, args, argc, 0, "variance");
    if (a->len == 0) vm_fail_or_warn(vm, "variance requires a non-empty array");
    double s = 0;
    for (size_t i = 0; i < a->len; i++) s += a->data[i];
    double m = s / (double)a->len;
    double v = 0;
    for (size_t i = 0; i < a->len; i++) { double d = a->data[i] - m; v += d * d; }
    return v_float(v / (double)a->len);
}
static Value bi_correlation(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "correlation expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "correlation"), *b = arg_arr(vm, args, argc, 1, "correlation");
    if (a->len != b->len || a->len == 0) vm_fail_or_warn(vm, "correlation requires equal non-empty arrays");
    double ma = 0, mb = 0;
    for (size_t i = 0; i < a->len; i++) { ma += a->data[i]; mb += b->data[i]; }
    ma /= (double)a->len; mb /= (double)a->len;
    double num = 0, da = 0, db = 0;
    for (size_t i = 0; i < a->len; i++) {
        double x = a->data[i] - ma, y = b->data[i] - mb;
        num += x * y; da += x * x; db += y * y;
    }
    if (da == 0 || db == 0) vm_fail_or_warn(vm, "correlation requires non-constant arrays");
    return v_float(num / sqrt(da * db));
}
static Value bi_percentile(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "percentile expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "percentile");
    double p = arg_num(vm, args, argc, 1, "percentile");
    if (a->len == 0) vm_fail_or_warn(vm, "percentile requires a non-empty array");
    if (p < 0 || p > 100) vm_fail_or_warn(vm, "percentile requires p in 0..100");
    double *tmp = xmalloc(a->len * sizeof(double));
    memcpy(tmp, a->data, a->len * sizeof(double));
    qsort(tmp, a->len, sizeof(double), cmp_double);
    double pos = (p / 100.0) * (double)(a->len - 1);
    size_t lo = (size_t)floor(pos), hi = (size_t)ceil(pos);
    double frac = pos - (double)lo;
    double r = tmp[lo] + (tmp[hi] - tmp[lo]) * frac;
    free(tmp);
    return v_float(r);
}
static Value bi_trapz(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "trapz expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "trapz");
    double h = arg_num(vm, args, argc, 1, "trapz");
    if (h <= 0) vm_fail_or_warn(vm, "trapz requires h > 0");
    if (a->len < 2) vm_fail_or_warn(vm, "trapz requires at least 2 samples");
    double s = 0;
    for (size_t i = 0; i + 1 < a->len; i++) s += (a->data[i] + a->data[i + 1]) / 2.0;
    return v_float(s * h);
}
static Value bi_simpson(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "simpson expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "simpson");
    double h = arg_num(vm, args, argc, 1, "simpson");
    if (h <= 0) vm_fail_or_warn(vm, "simpson requires h > 0");
    if (a->len < 3 || a->len % 2 == 0) vm_fail_or_warn(vm, "simpson requires an odd number of samples (at least 3)");
    double s = a->data[0] + a->data[a->len - 1];
    for (size_t i = 1; i + 1 < a->len; i++) s += (i % 2 ? 4.0 : 2.0) * a->data[i];
    return v_float(s * h / 3.0);
}

/* ============================================================
 * Matrix builtins
 * ============================================================ */
static ArrayVal *need_matrix(Vm *vm, Value *args, int argc, int i, const char *who) {
    ArrayVal *a = arg_arr(vm, args, argc, i, who);
    if (!a->is_matrix) vm_fail_or_warn(vm, "%s expects a matrix argument", who);
    return a;
}
static Value bi_matrix_rows(Vm *vm, Value *args, int argc) {
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_rows");
    return v_int((int64_t)a->rows);
}
static Value bi_matrix_cols(Vm *vm, Value *args, int argc) {
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_cols");
    return v_int((int64_t)a->cols);
}
static Value bi_matrix_at(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "matrix_at expects 3 arguments");
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_at");
    int64_t r = arg_int(vm, args, argc, 1, "matrix_at"), c = arg_int(vm, args, argc, 2, "matrix_at");
    if (r < 0 || (size_t)r >= a->rows || c < 0 || (size_t)c >= a->cols) vm_fail_or_warn(vm, "matrix_at index out of range");
    return v_float(a->data[(size_t)r * a->cols + (size_t)c]);
}
/* v22: matrix multiply kernel.  All variants accumulate each C[i][j] over k
 * in ascending order (exactly like the naive i-j-k loop), so default results
 * remain bit-identical; FMA is only used when #%fma = on.
 * v22.3: register-blocked (4 rows x 8 cols for AVX2, 4x4 for scalar). */
static void matmul_scalar(double *__restrict c, const double *__restrict a,
                          const double *__restrict b, size_t rows, size_t inner, size_t cols) {
    size_t i = 0, j0, k;
    for (; i + 4 <= rows; i += 4) {
        const double *a0 = a + (i + 0) * inner, *a1 = a + (i + 1) * inner;
        const double *a2 = a + (i + 2) * inner, *a3 = a + (i + 3) * inner;
        double *c0 = c + (i + 0) * cols, *c1 = c + (i + 1) * cols;
        double *c2 = c + (i + 2) * cols, *c3 = c + (i + 3) * cols;
        for (j0 = 0; j0 + 4 <= cols; j0 += 4) {
            double s00 = 0, s01 = 0, s02 = 0, s03 = 0;
            double s10 = 0, s11 = 0, s12 = 0, s13 = 0;
            double s20 = 0, s21 = 0, s22 = 0, s23 = 0;
            double s30 = 0, s31 = 0, s32 = 0, s33 = 0;
            for (k = 0; k < inner; k++) {
                const double *bk = b + k * cols + j0;
                double v0 = a0[k], v1 = a1[k], v2 = a2[k], v3 = a3[k];
                s00 += v0 * bk[0]; s01 += v0 * bk[1]; s02 += v0 * bk[2]; s03 += v0 * bk[3];
                s10 += v1 * bk[0]; s11 += v1 * bk[1]; s12 += v1 * bk[2]; s13 += v1 * bk[3];
                s20 += v2 * bk[0]; s21 += v2 * bk[1]; s22 += v2 * bk[2]; s23 += v2 * bk[3];
                s30 += v3 * bk[0]; s31 += v3 * bk[1]; s32 += v3 * bk[2]; s33 += v3 * bk[3];
            }
            c0[j0] = s00; c0[j0 + 1] = s01; c0[j0 + 2] = s02; c0[j0 + 3] = s03;
            c1[j0] = s10; c1[j0 + 1] = s11; c1[j0 + 2] = s12; c1[j0 + 3] = s13;
            c2[j0] = s20; c2[j0 + 1] = s21; c2[j0 + 2] = s22; c2[j0 + 3] = s23;
            c3[j0] = s30; c3[j0 + 1] = s31; c3[j0 + 2] = s32; c3[j0 + 3] = s33;
        }
        for (; j0 < cols; j0++) {
            double s0 = 0, s1 = 0, s2 = 0, s3 = 0;
            for (k = 0; k < inner; k++) {
                double bv = b[k * cols + j0];
                s0 += a0[k] * bv; s1 += a1[k] * bv; s2 += a2[k] * bv; s3 += a3[k] * bv;
            }
            c0[j0] = s0; c1[j0] = s1; c2[j0] = s2; c3[j0] = s3;
        }
    }
    for (; i < rows; i++) {
        double *ci = c + i * cols;
        for (j0 = 0; j0 < cols; j0++) ci[j0] = 0.0;
        for (k = 0; k < inner; k++) {
            double aik = a[i * inner + k];
            const double *bk = b + k * cols;
            for (j0 = 0; j0 < cols; j0++) ci[j0] += aik * bk[j0];
        }
    }
}

#if defined(__x86_64__) || defined(_M_X64)
/* v23: blocked + packed matmul with a 4x12 microkernel.  Twelve YMM
 * accumulators, three B vectors and one rotating A broadcast fill all 16 YMM
 * registers; each k needs 3 vector loads + 4 broadcasts for 12 FMAs (the old
 * 4x8 needed 2 + 4 for 8).  The k loop is unrolled by 2 and runs in ascending
 * order, so the result stays bit-identical to the scalar k-ascending loop
 * (FMA only with #%fma).  A panels are packed to [ir][k][4] with a 4x4 AVX
 * transpose, B panels to [jr][k][12].  One call runs every (jr, ir) tile of a
 * packed block: the Windows x64 ABI makes ymm6-15 callee-saved, so a call per
 * tile cost ~50 extra instructions each.  Column remainders of an NC block
 * use 4x8 / 4x4 kernels and a scalar tail for fewer than 4 columns. */
#define MM_MR 4
#define MM_NR 12
#define MM_MC 32
#define MM_KC 512
/* v22.5: NC 64 -> 512.  A packed panel is reused across the whole NC block;
 * with NC=64 an n=1024 matmul repacked A 16 times (0.085 ns/op), with 512 it
 * repacks twice (0.053 ns/op); the B panel stays small enough for L2. */
#define MM_NC 512

static double *mm_alloc_aligned(size_t doubles);
static void mm_free_aligned(void *p);

__attribute__((target("avx2")))
static void mm_pack_a(double *__restrict ap, const double *__restrict a,
                      size_t lda, size_t rows, size_t kc) {
    size_t ir, k;
    for (ir = 0; ir < rows; ir += MM_MR) {
        const double *r0 = a + (ir + 0) * lda, *r1 = a + (ir + 1) * lda;
        const double *r2 = a + (ir + 2) * lda, *r3 = a + (ir + 3) * lda;
        double *d = ap + ir * kc;
        for (k = 0; k + 4 <= kc; k += 4) {
            __m256d v0 = _mm256_loadu_pd(r0 + k), v1 = _mm256_loadu_pd(r1 + k);
            __m256d v2 = _mm256_loadu_pd(r2 + k), v3 = _mm256_loadu_pd(r3 + k);
            __m256d t0 = _mm256_unpacklo_pd(v0, v1), t1 = _mm256_unpackhi_pd(v0, v1);
            __m256d t2 = _mm256_unpacklo_pd(v2, v3), t3 = _mm256_unpackhi_pd(v2, v3);
            _mm256_storeu_pd(d + (k + 0) * 4, _mm256_permute2f128_pd(t0, t2, 0x20));
            _mm256_storeu_pd(d + (k + 1) * 4, _mm256_permute2f128_pd(t1, t3, 0x20));
            _mm256_storeu_pd(d + (k + 2) * 4, _mm256_permute2f128_pd(t0, t2, 0x31));
            _mm256_storeu_pd(d + (k + 3) * 4, _mm256_permute2f128_pd(t1, t3, 0x31));
        }
        for (; k < kc; k++)
            _mm256_storeu_pd(d + k * 4, _mm256_set_pd(r3[k], r2[k], r1[k], r0[k]));
    }
}

__attribute__((target("avx2")))
static void mm_pack_b12_range(double *__restrict bp, const double *__restrict b,
                              size_t ldb, size_t kc, size_t s0, size_t s1) {
    size_t s, k, k0;
    /* v23: pack in 32-row k blocks (strip outer, k inner within the block).
     * A 32-row block of B is small enough to stay cached while every strip
     * reads it, and adjacent strips share the cache line that holds the 12/8
     * double boundary; the old k-inner-full-column order walked rows with an
     * ldb stride (a fresh page for every row).  Kernel-side layout unchanged. */
    for (k0 = 0; k0 < kc; k0 += 32) {
        size_t kend = k0 + 32 < kc ? k0 + 32 : kc;
        for (s = s0; s < s1; s++) {
            const double *src = b + s * MM_NR;
            double *d = bp + s * kc * MM_NR;
            for (k = k0; k < kend; k++) {
                const double *r = src + k * ldb;
                _mm256_storeu_pd(d + k * MM_NR + 0, _mm256_loadu_pd(r + 0));
                _mm256_storeu_pd(d + k * MM_NR + 4, _mm256_loadu_pd(r + 4));
                _mm256_storeu_pd(d + k * MM_NR + 8, _mm256_loadu_pd(r + 8));
            }
        }
    }
}

__attribute__((target("avx2")))
static void mm_pack_b12(double *__restrict bp, const double *__restrict b,
                        size_t ldb, size_t kc, size_t strips) {
    mm_pack_b12_range(bp, b, ldb, kc, 0, strips);
}

__attribute__((target("avx2")))
static void mm_pack_bn(double *__restrict bp, const double *__restrict b,
                       size_t ldb, size_t kc, size_t nr) {
    size_t k;
    for (k = 0; k < kc; k++) {
        const double *r = b + k * ldb;
        double *d = bp + k * nr;
        _mm256_storeu_pd(d, _mm256_loadu_pd(r));
        if (nr == 8) _mm256_storeu_pd(d + 4, _mm256_loadu_pd(r + 4));
    }
}

#define MM_K12_FMA(AP, B0, B1, B2, K) do { \
    const double *ap_ = (AP); \
    __m256d a_; \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 0]); \
    d00 = _mm256_fmadd_pd(a_, (B0), d00); d01 = _mm256_fmadd_pd(a_, (B1), d01); d02 = _mm256_fmadd_pd(a_, (B2), d02); \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 1]); \
    d10 = _mm256_fmadd_pd(a_, (B0), d10); d11 = _mm256_fmadd_pd(a_, (B1), d11); d12 = _mm256_fmadd_pd(a_, (B2), d12); \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 2]); \
    d20 = _mm256_fmadd_pd(a_, (B0), d20); d21 = _mm256_fmadd_pd(a_, (B1), d21); d22 = _mm256_fmadd_pd(a_, (B2), d22); \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 3]); \
    d30 = _mm256_fmadd_pd(a_, (B0), d30); d31 = _mm256_fmadd_pd(a_, (B1), d31); d32 = _mm256_fmadd_pd(a_, (B2), d32); \
} while (0)

#define MM_K12_MUL(AP, B0, B1, B2, K) do { \
    const double *ap_ = (AP); \
    __m256d a_; \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 0]); \
    d00 = _mm256_add_pd(d00, _mm256_mul_pd(a_, (B0))); d01 = _mm256_add_pd(d01, _mm256_mul_pd(a_, (B1))); d02 = _mm256_add_pd(d02, _mm256_mul_pd(a_, (B2))); \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 1]); \
    d10 = _mm256_add_pd(d10, _mm256_mul_pd(a_, (B0))); d11 = _mm256_add_pd(d11, _mm256_mul_pd(a_, (B1))); d12 = _mm256_add_pd(d12, _mm256_mul_pd(a_, (B2))); \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 2]); \
    d20 = _mm256_add_pd(d20, _mm256_mul_pd(a_, (B0))); d21 = _mm256_add_pd(d21, _mm256_mul_pd(a_, (B1))); d22 = _mm256_add_pd(d22, _mm256_mul_pd(a_, (B2))); \
    a_ = _mm256_set1_pd(ap_[(K) * 4 + 3]); \
    d30 = _mm256_add_pd(d30, _mm256_mul_pd(a_, (B0))); d31 = _mm256_add_pd(d31, _mm256_mul_pd(a_, (B1))); d32 = _mm256_add_pd(d32, _mm256_mul_pd(a_, (B2))); \
} while (0)

#if defined(__GNUC__) || defined(__clang__)
/* v23: explicit-register 4x12 kernel for GCC/clang.  The 12 accumulators are
 * the "+x" operands (ymm0-11); ymm12-15 hold B0/B1/B2 and the rotating A
 * broadcast.  Left to itself GCC folds the B loads into 16 memory-operand
 * FMAs (B0/B1 reloaded for every row: 13 load uops per k-step = 6.5 cycles of
 * load-port pressure against 6 cycles of FMA work); pinned this way a k-step
 * is 3 B loads + 4 broadcasts = 7 load uops (3.5 cycles), so the 12 FMAs run
 * at the FMA-port limit.  The k loop is unrolled by 2; an odd kc does one
 * extra k in C (same ascending-k FMA order, bit-identical to the scalar
 * loop).  x64 MSVC has no inline asm, so it keeps the intrinsics kernel. */
__attribute__((target("avx2,fma")))
static void mm_panel4x12_fma(double *__restrict cbase, size_t ldc,
                                 const double *__restrict ap, const double *__restrict bp,
                                 size_t mfull, size_t n12, size_t kc, size_t bstride, int init) {
    size_t jr, ir;
    for (jr = 0; jr < n12; jr += 12) {
        for (ir = 0; ir < mfull; ir += 4) {
            double *c = cbase + ir * ldc + jr;
            const double *a = ap + ir * kc;
            const double *b = bp + jr * bstride;
            __m256d d00, d01, d02, d10, d11, d12, d20, d21, d22, d30, d31, d32;
            if (init) {
                d00 = d01 = d02 = d10 = d11 = d12 = _mm256_setzero_pd();
                d20 = d21 = d22 = d30 = d31 = d32 = _mm256_setzero_pd();
            } else {
                d00 = _mm256_loadu_pd(c);
                d01 = _mm256_loadu_pd(c + 0 * ldc + 4);
                d02 = _mm256_loadu_pd(c + 0 * ldc + 8);
                d10 = _mm256_loadu_pd(c + 1 * ldc + 0);
                d11 = _mm256_loadu_pd(c + 1 * ldc + 4);
                d12 = _mm256_loadu_pd(c + 1 * ldc + 8);
                d20 = _mm256_loadu_pd(c + 2 * ldc + 0);
                d21 = _mm256_loadu_pd(c + 2 * ldc + 4);
                d22 = _mm256_loadu_pd(c + 2 * ldc + 8);
                d30 = _mm256_loadu_pd(c + 3 * ldc + 0);
                d31 = _mm256_loadu_pd(c + 3 * ldc + 4);
                d32 = _mm256_loadu_pd(c + 3 * ldc + 8);
            }
            long long pairs = (long long)(kc >> 1);
            if (pairs > 0) {
                __asm__ __volatile__(
                    "1:\n\t"
                /* prefetch 16 k of A and 12-27 k of B ahead: both packed panels
                 * stream from L2/L3; without these the panel ran ~10% slower. */
                "prefetcht0 1024(%[a])\n\t"
                "prefetcht0 1536(%[b])\n\t"
                "prefetcht0 2048(%[b])\n\t"
                "prefetcht0 2560(%[b])\n\t"
                "vmovupd 0(%[b]), %%ymm12\n\t"
                "vmovupd 32(%[b]), %%ymm13\n\t"
                "vmovupd 64(%[b]), %%ymm14\n\t"
                "vbroadcastsd 0(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d00]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d01]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d02]\n\t"
                "vbroadcastsd 8(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d10]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d11]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d12]\n\t"
                "vbroadcastsd 16(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d20]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d21]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d22]\n\t"
                "vbroadcastsd 24(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d30]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d31]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d32]\n\t"
                "vmovupd 96(%[b]), %%ymm12\n\t"
                "vmovupd 128(%[b]), %%ymm13\n\t"
                "vmovupd 160(%[b]), %%ymm14\n\t"
                "vbroadcastsd 32(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d00]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d01]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d02]\n\t"
                "vbroadcastsd 40(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d10]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d11]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d12]\n\t"
                "vbroadcastsd 48(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d20]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d21]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d22]\n\t"
                "vbroadcastsd 56(%[a]), %%ymm15\n\t"
                "vfmadd231pd %%ymm12, %%ymm15, %[d30]\n\t"
                "vfmadd231pd %%ymm13, %%ymm15, %[d31]\n\t"
                "vfmadd231pd %%ymm14, %%ymm15, %[d32]\n\t"
                    "addq $64, %[a]\n\t"
                    "addq $192, %[b]\n\t"
                    "decq %[cnt]\n\t"
                    "jnz 1b\n\t"
                    : [d00] "+x" (d00), [d01] "+x" (d01), [d02] "+x" (d02), [d10] "+x" (d10), [d11] "+x" (d11), [d12] "+x" (d12), [d20] "+x" (d20), [d21] "+x" (d21), [d22] "+x" (d22), [d30] "+x" (d30), [d31] "+x" (d31), [d32] "+x" (d32), [a] "+r" (a), [b] "+r" (b), [cnt] "+r" (pairs)
                    :
                    : "ymm12", "ymm13", "ymm14", "ymm15", "cc", "memory");
            }
            if (kc & 1) {
                __m256d tb0 = _mm256_loadu_pd(b + 0), tb1 = _mm256_loadu_pd(b + 4), tb2 = _mm256_loadu_pd(b + 8);
                MM_K12_FMA(a, tb0, tb1, tb2, 0);
            }
            _mm256_storeu_pd(c, d00);
            _mm256_storeu_pd(c + 0 * ldc + 4, d01);
            _mm256_storeu_pd(c + 0 * ldc + 8, d02);
            _mm256_storeu_pd(c + 1 * ldc + 0, d10);
            _mm256_storeu_pd(c + 1 * ldc + 4, d11);
            _mm256_storeu_pd(c + 1 * ldc + 8, d12);
            _mm256_storeu_pd(c + 2 * ldc + 0, d20);
            _mm256_storeu_pd(c + 2 * ldc + 4, d21);
            _mm256_storeu_pd(c + 2 * ldc + 8, d22);
            _mm256_storeu_pd(c + 3 * ldc + 0, d30);
            _mm256_storeu_pd(c + 3 * ldc + 4, d31);
            _mm256_storeu_pd(c + 3 * ldc + 8, d32);
        }
    }
}

/* v23: the same 4x12 kernel reading A straight from four row pointers instead
 * of from a packed panel.  The microkernel only ever broadcasts single
 * elements of A, so packing A ([k][4] transposed) was pure overhead: it cost
 * ~5% of a 256-cube and bought nothing (the same 4 rows are re-read per column
 * strip from L2 either way, since each line of a row feeds 8 consecutive k).
 * One pointer per row, advancing 8 bytes per k; B stays packed (bstep 96
 * bytes per k).  Prefetch only B: four sequential A streams are picked up by
 * the hardware prefetcher. */
__attribute__((target("avx2,fma")))
static void mm_panel4x12_fma_direct(double *__restrict cbase, size_t ldc,
                                    const double *__restrict a, size_t lda,
                                    const double *__restrict bp,
                                    size_t mfull, size_t n12, size_t kc, size_t bstride, int init) {
    size_t jr, ir;
    for (jr = 0; jr < n12; jr += 12) {
        for (ir = 0; ir < mfull; ir += 4) {
            double *c = cbase + ir * ldc + jr;
            const double *a0 = a + (ir + 0) * lda;
            const double *a1 = a + (ir + 1) * lda;
            const double *a2 = a + (ir + 2) * lda;
            const double *a3 = a + (ir + 3) * lda;
            const double *b = bp + jr * bstride;
            __m256d d00, d01, d02, d10, d11, d12, d20, d21, d22, d30, d31, d32;
            if (init) {
                d00 = d01 = d02 = d10 = d11 = d12 = _mm256_setzero_pd();
                d20 = d21 = d22 = d30 = d31 = d32 = _mm256_setzero_pd();
            } else {
                d00 = _mm256_loadu_pd(c);
                d01 = _mm256_loadu_pd(c + 0 * ldc + 4);
                d02 = _mm256_loadu_pd(c + 0 * ldc + 8);
                d10 = _mm256_loadu_pd(c + 1 * ldc + 0);
                d11 = _mm256_loadu_pd(c + 1 * ldc + 4);
                d12 = _mm256_loadu_pd(c + 1 * ldc + 8);
                d20 = _mm256_loadu_pd(c + 2 * ldc + 0);
                d21 = _mm256_loadu_pd(c + 2 * ldc + 4);
                d22 = _mm256_loadu_pd(c + 2 * ldc + 8);
                d30 = _mm256_loadu_pd(c + 3 * ldc + 0);
                d31 = _mm256_loadu_pd(c + 3 * ldc + 4);
                d32 = _mm256_loadu_pd(c + 3 * ldc + 8);
            }
            long long pairs = (long long)(kc >> 1);
            if (pairs > 0) {
                /* 12 "+x" accumulators count as 24 asm operands against GCC's
                 * 30-operand limit, so the four row pointers are passed through
                 * a small array and held in r8-r11 (declared clobbered). */
                const double *ap4[4] = { a0, a1, a2, a3 };
                __asm__ __volatile__(
                    "movq 0(%[ap4]), %%r8\n\t"
                    "movq 8(%[ap4]), %%r9\n\t"
                    "movq 16(%[ap4]), %%r10\n\t"
                    "movq 24(%[ap4]), %%r11\n\t"
                    "1:\n\t"
                    "prefetcht0 1536(%[b])\n\t"
                    "prefetcht0 2048(%[b])\n\t"
                    "prefetcht0 2560(%[b])\n\t"
                    "vmovupd 0(%[b]), %%ymm12\n\t"
                    "vmovupd 32(%[b]), %%ymm13\n\t"
                    "vmovupd 64(%[b]), %%ymm14\n\t"
                    "vbroadcastsd 0(%%r8), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d00]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d01]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d02]\n\t"
                    "vbroadcastsd 0(%%r9), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d10]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d11]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d12]\n\t"
                    "vbroadcastsd 0(%%r10), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d20]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d21]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d22]\n\t"
                    "vbroadcastsd 0(%%r11), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d30]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d31]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d32]\n\t"
                    "vmovupd 96(%[b]), %%ymm12\n\t"
                    "vmovupd 128(%[b]), %%ymm13\n\t"
                    "vmovupd 160(%[b]), %%ymm14\n\t"
                    "vbroadcastsd 8(%%r8), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d00]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d01]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d02]\n\t"
                    "vbroadcastsd 8(%%r9), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d10]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d11]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d12]\n\t"
                    "vbroadcastsd 8(%%r10), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d20]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d21]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d22]\n\t"
                    "vbroadcastsd 8(%%r11), %%ymm15\n\t"
                    "vfmadd231pd %%ymm12, %%ymm15, %[d30]\n\t"
                    "vfmadd231pd %%ymm13, %%ymm15, %[d31]\n\t"
                    "vfmadd231pd %%ymm14, %%ymm15, %[d32]\n\t"
                    "addq $16, %%r8\n\t"
                    "addq $16, %%r9\n\t"
                    "addq $16, %%r10\n\t"
                    "addq $16, %%r11\n\t"
                    "addq $192, %[b]\n\t"
                    "decq %[cnt]\n\t"
                    "jnz 1b\n\t"
                    : [d00] "+x" (d00), [d01] "+x" (d01), [d02] "+x" (d02), [d10] "+x" (d10), [d11] "+x" (d11), [d12] "+x" (d12), [d20] "+x" (d20), [d21] "+x" (d21), [d22] "+x" (d22), [d30] "+x" (d30), [d31] "+x" (d31), [d32] "+x" (d32), [b] "+r" (b), [cnt] "+r" (pairs)
                    : [ap4] "r" (ap4)
                    : "r8", "r9", "r10", "r11", "ymm12", "ymm13", "ymm14", "ymm15", "cc", "memory");
            }
            if (kc & 1) {
                /* the asm loop advanced only registers r8-r11, so index the
                 * last k through the untouched C pointers; b already points
                 * at it (one pair = 2 k = 192 bytes). */
                __m256d tb0 = _mm256_loadu_pd(b + 0), tb1 = _mm256_loadu_pd(b + 4), tb2 = _mm256_loadu_pd(b + 8);
                size_t kl = kc - 1;
                __m256d va = _mm256_set1_pd(a0[kl]);
                d00 = _mm256_fmadd_pd(va, tb0, d00); d01 = _mm256_fmadd_pd(va, tb1, d01); d02 = _mm256_fmadd_pd(va, tb2, d02);
                va = _mm256_set1_pd(a1[kl]);
                d10 = _mm256_fmadd_pd(va, tb0, d10); d11 = _mm256_fmadd_pd(va, tb1, d11); d12 = _mm256_fmadd_pd(va, tb2, d12);
                va = _mm256_set1_pd(a2[kl]);
                d20 = _mm256_fmadd_pd(va, tb0, d20); d21 = _mm256_fmadd_pd(va, tb1, d21); d22 = _mm256_fmadd_pd(va, tb2, d22);
                va = _mm256_set1_pd(a3[kl]);
                d30 = _mm256_fmadd_pd(va, tb0, d30); d31 = _mm256_fmadd_pd(va, tb1, d31); d32 = _mm256_fmadd_pd(va, tb2, d32);
            }
            _mm256_storeu_pd(c, d00);
            _mm256_storeu_pd(c + 0 * ldc + 4, d01);
            _mm256_storeu_pd(c + 0 * ldc + 8, d02);
            _mm256_storeu_pd(c + 1 * ldc + 0, d10);
            _mm256_storeu_pd(c + 1 * ldc + 4, d11);
            _mm256_storeu_pd(c + 1 * ldc + 8, d12);
            _mm256_storeu_pd(c + 2 * ldc + 0, d20);
            _mm256_storeu_pd(c + 2 * ldc + 4, d21);
            _mm256_storeu_pd(c + 2 * ldc + 8, d22);
            _mm256_storeu_pd(c + 3 * ldc + 0, d30);
            _mm256_storeu_pd(c + 3 * ldc + 4, d31);
            _mm256_storeu_pd(c + 3 * ldc + 8, d32);
        }
    }
}
#else
/* Intrinsics 4x12 kernel (MSVC fallback; same arithmetic as the asm one). */
__attribute__((target("avx2,fma")))
static void mm_panel4x12_fma(double *__restrict cbase, size_t ldc,
                             const double *__restrict ap, const double *__restrict bp,
                             size_t mfull, size_t n12, size_t kc, size_t bstride, int init) {
    size_t jr, ir;
    for (jr = 0; jr < n12; jr += MM_NR) {
        for (ir = 0; ir < mfull; ir += MM_MR) {
            double *__restrict c = cbase + ir * ldc + jr;
            const double *__restrict a = ap + ir * kc;
            const double *__restrict b = bp + jr * bstride;
            __m256d d00, d01, d02, d10, d11, d12, d20, d21, d22, d30, d31, d32;
            if (init) {
                d00 = d01 = d02 = d10 = d11 = d12 = _mm256_setzero_pd();
                d20 = d21 = d22 = d30 = d31 = d32 = _mm256_setzero_pd();
            } else {
                d00 = _mm256_loadu_pd(c + 0 * ldc + 0); d01 = _mm256_loadu_pd(c + 0 * ldc + 4);
                d02 = _mm256_loadu_pd(c + 0 * ldc + 8);
                d10 = _mm256_loadu_pd(c + 1 * ldc + 0); d11 = _mm256_loadu_pd(c + 1 * ldc + 4);
                d12 = _mm256_loadu_pd(c + 1 * ldc + 8);
                d20 = _mm256_loadu_pd(c + 2 * ldc + 0); d21 = _mm256_loadu_pd(c + 2 * ldc + 4);
                d22 = _mm256_loadu_pd(c + 2 * ldc + 8);
                d30 = _mm256_loadu_pd(c + 3 * ldc + 0); d31 = _mm256_loadu_pd(c + 3 * ldc + 4);
                d32 = _mm256_loadu_pd(c + 3 * ldc + 8);
            }
            size_t k = 0;
            for (; k + 2 <= kc; k += 2) {
                __m256d b0 = _mm256_loadu_pd(b + k * 12 + 0), b1 = _mm256_loadu_pd(b + k * 12 + 4),
                        b2 = _mm256_loadu_pd(b + k * 12 + 8);
                MM_K12_FMA(a, b0, b1, b2, k);
                b0 = _mm256_loadu_pd(b + (k + 1) * 12 + 0);
                b1 = _mm256_loadu_pd(b + (k + 1) * 12 + 4);
                b2 = _mm256_loadu_pd(b + (k + 1) * 12 + 8);
                MM_K12_FMA(a, b0, b1, b2, k + 1);
            }
            for (; k < kc; k++) {
                __m256d b0 = _mm256_loadu_pd(b + k * 12 + 0), b1 = _mm256_loadu_pd(b + k * 12 + 4),
                        b2 = _mm256_loadu_pd(b + k * 12 + 8);
                MM_K12_FMA(a, b0, b1, b2, k);
            }
            _mm256_storeu_pd(c + 0 * ldc + 0, d00); _mm256_storeu_pd(c + 0 * ldc + 4, d01); _mm256_storeu_pd(c + 0 * ldc + 8, d02);
            _mm256_storeu_pd(c + 1 * ldc + 0, d10); _mm256_storeu_pd(c + 1 * ldc + 4, d11); _mm256_storeu_pd(c + 1 * ldc + 8, d12);
            _mm256_storeu_pd(c + 2 * ldc + 0, d20); _mm256_storeu_pd(c + 2 * ldc + 4, d21); _mm256_storeu_pd(c + 2 * ldc + 8, d22);
            _mm256_storeu_pd(c + 3 * ldc + 0, d30); _mm256_storeu_pd(c + 3 * ldc + 4, d31); _mm256_storeu_pd(c + 3 * ldc + 8, d32);
        }
    }
}

/* Intrinsics version of the direct-A kernel (MSVC fallback). */
__attribute__((target("avx2,fma")))
static void mm_panel4x12_fma_direct(double *__restrict cbase, size_t ldc,
                                    const double *__restrict a, size_t lda,
                                    const double *__restrict bp,
                                    size_t mfull, size_t n12, size_t kc, size_t bstride, int init) {
    size_t jr, ir;
    for (jr = 0; jr < n12; jr += MM_NR) {
        for (ir = 0; ir < mfull; ir += MM_MR) {
            double *__restrict c = cbase + ir * ldc + jr;
            const double *__restrict a0 = a + (ir + 0) * lda;
            const double *__restrict a1 = a + (ir + 1) * lda;
            const double *__restrict a2 = a + (ir + 2) * lda;
            const double *__restrict a3 = a + (ir + 3) * lda;
            const double *__restrict b = bp + jr * bstride;
            __m256d d00, d01, d02, d10, d11, d12, d20, d21, d22, d30, d31, d32;
            if (init) {
                d00 = d01 = d02 = d10 = d11 = d12 = _mm256_setzero_pd();
                d20 = d21 = d22 = d30 = d31 = d32 = _mm256_setzero_pd();
            } else {
                d00 = _mm256_loadu_pd(c + 0 * ldc + 0); d01 = _mm256_loadu_pd(c + 0 * ldc + 4);
                d02 = _mm256_loadu_pd(c + 0 * ldc + 8);
                d10 = _mm256_loadu_pd(c + 1 * ldc + 0); d11 = _mm256_loadu_pd(c + 1 * ldc + 4);
                d12 = _mm256_loadu_pd(c + 1 * ldc + 8);
                d20 = _mm256_loadu_pd(c + 2 * ldc + 0); d21 = _mm256_loadu_pd(c + 2 * ldc + 4);
                d22 = _mm256_loadu_pd(c + 2 * ldc + 8);
                d30 = _mm256_loadu_pd(c + 3 * ldc + 0); d31 = _mm256_loadu_pd(c + 3 * ldc + 4);
                d32 = _mm256_loadu_pd(c + 3 * ldc + 8);
            }
            size_t k;
            for (k = 0; k < kc; k++) {
                __m256d b0 = _mm256_loadu_pd(b + k * 12 + 0), b1 = _mm256_loadu_pd(b + k * 12 + 4),
                        b2 = _mm256_loadu_pd(b + k * 12 + 8);
                __m256d va = _mm256_set1_pd(a0[k]);
                d00 = _mm256_fmadd_pd(va, b0, d00); d01 = _mm256_fmadd_pd(va, b1, d01); d02 = _mm256_fmadd_pd(va, b2, d02);
                va = _mm256_set1_pd(a1[k]);
                d10 = _mm256_fmadd_pd(va, b0, d10); d11 = _mm256_fmadd_pd(va, b1, d11); d12 = _mm256_fmadd_pd(va, b2, d12);
                va = _mm256_set1_pd(a2[k]);
                d20 = _mm256_fmadd_pd(va, b0, d20); d21 = _mm256_fmadd_pd(va, b1, d21); d22 = _mm256_fmadd_pd(va, b2, d22);
                va = _mm256_set1_pd(a3[k]);
                d30 = _mm256_fmadd_pd(va, b0, d30); d31 = _mm256_fmadd_pd(va, b1, d31); d32 = _mm256_fmadd_pd(va, b2, d32);
            }
            _mm256_storeu_pd(c + 0 * ldc + 0, d00); _mm256_storeu_pd(c + 0 * ldc + 4, d01); _mm256_storeu_pd(c + 0 * ldc + 8, d02);
            _mm256_storeu_pd(c + 1 * ldc + 0, d10); _mm256_storeu_pd(c + 1 * ldc + 4, d11); _mm256_storeu_pd(c + 1 * ldc + 8, d12);
            _mm256_storeu_pd(c + 2 * ldc + 0, d20); _mm256_storeu_pd(c + 2 * ldc + 4, d21); _mm256_storeu_pd(c + 2 * ldc + 8, d22);
            _mm256_storeu_pd(c + 3 * ldc + 0, d30); _mm256_storeu_pd(c + 3 * ldc + 4, d31); _mm256_storeu_pd(c + 3 * ldc + 8, d32);
        }
    }
}
#endif

/* v23: column-tail kernels reading A straight from rows (companion to
 * mm_panel4x12_fma_direct; same arithmetic order as the packed ones). */
__attribute__((target("avx2,fma")))
static void mm_kernel4x8_fma_direct(double *__restrict c, size_t ldc,
                                    const double *__restrict a, size_t lda,
                                    const double *__restrict bp, size_t kc) {
    const double *a0 = a, *a1 = a + lda, *a2 = a + 2 * lda, *a3 = a + 3 * lda;
    __m256d d00 = _mm256_loadu_pd(c + 0 * ldc), d01 = _mm256_loadu_pd(c + 0 * ldc + 4);
    __m256d d10 = _mm256_loadu_pd(c + 1 * ldc), d11 = _mm256_loadu_pd(c + 1 * ldc + 4);
    __m256d d20 = _mm256_loadu_pd(c + 2 * ldc), d21 = _mm256_loadu_pd(c + 2 * ldc + 4);
    __m256d d30 = _mm256_loadu_pd(c + 3 * ldc), d31 = _mm256_loadu_pd(c + 3 * ldc + 4);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d b0 = _mm256_loadu_pd(bp + k * 8), b1 = _mm256_loadu_pd(bp + k * 8 + 4);
        __m256d v0 = _mm256_set1_pd(a0[k]), v1 = _mm256_set1_pd(a1[k]);
        __m256d v2 = _mm256_set1_pd(a2[k]), v3 = _mm256_set1_pd(a3[k]);
        d00 = _mm256_fmadd_pd(v0, b0, d00); d01 = _mm256_fmadd_pd(v0, b1, d01);
        d10 = _mm256_fmadd_pd(v1, b0, d10); d11 = _mm256_fmadd_pd(v1, b1, d11);
        d20 = _mm256_fmadd_pd(v2, b0, d20); d21 = _mm256_fmadd_pd(v2, b1, d21);
        d30 = _mm256_fmadd_pd(v3, b0, d30); d31 = _mm256_fmadd_pd(v3, b1, d31);
    }
    _mm256_storeu_pd(c + 0 * ldc, d00); _mm256_storeu_pd(c + 0 * ldc + 4, d01);
    _mm256_storeu_pd(c + 1 * ldc, d10); _mm256_storeu_pd(c + 1 * ldc + 4, d11);
    _mm256_storeu_pd(c + 2 * ldc, d20); _mm256_storeu_pd(c + 2 * ldc + 4, d21);
    _mm256_storeu_pd(c + 3 * ldc, d30); _mm256_storeu_pd(c + 3 * ldc + 4, d31);
}

__attribute__((target("avx2,fma")))
static void mm_kernel4x4_fma_direct(double *__restrict c, size_t ldc,
                                    const double *__restrict a, size_t lda,
                                    const double *__restrict bp, size_t kc) {
    const double *a0 = a, *a1 = a + lda, *a2 = a + 2 * lda, *a3 = a + 3 * lda;
    __m256d d0 = _mm256_loadu_pd(c + 0 * ldc), d1 = _mm256_loadu_pd(c + 1 * ldc);
    __m256d d2 = _mm256_loadu_pd(c + 2 * ldc), d3 = _mm256_loadu_pd(c + 3 * ldc);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d b0 = _mm256_loadu_pd(bp + k * 4);
        d0 = _mm256_fmadd_pd(_mm256_set1_pd(a0[k]), b0, d0);
        d1 = _mm256_fmadd_pd(_mm256_set1_pd(a1[k]), b0, d1);
        d2 = _mm256_fmadd_pd(_mm256_set1_pd(a2[k]), b0, d2);
        d3 = _mm256_fmadd_pd(_mm256_set1_pd(a3[k]), b0, d3);
    }
    _mm256_storeu_pd(c + 0 * ldc, d0); _mm256_storeu_pd(c + 1 * ldc, d1);
    _mm256_storeu_pd(c + 2 * ldc, d2); _mm256_storeu_pd(c + 3 * ldc, d3);
}

__attribute__((target("avx2")))
static void mm_panel4x12(double *__restrict cbase, size_t ldc,
                         const double *__restrict ap, const double *__restrict bp,
                         size_t mfull, size_t n12, size_t kc, size_t bstride) {
    size_t jr, ir;
    for (jr = 0; jr < n12; jr += MM_NR) {
        for (ir = 0; ir < mfull; ir += MM_MR) {
            double *__restrict c = cbase + ir * ldc + jr;
            const double *__restrict a = ap + ir * kc;
            const double *__restrict b = bp + jr * bstride;
            __m256d d00 = _mm256_loadu_pd(c + 0 * ldc + 0), d01 = _mm256_loadu_pd(c + 0 * ldc + 4),
                    d02 = _mm256_loadu_pd(c + 0 * ldc + 8);
            __m256d d10 = _mm256_loadu_pd(c + 1 * ldc + 0), d11 = _mm256_loadu_pd(c + 1 * ldc + 4),
                    d12 = _mm256_loadu_pd(c + 1 * ldc + 8);
            __m256d d20 = _mm256_loadu_pd(c + 2 * ldc + 0), d21 = _mm256_loadu_pd(c + 2 * ldc + 4),
                    d22 = _mm256_loadu_pd(c + 2 * ldc + 8);
            __m256d d30 = _mm256_loadu_pd(c + 3 * ldc + 0), d31 = _mm256_loadu_pd(c + 3 * ldc + 4),
                    d32 = _mm256_loadu_pd(c + 3 * ldc + 8);
            size_t k = 0;
            for (; k + 2 <= kc; k += 2) {
                __m256d b0 = _mm256_loadu_pd(b + k * 12 + 0), b1 = _mm256_loadu_pd(b + k * 12 + 4),
                        b2 = _mm256_loadu_pd(b + k * 12 + 8);
                MM_K12_MUL(a, b0, b1, b2, k);
                b0 = _mm256_loadu_pd(b + (k + 1) * 12 + 0);
                b1 = _mm256_loadu_pd(b + (k + 1) * 12 + 4);
                b2 = _mm256_loadu_pd(b + (k + 1) * 12 + 8);
                MM_K12_MUL(a, b0, b1, b2, k + 1);
            }
            for (; k < kc; k++) {
                __m256d b0 = _mm256_loadu_pd(b + k * 12 + 0), b1 = _mm256_loadu_pd(b + k * 12 + 4),
                        b2 = _mm256_loadu_pd(b + k * 12 + 8);
                MM_K12_MUL(a, b0, b1, b2, k);
            }
            _mm256_storeu_pd(c + 0 * ldc + 0, d00); _mm256_storeu_pd(c + 0 * ldc + 4, d01); _mm256_storeu_pd(c + 0 * ldc + 8, d02);
            _mm256_storeu_pd(c + 1 * ldc + 0, d10); _mm256_storeu_pd(c + 1 * ldc + 4, d11); _mm256_storeu_pd(c + 1 * ldc + 8, d12);
            _mm256_storeu_pd(c + 2 * ldc + 0, d20); _mm256_storeu_pd(c + 2 * ldc + 4, d21); _mm256_storeu_pd(c + 2 * ldc + 8, d22);
            _mm256_storeu_pd(c + 3 * ldc + 0, d30); _mm256_storeu_pd(c + 3 * ldc + 4, d31); _mm256_storeu_pd(c + 3 * ldc + 8, d32);
        }
    }
}

__attribute__((target("avx2")))
static void mm_kernel4x8(double *__restrict c, size_t ldc,
                         const double *__restrict ap, const double *__restrict bp, size_t kc) {
    __m256d d00 = _mm256_loadu_pd(c + 0 * ldc), d01 = _mm256_loadu_pd(c + 0 * ldc + 4);
    __m256d d10 = _mm256_loadu_pd(c + 1 * ldc), d11 = _mm256_loadu_pd(c + 1 * ldc + 4);
    __m256d d20 = _mm256_loadu_pd(c + 2 * ldc), d21 = _mm256_loadu_pd(c + 2 * ldc + 4);
    __m256d d30 = _mm256_loadu_pd(c + 3 * ldc), d31 = _mm256_loadu_pd(c + 3 * ldc + 4);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d b0 = _mm256_loadu_pd(bp + k * 8);
        __m256d b1 = _mm256_loadu_pd(bp + k * 8 + 4);
        __m256d v0 = _mm256_set1_pd(ap[k * 4 + 0]), v1 = _mm256_set1_pd(ap[k * 4 + 1]);
        __m256d v2 = _mm256_set1_pd(ap[k * 4 + 2]), v3 = _mm256_set1_pd(ap[k * 4 + 3]);
        d00 = _mm256_add_pd(d00, _mm256_mul_pd(v0, b0));
        d01 = _mm256_add_pd(d01, _mm256_mul_pd(v0, b1));
        d10 = _mm256_add_pd(d10, _mm256_mul_pd(v1, b0));
        d11 = _mm256_add_pd(d11, _mm256_mul_pd(v1, b1));
        d20 = _mm256_add_pd(d20, _mm256_mul_pd(v2, b0));
        d21 = _mm256_add_pd(d21, _mm256_mul_pd(v2, b1));
        d30 = _mm256_add_pd(d30, _mm256_mul_pd(v3, b0));
        d31 = _mm256_add_pd(d31, _mm256_mul_pd(v3, b1));
    }
    _mm256_storeu_pd(c + 0 * ldc, d00); _mm256_storeu_pd(c + 0 * ldc + 4, d01);
    _mm256_storeu_pd(c + 1 * ldc, d10); _mm256_storeu_pd(c + 1 * ldc + 4, d11);
    _mm256_storeu_pd(c + 2 * ldc, d20); _mm256_storeu_pd(c + 2 * ldc + 4, d21);
    _mm256_storeu_pd(c + 3 * ldc, d30); _mm256_storeu_pd(c + 3 * ldc + 4, d31);
}

__attribute__((target("avx2,fma")))
static void mm_kernel4x8_fma(double *__restrict c, size_t ldc,
                             const double *__restrict ap, const double *__restrict bp, size_t kc) {
    __m256d d00 = _mm256_loadu_pd(c + 0 * ldc), d01 = _mm256_loadu_pd(c + 0 * ldc + 4);
    __m256d d10 = _mm256_loadu_pd(c + 1 * ldc), d11 = _mm256_loadu_pd(c + 1 * ldc + 4);
    __m256d d20 = _mm256_loadu_pd(c + 2 * ldc), d21 = _mm256_loadu_pd(c + 2 * ldc + 4);
    __m256d d30 = _mm256_loadu_pd(c + 3 * ldc), d31 = _mm256_loadu_pd(c + 3 * ldc + 4);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d b0 = _mm256_loadu_pd(bp + k * 8);
        __m256d b1 = _mm256_loadu_pd(bp + k * 8 + 4);
        __m256d v0 = _mm256_set1_pd(ap[k * 4 + 0]), v1 = _mm256_set1_pd(ap[k * 4 + 1]);
        __m256d v2 = _mm256_set1_pd(ap[k * 4 + 2]), v3 = _mm256_set1_pd(ap[k * 4 + 3]);
        d00 = _mm256_fmadd_pd(v0, b0, d00);
        d01 = _mm256_fmadd_pd(v0, b1, d01);
        d10 = _mm256_fmadd_pd(v1, b0, d10);
        d11 = _mm256_fmadd_pd(v1, b1, d11);
        d20 = _mm256_fmadd_pd(v2, b0, d20);
        d21 = _mm256_fmadd_pd(v2, b1, d21);
        d30 = _mm256_fmadd_pd(v3, b0, d30);
        d31 = _mm256_fmadd_pd(v3, b1, d31);
    }
    _mm256_storeu_pd(c + 0 * ldc, d00); _mm256_storeu_pd(c + 0 * ldc + 4, d01);
    _mm256_storeu_pd(c + 1 * ldc, d10); _mm256_storeu_pd(c + 1 * ldc + 4, d11);
    _mm256_storeu_pd(c + 2 * ldc, d20); _mm256_storeu_pd(c + 2 * ldc + 4, d21);
    _mm256_storeu_pd(c + 3 * ldc, d30); _mm256_storeu_pd(c + 3 * ldc + 4, d31);
}

__attribute__((target("avx2")))
static void mm_kernel4x4(double *__restrict c, size_t ldc,
                         const double *__restrict ap, const double *__restrict bp, size_t kc) {
    __m256d d0 = _mm256_loadu_pd(c + 0 * ldc), d1 = _mm256_loadu_pd(c + 1 * ldc);
    __m256d d2 = _mm256_loadu_pd(c + 2 * ldc), d3 = _mm256_loadu_pd(c + 3 * ldc);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d b0 = _mm256_loadu_pd(bp + k * 4);
        d0 = _mm256_add_pd(d0, _mm256_mul_pd(_mm256_set1_pd(ap[k * 4 + 0]), b0));
        d1 = _mm256_add_pd(d1, _mm256_mul_pd(_mm256_set1_pd(ap[k * 4 + 1]), b0));
        d2 = _mm256_add_pd(d2, _mm256_mul_pd(_mm256_set1_pd(ap[k * 4 + 2]), b0));
        d3 = _mm256_add_pd(d3, _mm256_mul_pd(_mm256_set1_pd(ap[k * 4 + 3]), b0));
    }
    _mm256_storeu_pd(c + 0 * ldc, d0); _mm256_storeu_pd(c + 1 * ldc, d1);
    _mm256_storeu_pd(c + 2 * ldc, d2); _mm256_storeu_pd(c + 3 * ldc, d3);
}

__attribute__((target("avx2,fma")))
static void mm_kernel4x4_fma(double *__restrict c, size_t ldc,
                             const double *__restrict ap, const double *__restrict bp, size_t kc) {
    __m256d d0 = _mm256_loadu_pd(c + 0 * ldc), d1 = _mm256_loadu_pd(c + 1 * ldc);
    __m256d d2 = _mm256_loadu_pd(c + 2 * ldc), d3 = _mm256_loadu_pd(c + 3 * ldc);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d b0 = _mm256_loadu_pd(bp + k * 4);
        d0 = _mm256_fmadd_pd(_mm256_set1_pd(ap[k * 4 + 0]), b0, d0);
        d1 = _mm256_fmadd_pd(_mm256_set1_pd(ap[k * 4 + 1]), b0, d1);
        d2 = _mm256_fmadd_pd(_mm256_set1_pd(ap[k * 4 + 2]), b0, d2);
        d3 = _mm256_fmadd_pd(_mm256_set1_pd(ap[k * 4 + 3]), b0, d3);
    }
    _mm256_storeu_pd(c + 0 * ldc, d0); _mm256_storeu_pd(c + 1 * ldc, d1);
    _mm256_storeu_pd(c + 2 * ldc, d2); _mm256_storeu_pd(c + 3 * ldc, d3);
}

/* v23 GEMV (#%fma tier): 4 rows at a time, 4-wide k accumulation per row
 * plus a horizontal sum.  One x vector load feeds four row FMAs. */
__attribute__((target("avx2,fma")))
static double gemv_hsum(__m256d v) {
    __m128d s = _mm_add_pd(_mm256_castpd256_pd128(v), _mm256_extractf128_pd(v, 1));
    s = _mm_add_sd(s, _mm_unpackhi_pd(s, s));
    return _mm_cvtsd_f64(s);
}

__attribute__((target("avx2,fma")))
static void gemv_avx2_fma_v0(double *__restrict y, const double *__restrict a,
                          const double *__restrict x, size_t rows, size_t cols) {
    size_t i = 0, k;
    for (; i + 4 <= rows; i += 4) {
        const double *a0 = a + (i + 0) * cols, *a1 = a + (i + 1) * cols;
        const double *a2 = a + (i + 2) * cols, *a3 = a + (i + 3) * cols;
        __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
        __m256d t0 = s0, t1 = s0, t2 = s0, t3 = s0;
        for (k = 0; k + 8 <= cols; k += 8) {
            __m256d xa = _mm256_loadu_pd(x + k), xb = _mm256_loadu_pd(x + k + 4);
            s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a0 + k), xa, s0);
            s1 = _mm256_fmadd_pd(_mm256_loadu_pd(a1 + k), xa, s1);
            s2 = _mm256_fmadd_pd(_mm256_loadu_pd(a2 + k), xa, s2);
            s3 = _mm256_fmadd_pd(_mm256_loadu_pd(a3 + k), xa, s3);
            t0 = _mm256_fmadd_pd(_mm256_loadu_pd(a0 + k + 4), xb, t0);
            t1 = _mm256_fmadd_pd(_mm256_loadu_pd(a1 + k + 4), xb, t1);
            t2 = _mm256_fmadd_pd(_mm256_loadu_pd(a2 + k + 4), xb, t2);
            t3 = _mm256_fmadd_pd(_mm256_loadu_pd(a3 + k + 4), xb, t3);
        }
        for (; k + 4 <= cols; k += 4) {
            __m256d xv = _mm256_loadu_pd(x + k);
            s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a0 + k), xv, s0);
            s1 = _mm256_fmadd_pd(_mm256_loadu_pd(a1 + k), xv, s1);
            s2 = _mm256_fmadd_pd(_mm256_loadu_pd(a2 + k), xv, s2);
            s3 = _mm256_fmadd_pd(_mm256_loadu_pd(a3 + k), xv, s3);
        }
        s0 = _mm256_add_pd(s0, t0); s1 = _mm256_add_pd(s1, t1);
        s2 = _mm256_add_pd(s2, t2); s3 = _mm256_add_pd(s3, t3);
        double r0 = gemv_hsum(s0), r1 = gemv_hsum(s1), r2 = gemv_hsum(s2), r3 = gemv_hsum(s3);
        for (; k < cols; k++) {
            double xv = x[k];
            r0 += a0[k] * xv; r1 += a1[k] * xv; r2 += a2[k] * xv; r3 += a3[k] * xv;
        }
        y[i + 0] = r0; y[i + 1] = r1; y[i + 2] = r2; y[i + 3] = r3;
    }
    for (; i < rows; i++) {
        const double *a0 = a + i * cols;
        __m256d s0 = _mm256_setzero_pd();
        for (k = 0; k + 4 <= cols; k += 4)
            s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a0 + k), _mm256_loadu_pd(x + k), s0);
        double r0 = gemv_hsum(s0);
        for (; k < cols; k++) r0 += a0[k] * x[k];
        y[i] = r0;
    }
}

__attribute__((target("avx2,fma")))
static void gemv_avx2_fma(double *__restrict y, const double *__restrict a,
                             const double *__restrict x, size_t rows, size_t cols) {
    if (cols & 3) { gemv_avx2_fma_v0(y, a, x, rows, cols); return; }
    size_t i = 0, k;
    size_t head = ((32u - ((uintptr_t)a & 31u)) & 31u) / 8u;
    if (head > cols) head = 0;
    for (; i + 4 <= rows; i += 4) {
        const double *a0 = a + (i + 0) * cols, *a1 = a + (i + 1) * cols;
        const double *a2 = a + (i + 2) * cols, *a3 = a + (i + 3) * cols;
        __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
        __m256d t0 = s0, t1 = s0, t2 = s0, t3 = s0;
        double h0 = 0.0, h1 = 0.0, h2 = 0.0, h3 = 0.0;
        for (k = 0; k < head; k++) {
            double xv = x[k];
            h0 += a0[k] * xv; h1 += a1[k] * xv; h2 += a2[k] * xv; h3 += a3[k] * xv;
        }
        for (; k + 16 <= cols; k += 16) {
            /* gbench: explicit prefetches cost ~2% here; the 4 row streams are
             * picked up by the hardware prefetcher. */
            __m256d xa = _mm256_loadu_pd(x + k), xb = _mm256_loadu_pd(x + k + 4);
            __m256d xc = _mm256_loadu_pd(x + k + 8), xd = _mm256_loadu_pd(x + k + 12);
            s0 = _mm256_fmadd_pd(_mm256_load_pd(a0 + k), xa, s0);
            s1 = _mm256_fmadd_pd(_mm256_load_pd(a1 + k), xa, s1);
            s2 = _mm256_fmadd_pd(_mm256_load_pd(a2 + k), xa, s2);
            s3 = _mm256_fmadd_pd(_mm256_load_pd(a3 + k), xa, s3);
            t0 = _mm256_fmadd_pd(_mm256_load_pd(a0 + k + 4), xb, t0);
            t1 = _mm256_fmadd_pd(_mm256_load_pd(a1 + k + 4), xb, t1);
            t2 = _mm256_fmadd_pd(_mm256_load_pd(a2 + k + 4), xb, t2);
            t3 = _mm256_fmadd_pd(_mm256_load_pd(a3 + k + 4), xb, t3);
            s0 = _mm256_fmadd_pd(_mm256_load_pd(a0 + k + 8), xc, s0);
            s1 = _mm256_fmadd_pd(_mm256_load_pd(a1 + k + 8), xc, s1);
            s2 = _mm256_fmadd_pd(_mm256_load_pd(a2 + k + 8), xc, s2);
            s3 = _mm256_fmadd_pd(_mm256_load_pd(a3 + k + 8), xc, s3);
            t0 = _mm256_fmadd_pd(_mm256_load_pd(a0 + k + 12), xd, t0);
            t1 = _mm256_fmadd_pd(_mm256_load_pd(a1 + k + 12), xd, t1);
            t2 = _mm256_fmadd_pd(_mm256_load_pd(a2 + k + 12), xd, t2);
            t3 = _mm256_fmadd_pd(_mm256_load_pd(a3 + k + 12), xd, t3);
        }
        for (; k + 8 <= cols; k += 8) {
            __m256d xa = _mm256_loadu_pd(x + k), xb = _mm256_loadu_pd(x + k + 4);
            s0 = _mm256_fmadd_pd(_mm256_load_pd(a0 + k), xa, s0);
            s1 = _mm256_fmadd_pd(_mm256_load_pd(a1 + k), xa, s1);
            s2 = _mm256_fmadd_pd(_mm256_load_pd(a2 + k), xa, s2);
            s3 = _mm256_fmadd_pd(_mm256_load_pd(a3 + k), xa, s3);
            t0 = _mm256_fmadd_pd(_mm256_load_pd(a0 + k + 4), xb, t0);
            t1 = _mm256_fmadd_pd(_mm256_load_pd(a1 + k + 4), xb, t1);
            t2 = _mm256_fmadd_pd(_mm256_load_pd(a2 + k + 4), xb, t2);
            t3 = _mm256_fmadd_pd(_mm256_load_pd(a3 + k + 4), xb, t3);
        }
        for (; k + 4 <= cols; k += 4) {
            __m256d xv = _mm256_loadu_pd(x + k);
            s0 = _mm256_fmadd_pd(_mm256_load_pd(a0 + k), xv, s0);
            s1 = _mm256_fmadd_pd(_mm256_load_pd(a1 + k), xv, s1);
            s2 = _mm256_fmadd_pd(_mm256_load_pd(a2 + k), xv, s2);
            s3 = _mm256_fmadd_pd(_mm256_load_pd(a3 + k), xv, s3);
        }
        s0 = _mm256_add_pd(s0, t0); s1 = _mm256_add_pd(s1, t1);
        s2 = _mm256_add_pd(s2, t2); s3 = _mm256_add_pd(s3, t3);
        double r0 = gemv_hsum(s0) + h0, r1 = gemv_hsum(s1) + h1;
        double r2 = gemv_hsum(s2) + h2, r3 = gemv_hsum(s3) + h3;
        for (; k < cols; k++) {
            double xv = x[k];
            r0 += a0[k] * xv; r1 += a1[k] * xv; r2 += a2[k] * xv; r3 += a3[k] * xv;
        }
        y[i + 0] = r0; y[i + 1] = r1; y[i + 2] = r2; y[i + 3] = r3;
    }
    for (; i < rows; i++) {
        const double *a0 = a + i * cols;
        __m256d s0 = _mm256_setzero_pd();
        for (k = 0; k + 4 <= cols; k += 4)
            s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a0 + k), _mm256_loadu_pd(x + k), s0);
        double r0 = gemv_hsum(s0);
        for (; k < cols; k++) r0 += a0[k] * x[k];
        y[i] = r0;
    }
}



/* Scalar remainders of an (ic, jc) block: rows below mfull for the kernel
 * columns [0, nvec), then columns [nvec, ncb) for all rows.  k ascending. */
static void mm_tail_scalar(double *__restrict c, const double *__restrict a, const double *__restrict b,
                           size_t inner, size_t cols, size_t ic, size_t mcb, size_t jc,
                           size_t pc, size_t kcb, size_t mfull, size_t nvec, size_t ncb) {
    size_t i, j, k;
    for (i = mfull; i < mcb; i++) {
        double *ci = c + (ic + i) * cols + jc;
        const double *ai = a + (ic + i) * inner + pc;
        for (j = 0; j < nvec; j++) {
            double s = ci[j];
            for (k = 0; k < kcb; k++) s += ai[k] * b[(pc + k) * cols + jc + j];
            ci[j] = s;
        }
    }
    for (j = nvec; j < ncb; j++) {
        size_t gj = jc + j;
        for (i = 0; i < mcb; i++) {
            double *cp = c + (ic + i) * cols + gj;
            const double *ai = a + (ic + i) * inner + pc;
            double s = *cp;
            for (k = 0; k < kcb; k++) s += ai[k] * b[(pc + k) * cols + gj];
            *cp = s;
        }
    }
}

/* v22.5: ap/bp are caller-owned pack scratch (MM_MC*MM_KC and MM_NC*MM_KC
 * doubles).  The thread pool hands out persistent buffers so a call does not
 * hit malloc/free; a NULL pair falls back to one-shot allocation. */
__attribute__((target("avx2")))
static void matmul_avx2(double *__restrict c, const double *__restrict a,
                        const double *__restrict b, size_t rows, size_t inner, size_t cols,
                        double *ap, double *bp) {
    if (rows == 0 || inner == 0 || cols == 0) return;
    int own = 0;
    if (!ap || !bp) {
        double *a2 = mm_alloc_aligned((size_t)MM_MC * MM_KC);
        double *b2 = mm_alloc_aligned((size_t)MM_NC * MM_KC);
        if (!a2 || !b2) { mm_free_aligned(a2); mm_free_aligned(b2); matmul_scalar(c, a, b, rows, inner, cols); return; }
        ap = a2; bp = b2; own = 1;
    }
    size_t jc, pc, ic, ir;
    for (jc = 0; jc < cols; jc += MM_NC) {
        size_t ncb = cols - jc < MM_NC ? cols - jc : MM_NC;
        size_t n12 = (ncb / MM_NR) * MM_NR;
        size_t rem = ncb - n12;
        size_t t8 = rem >= 8 ? 8 : 0;
        size_t t4 = (rem - t8) >= 4 ? 4 : 0;
        size_t nvec = n12 + t8 + t4;
        for (pc = 0; pc < inner; pc += MM_KC) {
            size_t kcb = inner - pc < MM_KC ? inner - pc : MM_KC;
            if (n12) mm_pack_b12(bp, b + pc * cols + jc, cols, kcb, n12 / MM_NR);
            if (t8) mm_pack_bn(bp + n12 * kcb, b + pc * cols + jc + n12, cols, kcb, 8);
            if (t4) mm_pack_bn(bp + (n12 + t8) * kcb, b + pc * cols + jc + n12 + t8, cols, kcb, 4);
            for (ic = 0; ic < rows; ic += MM_MC) {
                size_t mcb = rows - ic < MM_MC ? rows - ic : MM_MC;
                size_t mfull = (mcb / MM_MR) * MM_MR;
                if (mfull) {
                    mm_pack_a(ap, a + ic * inner + pc, inner, mfull, kcb);
                    if (n12)
                        mm_panel4x12(c + ic * cols + jc, cols, ap, bp, mfull, n12, kcb, kcb);
                    if (t8)
                        for (ir = 0; ir < mfull; ir += MM_MR)
                            mm_kernel4x8(c + (ic + ir) * cols + jc + n12, cols,
                                         ap + ir * kcb, bp + n12 * kcb, kcb);
                    if (t4)
                        for (ir = 0; ir < mfull; ir += MM_MR)
                            mm_kernel4x4(c + (ic + ir) * cols + jc + n12 + t8, cols,
                                         ap + ir * kcb, bp + (n12 + t8) * kcb, kcb);
                }
                if (mfull < mcb || nvec < ncb)
                    mm_tail_scalar(c, a, b, inner, cols, ic, mcb, jc, pc, kcb, mfull, nvec, ncb);
            }
        }
    }
    if (own) { mm_free_aligned(ap); mm_free_aligned(bp); }
}

__attribute__((target("avx2,fma")))
static void matmul_avx2_fma(double *__restrict c, const double *__restrict a,
                            const double *__restrict b, size_t rows, size_t inner, size_t cols,
                            double *ap, double *bp, int init) {
    if (rows == 0 || inner == 0 || cols == 0) return;
    int own = 0;
    if (!ap || !bp) {
        double *a2 = mm_alloc_aligned((size_t)MM_MC * MM_KC);
        double *b2 = mm_alloc_aligned((size_t)MM_NC * MM_KC);
        if (!a2 || !b2) {
            mm_free_aligned(a2); mm_free_aligned(b2);
            if (init) memset(c, 0, rows * cols * sizeof(double));
            matmul_scalar(c, a, b, rows, inner, cols);
            return;
        }
        ap = a2; bp = b2; own = 1;
    }
    size_t jc, pc, ic, ir;
    for (jc = 0; jc < cols; jc += MM_NC) {
        size_t ncb = cols - jc < MM_NC ? cols - jc : MM_NC;
        size_t n12 = (ncb / MM_NR) * MM_NR;
        size_t rem = ncb - n12;
        size_t t8 = rem >= 8 ? 8 : 0;
        size_t t4 = (rem - t8) >= 4 ? 4 : 0;
        size_t nvec = n12 + t8 + t4;
        for (pc = 0; pc < inner; pc += MM_KC) {
            size_t kcb = inner - pc < MM_KC ? inner - pc : MM_KC;
            int pinit = init && pc == 0;
            if (pinit && n12 < ncb) {
                /* v23: C comes from malloc (not calloc); the 4x12 tiles are
                 * overwritten from zero accumulators, so only the 4x8/4x4
                 * column tail and the scalar remainders need zeroing. */
                size_t rr;
                for (rr = 0; rr < rows; rr++)
                    memset(c + rr * cols + jc + n12, 0, (ncb - n12) * sizeof(double));
            }
            if (n12) mm_pack_b12(bp, b + pc * cols + jc, cols, kcb, n12 / MM_NR);
            if (t8) mm_pack_bn(bp + n12 * kcb, b + pc * cols + jc + n12, cols, kcb, 8);
            if (t4) mm_pack_bn(bp + (n12 + t8) * kcb, b + pc * cols + jc + n12 + t8, cols, kcb, 4);
            for (ic = 0; ic < rows; ic += MM_MC) {
                size_t mcb = rows - ic < MM_MC ? rows - ic : MM_MC;
                size_t mfull = (mcb / MM_MR) * MM_MR;
                if (pinit && mfull < mcb) {
                    size_t rr;
                    for (rr = mfull; rr < mcb; rr++)
                        memset(c + (ic + rr) * cols + jc, 0, ncb * sizeof(double));
                }
                if (mfull) {
                    mm_pack_a(ap, a + ic * inner + pc, inner, mfull, kcb);
                    if (n12)
                        mm_panel4x12_fma(c + ic * cols + jc, cols, ap, bp, mfull, n12, kcb, kcb, pinit);
                    if (t8)
                        for (ir = 0; ir < mfull; ir += MM_MR)
                            mm_kernel4x8_fma(c + (ic + ir) * cols + jc + n12, cols,
                                             ap + ir * kcb, bp + n12 * kcb, kcb);
                    if (t4)
                        for (ir = 0; ir < mfull; ir += MM_MR)
                            mm_kernel4x4_fma(c + (ic + ir) * cols + jc + n12 + t8, cols,
                                             ap + ir * kcb, bp + (n12 + t8) * kcb, kcb);
                }
                if (mfull < mcb || nvec < ncb)
                    mm_tail_scalar(c, a, b, inner, cols, ic, mcb, jc, pc, kcb, mfull, nvec, ncb);
            }
        }
    }
    if (own) { mm_free_aligned(ap); mm_free_aligned(bp); }
}

/* v23: FMA GEMM against a B matrix packed once for the whole call by the main
 * thread: strips of 12 columns are laid out [strip][k=0..inner)[12], the 8/4
 * column tails follow after them.  Every worker reads the same packed buffer
 * (read-only), so the per-worker 1 MB bp scratch and the 6x redundant packing
 * of B are gone; only A is packed per worker (its own row band).
 * Column loop order: k blocks outer, then MC row blocks; each MC block packs
 * A and runs the whole column width in one panel call. */
static void mm_bpack_icpc(double *__restrict c, const double *__restrict a,
                          const double *__restrict b, size_t inner, size_t cols,
                          const double *__restrict bpack, double *ap,
                          size_t ic, size_t mcb, size_t mfull,
                          size_t pc, size_t kcb, int pinit,
                          size_t n12, size_t t8, size_t t4, size_t nvec) {
    size_t ir;
    if (pinit && mfull < mcb) {
        size_t rr;
        for (rr = mfull; rr < mcb; rr++)
            memset(c + (ic + rr) * cols, 0, cols * sizeof(double));
    }
    if (mfull) {
        /* v23: A is read straight from its rows when the row stride is
         * not a multiple of 4 KB — the A panel packing is pure overhead then
         * (measured +2% at 256x256).  With a 4 KB stride (inner = 512, 1024)
         * the four rows of a tile land in the same L1 set as each other and
         * as the C rows, and the direct kernel measured 2.7% slower than the
         * packed one, so those sizes keep packing A into the contiguous
         * [k][4] panel. */
        int a_direct = (inner % 512) != 0 || ap == NULL;
        const double *ab = a + ic * inner + pc;
        if (a_direct) {
            if (n12)
                mm_panel4x12_fma_direct(c + ic * cols, cols, ab, inner, bpack + pc * 12,
                                        mfull, n12, kcb, inner, pinit);
            if (t8) {
                const double *b8 = bpack + n12 * inner + pc * 8;
                for (ir = 0; ir < mfull; ir += MM_MR)
                    mm_kernel4x8_fma_direct(c + (ic + ir) * cols + n12, cols,
                                            ab + ir * inner, inner, b8, kcb);
            }
            if (t4) {
                const double *b4 = bpack + n12 * inner + t8 * inner + pc * 4;
                for (ir = 0; ir < mfull; ir += MM_MR)
                    mm_kernel4x4_fma_direct(c + (ic + ir) * cols + n12 + t8, cols,
                                            ab + ir * inner, inner, b4, kcb);
            }
        } else {
            mm_pack_a(ap, ab, inner, mfull, kcb);
            if (n12)
                mm_panel4x12_fma(c + ic * cols, cols, ap, bpack + pc * 12, mfull, n12, kcb, inner, pinit);
            if (t8) {
                const double *b8 = bpack + n12 * inner + pc * 8;
                for (ir = 0; ir < mfull; ir += MM_MR)
                    mm_kernel4x8_fma(c + (ic + ir) * cols + n12, cols, ap + ir * kcb, b8, kcb);
            }
            if (t4) {
                const double *b4 = bpack + n12 * inner + t8 * inner + pc * 4;
                for (ir = 0; ir < mfull; ir += MM_MR)
                    mm_kernel4x4_fma(c + (ic + ir) * cols + n12 + t8, cols, ap + ir * kcb, b4, kcb);
            }
        }
    }
    if (mfull < mcb || nvec < cols)
        mm_tail_scalar(c, a, b, inner, cols, ic, mcb, 0, pc, kcb, mfull, nvec, cols);
}

/* Column-blocked GEMM for a large B (cols*inner >= 64K, e.g. 256^3 and up).
 * With the full width in one pass the 8 MB packed B and the 8 MB C both stream
 * through the 9 MB L3 and every row block refetches B and reloads C between KC
 * blocks (measured ~25% slower than OpenBLAS at 1024).  Blocking columns to
 * NC=204 (17 strips) makes the packed B panel and the C panel L3-resident
 * across the row blocks.  Each (nc x kc) B tile is packed just before it is
 * used and every row block consumes it while it is still cache-resident; the
 * kbench harness A/B measured nc=204, mc=16, kc=512 as the best combination.
 * A is read straight from its rows (packing A measured slower).  The < 12
 * column tail is computed inside the last panel's k loop so A is not re-read
 * for it.  Per-element k order is unchanged (pc ascending, k ascending inside
 * the kernel) -> bit-identical. */
#define MM_NC_LARGE 204
#define MM_NC_MC 16

static size_t mm_kc_override(void) {
    static int cached = -1;
    static size_t width = 0;
    if (cached < 0) {
        const char *e = getenv("COSMIC_MM_KC");
        cached = 0;
        if (e && *e) {
            char *end = NULL;
            long v = strtol(e, &end, 10);
            if (end && !*end && v >= 32 && v <= 4096) { width = (size_t)v; cached = 1; }
        }
    }
    return cached ? width : 0;
}

/* v23.5: pack rows [k0, k0+kc) of strips [s0, s1) into bp[(s-s0)*kc*12 + k*12].
 * Same 32-row k blocking as mm_pack_b12_range, but with a k origin and a
 * kc-sized strip stride, so one (nc x kc) tile can be packed into scratch,
 * consumed by every row block while it is cache-resident, and then dropped. */
__attribute__((target("avx2")))
static void mm_pack_b12_tile(double *__restrict bp, const double *__restrict b,
                             size_t ldb, size_t k0, size_t kc, size_t s0, size_t s1) {
    size_t s, k, kb;
    for (kb = 0; kb < kc; kb += 32) {
        size_t kend = kb + 32 < kc ? kb + 32 : kc;
        for (s = s0; s < s1; s++) {
            const double *src = b + s * MM_NR + k0 * ldb;
            double *d = bp + (s - s0) * kc * MM_NR;
            for (k = kb; k < kend; k++) {
                const double *r = src + k * ldb;
                _mm256_storeu_pd(d + k * MM_NR + 0, _mm256_loadu_pd(r + 0));
                _mm256_storeu_pd(d + k * MM_NR + 4, _mm256_loadu_pd(r + 4));
                _mm256_storeu_pd(d + k * MM_NR + 8, _mm256_loadu_pd(r + 8));
            }
        }
    }
}

static void mm_bpack_nc_direct(double *__restrict c, const double *__restrict a,
                               const double *__restrict b, size_t rows, size_t inner, size_t cols,
                               double *__restrict bpack, int init, size_t nc) {
    size_t n12 = (cols / MM_NR) * MM_NR;
    nc = (nc / MM_NR) * MM_NR;
    if (!nc || nc > n12) nc = n12;
    size_t kc_tile = mm_kc_override();
    if (!kc_tile) kc_tile = MM_KC;
    size_t rem = cols - n12;
    size_t t8 = rem >= 8 ? 8 : 0;
    size_t t4 = (rem - t8) >= 4 ? 4 : 0;
    size_t ntail = t8 + t4;
    for (size_t nc0 = 0; nc0 < n12; nc0 += nc) {
        size_t ncb = n12 - nc0 < nc ? n12 - nc0 : nc;
        int last = (nc0 + ncb >= n12);
        for (size_t pc = 0; pc < inner; pc += kc_tile) {
            size_t kcb = inner - pc < kc_tile ? inner - pc : kc_tile;
            int pinit = init && pc == 0;
            mm_pack_b12_tile(bpack, b + nc0, cols, pc, kcb, 0, ncb / MM_NR);
            for (size_t ic = 0; ic < rows; ic += MM_NC_MC) {
                size_t mcb = rows - ic < MM_NC_MC ? rows - ic : MM_NC_MC;
                size_t mfull = (mcb / MM_MR) * MM_MR;
                if (pinit && mfull < mcb) {
                    size_t rr;
                    for (rr = mfull; rr < mcb; rr++)
                        memset(c + (ic + rr) * cols + nc0, 0, ncb * sizeof(double));
                }
                if (mfull) {
                    mm_panel4x12_fma_direct(c + ic * cols + nc0, cols, a + ic * inner + pc, inner,
                                            bpack, mfull, ncb, kcb, kcb, pinit);
                    /* v23.5: the < 12 column tail is computed here, while this
                     * row chunk of A is already hot from the panel kernel,
                     * instead of a separate pass that re-read the whole A. */
                    if (last && rem) {
                        const double *ab = a + ic * inner + pc;
                        size_t ir;
                        if (t8) {
                            const double *b8 = bpack + n12 * inner + pc * 8;
                            for (ir = 0; ir < mfull; ir += MM_MR)
                                mm_kernel4x8_fma_direct(c + (ic + ir) * cols + n12, cols,
                                                        ab + ir * inner, inner, b8, kcb);
                        }
                        if (t4) {
                            const double *b4 = bpack + n12 * inner + t8 * inner + pc * 4;
                            for (ir = 0; ir < mfull; ir += MM_MR)
                                mm_kernel4x4_fma_direct(c + (ic + ir) * cols + n12 + t8, cols,
                                                        ab + ir * inner, inner, b4, kcb);
                        }
                    }
                }
                if (mfull < mcb) {
                    if (last && rem) {
                        if (pinit) {
                            size_t rr;
                            for (rr = mfull; rr < mcb; rr++)
                                memset(c + (ic + rr) * cols + n12, 0, rem * sizeof(double));
                        }
                        mm_tail_scalar(c, a, b, inner, cols, ic, mcb, n12, pc, kcb, mfull, ntail, rem);
                    }
                    mm_tail_scalar(c, a, b, inner, cols, ic, mcb, nc0, pc, kcb, mfull, ncb, ncb);
                }
            }
        }
    }
}

static size_t mm_nc_override(void) {
    static int cached = -1;
    static size_t width = 0;
    if (cached < 0) {
        const char *e = getenv("COSMIC_MM_NC");
        cached = 0;
        if (e && *e) {
            char *end = NULL;
            long v = strtol(e, &end, 10);
            if (end && !*end && v >= 12 && v <= 1000000) { width = (size_t)v; cached = 1; }
        }
    }
    return cached ? width : 0;
}

static int mm_bpack_is_large(size_t cols, size_t inner) {
    size_t n12 = (cols / MM_NR) * MM_NR;
    if (!n12) return 0;
    if (mm_nc_override() || mm_kc_override()) return 1;
    return (size_t)cols * inner >= 65536u;
}

__attribute__((target("avx2,fma")))
static void matmul_avx2_fma_bpack(double *__restrict c, const double *__restrict a,
                                  const double *__restrict b, size_t rows, size_t inner, size_t cols,
                                  const double *__restrict bpack, double *ap, int init) {
    if (rows == 0 || inner == 0 || cols == 0) return;
    size_t n12 = (cols / MM_NR) * MM_NR;
    size_t rem = cols - n12;
    size_t t8 = rem >= 8 ? 8 : 0;
    size_t t4 = (rem - t8) >= 4 ? 4 : 0;
    size_t nvec = n12 + t8 + t4;
    if (mm_bpack_is_large(cols, inner)) {
        size_t ncv = mm_nc_override();
        mm_bpack_nc_direct(c, a, b, rows, inner, cols, (double *)bpack, init, ncv ? ncv : MM_NC_LARGE);
        return;
    }
    size_t pc, ic;
    if (init && n12 < cols) {
        size_t rr;
        for (rr = 0; rr < rows; rr++)
            memset(c + rr * cols + n12, 0, (cols - n12) * sizeof(double));
    }
    for (pc = 0; pc < inner; pc += MM_KC) {
        size_t kcb = inner - pc < MM_KC ? inner - pc : MM_KC;
        int pinit = init && pc == 0;
        for (ic = 0; ic < rows; ic += MM_MC) {
            size_t mcb = rows - ic < MM_MC ? rows - ic : MM_MC;
            size_t mfull = (mcb / MM_MR) * MM_MR;
            mm_bpack_icpc(c, a, b, inner, cols, bpack, ap, ic, mcb, mfull, pc, kcb, pinit, n12, t8, t4, nvec);
        }
    }
}
#endif

/* v22.3: matrix_mul worker threads.  Row bands are independent (each C[i][*]
 * is computed by exactly one worker) and every element still accumulates over
 * k in ascending order, so the threaded result is bit-identical to the serial
 * one.  The count comes from #%threads = N (0 = auto), overridden by the
 * COSMIC_THREADS environment variable. */
static int mm_num_cpus(void) {
    static int cached = 0;
    if (cached > 0) return cached;
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    cached = n;
    return n;
}

static int mm_env_threads(void) {
    static int cached = -2;
    if (cached == -2) {
        const char *e = getenv("COSMIC_THREADS");
        cached = -1;
        if (e && *e) {
            char *end = NULL;
            long v = strtol(e, &end, 10);
            if (end && !*end && v >= 0 && v <= 64) cached = (int)v;
        }
    }
    return cached;
}

/* v22.5: hybrid spin-then-sleep wait.  A pure condition-variable handoff
 * costs tens of microseconds per call, comparable to a worker band of a
 * 256x256 matmul.  Both sides spin for COSMIC_MM_SPIN pause iterations
 * (default 2048) before falling back to the CV, so back-to-back calls hand
 * off without a kernel transition; on a loaded machine the spinner backs off
 * to sleep instead of stealing the core it waits for. */
#if defined(_WIN32)
typedef LONG mm_atomic_t;
static long mm_atomic_load(const volatile mm_atomic_t *p) { return (long)(*(const volatile mm_atomic_t *)p); }
static void mm_atomic_store(volatile mm_atomic_t *p, long v) { InterlockedExchange((volatile LONG *)p, (LONG)v); }
static long mm_atomic_dec(volatile mm_atomic_t *p) { return (long)InterlockedDecrement((volatile LONG *)p); }
static long mm_atomic_inc(volatile mm_atomic_t *p) { return (long)InterlockedIncrement((volatile LONG *)p); }
static int mm_atomic_cas(volatile mm_atomic_t *p, long cmp, long val) {
    return InterlockedCompareExchange((volatile LONG *)p, (LONG)val, (LONG)cmp) == (LONG)cmp;
}
#else
typedef int mm_atomic_t;
static long mm_atomic_load(const volatile mm_atomic_t *p) { return (long)__atomic_load_n((const mm_atomic_t *)p, __ATOMIC_ACQUIRE); }
static void mm_atomic_store(volatile mm_atomic_t *p, long v) { __atomic_store_n((mm_atomic_t *)p, (int)v, __ATOMIC_RELEASE); }
static long mm_atomic_dec(volatile mm_atomic_t *p) { return (long)__atomic_sub_fetch((mm_atomic_t *)p, 1, __ATOMIC_ACQ_REL); }
static long mm_atomic_inc(volatile mm_atomic_t *p) { return (long)__atomic_add_fetch((mm_atomic_t *)p, 1, __ATOMIC_ACQ_REL); }
static int mm_atomic_cas(volatile mm_atomic_t *p, long cmp, long val) {
    int c = (int)cmp;
    return __atomic_compare_exchange_n((mm_atomic_t *)p, &c, (int)val, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#endif

static void mm_cpu_pause(void) {
#if defined(_WIN32)
    YieldProcessor();
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

static double mm_wall_secs(void) {
#ifdef _WIN32
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

static void mm_calib_burn(volatile unsigned long long *sink, int chunks) {
    unsigned long long x = *sink;
    for (int c = 0; c < chunks; c++) {
        for (long i = 0; i < 100000L; i++) {
            x = x * 6364136223846793005ULL + 1442695040888963407ULL;
            x ^= x >> 29;
        }
    }
    *sink = x;
}

static double mm_proc_cpu_secs(void) {
#ifdef _WIN32
    FILETIME c, e, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        ULARGE_INTEGER kk, uu;
        kk.LowPart = k.dwLowDateTime; kk.HighPart = k.dwHighDateTime;
        uu.LowPart = u.dwLowDateTime; uu.HighPart = u.dwHighDateTime;
        return (double)(kk.QuadPart + uu.QuadPart) * 1e-7;
    }
    return 0.0;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0)
        return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    return 0.0;
#endif
}

static volatile mm_atomic_t g_mm_calib_ready;
static volatile mm_atomic_t g_mm_calib_go;
static volatile mm_atomic_t g_mm_calib_done;
/* v23: set when the scaling calibration finds fewer effective cores than host
 * (the machine is loaded by other processes); the thread pool then backs off
 * its spin waiting so the scarce cores go to the workers, not to spinners. */
static volatile mm_atomic_t g_mm_loaded;

static void mm_calib_helper(void) {
    volatile unsigned long long sink = 0x9E3779B97F4A7C15ULL;
    mm_atomic_inc(&g_mm_calib_ready);
    while (!mm_atomic_load(&g_mm_calib_go)) mm_cpu_pause();
    mm_calib_burn(&sink, 20);
    mm_atomic_inc(&g_mm_calib_done);
}

#ifdef _WIN32
static DWORD WINAPI mm_calib_entry(LPVOID p) { (void)p; mm_calib_helper(); return 0; }
#else
static void *mm_calib_entry(void *p) { (void)p; mm_calib_helper(); return NULL; }
#endif

/* v22.5: effective core count.  host-1 helpers park on a spin barrier, then
 * all host threads run the same fixed CPU burn; E = host * T1 / Tn where T1
 * is the main thread's solo burn and Tn the wall time of the parallel burn
 * (waited on the barrier first, so thread startup is not counted).  On an
 * idle 6-core box E ~ 6; when the machine is busy E drops (e.g. 2.8) and
 * spawning six workers only adds preemption.  Two rounds, best E kept.
 * COSMIC_MM_CALIBRATE=0 disables (auto = host). */
static int mm_calibrate(int host) {
    if (host <= 1) return 1;
    const char *e = getenv("COSMIC_MM_CALIBRATE");
    if (e && e[0] == '0' && e[1] == 0) return host;
    double t1 = 0.0;
    for (int r = 0; r < 2; r++) {
        volatile unsigned long long sink = 0x9E3779B97F4A7C15ULL;
        double a = mm_wall_secs();
        mm_calib_burn(&sink, 20);
        double d = mm_wall_secs() - a;
        if (r == 0 || (d > 0.0 && d < t1)) t1 = d;
    }
    if (t1 <= 0.0) return host;
    double eff_best = 0.0;
    for (int round = 0; round < 2; round++) {
        int made = 0;
        mm_atomic_store(&g_mm_calib_ready, 0);
        mm_atomic_store(&g_mm_calib_go, 0);
        mm_atomic_store(&g_mm_calib_done, 0);
#ifdef _WIN32
        HANDLE h[64];
        for (int i = 0; i < host - 1 && i < 63; i++) {
            h[made] = CreateThread(NULL, 0, mm_calib_entry, NULL, 0, NULL);
            if (!h[made]) break;
            made++;
        }
#else
        pthread_t th[64];
        for (int i = 0; i < host - 1 && i < 63; i++) {
            if (pthread_create(&th[made], NULL, mm_calib_entry, NULL) != 0) break;
            made++;
        }
#endif
        if (made == 0) return host;
        while (mm_atomic_load(&g_mm_calib_ready) < made) mm_cpu_pause();
        volatile unsigned long long sink = 0x123456789ULL;
        double w0 = mm_wall_secs();
        mm_atomic_store(&g_mm_calib_go, 1);
        mm_calib_burn(&sink, 20);
        while (mm_atomic_load(&g_mm_calib_done) < made) mm_cpu_pause();
        double tn = mm_wall_secs() - w0;
#ifdef _WIN32
        WaitForMultipleObjects((DWORD)made, h, TRUE, INFINITE);
        for (int i = 0; i < made; i++) CloseHandle(h[i]);
#else
        for (int i = 0; i < made; i++) pthread_join(th[i], NULL);
#endif
        if (tn > 0.0) {
            double eff = (double)host * t1 / tn;
            if (eff > eff_best) eff_best = eff;
        }
    }
    if (eff_best <= 0.0) return host;
    if (eff_best > (double)host) eff_best = (double)host;
    int n = (int)(eff_best + 0.5);
    if (n < 2) n = 2; /* a 1.0 reading is load noise; keep two workers */
    if (n > host) n = host;
    const char *dbg = getenv("COSMIC_MM_DEBUG");
    if (dbg && *dbg) fprintf(stderr, "mm: calibrate host=%d E=%.2f -> %d\n", host, eff_best, n);
    mm_atomic_store(&g_mm_loaded, n < host ? 1 : 0);
    return n;
}

typedef struct MmJob {
    double *c;
    const double *a;
    const double *b;
    size_t rows, inner, cols;
    int mode; /* 0 = scalar, 1 = AVX2, 2 = AVX2+FMA */
    double *ap, *bp; /* v22.5: pack scratch (pool-owned, or NULL = allocate) */
    const double *bpack; /* v23: B packed once for the whole call (shared by workers), or NULL */
    int init;            /* v23: C is uninitialised (malloc); first k block overwrites it */
    int dyn;             /* v23: workers pull row chunks from g_mm_pool.dyn_next */
    size_t dyn_chunk;    /* rows per pulled chunk */
    int strip_mode;      /* v23.5: workers pull 12-column strips, pack and compute them */
    size_t strip_chunk;  /* v23.5: strips per pulled task */
    int do_tail;         /* v23.5: this job also computes the < 12 column tail */
    double *tail_bp;     /* v23.5: packed 8/4-column tail scratch (main thread only) */
    int band_mode;       /* v23.5: cooperative full-width pack + row-band NC compute */
    int tidx, nthreads;  /* v23.5: band-mode thread index / thread count */
    void *elim;          /* v23.7: mode 4 = row-parallel elimination state (MmElim) */
} MmJob;

static void mm_elim_job(const MmJob *j); /* v23.7: defined in the LAPACK section */

/* v22.3: persistent worker pool.  The workers are created once and reused;
 * every call publishes the job list and waits for the pending counter to
 * reach zero.  (v22.4: a newly created worker starts at the *current*
 * generation so it waits for the next job instead of consuming a stale
 * slot; a pool that grows between calls used to run garbage jobs.) */
static struct {
    int inited;
    int nworkers;
#ifdef _WIN32
    HANDLE threads[63];
    CRITICAL_SECTION cs;
    CONDITION_VARIABLE cv;
    CONDITION_VARIABLE cv_done;
#else
    pthread_t threads[63];
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_cond_t cv_done;
#endif
    MmJob jobs[63];
    volatile mm_atomic_t pending;
    volatile mm_atomic_t gen;
    volatile mm_atomic_t shutdown;
    volatile mm_atomic_t worker_last[63];
    volatile mm_atomic_t busy;          /* one threaded call at a time */
    volatile mm_atomic_t auto_nworkers; /* calibrated auto thread count */
    volatile mm_atomic_t dyn_next;      /* v23: next dynamic row chunk */
    volatile mm_atomic_t pack_next;     /* v23.5: next strip to pack (band mode) */
    volatile mm_atomic_t pack_done;     /* v23.5: threads finished packing (band mode) */
    volatile mm_atomic_t last_dispatch; /* v23.5: low 32 bits of rdtsc at last wake */
    int spin_limit;
    int join_spin_limit; /* v23.5: shorter spin in mm_join so a cold pool blocks promptly */
    double *w_ap[63];                   /* per-worker pack scratch */
    double *w_bp[63];
    double *m_ap;                       /* main-caller pack scratch */
    double *m_bp;
    double *shared_bp;                  /* v23: B packed once for all workers (threaded FMA GEMM) */
    size_t shared_bp_cap;
    double *bpack_ap;                   /* v23.5: A panel scratch for the 1t packed-B GEMM (MC*1024) */
} g_mm_pool;

static double *mm_alloc_aligned(size_t doubles) {
    unsigned char *raw = (unsigned char *)malloc(doubles * sizeof(double) + 72);
    if (!raw) return NULL;
    uintptr_t p = ((uintptr_t)raw + sizeof(void *) + 63u) & ~(uintptr_t)63u;
    ((void **)p)[-1] = raw;
    return (double *)p;
}

static void mm_free_aligned(void *p) {
    if (p) free(((void **)p)[-1]);
}

static double *mm_scratch(double **slot, size_t doubles) {
    if (!*slot) *slot = mm_alloc_aligned(doubles);
    return *slot;
}

static double *mm_scratch_cap(double **slot, size_t *cap, size_t doubles) {
    if (*cap < doubles) {
        double *p = mm_alloc_aligned(doubles);
        if (!p) return NULL;
        if (*slot) mm_free_aligned(*slot);
        *slot = p;
        *cap = doubles;
    }
    return *slot;
}

static int mm_auto_threads(int host) {
    long v = mm_atomic_load(&g_mm_pool.auto_nworkers);
    if (v > 0) return (int)v;
    if (mm_atomic_cas(&g_mm_pool.auto_nworkers, 0, -1)) {
        /* v23: auto uses every host core by default.  The v22.5 T1/Tn scaling
         * calibration only ran once per process; on a machine with background
         * load it could lock the process to 2-3 threads while OpenBLAS scaled
         * back up as soon as the machine freed up (host threads measured 1.6-
         * 2x faster at 256/512 in the windows where the calibration undershot).
         * It is still available explicitly with COSMIC_MM_CALIBRATE=1. */
        const char *e = getenv("COSMIC_MM_CALIBRATE");
        int n = (e && e[0] == '1' && e[1] == 0) ? mm_calibrate(host) : host;
        const char *dbg = getenv("COSMIC_MM_DEBUG");
        if (dbg && *dbg) fprintf(stderr, "mm: auto threads=%d (host=%d)\n", n, host);
        mm_atomic_store(&g_mm_pool.auto_nworkers, n);
        return n;
    }
    while ((v = mm_atomic_load(&g_mm_pool.auto_nworkers)) <= 0) mm_cpu_pause();
    return (int)v;
}

static unsigned long long mm_rdtsc(void);

static int mm_threads(const Vm *vm, size_t rows, size_t inner, size_t cols, double min_work) {
    int req = mm_env_threads();
    if (req < 0) req = vm ? vm->threads_req : 0;
    double work = (double)rows * (double)inner * (double)cols;
    if (work < min_work) return 1;              /* too small to pay for the spawn */
    int host = mm_num_cpus();
    /* v23: auto = every host core (see mm_auto_threads). */
    int nt = req > 0 ? req : mm_auto_threads(host);
    if (nt > host) nt = host;
    if ((size_t)nt > rows / 2) nt = (int)(rows / 2); /* keep >= 2 rows per worker */
    /* v23.5: small workloads (GEMV) are not worth a worker wake-up: threading
     * a 512x512 GEMV measured slower than the serial kernel even when called
     * back-to-back (pool wake + dispatch costs more than the 5 us of
     * per-thread work), so small calls always stay serial.  v23.7: the cutoff
     * moved from 3e6 to 1e6 - a 1024x1024 GEMV (1.05e6) now threads and runs
     * ~1.3x faster than its own serial time (0.23 -> 0.17 ms); 512x512 (2.6e5)
     * stays serial. */
    if (nt > 1 && work < 1.0e6) nt = 1;
    return nt < 1 ? 1 : nt;
}

#if defined(__x86_64__) || defined(_M_X64)
/* v23.5: one 12-column strip of C = A * B.  The strip's packed B block was just
 * written to sb + s*inner*12 by this thread, so it is L1/L2-hot; A is read
 * straight from its rows (direct kernel) because packing A per strip would
 * redo the full A pack for every strip.  Arithmetic per element matches the
 * packed path: FMA over ascending k, KC blocks ascending, same tail rules. */
static void mm_bpack_strip_fma(double *__restrict c, const double *__restrict a,
                               const double *__restrict b, size_t rows, size_t inner, size_t cols,
                               const double *__restrict sb, size_t s0, size_t s1, int init) {
    size_t j0 = s0 * MM_NR;
    size_t n12 = (s1 - s0) * MM_NR;
    const double *bp = sb + j0 * inner;
    size_t pc, ic;
    for (pc = 0; pc < inner; pc += MM_KC) {
        size_t kcb = inner - pc < MM_KC ? inner - pc : MM_KC;
        int pinit = init && pc == 0;
        for (ic = 0; ic < rows; ic += MM_MC) {
            size_t mcb = rows - ic < MM_MC ? rows - ic : MM_MC;
            size_t mfull = (mcb / MM_MR) * MM_MR;
            if (pinit && mfull < mcb) {
                size_t rr;
                for (rr = mfull; rr < mcb; rr++)
                    memset(c + (ic + rr) * cols + j0, 0, n12 * sizeof(double));
            }
            if (mfull)
                mm_panel4x12_fma_direct(c + ic * cols + j0, cols,
                                        a + ic * inner + pc, inner,
                                        bp + pc * MM_NR, mfull, n12, kcb, inner, pinit);
            if (mfull < mcb)
                mm_tail_scalar(c, a, b, inner, cols, ic, mcb, j0, pc, kcb, mfull, n12, n12);
        }
    }
}

static void mm_tail_cols_fma(const MmJob *j) {
    size_t cols = j->cols, inner = j->inner, rows = j->rows;
    size_t n12 = (cols / MM_NR) * MM_NR;
    if (n12 >= cols) return;
    size_t rem = cols - n12;
    size_t t8 = rem >= 8 ? 8 : 0;
    size_t t4 = (rem - t8) >= 4 ? 4 : 0;
    size_t nvec = n12 + t8 + t4;
    double *tb = j->tail_bp;
    if (t8) mm_pack_bn(tb, j->b + n12, cols, inner, 8);
    if (t4) mm_pack_bn(tb + (t8 ? 8 * inner : 0), j->b + n12 + t8, cols, inner, 4);
    if (j->init) {
        size_t rr;
        for (rr = 0; rr < rows; rr++)
            memset(j->c + rr * cols + n12, 0, (cols - n12) * sizeof(double));
    }
    size_t pc, ic, ir;
    for (pc = 0; pc < inner; pc += MM_KC) {
        size_t kcb = inner - pc < MM_KC ? inner - pc : MM_KC;
        for (ic = 0; ic < rows; ic += MM_MC) {
            size_t mcb = rows - ic < MM_MC ? rows - ic : MM_MC;
            size_t mfull = (mcb / MM_MR) * MM_MR;
            if (mfull) {
                const double *ab = j->a + ic * inner + pc;
                if (t8) {
                    const double *b8 = tb + pc * 8;
                    for (ir = 0; ir < mfull; ir += MM_MR)
                        mm_kernel4x8_fma_direct(j->c + (ic + ir) * cols + n12, cols,
                                                ab + ir * inner, inner, b8, kcb);
                }
                if (t4) {
                    const double *b4 = tb + (t8 ? 8 * inner : 0) + pc * 4;
                    for (ir = 0; ir < mfull; ir += MM_MR)
                        mm_kernel4x4_fma_direct(j->c + (ic + ir) * cols + n12 + t8, cols,
                                                ab + ir * inner, inner, b4, kcb);
                }
            }
            if (mfull < mcb || nvec < cols)
                mm_tail_scalar(j->c, j->a, j->b, inner, cols, ic, mcb, n12, pc, kcb, mfull, nvec - n12, cols - n12);
        }
    }
}


/* v23.5: threaded FMA GEMM for large matrices (cols*inner >= 64K).
 * Phase 1 packs B cooperatively into the shared full-width buffer: threads
 * pull 12-column strips from pack_next until the strip list is exhausted; the
 * hand-off barrier watches how many strips are packed (not how many threads
 * arrived), so a worker that wakes late never stalls the others.
 * Phase 2 pulls (nc-panel, 16-row chunk) tasks from a shared counter: every
 * task walks the same nc=204 panel / kc=512 layout as the 1t path, reading B
 * straight from the shared packed buffer, so each panel's 835 KB k-tile is
 * L3-resident and shared by all threads and A is read once per panel.  No
 * static bands: whoever is scheduled keeps pulling chunks, so a preempted
 * worker only delays its own last chunk. */
static int mm_prof_on(void);
static unsigned long long mm_rdtsc(void);

static void mm_band_tasks(const MmJob *j) {
    size_t cols = j->cols, inner = j->inner, rows = j->rows;
    size_t n12 = (cols / MM_NR) * MM_NR;
    size_t strips = n12 / MM_NR;
    size_t rem = cols - n12;
    double *sb = (double *)j->bpack;
    if (strips) {
        for (;;) {
            long s = mm_atomic_inc(&g_mm_pool.pack_next) - 1;
            if ((size_t)s >= strips) break;
            mm_pack_b12_range(sb, j->b, cols, inner, (size_t)s, (size_t)s + 1);
            mm_atomic_inc(&g_mm_pool.pack_done);
        }
        while ((size_t)mm_atomic_load(&g_mm_pool.pack_done) < strips) mm_cpu_pause();
    }
    size_t nc = MM_NC_LARGE;
    if (nc > n12) nc = n12;
    size_t npanels = nc ? (n12 + nc - 1) / nc : 0;
    size_t nchunks = (rows + MM_NC_MC - 1) / MM_NC_MC;
    size_t ntasks = npanels * nchunks;
    if (ntasks) {
        for (;;) {
            long tidx = mm_atomic_inc(&g_mm_pool.dyn_next) - 1;
            if ((size_t)tidx >= ntasks) break;
            size_t panel = (size_t)tidx / nchunks;
            size_t chunk = (size_t)tidx % nchunks;
            size_t nc0 = panel * nc;
            size_t ncb = n12 - nc0 < nc ? n12 - nc0 : nc;
            size_t ic = chunk * MM_NC_MC;
            size_t mcb = rows - ic < MM_NC_MC ? rows - ic : MM_NC_MC;
            size_t mfull = (mcb / MM_MR) * MM_MR;
            double *c = j->c + ic * cols;
            const double *a = j->a + ic * inner;
            for (size_t pc = 0; pc < inner; pc += MM_KC) {
                size_t kcb = inner - pc < MM_KC ? inner - pc : MM_KC;
                int pinit = j->init && pc == 0;
                if (pinit && mfull < mcb) {
                    size_t rr;
                    for (rr = mfull; rr < mcb; rr++)
                        memset(c + rr * cols + nc0, 0, ncb * sizeof(double));
                }
                if (mfull)
                    mm_panel4x12_fma_direct(c + nc0, cols, a + pc, inner,
                                            sb + nc0 * inner + pc * MM_NR, mfull, ncb, kcb, inner, pinit);
                if (mfull < mcb)
                    mm_tail_scalar(c, a, j->b, inner, cols, ic, mcb, nc0, pc, kcb, mfull, ncb, ncb);
            }
        }
    }
    if (j->do_tail && rem && j->tail_bp) mm_tail_cols_fma(j);
}

static void mm_strip_tasks(const MmJob *j) {
    size_t sc = j->strip_chunk ? j->strip_chunk : 1;
    size_t strips = j->cols / MM_NR;
    size_t ntasks = (strips + sc - 1) / sc;
    for (;;) {
        long idx = mm_atomic_inc(&g_mm_pool.dyn_next) - 1;
        if ((size_t)idx >= ntasks) break;
        size_t s0 = (size_t)idx * sc;
        size_t s1 = s0 + sc < strips ? s0 + sc : strips;
        mm_pack_b12_range((double *)j->bpack, j->b, j->cols, j->inner, s0, s1);
        mm_bpack_strip_fma(j->c, j->a, j->b, j->rows, j->inner, j->cols, j->bpack, s0, s1, j->init);
    }
    if (j->do_tail) mm_tail_cols_fma(j);
}
#endif

static void mm_run_band(const MmJob *j) {
    if (j->mode == 4) { mm_elim_job(j); return; }
#if defined(__x86_64__) || defined(_M_X64)
    if (j->band_mode && j->nthreads > 0) { mm_band_tasks(j); return; }
    if (j->strip_mode) { mm_strip_tasks(j); return; }
    if (j->dyn) {
        /* v23: dynamic row chunks for the FMA GEMM.  A static band per worker
         * makes the call wait for the slowest worker; on a loaded machine one
         * preempted worker stalled the whole GEMM (auto dgemm swung 4x between
         * runs).  With chunks of one MC panel whoever is scheduled keeps
         * pulling work, so a starved worker only delays its last chunk.
         * (GEMV stays static: its whole call is shorter than a chunk pull and
         * the atomic ping-pong cost more than the balance it bought.) */
        size_t chunk = j->dyn_chunk ? j->dyn_chunk : MM_MC;
        for (;;) {
            long idx = mm_atomic_inc(&g_mm_pool.dyn_next) - 1;
            size_t start = (size_t)idx * chunk;
            if (start >= j->rows) break;
            size_t n = j->rows - start < chunk ? j->rows - start : chunk;
            matmul_avx2_fma_bpack(j->c + start * j->cols, j->a + start * j->inner, j->b, n,
                                  j->inner, j->cols, j->bpack, j->ap, j->init);
        }
        return;
    }
    if (j->mode == 3) { gemv_avx2_fma(j->c, j->a, j->b, j->rows, j->inner); return; }
    if (j->mode == 2) {
        if (j->bpack) matmul_avx2_fma_bpack(j->c, j->a, j->b, j->rows, j->inner, j->cols, j->bpack, j->ap, j->init);
        else matmul_avx2_fma(j->c, j->a, j->b, j->rows, j->inner, j->cols, j->ap, j->bp, j->init);
        return;
    }
    if (j->mode == 1) { matmul_avx2(j->c, j->a, j->b, j->rows, j->inner, j->cols, j->ap, j->bp); return; }
#endif
    matmul_scalar(j->c, j->a, j->b, j->rows, j->inner, j->cols);
}

static int mm_pool_wait(int idx, MmJob *job) {
#ifdef _WIN32
    long spins = 0;
    for (;;) {
        long gen = mm_atomic_load(&g_mm_pool.gen);
        if (mm_atomic_load(&g_mm_pool.worker_last[idx]) != gen) {
            mm_atomic_store(&g_mm_pool.worker_last[idx], gen);
            *job = g_mm_pool.jobs[idx];
            return 1;
        }
        if (mm_atomic_load(&g_mm_pool.shutdown)) return 0;
        if (spins < g_mm_pool.spin_limit) { spins++; mm_cpu_pause(); continue; }
        EnterCriticalSection(&g_mm_pool.cs);
        while (mm_atomic_load(&g_mm_pool.worker_last[idx]) == mm_atomic_load(&g_mm_pool.gen) &&
               !mm_atomic_load(&g_mm_pool.shutdown))
            SleepConditionVariableCS(&g_mm_pool.cv, &g_mm_pool.cs, INFINITE);
        if (mm_atomic_load(&g_mm_pool.shutdown)) { LeaveCriticalSection(&g_mm_pool.cs); return 0; }
        mm_atomic_store(&g_mm_pool.worker_last[idx], mm_atomic_load(&g_mm_pool.gen));
        *job = g_mm_pool.jobs[idx];
        LeaveCriticalSection(&g_mm_pool.cs);
        return 1;
    }
#else
    long spins = 0;
    for (;;) {
        long gen = mm_atomic_load(&g_mm_pool.gen);
        if (mm_atomic_load(&g_mm_pool.worker_last[idx]) != gen) {
            mm_atomic_store(&g_mm_pool.worker_last[idx], gen);
            *job = g_mm_pool.jobs[idx];
            return 1;
        }
        if (mm_atomic_load(&g_mm_pool.shutdown)) return 0;
        if (spins < g_mm_pool.spin_limit) { spins++; mm_cpu_pause(); continue; }
        pthread_mutex_lock(&g_mm_pool.mu);
        while (mm_atomic_load(&g_mm_pool.worker_last[idx]) == mm_atomic_load(&g_mm_pool.gen) &&
               !mm_atomic_load(&g_mm_pool.shutdown))
            pthread_cond_wait(&g_mm_pool.cv, &g_mm_pool.mu);
        if (mm_atomic_load(&g_mm_pool.shutdown)) { pthread_mutex_unlock(&g_mm_pool.mu); return 0; }
        mm_atomic_store(&g_mm_pool.worker_last[idx], mm_atomic_load(&g_mm_pool.gen));
        *job = g_mm_pool.jobs[idx];
        pthread_mutex_unlock(&g_mm_pool.mu);
        return 1;
    }
#endif
}

static void mm_pool_worker(int idx) {
    for (;;) {
        MmJob job;
        if (!mm_pool_wait(idx, &job)) return;
        mm_run_band(&job);
#ifdef _WIN32
        if (mm_atomic_dec(&g_mm_pool.pending) == 0) {
            EnterCriticalSection(&g_mm_pool.cs);
            WakeAllConditionVariable(&g_mm_pool.cv_done);
            LeaveCriticalSection(&g_mm_pool.cs);
        }
#else
        if (mm_atomic_dec(&g_mm_pool.pending) == 0) {
            pthread_mutex_lock(&g_mm_pool.mu);
            pthread_cond_broadcast(&g_mm_pool.cv_done);
            pthread_mutex_unlock(&g_mm_pool.mu);
        }
#endif
    }
}

#ifdef _WIN32
static DWORD WINAPI mm_pool_entry(LPVOID p) {
    mm_pool_worker((int)(intptr_t)p);
    return 0;
}
#else
static void *mm_pool_entry(void *p) {
    mm_pool_worker((int)(intptr_t)p);
    return NULL;
}
#endif

static void mm_pool_init(void) {
    if (g_mm_pool.inited) return;
#ifdef _WIN32
    InitializeCriticalSection(&g_mm_pool.cs);
    InitializeConditionVariable(&g_mm_pool.cv);
    InitializeConditionVariable(&g_mm_pool.cv_done);
#else
    pthread_mutex_init(&g_mm_pool.mu, NULL);
    pthread_cond_init(&g_mm_pool.cv, NULL);
    pthread_cond_init(&g_mm_pool.cv_done, NULL);
#endif
    /* v23.5: a short spin keeps warm workers ready for back-to-back calls,
     * but must stay small: on a machine whose cores are shared with other
     * work, spinning workers (and a spinning main thread) steal scheduling
     * slots from the thread doing the arithmetic - 200k spins measured 4x
     * slower than 0 in that situation, while 2048 is the safe middle
     * (idle-machine hand-over through the spin loop, fast parking under
     * load).  COSMIC_MM_SPIN overrides it; 0 = park immediately. */
    int spin = 2048;
    const char *e = getenv("COSMIC_MM_SPIN");
    if (e && *e) {
        char *end = NULL;
        long v = strtol(e, &end, 10);
        if (end && !*end && v >= 0 && v <= 1000000) spin = (int)v;
    } else if (mm_atomic_load(&g_mm_loaded)) {
        spin = 64;
    }
    g_mm_pool.spin_limit = spin;
    g_mm_pool.join_spin_limit = spin < 256 ? spin : 256;
    g_mm_pool.inited = 1;
}

static int mm_pool_ensure(int want) {
    mm_pool_init();
    while (g_mm_pool.nworkers < want && g_mm_pool.nworkers < 63) {
        int idx = g_mm_pool.nworkers;
        mm_atomic_store(&g_mm_pool.worker_last[idx], mm_atomic_load(&g_mm_pool.gen));
#ifdef _WIN32
        g_mm_pool.threads[idx] = CreateThread(NULL, 0, mm_pool_entry, (LPVOID)(intptr_t)idx, 0, NULL);
        if (!g_mm_pool.threads[idx]) break;
#else
        if (pthread_create(&g_mm_pool.threads[idx], NULL, mm_pool_entry, (void *)(intptr_t)idx) != 0) break;
#endif
        g_mm_pool.nworkers++;
    }
    return g_mm_pool.nworkers >= want;
}

static unsigned long long mm_rdtsc(void);

static int mm_prof_on(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *e = getenv("COSMIC_MM_PROF");
        cached = (e && *e) ? 1 : 0;
    }
    return cached;
}

static void mm_wake(int nt) {
#ifdef _WIN32
    EnterCriticalSection(&g_mm_pool.cs);
    mm_atomic_store(&g_mm_pool.pending, nt - 1);
    mm_atomic_store(&g_mm_pool.last_dispatch, (long)(uint32_t)mm_rdtsc());
    mm_atomic_store(&g_mm_pool.gen, mm_atomic_load(&g_mm_pool.gen) + 1);
    WakeAllConditionVariable(&g_mm_pool.cv);
    LeaveCriticalSection(&g_mm_pool.cs);
#else
    pthread_mutex_lock(&g_mm_pool.mu);
    mm_atomic_store(&g_mm_pool.pending, nt - 1);
    mm_atomic_store(&g_mm_pool.last_dispatch, (long)(uint32_t)mm_rdtsc());
    mm_atomic_store(&g_mm_pool.gen, mm_atomic_load(&g_mm_pool.gen) + 1);
    pthread_cond_broadcast(&g_mm_pool.cv);
    pthread_mutex_unlock(&g_mm_pool.mu);
#endif
}

static void mm_join(void) {
#ifdef _WIN32
    long spins = 0;
    while (mm_atomic_load(&g_mm_pool.pending) > 0) {
        if (spins < g_mm_pool.join_spin_limit) { spins++; mm_cpu_pause(); continue; }
        EnterCriticalSection(&g_mm_pool.cs);
        while (mm_atomic_load(&g_mm_pool.pending) > 0)
            SleepConditionVariableCS(&g_mm_pool.cv_done, &g_mm_pool.cs, INFINITE);
        LeaveCriticalSection(&g_mm_pool.cs);
        break;
    }
#else
    long spins = 0;
    while (mm_atomic_load(&g_mm_pool.pending) > 0) {
        if (spins < g_mm_pool.join_spin_limit) { spins++; mm_cpu_pause(); continue; }
        pthread_mutex_lock(&g_mm_pool.mu);
        while (mm_atomic_load(&g_mm_pool.pending) > 0)
            pthread_cond_wait(&g_mm_pool.cv_done, &g_mm_pool.mu);
        pthread_mutex_unlock(&g_mm_pool.mu);
        break;
    }
#endif
}

static void mm_dispatch(MmJob *main_job, int nt) {
    mm_wake(nt);
    mm_run_band(main_job);
    mm_join();
}

/* v23: FMA GEMM with one packed copy of B (full width [strip][k][12]).
 * The caller holds busy.  Large-B shapes take the band path (mm_band_tasks):
 * strips of B are packed cooperatively (pack_next/pack_done) and the compute
 * pulls (NC panel, 16-row chunk) tasks from a shared counter, so a late
 * worker never blocks the others and a starved core only delays its last
 * chunk.  Smaller shapes pull 12-column strips and pack/compute them
 * per thread.  A single-thread call packs only what the chosen 1t path needs. */
static void mm_run_shared_fma(MmJob *base, int nt) {
    const int prof = mm_prof_on();
    unsigned long long pt0 = prof ? mm_rdtsc() : 0;
    size_t cols = base->cols, inner = base->inner;
    size_t n12 = (cols / MM_NR) * MM_NR;
    size_t strips = n12 / MM_NR;
    size_t rem = cols - n12;
    size_t t8 = rem >= 8 ? 8 : 0;
    size_t t4 = (rem - t8) >= 4 ? 4 : 0;
    size_t need = n12 * inner + (t8 ? 8 * inner : 0) + (t4 ? 4 * inner : 0);
    double *sb = mm_scratch_cap(&g_mm_pool.shared_bp, &g_mm_pool.shared_bp_cap, need);
    if (!sb) { mm_run_band(base); mm_atomic_store(&g_mm_pool.busy, 0); return; }
    if (nt <= 1) {
        /* single-thread FMA.  The large-B path (mm_bpack_is_large) packs each
         * NC panel just before using it, so the full-width strip pack is
         * skipped there; the < 12 tail columns are still packed here. */
        if (n12 && !mm_bpack_is_large(cols, inner)) mm_pack_b12(sb, base->b, cols, inner, strips);
        if (t8) mm_pack_bn(sb + n12 * inner, base->b + n12, cols, inner, 8);
        if (t4) mm_pack_bn(sb + n12 * inner + t8 * inner, base->b + n12 + t8, cols, inner, 4);
        unsigned long long pt1 = prof ? mm_rdtsc() : 0;
        MmJob job = *base;
        job.bpack = sb;
        job.band_mode = 0;
        job.strip_mode = 0;
        job.ap = mm_scratch(&g_mm_pool.bpack_ap, (size_t)MM_MC * 1024);
        mm_run_band(&job);
        if (prof) {
            unsigned long long pt2 = mm_rdtsc();
            fprintf(stderr, "mmprof bpack1 nt=1 pack=%llu compute=%llu total=%llu (total %.4f ns/op)\n",
                    pt1 - pt0, pt2 - pt1, pt2 - pt0,
                    (double)(pt2 - pt0) * 1000.0 / 2904.0 / ((double)base->rows * (double)base->inner * (double)base->cols));
        }
        mm_atomic_store(&g_mm_pool.busy, 0);
        return;
    }
    if (mm_bpack_is_large(cols, inner)) {
        /* v23.5: cooperative pack + row-band NC compute (see mm_band_tasks). */
        mm_atomic_store(&g_mm_pool.pack_next, 0);
        mm_atomic_store(&g_mm_pool.pack_done, 0);
        mm_atomic_store(&g_mm_pool.dyn_next, 0);
        MmJob main_job = *base;
        main_job.bpack = sb;
        main_job.strip_mode = 0;
        main_job.band_mode = 1;
        main_job.tidx = 0;
        main_job.nthreads = nt;
        main_job.do_tail = (n12 < cols) ? 1 : 0;
        main_job.tail_bp = (t8 || t4) ? mm_scratch(&g_mm_pool.m_bp, (t8 ? 8 * inner : 0) + (t4 ? 4 * inner : 0)) : NULL;
        for (int t = 1; t < nt; t++) {
            MmJob job = *base;
            job.bpack = sb;
            job.strip_mode = 0;
            job.band_mode = 1;
            job.tidx = t;
            job.nthreads = nt;
            job.do_tail = 0;
            job.tail_bp = NULL;
            g_mm_pool.jobs[t - 1] = job;
        }
        unsigned long long pt1b = prof ? mm_rdtsc() : 0;
        mm_dispatch(&main_job, nt);
        if (prof) {
            unsigned long long pt2b = mm_rdtsc();
            fprintf(stderr, "mmprof band nt=%d pack=%llu compute=%llu (total %.4f ns/op)\n",
                    nt, pt1b - pt0, pt2b - pt1b,
                    (double)(pt2b - pt0) * 1000.0 / 2904.0 / ((double)base->rows * (double)base->inner * (double)base->cols));
        }
        mm_atomic_store(&g_mm_pool.busy, 0);
        return;
    }
    /* v23.5: column-strip tasks.  No serial pack and no barrier: every thread
     * pulls the next 12-column strip, packs it into its own slice of sb and
     * computes all rows for that strip right away.  The main thread also takes
     * the < 12 column tail after the strips run out.  A sleeping worker never
     * blocks the others (main can finish every strip alone). */
    mm_atomic_store(&g_mm_pool.dyn_next, 0);
    /* Pick strips per task to minimise the slowest thread's strip count while
     * keeping tasks coarse enough that A is not re-read per 12 columns. */
    size_t strip_chunk = 1, best_score = (size_t)-1;
    for (size_t cand = 1; cand <= 6 && cand <= (strips ? strips : 1); cand++) {
        size_t ntasks = (strips + cand - 1) / cand;
        size_t per = ntasks ? (ntasks + (size_t)nt - 1) / (size_t)nt : 0;
        size_t score = per * cand;
        if (score <= best_score) { best_score = score; strip_chunk = cand; }
    }
    MmJob main_job = *base;
    main_job.bpack = sb;
    main_job.dyn = 0;
    main_job.band_mode = 0;
    main_job.strip_mode = 1;
    main_job.strip_chunk = strip_chunk;
    main_job.do_tail = (n12 < cols) ? 1 : 0;
    main_job.tail_bp = (t8 || t4) ? mm_scratch(&g_mm_pool.m_bp, (t8 ? 8 * inner : 0) + (t4 ? 4 * inner : 0)) : NULL;
    main_job.ap = NULL;
    for (int t = 1; t < nt; t++) {
        MmJob job = *base;
        job.bpack = sb;
        job.dyn = 0;
        job.band_mode = 0;
        job.strip_mode = 1;
        job.strip_chunk = strip_chunk;
        job.do_tail = 0;
        job.tail_bp = NULL;
        job.ap = NULL;
        g_mm_pool.jobs[t - 1] = job;
    }
    unsigned long long pt1 = prof ? mm_rdtsc() : 0;
    mm_dispatch(&main_job, nt);
    if (prof) {
        unsigned long long pt2 = mm_rdtsc();
        fprintf(stderr, "mmprof shared nt=%d pack=%llu compute=%llu (total %.4f ns/op)\n",
                nt, pt1 - pt0, pt2 - pt1,
                (double)(pt2 - pt0) * 1000.0 / 2904.0 / ((double)base->rows * (double)base->inner * (double)base->cols));
    }
    mm_atomic_store(&g_mm_pool.busy, 0);
}

static void mm_run(MmJob *base, int nt) {
#if defined(__x86_64__) || defined(_M_X64)
    if (base->mode == 3 && nt <= 1) { /* serial GEMV: skip pool bookkeeping */
        gemv_avx2_fma(base->c, base->a, base->b, base->rows, base->inner);
        return;
    }
#endif
    if (nt <= 1) {
        /* v23: mode 2 takes the full-width packed-B path (persistent scratch,
         * no per-call malloc/free and no per-NC-block re-packing of A); other
         * modes reuse the pool's pack scratch instead of allocating per call. */
        if (mm_atomic_cas(&g_mm_pool.busy, 0, 1)) {
            if (base->mode == 2) { mm_run_shared_fma(base, 1); return; }
            MmJob j = *base;
            if (!j.ap) j.ap = mm_scratch(&g_mm_pool.m_ap, (size_t)MM_MC * MM_KC);
            if (!j.bp) j.bp = mm_scratch(&g_mm_pool.m_bp, (size_t)MM_NC * MM_KC);
            mm_run_band(&j);
            mm_atomic_store(&g_mm_pool.busy, 0);
        } else {
            mm_run_band(base);
        }
        return;
    }
    /* One threaded call at a time; a concurrent caller (e.g. a task worker)
     * runs its own band serially instead of corrupting the shared job list. */
    if (!mm_atomic_cas(&g_mm_pool.busy, 0, 1)) { mm_run_band(base); return; }
    if (!mm_pool_ensure(nt - 1)) { mm_atomic_store(&g_mm_pool.busy, 0); mm_run_band(base); return; }
    if (base->mode == 2) { mm_run_shared_fma(base, nt); return; }
    /* v22.4: split in 4-row units so every band is a multiple of the
     * microkernel height (no scalar row tail inside the workers). */
    size_t units = (base->rows + MM_MR - 1) / MM_MR;
    size_t band = units / (size_t)nt, rem = units % (size_t)nt, r = 0;
    MmJob main_job = *base;
    for (int t = 0; t < nt; t++) {
        size_t n = (band + ((size_t)t < rem ? 1 : 0)) * MM_MR;
        if (r + n > base->rows) n = base->rows - r;
        MmJob job = *base;
        job.a = base->a + r * base->inner;
        job.c = base->c + r * base->cols;
        job.rows = n;
        if (t == 0) {
            main_job = job;
            main_job.ap = mm_scratch(&g_mm_pool.m_ap, (size_t)MM_MC * MM_KC);
            main_job.bp = mm_scratch(&g_mm_pool.m_bp, (size_t)MM_NC * MM_KC);
        } else {
            job.ap = mm_scratch(&g_mm_pool.w_ap[t - 1], (size_t)MM_MC * MM_KC);
            job.bp = mm_scratch(&g_mm_pool.w_bp[t - 1], (size_t)MM_NC * MM_KC);
            g_mm_pool.jobs[t - 1] = job;
        }
        r += n;
    }
    mm_dispatch(&main_job, nt);
    mm_atomic_store(&g_mm_pool.busy, 0);
}

static unsigned long long mm_rdtsc(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return (unsigned long long)__rdtsc();
#else
    return 0ULL;
#endif
}

static Value bi_matrix_mul(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "matrix_mul expects 2 arguments");
    const int mm_prof = mm_prof_on();
    unsigned long long pt0 = mm_prof ? mm_rdtsc() : 0;
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_mul"), *b = need_matrix(vm, args, argc, 1, "matrix_mul");
    if (a->cols != b->rows) vm_fail_or_warn(vm, "matrix_mul dimensions do not match");
    MmJob job;
    memset(&job, 0, sizeof(job));
    job.rows = a->rows;
    job.inner = a->cols;
    job.cols = b->cols;
    job.mode = 0;
    job.ap = NULL;
    job.bp = NULL;
    job.bpack = NULL;
    job.init = 0;
    job.dyn = 0;
    job.dyn_chunk = 0;
    job.strip_mode = 0;
    job.strip_chunk = 0;
    job.do_tail = 0;
    job.tail_bp = NULL;
#if defined(__x86_64__) || defined(_M_X64)
    int tier = cosmic_cpu_host_tier();
    if (tier >= COSMIC_CPU_V2 && a->cols >= 8 && a->rows * a->cols * b->cols >= 4096)
        job.mode = (vm->fma_allowed && tier >= COSMIC_CPU_V2A) ? 2 : 1;
#endif
    /* v23: on the FMA path C is allocated uninitialised (malloc, no memset /
     * lazy-zero page faults) — the first k block overwrites the 4x12 tiles from
     * zero accumulators and the caller zeroes only the edge remainders. */
    ArrayVal *r = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
    r->len = a->rows * b->cols;
    r->rows = a->rows; r->cols = b->cols; r->is_matrix = 1;
    if (job.mode == 2) {
        r->data = (double *)gc_data_alloc((r->len ? r->len : 1) * sizeof(double), 0);
        job.init = 1;
    } else {
        r->data = (double *)gc_data_alloc((r->len ? r->len : 1) * sizeof(double), 1);
    }
    job.c = r->data;
    job.a = a->data;
    job.b = b->data;
    {
        int nt_used = mm_threads(vm, a->rows, a->cols, b->cols, 4.0e6);
        unsigned long long pt1 = mm_prof ? mm_rdtsc() : 0;
        mm_run(&job, nt_used);
        if (mm_prof) {
            unsigned long long pt2 = mm_rdtsc();
            fprintf(stderr, "mmprof %zux%zux%zu nt=%d mode=%d alloc=%llu run=%llu (run %.4f ns/op @2904MHz)\n",
                    a->rows, a->cols, b->cols, nt_used, job.mode, pt1 - pt0, pt2 - pt1,
                    (double)(pt2 - pt1) * 1000.0 / 2904.0 / ((double)a->rows * (double)a->cols * (double)b->cols));
        }
    }
    return v_array(r);
}
/* v22.4: y = M * x.  Each row is an ascending-k dot product, so the row-band
 * threading is bit-identical to the serial result. */
static Value bi_matrix_vec_mul(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "matrix_vec_mul expects 2 arguments");
    ArrayVal *m = need_matrix(vm, args, argc, 0, "matrix_vec_mul");
    ArrayVal *x = arg_arr(vm, args, argc, 1, "matrix_vec_mul");
    size_t xlen = x->is_matrix ? (x->cols == 1 ? x->rows : 0) : x->len;
    if (xlen != m->cols)
        vm_fail_or_warn(vm, "matrix_vec_mul vector length does not match matrix columns");
    /* v23.5: the GEMV result is fully written (every row), so skip the zero
     * fill; at 512x512 the per-call fixed cost shows up next to the ~34 us
     * kernel time. */
    ArrayVal *r = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
    r->len = m->rows;
    r->data = (double *)gc_data_alloc((r->len ? r->len : 1) * sizeof(double), 0);
    MmJob job;
    memset(&job, 0, sizeof(job));
    job.c = r->data;
    job.a = m->data;
    job.b = x->data;
    job.rows = m->rows;
    job.inner = m->cols;
    job.cols = 1;
    job.mode = 0;
    job.ap = NULL;
    job.bp = NULL;
    job.bpack = NULL;
    job.init = 0;
    job.dyn = 0;
    job.dyn_chunk = 0;
    job.strip_mode = 0;
    job.strip_chunk = 0;
    job.do_tail = 0;
    job.tail_bp = NULL;
#if defined(__x86_64__) || defined(_M_X64)
    int tier = cosmic_cpu_host_tier();
    if (vm->fma_allowed && tier >= COSMIC_CPU_V2A && m->cols >= 8 && m->rows * m->cols >= 4096)
        job.mode = 3;
#endif
    /* v23.5: the aligned gemv kernel uses loadu for x (gbench: the per-call
     * x copy + aligned malloc cost ~1-2% and bought nothing).  v23.7: the
     * serial cutoff is 1e6 (was 3e6) so 1024x1024 GEMV threads; 512x512 and
     * smaller stay serial (wake-up latency dwarfs their ~5 us of work). */
    mm_run(&job, mm_threads(vm, m->rows, m->cols, 1, 1.0e6));
    return v_array(r);
}
/* v23.5: AVX2 helpers for the scalar double loops of the array/matrix
 * builtins.  Elementwise ops and the row updates (a -= f*b, row /= d) do the
 * same single IEEE operation per element as the scalar loop, so they run
 * whenever the CPU is v2 (AVX2) -- results are bit-identical.  Reductions
 * (dot, array_sum, Frobenius norm) sum with four vector accumulators, which
 * changes the summation order and therefore needs #%reassoc; the fused row
 * update (fnmadd) and the fused dot/square-sum additionally need #%fma. */
typedef void (*kd_submul_fn)(double *__restrict, const double *__restrict, double, size_t);
typedef void (*kd_submul_rows_fn)(double *const *, const double *__restrict, const double *, size_t, size_t);
typedef void (*kd_ger2_fn)(double *__restrict, double *__restrict, double *__restrict, double *__restrict,
                           const double *__restrict, const double *__restrict, const double *, size_t);
typedef void (*kd_div_fn)(double *__restrict, double, size_t);

#if defined(__x86_64__) || defined(_M_X64)
/* Always-inline horizontal sum: keeping the extraction in registers avoids
 * the 32-byte aligned stack temp GCC would create for a by-value __m256d
 * argument (MinGW builds with SEH unwind info assume a 32B-aligned stack for
 * that spill while the Win64 ABI only guarantees 16B -> GP fault). */
__attribute__((target("avx2"), always_inline))
static inline double kd_hsum256(__m256d v) {
    __m128d s = _mm_add_pd(_mm256_castpd256_pd128(v), _mm256_extractf128_pd(v, 1));
    s = _mm_add_sd(s, _mm_unpackhi_pd(s, s));
    return _mm_cvtsd_f64(s);
}
__attribute__((target("avx2")))
static void kd_add_avx2(double *__restrict r, const double *__restrict a, const double *__restrict b, size_t n) {
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
        _mm256_storeu_pd(r + i, _mm256_add_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i)));
    for (; i < n; i++) r[i] = a[i] + b[i];
}
__attribute__((target("avx2")))
static void kd_sub_avx2(double *__restrict r, const double *__restrict a, const double *__restrict b, size_t n) {
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
        _mm256_storeu_pd(r + i, _mm256_sub_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i)));
    for (; i < n; i++) r[i] = a[i] - b[i];
}
__attribute__((target("avx2")))
static void kd_scale_avx2(double *__restrict r, const double *__restrict a, double k, size_t n) {
    size_t i = 0;
    __m256d kv = _mm256_set1_pd(k);
    for (; i + 4 <= n; i += 4)
        _mm256_storeu_pd(r + i, _mm256_mul_pd(_mm256_loadu_pd(a + i), kv));
    for (; i < n; i++) r[i] = a[i] * k;
}

/* v23.7: non-temporal stores for big out-of-place elementwise results.
 * The result buffer is freshly allocated (not in any cache), so a normal store
 * pays a read-for-ownership of the whole line before overwriting it.  A
 * streaming store skips that read: matrix_add reads A, reads B, writes C
 * (24 MB instead of 32 MB for 1024^2).  The arithmetic per element is the same
 * IEEE operation, so the bits are identical; the head up to the next 64-byte
 * line and the tail after the last full line use normal stores (no line is
 * written both ways), and an sfence orders the streaming writes before the
 * caller can load the result. */
#define KD_NT_MIN 262144u /* >= 2 MB of output doubles */

__attribute__((target("avx2")))
static void kd_add_nt_avx2(double *__restrict r, const double *__restrict a, const double *__restrict b, size_t n) {
    size_t i = 0;
    size_t head = ((64u - ((uintptr_t)r & 63u)) & 63u) / 8u;
    if (head > n) head = n;
    for (; i < head; i++) r[i] = a[i] + b[i];
    size_t end = i + ((n - i) & ~(size_t)7);
    for (; i < end; i += 4)
        _mm256_stream_pd(r + i, _mm256_add_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i)));
    _mm_sfence();
    for (; i < n; i++) r[i] = a[i] + b[i];
}
__attribute__((target("avx2")))
static void kd_sub_nt_avx2(double *__restrict r, const double *__restrict a, const double *__restrict b, size_t n) {
    size_t i = 0;
    size_t head = ((64u - ((uintptr_t)r & 63u)) & 63u) / 8u;
    if (head > n) head = n;
    for (; i < head; i++) r[i] = a[i] - b[i];
    size_t end = i + ((n - i) & ~(size_t)7);
    for (; i < end; i += 4)
        _mm256_stream_pd(r + i, _mm256_sub_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i)));
    _mm_sfence();
    for (; i < n; i++) r[i] = a[i] - b[i];
}
__attribute__((target("avx2")))
static void kd_scale_nt_avx2(double *__restrict r, const double *__restrict a, double k, size_t n) {
    size_t i = 0;
    size_t head = ((64u - ((uintptr_t)r & 63u)) & 63u) / 8u;
    if (head > n) head = n;
    for (; i < head; i++) r[i] = a[i] * k;
    size_t end = i + ((n - i) & ~(size_t)7);
    __m256d kv = _mm256_set1_pd(k);
    for (; i < end; i += 4)
        _mm256_stream_pd(r + i, _mm256_mul_pd(_mm256_loadu_pd(a + i), kv));
    _mm_sfence();
    for (; i < n; i++) r[i] = a[i] * k;
}
__attribute__((target("avx2")))
static double kd_dot_avx2(const double *__restrict a, const double *__restrict b, size_t n) {
    size_t i = 0;
    __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
    for (; i + 16 <= n; i += 16) {
        s0 = _mm256_add_pd(s0, _mm256_mul_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i)));
        s1 = _mm256_add_pd(s1, _mm256_mul_pd(_mm256_loadu_pd(a + i + 4), _mm256_loadu_pd(b + i + 4)));
        s2 = _mm256_add_pd(s2, _mm256_mul_pd(_mm256_loadu_pd(a + i + 8), _mm256_loadu_pd(b + i + 8)));
        s3 = _mm256_add_pd(s3, _mm256_mul_pd(_mm256_loadu_pd(a + i + 12), _mm256_loadu_pd(b + i + 12)));
    }
    for (; i + 4 <= n; i += 4)
        s0 = _mm256_add_pd(s0, _mm256_mul_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i)));
    double s = kd_hsum256(_mm256_add_pd(_mm256_add_pd(s0, s1), _mm256_add_pd(s2, s3)));
    for (; i < n; i++) s += a[i] * b[i];
    return s;
}
__attribute__((target("avx2,fma")))
static double kd_dot_fma(const double *__restrict a, const double *__restrict b, size_t n) {
    size_t i = 0;
    __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
    __m256d s4 = s0, s5 = s0, s6 = s0, s7 = s0;
    for (; i + 32 <= n; i += 32) {
        _mm_prefetch((const char *)(a + i + 64), _MM_HINT_T0);
        _mm_prefetch((const char *)(b + i + 64), _MM_HINT_T0);
        s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i), s0);
        s1 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 4), _mm256_loadu_pd(b + i + 4), s1);
        s2 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 8), _mm256_loadu_pd(b + i + 8), s2);
        s3 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 12), _mm256_loadu_pd(b + i + 12), s3);
        s4 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 16), _mm256_loadu_pd(b + i + 16), s4);
        s5 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 20), _mm256_loadu_pd(b + i + 20), s5);
        s6 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 24), _mm256_loadu_pd(b + i + 24), s6);
        s7 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 28), _mm256_loadu_pd(b + i + 28), s7);
    }
    for (; i + 16 <= n; i += 16) {
        s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i), s0);
        s1 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 4), _mm256_loadu_pd(b + i + 4), s1);
        s2 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 8), _mm256_loadu_pd(b + i + 8), s2);
        s3 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 12), _mm256_loadu_pd(b + i + 12), s3);
    }
    for (; i + 4 <= n; i += 4)
        s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i), s0);
    double s = kd_hsum256(_mm256_add_pd(
        _mm256_add_pd(_mm256_add_pd(s0, s1), _mm256_add_pd(s2, s3)),
        _mm256_add_pd(_mm256_add_pd(s4, s5), _mm256_add_pd(s6, s7))));
    for (; i < n; i++) s += a[i] * b[i];
    return s;
}
__attribute__((target("avx2")))
static double kd_sum_avx2(const double *__restrict a, size_t n) {
    size_t i = 0;
    __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
    for (; i + 16 <= n; i += 16) {
        s0 = _mm256_add_pd(s0, _mm256_loadu_pd(a + i));
        s1 = _mm256_add_pd(s1, _mm256_loadu_pd(a + i + 4));
        s2 = _mm256_add_pd(s2, _mm256_loadu_pd(a + i + 8));
        s3 = _mm256_add_pd(s3, _mm256_loadu_pd(a + i + 12));
    }
    for (; i + 4 <= n; i += 4) s0 = _mm256_add_pd(s0, _mm256_loadu_pd(a + i));
    double s = kd_hsum256(_mm256_add_pd(_mm256_add_pd(s0, s1), _mm256_add_pd(s2, s3)));
    for (; i < n; i++) s += a[i];
    return s;
}
__attribute__((target("avx2")))
static double kd_sumsq_avx2(const double *__restrict a, size_t n) {
    size_t i = 0;
    __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
    for (; i + 16 <= n; i += 16) {
        __m256d v0 = _mm256_loadu_pd(a + i), v1 = _mm256_loadu_pd(a + i + 4);
        __m256d v2 = _mm256_loadu_pd(a + i + 8), v3 = _mm256_loadu_pd(a + i + 12);
        s0 = _mm256_add_pd(s0, _mm256_mul_pd(v0, v0));
        s1 = _mm256_add_pd(s1, _mm256_mul_pd(v1, v1));
        s2 = _mm256_add_pd(s2, _mm256_mul_pd(v2, v2));
        s3 = _mm256_add_pd(s3, _mm256_mul_pd(v3, v3));
    }
    for (; i + 4 <= n; i += 4) {
        __m256d v = _mm256_loadu_pd(a + i);
        s0 = _mm256_add_pd(s0, _mm256_mul_pd(v, v));
    }
    double s = kd_hsum256(_mm256_add_pd(_mm256_add_pd(s0, s1), _mm256_add_pd(s2, s3)));
    for (; i < n; i++) s += a[i] * a[i];
    return s;
}
__attribute__((target("avx2,fma")))
static double kd_sumsq_fma(const double *__restrict a, size_t n) {
    size_t i = 0;
    __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
    for (; i + 16 <= n; i += 16) {
        __m256d v0 = _mm256_loadu_pd(a + i), v1 = _mm256_loadu_pd(a + i + 4);
        __m256d v2 = _mm256_loadu_pd(a + i + 8), v3 = _mm256_loadu_pd(a + i + 12);
        s0 = _mm256_fmadd_pd(v0, v0, s0);
        s1 = _mm256_fmadd_pd(v1, v1, s1);
        s2 = _mm256_fmadd_pd(v2, v2, s2);
        s3 = _mm256_fmadd_pd(v3, v3, s3);
    }
    for (; i + 4 <= n; i += 4) {
        __m256d v = _mm256_loadu_pd(a + i);
        s0 = _mm256_fmadd_pd(v, v, s0);
    }
    double s = kd_hsum256(_mm256_add_pd(_mm256_add_pd(s0, s1), _mm256_add_pd(s2, s3)));
    for (; i < n; i++) s += a[i] * a[i];
    return s;
}
__attribute__((target("avx2")))
static void kd_submul_avx2(double *__restrict r, const double *__restrict p, double f, size_t n) {
    size_t j = 0;
    __m256d fv = _mm256_set1_pd(f);
    for (; j + 4 <= n; j += 4)
        _mm256_storeu_pd(r + j, _mm256_sub_pd(_mm256_loadu_pd(r + j), _mm256_mul_pd(fv, _mm256_loadu_pd(p + j))));
    for (; j < n; j++) r[j] -= f * p[j];
}
__attribute__((target("avx2,fma")))
static void kd_submul_fma(double *__restrict r, const double *__restrict p, double f, size_t n) {
    size_t j = 0;
    __m256d fv = _mm256_set1_pd(f);
    for (; j + 4 <= n; j += 4)
        _mm256_storeu_pd(r + j, _mm256_fnmadd_pd(fv, _mm256_loadu_pd(p + j), _mm256_loadu_pd(r + j)));
    for (; j < n; j++) r[j] = fma(-f, p[j], r[j]);
}
__attribute__((target("avx2")))
static void kd_div_avx2(double *__restrict r, double d, size_t n) {
    size_t j = 0;
    __m256d dv = _mm256_set1_pd(d);
    for (; j + 4 <= n; j += 4)
        _mm256_storeu_pd(r + j, _mm256_div_pd(_mm256_loadu_pd(r + j), dv));
    for (; j < n; j++) r[j] /= d;
}
#endif

#if defined(__x86_64__) || defined(_M_X64)
/* v23.9: the same row update for up to four rows against one shared pivot row.
 * Each element still computes exactly r[j] = fnmadd(f, p[j], r[j]) (or
 * r[j] -= f * p[j] without FMA), so the result is bit-identical to four
 * kd_submul calls; the gain is that p is loaded once for all four rows:
 * 2 load / 1 FMA per element becomes 1.25 load / 1 FMA, and the row updates
 * of a column in n = 64/128 elimination (len 32..127) stop being load-bound. */
__attribute__((target("avx2,fma")))
static void kd_submul4_fma(double *__restrict r0, double *__restrict r1,
                           double *__restrict r2, double *__restrict r3,
                           const double *__restrict p, double f0, double f1, double f2, double f3, size_t n) {
    size_t j = 0;
    __m256d v0 = _mm256_set1_pd(f0), v1 = _mm256_set1_pd(f1);
    __m256d v2 = _mm256_set1_pd(f2), v3 = _mm256_set1_pd(f3);
    for (; j + 8 <= n; j += 8) {
        __m256d pa = _mm256_loadu_pd(p + j), pb = _mm256_loadu_pd(p + j + 4);
        _mm256_storeu_pd(r0 + j, _mm256_fnmadd_pd(v0, pa, _mm256_loadu_pd(r0 + j)));
        _mm256_storeu_pd(r1 + j, _mm256_fnmadd_pd(v1, pa, _mm256_loadu_pd(r1 + j)));
        _mm256_storeu_pd(r2 + j, _mm256_fnmadd_pd(v2, pa, _mm256_loadu_pd(r2 + j)));
        _mm256_storeu_pd(r3 + j, _mm256_fnmadd_pd(v3, pa, _mm256_loadu_pd(r3 + j)));
        _mm256_storeu_pd(r0 + j + 4, _mm256_fnmadd_pd(v0, pb, _mm256_loadu_pd(r0 + j + 4)));
        _mm256_storeu_pd(r1 + j + 4, _mm256_fnmadd_pd(v1, pb, _mm256_loadu_pd(r1 + j + 4)));
        _mm256_storeu_pd(r2 + j + 4, _mm256_fnmadd_pd(v2, pb, _mm256_loadu_pd(r2 + j + 4)));
        _mm256_storeu_pd(r3 + j + 4, _mm256_fnmadd_pd(v3, pb, _mm256_loadu_pd(r3 + j + 4)));
    }
    for (; j + 4 <= n; j += 4) {
        __m256d pa = _mm256_loadu_pd(p + j);
        _mm256_storeu_pd(r0 + j, _mm256_fnmadd_pd(v0, pa, _mm256_loadu_pd(r0 + j)));
        _mm256_storeu_pd(r1 + j, _mm256_fnmadd_pd(v1, pa, _mm256_loadu_pd(r1 + j)));
        _mm256_storeu_pd(r2 + j, _mm256_fnmadd_pd(v2, pa, _mm256_loadu_pd(r2 + j)));
        _mm256_storeu_pd(r3 + j, _mm256_fnmadd_pd(v3, pa, _mm256_loadu_pd(r3 + j)));
    }
    for (; j < n; j++) {
        double pj = p[j];
        r0[j] = fma(-f0, pj, r0[j]); r1[j] = fma(-f1, pj, r1[j]);
        r2[j] = fma(-f2, pj, r2[j]); r3[j] = fma(-f3, pj, r3[j]);
    }
}
__attribute__((target("avx2"), always_inline))
static inline void kd_submul4_avx2(double *__restrict r0, double *__restrict r1,
                                   double *__restrict r2, double *__restrict r3,
                                   const double *__restrict p, double f0, double f1, double f2, double f3, size_t n) {
    size_t j = 0;
    __m256d v0 = _mm256_set1_pd(f0), v1 = _mm256_set1_pd(f1);
    __m256d v2 = _mm256_set1_pd(f2), v3 = _mm256_set1_pd(f3);
    for (; j + 4 <= n; j += 4) {
        __m256d pa = _mm256_loadu_pd(p + j);
        _mm256_storeu_pd(r0 + j, _mm256_sub_pd(_mm256_loadu_pd(r0 + j), _mm256_mul_pd(v0, pa)));
        _mm256_storeu_pd(r1 + j, _mm256_sub_pd(_mm256_loadu_pd(r1 + j), _mm256_mul_pd(v1, pa)));
        _mm256_storeu_pd(r2 + j, _mm256_sub_pd(_mm256_loadu_pd(r2 + j), _mm256_mul_pd(v2, pa)));
        _mm256_storeu_pd(r3 + j, _mm256_sub_pd(_mm256_loadu_pd(r3 + j), _mm256_mul_pd(v3, pa)));
    }
    for (; j < n; j++) {
        double pj = p[j];
        r0[j] -= f0 * pj; r1[j] -= f1 * pj; r2[j] -= f2 * pj; r3[j] -= f3 * pj;
    }
}
#endif
static void kd_submul_rows_scalar(double *const *rows, const double *__restrict p, const double *f, size_t k, size_t n) {
    for (size_t r = 0; r < k; r++) {
        double fr = f[r];
        double *rr = rows[r];
        for (size_t j = 0; j < n; j++) rr[j] -= fr * p[j];
    }
}
#if defined(__x86_64__) || defined(_M_X64)
__attribute__((target("avx2,fma")))
static void kd_submul_rows_fma(double *const *rows, const double *__restrict p, const double *f, size_t k, size_t n) {
    size_t r = 0;
    for (; r + 4 <= k; r += 4)
        kd_submul4_fma(rows[r], rows[r + 1], rows[r + 2], rows[r + 3], p,
                       f[r], f[r + 1], f[r + 2], f[r + 3], n);
    for (; r < k; r++) kd_submul_fma(rows[r], p, f[r], n);
}
__attribute__((target("avx2")))
static void kd_submul_rows_avx2(double *const *rows, const double *__restrict p, const double *f, size_t k, size_t n) {
    size_t r = 0;
    for (; r + 4 <= k; r += 4)
        kd_submul4_avx2(rows[r], rows[r + 1], rows[r + 2], rows[r + 3], p,
                        f[r], f[r + 1], f[r + 2], f[r + 3], n);
    for (; r < k; r++) kd_submul_avx2(rows[r], p, f[r], n);
}
/* v23.9: two rank-1 terms against four target rows in one pass.  Per 4
 * elements it loads 4 target vectors + 2 pivot vectors, does 8 FMA and 4
 * stores, so one element update costs 0.125 cycles (FMA/store bound) instead
 * of the rank-1 0.21 (store-port bound).  Term order is k = 0 then k = 1 per
 * element, the same sequence the per-column updates performed. */
__attribute__((target("avx2,fma")))
static void kd_ger2_fma(double *__restrict r0, double *__restrict r1,
                        double *__restrict r2, double *__restrict r3,
                        const double *__restrict u0, const double *__restrict u1,
                        const double *f, size_t n) {
    size_t j = 0;
    __m256d a0 = _mm256_set1_pd(f[0]), a1 = _mm256_set1_pd(f[1]);
    __m256d b0 = _mm256_set1_pd(f[2]), b1 = _mm256_set1_pd(f[3]);
    __m256d c0 = _mm256_set1_pd(f[4]), c1 = _mm256_set1_pd(f[5]);
    __m256d d0 = _mm256_set1_pd(f[6]), d1 = _mm256_set1_pd(f[7]);
    for (; j + 4 <= n; j += 4) {
        __m256d p0 = _mm256_loadu_pd(u0 + j), p1 = _mm256_loadu_pd(u1 + j);
        __m256d x0 = _mm256_loadu_pd(r0 + j);
        x0 = _mm256_fnmadd_pd(a0, p0, x0); x0 = _mm256_fnmadd_pd(a1, p1, x0);
        _mm256_storeu_pd(r0 + j, x0);
        __m256d x1 = _mm256_loadu_pd(r1 + j);
        x1 = _mm256_fnmadd_pd(b0, p0, x1); x1 = _mm256_fnmadd_pd(b1, p1, x1);
        _mm256_storeu_pd(r1 + j, x1);
        __m256d x2 = _mm256_loadu_pd(r2 + j);
        x2 = _mm256_fnmadd_pd(c0, p0, x2); x2 = _mm256_fnmadd_pd(c1, p1, x2);
        _mm256_storeu_pd(r2 + j, x2);
        __m256d x3 = _mm256_loadu_pd(r3 + j);
        x3 = _mm256_fnmadd_pd(d0, p0, x3); x3 = _mm256_fnmadd_pd(d1, p1, x3);
        _mm256_storeu_pd(r3 + j, x3);
    }
    for (; j < n; j++) {
        /* the <= 3 element remainder is the same unfused mul+sub the per-row
         * kernels do in their scalar tail, so it stays bit-identical */
        double p0 = u0[j], p1 = u1[j], t;
        t = fma(-f[0], p0, r0[j]); r0[j] = fma(-f[1], p1, t);
        t = fma(-f[2], p0, r1[j]); r1[j] = fma(-f[3], p1, t);
        t = fma(-f[4], p0, r2[j]); r2[j] = fma(-f[5], p1, t);
        t = fma(-f[6], p0, r3[j]); r3[j] = fma(-f[7], p1, t);
    }
}
#endif

static void kd_submul_scalar(double *__restrict r, const double *__restrict p, double f, size_t n) {
    for (size_t j = 0; j < n; j++) r[j] -= f * p[j];
}
static void kd_div_scalar(double *__restrict r, double d, size_t n) {
    for (size_t j = 0; j < n; j++) r[j] /= d;
}

static void kd_vec_add(double *r, const double *a, const double *b, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (n >= 16 && cosmic_cpu_host_tier() >= COSMIC_CPU_V2) {
        if (n >= KD_NT_MIN) kd_add_nt_avx2(r, a, b, n);
        else kd_add_avx2(r, a, b, n);
        return;
    }
#endif
    for (size_t i = 0; i < n; i++) r[i] = a[i] + b[i];
}
static void kd_vec_sub(double *r, const double *a, const double *b, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (n >= 16 && cosmic_cpu_host_tier() >= COSMIC_CPU_V2) {
        if (n >= KD_NT_MIN) kd_sub_nt_avx2(r, a, b, n);
        else kd_sub_avx2(r, a, b, n);
        return;
    }
#endif
    for (size_t i = 0; i < n; i++) r[i] = a[i] - b[i];
}
static void kd_vec_scale(double *r, const double *a, double k, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (n >= 16 && cosmic_cpu_host_tier() >= COSMIC_CPU_V2) {
        if (n >= KD_NT_MIN) kd_scale_nt_avx2(r, a, k, n);
        else kd_scale_avx2(r, a, k, n);
        return;
    }
#endif
    for (size_t i = 0; i < n; i++) r[i] = a[i] * k;
}
static double kd_dot(const Vm *vm, const double *a, const double *b, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (vm && vm->reassoc_allowed && n >= 32) {
        int tier = cosmic_cpu_host_tier();
        if (vm->fma_allowed && tier >= COSMIC_CPU_V2A) return kd_dot_fma(a, b, n);
        if (tier >= COSMIC_CPU_V2) return kd_dot_avx2(a, b, n);
    }
#else
    (void)vm;
#endif
    double s = 0;
    for (size_t i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}
static double kd_sum(const Vm *vm, const double *a, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (vm && vm->reassoc_allowed && n >= 32 && cosmic_cpu_host_tier() >= COSMIC_CPU_V2)
        return kd_sum_avx2(a, n);
#else
    (void)vm;
#endif
    double s = 0;
    for (size_t i = 0; i < n; i++) s += a[i];
    return s;
}
static double kd_sumsq(const Vm *vm, const double *a, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (vm && vm->reassoc_allowed && n >= 32) {
        int tier = cosmic_cpu_host_tier();
        if (vm->fma_allowed && tier >= COSMIC_CPU_V2A) return kd_sumsq_fma(a, n);
        if (tier >= COSMIC_CPU_V2) return kd_sumsq_avx2(a, n);
    }
#else
    (void)vm;
#endif
    double s = 0;
    for (size_t i = 0; i < n; i++) s += a[i] * a[i];
    return s;
}
static kd_div_fn kd_pick_div(size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (n >= 8 && cosmic_cpu_host_tier() >= COSMIC_CPU_V2) return kd_div_avx2;
#else
    (void)n;
#endif
    return kd_div_scalar;
}
static kd_ger2_fn kd_pick_ger2(const Vm *vm) {
#if defined(__x86_64__) || defined(_M_X64)
    if (vm && vm->fma_allowed && cosmic_cpu_host_tier() >= COSMIC_CPU_V2A) return kd_ger2_fma;
#else
    (void)vm;
#endif
    return NULL;
}
static kd_submul_rows_fn kd_pick_submul_rows(const Vm *vm, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (n >= 8) {
        int tier = cosmic_cpu_host_tier();
        if (vm && vm->fma_allowed && tier >= COSMIC_CPU_V2A) return kd_submul_rows_fma;
        if (tier >= COSMIC_CPU_V2) return kd_submul_rows_avx2;
    }
#else
    (void)vm; (void)n;
#endif
    return kd_submul_rows_scalar;
}

/* v23.7: row-parallel Gaussian elimination for matrix_det / matrix_inverse.
 *
 * The elimination is sequential over columns, but a column's row updates
 * (a[r] -= f * a[col], plus the same on the augmented block) are independent
 * rows and every element keeps the exact same operation order, so the result
 * is bit-identical for any thread count.  One pool dispatch per column would
 * cost more than the column's work, so the workers stay inside one mode-4 job
 * for the whole elimination and spin on a column generation counter: the main
 * thread (tidx 0) does the pivot search / swap / row divide, publishes
 * (col, d) and bumps gen, then does its own share of the rows and waits for
 * the worker `done` counter. */
typedef struct MmElim {
    double *a;               /* n x n working copy (eliminated in place) */
    double *inv;             /* n x n augmented block (matrix_inverse) or NULL */
    size_t n;
    int kind;                /* 1 = det (rows col+1..n-1), 2 = inverse (all r != col) */
    int nt;                  /* threads incl. main */
    int failed;              /* inverse: singular; det: zero pivot (det = 0) */
    size_t npar;             /* columns done in parallel; the short tail runs serial */
    kd_submul_rows_fn rowsf; /* v23.9: rows sharing one pivot, up to 4 at a time */
    kd_ger2_fn ger2;         /* v23.9: two rank-1 terms against four rows (NULL = per-row) */
    double *lf, *ua, *ui;    /* v23.9 blocked path scratch (panel factors / pivot rows) */
    kd_div_fn rowdiv;
    volatile mm_atomic_t gen;  /* columns published so far */
    volatile mm_atomic_t done; /* workers finished the current column */
    volatile mm_atomic_t stop;
    double d;                /* published pivot for the det row factors */
    double det;              /* determinant accumulator (det) */
} MmElim;

/* Rows of one column are split over `nt` threads; thread `tidx` gets an even
 * share of the *active* rows (for det those are col+1..n-1, so the split stays
 * balanced as the column grows). */
static void mm_elim_rows(const MmElim *e, size_t col, int tidx, int nt) {
    size_t n = e->n, nts = (size_t)nt;
    size_t len = n - col - 1;
    if (e->kind == 1) {
        if (!len) return;
        size_t chunk = (len + nts - 1) / nts;
        size_t r0 = col + 1 + (size_t)tidx * chunk;
        if (r0 >= n) return;
        size_t r1 = r0 + chunk < n ? r0 + chunk : n;
        const double *piv = e->a + col * n + col + 1;
        double d = e->d;
        double *brows[4], bf[4];
        size_t nb = 0;
        /* v23.9: hand four rows sharing this column's pivot row to one call so
         * the pivot is loaded once per four rows (see kd_submul4_fma). */
        for (size_t r = r0; r < r1; r++) {
            double f = e->a[r * n + col] / d;
            if (f == 0.0) continue;
            brows[nb] = e->a + r * n + col + 1;
            bf[nb] = f;
            if (++nb == 4) { e->rowsf(brows, piv, bf, nb, len); nb = 0; }
        }
        if (nb) e->rowsf(brows, piv, bf, nb, len);
    } else {
        size_t m = n - 1; /* every row except col */
        size_t chunk = (m + nts - 1) / nts;
        size_t i0 = (size_t)tidx * chunk;
        if (i0 >= m) return;
        size_t i1 = i0 + chunk < m ? i0 + chunk : m;
        const double *pa = e->a + col * n;
        const double *pb = e->inv + col * n;
        double *arows[4], *irows[4], bf[4];
        size_t nb = 0;
        for (size_t i = i0; i < i1; i++) {
            size_t r = i < col ? i : i + 1;
            double f = e->a[r * n + col];
            if (f == 0.0) continue;
            /* columns left of col are already the identity: a[col][k] = 0
             * there, so the update starts at col+1 and column col is set to
             * 0.0 directly (identical to f - f*1.0). */
            if (len) arows[nb] = e->a + r * n + col + 1;
            irows[nb] = e->inv + r * n;
            bf[nb] = f;
            e->a[r * n + col] = 0.0;
            if (++nb == 4) {
                if (len) e->rowsf(arows, pa + col + 1, bf, nb, len);
                e->rowsf(irows, pb, bf, nb, n);
                nb = 0;
            }
        }
        if (nb) {
            if (len) e->rowsf(arows, pa + col + 1, bf, nb, len);
            e->rowsf(irows, pb, bf, nb, n);
        }
    }
}

/* v23.9: four-column blocked elimination (single thread).
 *
 * The column-at-a-time code was store-port bound: every element update read
 * two vectors and wrote one, so 4 elements per cycle was the ceiling no matter
 * how wide the vector was.  Here a panel of four columns is factored first
 * (pivot search / swap / row divide / panel-column update only) and the
 * trailing rectangle is updated once with the four rank-1 terms, four target
 * rows at a time: one load and one store per four term applications.
 *
 * Per element the terms are still applied in ascending k with one rounded
 * fnmadd each, and the pivot rows are snapshotted right after they are
 * finalised, so every element sees the exact same operation sequence as the
 * column-at-a-time code -- the result is bit-identical. */
#if defined(__x86_64__) || defined(_M_X64)
/* v23.9: the panel lives in a compact column-major buffer P[k*n + r] (four
 * columns), so the multiplier column f[r] = P[k][r] / d and the rank-1 update
 * P[j][r] -= f[r] * u are whole-column vector loops over r.  Without it the
 * panel work was one division plus a <= 3 element scalar update per row per
 * column, which at n = 64/128 cost more than the trailing update itself. */
__attribute__((target("avx2,fma")))
static void kd_panel_fdiv_fma(double *f, const double *c, double d, size_t r0, size_t r1) {
    size_t r = r0;
    __m256d dv = _mm256_set1_pd(d);
    for (; r + 4 <= r1; r += 4)
        _mm256_storeu_pd(f + r, _mm256_div_pd(_mm256_loadu_pd(c + r), dv));
    for (; r < r1; r++) f[r] = c[r] / d;
}
__attribute__((target("avx2,fma")))
static void kd_panel_rank1_fma(double *col, const double *f, double u, size_t r0, size_t r1) {
    size_t r = r0;
    __m256d uv = _mm256_set1_pd(u);
    for (; r + 4 <= r1; r += 4)
        _mm256_storeu_pd(col + r, _mm256_fnmadd_pd(_mm256_loadu_pd(f + r), uv, _mm256_loadu_pd(col + r)));
    for (; r < r1; r++) col[r] = fma(-f[r], u, col[r]);
}
#endif
static void kd_panel_fdiv_plain(double *f, const double *c, double d, size_t r0, size_t r1) {
    for (size_t r = r0; r < r1; r++) f[r] = c[r] / d;
}
static void kd_panel_rank1_plain(double *col, const double *f, double u, size_t r0, size_t r1) {
    for (size_t r = r0; r < r1; r++) col[r] -= f[r] * u;
}
static void kd_panel_fdiv(double *f, const double *c, double d, size_t r0, size_t r1, int usefma) {
#if defined(__x86_64__) || defined(_M_X64)
    if (usefma) { kd_panel_fdiv_fma(f, c, d, r0, r1); return; }
#else
    (void)usefma;
#endif
    kd_panel_fdiv_plain(f, c, d, r0, r1);
}
static void kd_panel_rank1(double *col, const double *f, double u, size_t r0, size_t r1, int usefma) {
#if defined(__x86_64__) || defined(_M_X64)
    if (usefma) { kd_panel_rank1_fma(col, f, u, r0, r1); return; }
#else
    (void)usefma;
#endif
    kd_panel_rank1_plain(col, f, u, r0, r1);
}

static void mm_elim_ger(MmElim *e, double *base, size_t r0, size_t r1,
                        const double *u, const double *lf, size_t nb, size_t n,
                        size_t j0, size_t len) {
    if (len == 0 || r0 >= r1) return;
    size_t r = r0;
#if defined(__x86_64__) || defined(_M_X64)
    if (e->ger2 && nb == 4) {
        double f[8];
        for (; r + 4 <= r1; r += 4) {
            for (size_t h = 0; h < 2; h++) {
                size_t k = h * 2;
                for (size_t i = 0; i < 4; i++) {
                    f[i * 2 + 0] = lf[k * n + r + i];
                    f[i * 2 + 1] = lf[(k + 1) * n + r + i];
                }
                e->ger2(base + (r + 0) * n + j0, base + (r + 1) * n + j0,
                        base + (r + 2) * n + j0, base + (r + 3) * n + j0,
                        u + k * n + j0, u + (k + 1) * n + j0, f, len);
            }
        }
    }
#endif
    for (; r < r1; r++) {
        for (size_t k = 0; k < nb; k++) {
            double fk = lf[k * n + r];
            if (fk == 0.0) continue;
            double *rp = base + r * n + j0;
            e->rowsf(&rp, u + k * n + j0, &fk, 1, len);
        }
    }
}

/* Columns [col0, n) of the column-at-a-time elimination (used for the panel
 * tail and as the out-of-memory fallback). */
static void mm_elim_cols_plain(MmElim *e, size_t col0) {
    size_t n = e->n;
    double *a = e->a;
    if (e->kind == 1) {
        for (size_t col = col0; col < n; col++) {
            size_t piv = col;
            double best = fabs(a[col * n + col]);
            for (size_t r = col + 1; r < n; r++) {
                double v = fabs(a[r * n + col]);
                if (v > best) { best = v; piv = r; }
            }
            if (best == 0.0) { e->det = 0.0; return; }
            if (piv != col) {
                for (size_t jj = 0; jj < n; jj++) {
                    double t = a[col * n + jj];
                    a[col * n + jj] = a[piv * n + jj];
                    a[piv * n + jj] = t;
                }
                e->det = -e->det;
            }
            double d = a[col * n + col];
            e->det *= d;
            e->d = d;
            mm_elim_rows(e, col, 0, 1);
        }
        return;
    }
    for (size_t col = col0; col < n; col++) {
        size_t piv = col;
        double best = fabs(a[col * n + col]);
        for (size_t r = col + 1; r < n; r++) {
            double v = fabs(a[r * n + col]);
            if (v > best) { best = v; piv = r; }
        }
        if (best < 1e-300) { e->failed = 1; return; }
        if (piv != col) {
            for (size_t jj = 0; jj < n; jj++) {
                double t = a[col * n + jj];
                a[col * n + jj] = a[piv * n + jj];
                a[piv * n + jj] = t;
                t = e->inv[col * n + jj];
                e->inv[col * n + jj] = e->inv[piv * n + jj];
                e->inv[piv * n + jj] = t;
            }
        }
        double d = a[col * n + col];
        e->d = d;
        e->rowdiv(a + col * n, d, n);
        e->rowdiv(e->inv + col * n, d, n);
        mm_elim_rows(e, col, 0, 1);
    }
}

/* Deferred rank-4 update of the panel at c0, for thread tidx of nt. */
static void mm_elim_blocked_deferred(MmElim *e, size_t c0, int tidx, int nt) {
    size_t n = e->n, j0 = c0 + 4, len = n - j0;
    size_t t = (size_t)tidx, nts = (size_t)nt;
    double *a = e->a, *inv = e->inv;
    double *lf = e->lf, *ua = e->ua, *ui = e->ui;
    if (e->kind == 1) {
        size_t chunk = (len + nts - 1) / nts;
        size_t r0 = j0 + t * chunk;
        size_t r1 = r0 + chunk < n ? r0 + chunk : n;
        if (r0 < r1) mm_elim_ger(e, a, r0, r1, ua, lf, 4, n, j0, len);
        return;
    }
    size_t chunk = (n + nts - 1) / nts;
    size_t r0 = t * chunk, r1 = r0 + chunk < n ? r0 + chunk : n;
    if (r0 >= r1) return;
    size_t e1 = r1 < c0 ? r1 : c0;      /* rows above the panel */
    if (r0 < e1) {
        mm_elim_ger(e, a, r0, e1, ua, lf, 4, n, j0, len);
        mm_elim_ger(e, inv, r0, e1, ui, lf, 4, n, 0, n);
    }
    size_t s2 = r0 > c0 + 4 ? r0 : c0 + 4;   /* rows below the panel */
    if (s2 < r1) {
        mm_elim_ger(e, a, s2, r1, ua, lf, 4, n, j0, len);
        mm_elim_ger(e, inv, s2, r1, ui, lf, 4, n, 0, n);
    }
}

static void mm_elim_stop_workers(MmElim *e) {
    if (e->nt > 1) {
        mm_atomic_store(&e->stop, 1);
        mm_atomic_store(&e->gen, (long)e->n + 2);
    }
}

static int mm_elim_blocked(MmElim *e, int nt) {
    /* COSMIC_NO_ELIMBLOCK=1 forces the column-at-a-time path (test knob). */
    {
        const char *nb_env = getenv("COSMIC_NO_ELIMBLOCK");
        if (nb_env && *nb_env && *nb_env != '0') return 0;
    }
    size_t n = e->n;
    double *a = e->a, *inv = e->inv;
    double *blk = (double *)malloc((inv ? 17 : 13) * n * sizeof(double));
    if (!blk) return 0;
    double *lf = blk;                 /* multipliers: lf[k*n + r] */
    double *ua = lf + 4 * n;          /* pivot rows of a */
    double *ui = ua + 4 * n;          /* pivot rows of inv (kind 2) */
    double *pv = inv ? ui + 4 * n : ui; /* panel columns P[k*n + r] */
    double *fv = pv + 4 * n;          /* current column's multipliers */
    e->lf = lf;
    e->ua = ua;
    e->ui = inv ? ui : NULL;
    int usefma = e->ger2 != NULL;
    size_t npanels = n / 4;
    for (size_t p = 0; p < npanels; p++) {
        size_t c0 = p * 4, t0 = c0 + 4, tlen = n - t0;
        for (size_t r = 0; r < n; r++) {
            const double *ar = a + r * n + c0;
            pv[0 * n + r] = ar[0]; pv[1 * n + r] = ar[1];
            pv[2 * n + r] = ar[2]; pv[3 * n + r] = ar[3];
        }
        for (size_t k = 0; k < 4; k++) {
            size_t col = c0 + k;
            double *pk = pv + k * n;
            size_t piv = col;
            double best = fabs(pk[col]);
            for (size_t r = col + 1; r < n; r++) {
                double v = fabs(pk[r]);
                if (v > best) { best = v; piv = r; }
            }
            if (e->kind == 1) {
                if (best == 0.0) { e->det = 0.0; goto out; }
            } else if (best < 1e-300) {
                e->failed = 1;
                goto out;
            }
            if (piv != col) {
                for (size_t jj = 0; jj < n; jj++) {
                    double s = a[col * n + jj];
                    a[col * n + jj] = a[piv * n + jj];
                    a[piv * n + jj] = s;
                    if (inv) {
                        s = inv[col * n + jj];
                        inv[col * n + jj] = inv[piv * n + jj];
                        inv[piv * n + jj] = s;
                    }
                }
                for (size_t kk = 0; kk < 4; kk++) {
                    double s = pv[kk * n + col];
                    pv[kk * n + col] = pv[kk * n + piv];
                    pv[kk * n + piv] = s;
                }
                for (size_t kk = 0; kk < k; kk++) {
                    double s = lf[kk * n + col];
                    lf[kk * n + col] = lf[kk * n + piv];
                    lf[kk * n + piv] = s;
                }
                if (e->kind == 1) e->det = -e->det;
            }
            double d = pk[col];
            if (e->kind == 1) {
                e->det *= d;
            } else {
                e->rowdiv(a + col * n, d, n);
                e->rowdiv(inv + col * n, d, n);
                for (size_t j = 0; j < 4; j++) pv[j * n + col] /= d;
            }
            memcpy(ua + k * n, a + col * n, n * sizeof(double));
            if (inv) memcpy(ui + k * n, inv + col * n, n * sizeof(double));
            if (e->kind == 1) {
                kd_panel_fdiv(fv, pk, d, col + 1, n, usefma);
                memcpy(lf + k * n + col + 1, fv + col + 1, (n - col - 1) * sizeof(double));
                for (size_t r = col + 1; r < t0 && r < n; r++) {
                    double f = fv[r];
                    if (f == 0.0) continue;
                    double *rp = a + r * n + t0;
                    e->rowsf(&rp, ua + k * n + t0, &f, 1, tlen);
                }
                for (size_t j = k + 1; j < 4; j++)
                    kd_panel_rank1(pv + j * n, fv, pv[j * n + col], col + 1, n, usefma);
            } else {
                memcpy(fv, pk, n * sizeof(double));
                fv[col] = 0.0;
                memcpy(lf + k * n, fv, n * sizeof(double));
                for (size_t r = c0; r < c0 + 4; r++) {
                    if (r == col) continue;
                    double f = fv[r];
                    if (f == 0.0) continue;
                    double *rp = a + r * n + t0;
                    e->rowsf(&rp, ua + k * n + t0, &f, 1, tlen);
                    rp = inv + r * n;
                    e->rowsf(&rp, ui + k * n, &f, 1, n);
                }
                for (size_t j = k + 1; j < 4; j++) {
                    double uj = pv[j * n + col];
                    kd_panel_rank1(pv + j * n, fv, uj, 0, col, usefma);
                    kd_panel_rank1(pv + j * n, fv, uj, col + 1, n, usefma);
                }
            }
        }
        if (nt > 1) {
            mm_atomic_store(&e->gen, (long)p + 1);
            mm_elim_blocked_deferred(e, c0, 0, nt);
            while (mm_atomic_load(&e->done) < (long)(nt - 1)) mm_cpu_pause();
            mm_atomic_store(&e->done, 0);
        } else {
            mm_elim_blocked_deferred(e, c0, 0, 1);
        }
    }
    mm_elim_stop_workers(e);
    if (npanels * 4 < n) mm_elim_cols_plain(e, npanels * 4);
out:
    mm_elim_stop_workers(e);
    free(blk);
    e->lf = e->ua = e->ui = NULL;
    return 1;
}

static int mm_elim_threads(const Vm *vm, size_t n) {
    if (n < 96) return 1;
    int req = mm_env_threads();
    if (req < 0) req = vm ? vm->threads_req : 0;
    int host = mm_num_cpus();
    int nt = req > 0 ? req : mm_auto_threads(host);
    if (nt > host) nt = host;
    if ((size_t)nt > n / 32) nt = (int)(n / 32); /* keep >= 32 rows per thread */
    return nt < 1 ? 1 : nt;
}

static void mm_elim_blocked_worker(MmElim *e, int tidx, int nt) {
    size_t npanels = e->n / 4;
    for (size_t p = 0; p < npanels; p++) {
        while (mm_atomic_load(&e->gen) < (long)p + 1) {
            if (mm_atomic_load(&e->stop)) return;
            mm_cpu_pause();
        }
        if (mm_atomic_load(&e->stop)) return;
        mm_elim_blocked_deferred(e, p * 4, tidx, nt);
        mm_atomic_inc(&e->done);
    }
}

static void mm_elim_job(const MmJob *j) {
    MmElim *e = (MmElim *)j->elim;
    if (j->tidx != 0) { mm_elim_blocked_worker(e, j->tidx, e->nt); return; }
    if (mm_elim_blocked(e, e->nt)) return;
    mm_elim_stop_workers(e);
    mm_elim_cols_plain(e, 0);
}

static void mm_elim_run(MmElim *e, int nt) {
    if (nt > 1 && mm_atomic_cas(&g_mm_pool.busy, 0, 1)) {
        if (mm_pool_ensure(nt - 1)) {
            /* mm_wake bumps gen for every pool worker, so *all* of them must
             * have a valid job slot: workers beyond nt-1 get an empty mode-0
             * job (0 rows) and decrement pending without touching memory.
             * (Leaving a stale slot made a surplus worker run a previous call's
             * job - with an elim pointer to a dead stack frame.) */
            int nw = g_mm_pool.nworkers;
            e->nt = nt;
            MmJob main_job;
            memset(&main_job, 0, sizeof(main_job));
            main_job.mode = 4;
            main_job.elim = e;
            main_job.tidx = 0;
            main_job.nthreads = nt;
            for (int t = 1; t <= nw; t++) {
                MmJob job = main_job;
                if (t < nt) {
                    job.tidx = t;
                } else {
                    job.mode = 0;
                    job.elim = NULL;
                    job.rows = 0;
                    job.inner = 0;
                    job.cols = 0;
                }
                g_mm_pool.jobs[t - 1] = job;
            }
            mm_dispatch(&main_job, nw + 1);
            mm_atomic_store(&g_mm_pool.busy, 0);
            return;
        }
        mm_atomic_store(&g_mm_pool.busy, 0);
    }
    e->nt = 1;
    if (mm_elim_blocked(e, 1)) return;
    MmJob job;
    memset(&job, 0, sizeof(job));
    job.mode = 4;
    job.elim = e;
    job.tidx = 0;
    job.nthreads = 1;
    mm_elim_job(&job);
}

/* v23: general n x n determinant / inverse (Gaussian elimination with partial
 * pivoting) and matrix norms (Frobenius, 1, inf, spectral via power iteration). */
static double *matrix_copy_square(Vm *vm, ArrayVal *m, const char *who, size_t *n_out) {
    if (m->rows != m->cols || m->rows == 0)
        vm_fail_or_warn(vm, "%s requires a non-empty square matrix", who);
    size_t n = m->rows;
    if (n > 256) vm_fail_or_warn(vm, "%s supports at most 256 rows/columns", who);
    double *a = (double *)malloc(n * n * sizeof(double));
    if (!a) vm_fail_or_warn(vm, "%s: out of memory", who);
    memcpy(a, m->data, n * n * sizeof(double));
    *n_out = n;
    return a;
}

static Value bi_matrix_det(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "matrix_det expects 1 argument");
    ArrayVal *m = need_matrix(vm, args, argc, 0, "matrix_det");
    size_t n = 0;
    double *a = matrix_copy_square(vm, m, "matrix_det", &n);
    MmElim e;
    memset(&e, 0, sizeof(e));
    e.a = a;
    e.n = n;
    e.kind = 1;
    e.rowsf = kd_pick_submul_rows(vm, n);
    e.ger2 = kd_pick_ger2(vm);
    e.det = 1.0;
    e.npar = n > 64 ? n - 64 : 0; /* the short trailing columns are serial */
    mm_elim_run(&e, mm_elim_threads(vm, n));
    free(a);
    return v_float(e.det);
}

static Value bi_matrix_inverse(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "matrix_inverse expects 1 argument");
    ArrayVal *m = need_matrix(vm, args, argc, 0, "matrix_inverse");
    size_t n = 0;
    double *a = matrix_copy_square(vm, m, "matrix_inverse", &n);
    /* v23.7: build the inverse directly in the result array (array_new zero
     * fills it) instead of a separate calloc block + memcpy. */
    ArrayVal *res = array_new(n * n);
    res->rows = n; res->cols = n; res->is_matrix = 1;
    double *inv = res->data;
    MmElim e;
    memset(&e, 0, sizeof(e));
    e.a = a;
    e.inv = inv;
    e.n = n;
    e.kind = 2;
    e.rowsf = kd_pick_submul_rows(vm, n);
    e.ger2 = kd_pick_ger2(vm);
    e.rowdiv = kd_pick_div(n);
    e.npar = n > 16 ? n - 16 : 0;
    for (size_t i = 0; i < n; i++) inv[i * n + i] = 1.0;
    mm_elim_run(&e, mm_elim_threads(vm, n));
    free(a);
    if (e.failed) vm_fail_or_warn(vm, "matrix_inverse requires an invertible matrix");
    return v_array(res);
}

static Value bi_matrix_norm(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail_or_warn(vm, "matrix_norm expects at least 1 argument");
    ArrayVal *m = need_matrix(vm, args, argc, 0, "matrix_norm");
    int kind = 0; /* 0 = Frobenius, 1 = 1-norm, 2 = inf-norm, 3 = spectral (2) */
    if (argc > 1) {
        if (args[1].tag == V_INT) {
            int64_t k = args[1].u.i;
            kind = (k == 1) ? 1 : (k == 2) ? 3 : (k == 0 ? 0 : -1);
        } else if (args[1].tag == V_TEXT) {
            const char *s = args[1].u.s;
            if (strcmp(s, "fro") == 0 || strcmp(s, "frobenius") == 0 || strcmp(s, "F") == 0) kind = 0;
            else if (strcmp(s, "1") == 0) kind = 1;
            else if (strcmp(s, "inf") == 0 || strcmp(s, "infinity") == 0) kind = 2;
            else if (strcmp(s, "2") == 0 || strcmp(s, "spectral") == 0) kind = 3;
            else kind = -1;
        } else {
            kind = -1;
        }
    }
    size_t rows = m->rows, cols = m->cols;
    double res = 0.0;
    if (kind == 0) {
        res = sqrt(kd_sumsq(vm, m->data, rows * cols));
    } else if (kind == 1) {
        for (size_t j = 0; j < cols; j++) {
            double s = 0.0;
            for (size_t i = 0; i < rows; i++) s += fabs(m->data[i * cols + j]);
            if (s > res) res = s;
        }
    } else if (kind == 2) {
        for (size_t i = 0; i < rows; i++) {
            double s = 0.0;
            for (size_t j = 0; j < cols; j++) s += fabs(m->data[i * cols + j]);
            if (s > res) res = s;
        }
    } else if (kind == 3) {
        size_t n = cols;
        double *ata = (double *)calloc(n * n, sizeof(double));
        double *v = (double *)malloc(n * sizeof(double));
        double *w = (double *)malloc(n * sizeof(double));
        if (!ata || !v || !w) {
            free(ata); free(v); free(w);
            vm_fail_or_warn(vm, "matrix_norm: out of memory");
        }
        for (size_t i = 0; i < n; i++)
            for (size_t j = i; j < n; j++) {
                double s = 0.0;
                for (size_t k = 0; k < rows; k++) s += m->data[k * cols + i] * m->data[k * cols + j];
                ata[i * n + j] = s;
                ata[j * n + i] = s;
            }
        /* deterministic start vector: all ones, normalised (or e0 when n == 0) */
        double vn = 0.0;
        for (size_t i = 0; i < n; i++) { v[i] = 1.0; vn += 1.0; }
        vn = n ? sqrt(vn) : 1.0;
        for (size_t i = 0; i < n; i++) v[i] /= vn;
        for (int it = 0; it < 200; it++) {
            double wn = 0.0;
            for (size_t i = 0; i < n; i++) {
                double s = 0.0;
                for (size_t j = 0; j < n; j++) s += ata[i * n + j] * v[j];
                w[i] = s;
                wn += s * s;
            }
            wn = sqrt(wn);
            if (wn == 0.0) break;
            for (size_t i = 0; i < n; i++) v[i] = w[i] / wn;
        }
        double rq = 0.0;
        for (size_t i = 0; i < n; i++)
            for (size_t j = 0; j < n; j++) rq += v[i] * ata[i * n + j] * v[j];
        res = rq > 0.0 ? sqrt(rq) : 0.0;
        free(ata); free(v); free(w);
    } else {
        vm_fail_or_warn(vm, "matrix_norm kind must be fro, 1, inf or 2");
    }
    return v_float(res);
}

static Value bi_matrix_transpose(Vm *vm, Value *args, int argc) {
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_transpose");
    ArrayVal *r = array_new(a->rows * a->cols);
    r->rows = a->cols; r->cols = a->rows; r->is_matrix = 1;
    for (size_t i = 0; i < a->rows; i++)
        for (size_t j = 0; j < a->cols; j++) r->data[j * a->rows + i] = a->data[i * a->cols + j];
    return v_array(r);
}
static ArrayVal *matrix_inverse(ArrayVal *m, int order) {
    if (m->rows != (size_t)order || m->cols != (size_t)order) return NULL;
    double aug[3][6];
    for (int i = 0; i < order; i++) {
        for (int j = 0; j < order; j++) aug[i][j] = m->data[i * order + j];
        for (int j = 0; j < order; j++) aug[i][order + j] = (i == j) ? 1.0 : 0.0;
    }
    for (int col = 0; col < order; col++) {
        int pivot = -1;
        for (int r = col; r < order; r++) if (fabs(aug[r][col]) > fabs(aug[pivot < 0 ? col : pivot][col])) pivot = r;
        if (!pivot || pivot < 0) pivot = col;
        if (fabs(aug[pivot][col]) < 1e-12) return NULL;
        if (pivot != col) for (int j = 0; j < 2 * order; j++) { double t = aug[col][j]; aug[col][j] = aug[pivot][j]; aug[pivot][j] = t; }
        double d = aug[col][col];
        for (int j = 0; j < 2 * order; j++) aug[col][j] /= d;
        for (int r = 0; r < order; r++) {
            if (r == col) continue;
            double f = aug[r][col];
            if (f == 0) continue;
            for (int j = 0; j < 2 * order; j++) aug[r][j] -= f * aug[col][j];
        }
    }
    ArrayVal *inv = array_new((size_t)(order * order));
    inv->rows = order; inv->cols = order; inv->is_matrix = 1;
    for (int i = 0; i < order; i++) for (int j = 0; j < order; j++) inv->data[i * order + j] = aug[i][order + j];
    return inv;
}
static Value bi_matrix2_inverse(Vm *vm, Value *args, int argc) {
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix2_inverse");
    ArrayVal *inv = matrix_inverse(a, 2);
    if (!inv) vm_fail_or_warn(vm, "matrix2_inverse requires an invertible 2x2 matrix");
    return v_array(inv);
}
static Value bi_matrix3_inverse(Vm *vm, Value *args, int argc) {
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix3_inverse");
    ArrayVal *inv = matrix_inverse(a, 3);
    if (!inv) vm_fail_or_warn(vm, "matrix3_inverse requires an invertible 3x3 matrix");
    return v_array(inv);
}
static Value bi_matrix2_det(Vm *vm, Value *args, int argc) {
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix2_det");
    if (a->rows != 2 || a->cols != 2) vm_fail_or_warn(vm, "matrix2_det requires a 2x2 matrix");
    return v_float(a->data[0] * a->data[3] - a->data[1] * a->data[2]);
}
static Value bi_matrix2_mul_entry(Vm *vm, Value *args, int argc) {
    if (argc != 4) vm_fail_or_warn(vm, "matrix2_mul_entry expects 4 arguments");
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix2_mul_entry"), *b = need_matrix(vm, args, argc, 1, "matrix2_mul_entry");
    int64_t r = arg_int(vm, args, argc, 2, "matrix2_mul_entry"), c = arg_int(vm, args, argc, 3, "matrix2_mul_entry");
    if (a->rows != 2 || a->cols != 2 || b->rows != 2 || b->cols != 2) vm_fail_or_warn(vm, "matrix2_mul_entry requires 2x2 matrices");
    if (r < 0 || r > 1 || c < 0 || c > 1) vm_fail_or_warn(vm, "matrix2_mul_entry index must be 0 or 1");
    double s = 0;
    for (int k = 0; k < 2; k++) s += a->data[(size_t)r * 2 + k] * b->data[k * 2 + (size_t)c];
    return v_float(s);
}
static Value bi_solve_linear(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "solve_linear expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "solve_linear"), *b = arg_arr(vm, args, argc, 1, "solve_linear");
    size_t n = b->len;
    if (n == 0 || a->rows != n || a->cols != n) vm_fail_or_warn(vm, "solve_linear requires a square matrix and matching vector");
    double mat[64][65];
    if (n > 64) vm_fail(vm, "solve_linear matrix too large");
    for (size_t i = 0; i < n; i++) {
        for (size_t j = 0; j < n; j++) mat[i][j] = a->data[i * n + j];
        mat[i][n] = b->data[i];
    }
    for (size_t col = 0; col < n; col++) {
        size_t pivot = col;
        for (size_t r = col + 1; r < n; r++) if (fabs(mat[r][col]) > fabs(mat[pivot][col])) pivot = r;
        if (fabs(mat[pivot][col]) < 1e-12) vm_fail_or_warn(vm, "solve_linear: singular matrix");
        if (pivot != col) for (size_t j = 0; j <= n; j++) { double t = mat[col][j]; mat[col][j] = mat[pivot][j]; mat[pivot][j] = t; }
        double d = mat[col][col];
        for (size_t j = col; j <= n; j++) mat[col][j] /= d;
        for (size_t r = 0; r < n; r++) {
            if (r == col) continue;
            double f = mat[r][col];
            for (size_t j = col; j <= n; j++) mat[r][j] -= f * mat[col][j];
        }
    }
    ArrayVal *x = array_new(n);
    for (size_t i = 0; i < n; i++) x->data[i] = mat[i][n];
    return v_array(x);
}

/* ============================================================
 * Bytes builtins
 * ============================================================ */
static BytesVal *bytes_reserve(BytesVal *b, size_t need) {
    if (need <= b->cap) return b;
    size_t cap = b->cap ? b->cap : 16;
    while (cap < need) {
        if (cap > (size_t)(256u * 1024u * 1024u)) { cap = need; break; }
        cap *= 2;
    }
    b->data = (unsigned char *)gc_data_realloc(b->data, b->cap, cap, 0);
    b->cap = cap;
    return b;
}
static Value bi_bytes_len(Vm *vm, Value *args, int argc) {
    if (argc >= 1 && args[0].tag == V_ARRAY) return v_int((int64_t)args[0].u.arr->len);
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_len");
    return v_int((int64_t)b->len);
}
static Value bi_bytes_get(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_get expects 2 arguments");
    if (args[0].tag == V_ARRAY) {
        int64_t i = arg_int(vm, args, argc, 1, "bytes_get");
        if (i < 0 || (size_t)i >= args[0].u.arr->len) vm_fail_or_warn(vm, "bytes_get index out of range");
        return v_int((int64_t)args[0].u.arr->data[i]);
    }
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_get");
    int64_t i = arg_int(vm, args, argc, 1, "bytes_get");
    if (i < 0 || (size_t)i >= b->len) vm_fail_or_warn(vm, "bytes_get index out of range");
    return v_int(b->data[i]);
}
static Value bi_bytes_set(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "bytes_set expects 3 arguments");
    if (args[0].tag == V_ARRAY) {
        int64_t i = arg_int(vm, args, argc, 1, "bytes_set");
        int64_t v = arg_int(vm, args, argc, 2, "bytes_set");
        if (i < 0 || (size_t)i >= args[0].u.arr->len) vm_fail_or_warn(vm, "bytes_set index out of range");
        args[0].u.arr->data[i] = (double)v;
        return v_int(v);
    }
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_set");
    int64_t i = arg_int(vm, args, argc, 1, "bytes_set"), v = arg_int(vm, args, argc, 2, "bytes_set");
    if (i < 0 || (size_t)i >= b->len) vm_fail_or_warn(vm, "bytes_set index out of range");
    b->data[i] = (unsigned char)(v & 0xFF);
    return args[0];
}
static Value bi_bytes_from_str(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "bytes_from_str expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "bytes_from_str");
    BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
    b->len = strlen(s);
    b->data = (unsigned char *)gc_data_alloc(b->len ? b->len : 1, 0);
    if (b->len) memcpy(b->data, s, b->len);
    b->cap = b->len;
    return v_bytes(b);
}
static Value bi_str_from_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "str_from_bytes expects 1 argument");
    if (args[0].tag == V_BYTES) {
        BytesVal *b = args[0].u.bytes;
        return vm_text(vm, xstrndup((const char *)b->data, b->len));
    }
    if (args[0].tag == V_ARRAY) {
        ArrayVal *a = args[0].u.arr;
        char *buf = xmalloc(a->len + 1);
        for (size_t i = 0; i < a->len; i++) buf[i] = (char)((int)a->data[i] & 0xFF);
        buf[a->len] = 0;
        return vm_text(vm, buf);
    }
    vm_fail_or_warn(vm, "str_from_bytes expects bytes");
    return v_none();
}

/* ============================================================
 * v12.2: self-hosting builtins (program arguments, binary files, f64 bit casts)
 * ============================================================ */
static Value bi_args_count(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "args_count expects no arguments");
    return v_int((int64_t)vm->prog_argc);
}
static Value bi_args_at(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "args_at expects 1 argument");
    int64_t i = arg_int(vm, args, argc, 0, "args_at");
    if (i < 0 || i >= (int64_t)vm->prog_argc) vm_fail_or_warn(vm, "args_at index out of range");
    return vm_text(vm, vm->prog_argv[i]);
}
static Value bi_warnings_count(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "warnings_count expects no arguments");
    return v_int((int64_t)vm->nwarnings);
}
static Value bi_warnings_get(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "warnings_get expects 1 argument");
    int64_t i = arg_int(vm, args, argc, 0, "warnings_get");
    if (i < 0 || i >= (int64_t)vm->nwarnings) return v_none();
    return vm_text(vm, vm->warnings[i].message);
}
static Value bi_warnings_last(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "warnings_last expects no arguments");
    if (vm->nwarnings <= 0) return v_none();
    return vm_text(vm, vm->warnings[vm->nwarnings - 1].message);
}
static Value bi_warnings_clear(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "warnings_clear expects no arguments");
    for (int i = 0; i < vm->nwarnings; i++) free(vm->warnings[i].message);
    vm->nwarnings = 0;
    vm->warnings_dropped = 0;
    return v_none();
}
static Value bi_read_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "read_bytes expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "read_bytes");
    FILE *f = fopen(path, "rb");
    if (!f) vm_fail(vm, "cannot read '%s'", path);
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); vm_fail(vm, "cannot read '%s'", path); }
    long size = ftell(f);
    if (size < 0) { fclose(f); vm_fail(vm, "cannot read '%s'", path); }
    rewind(f);
    BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
    b->len = (size_t)size;
    b->data = (unsigned char *)gc_data_alloc(b->len ? b->len : 1, 1);
    b->cap = b->len;
    if (b->len && fread(b->data, 1, b->len, f) != b->len) {
        fclose(f);
        vm_fail(vm, "cannot read '%s'", path);
    }
    fclose(f);
    return v_bytes(b);
}
static Value bi_write_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "write_bytes expects 2 arguments");
    const char *path = arg_str(vm, args, argc, 0, "write_bytes");
    BytesVal *b = arg_bytes(vm, args, argc, 1, "write_bytes");
    FILE *f = fopen(path, "wb");
    if (!f) vm_fail(vm, "cannot write '%s'", path);
    if (b->len && fwrite(b->data, 1, b->len, f) != b->len) { fclose(f); vm_fail(vm, "cannot write '%s'", path); }
    if (fclose(f) != 0) vm_fail(vm, "cannot write '%s'", path);
    return v_int((int64_t)b->len);
}
/* v22: internal helper used by the self-hosted compiler to append the same
 * TYP1 analysis blob the C front-end emits. */
static Value bi_cbc2_types(Vm *vm, Value *args, int argc) {
    if (argc != 1) {
        vm_fail_or_warn(vm, "__cbc2_types expects 1 argument");
        return v_none();
    }
    BytesVal *b = arg_bytes(vm, args, argc, 0, "__cbc2_types");
    if (!b) return v_none();
    unsigned char *out = NULL;
    size_t out_len = 0;
    char *err = NULL;
    if (typeinfo_attach_cbc2(b->data, b->len, &out, &out_len, &err) != 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "%s", err ? err : "type analysis failed");
        free(err);
        vm_fail(vm, "__cbc2_types: %s", msg);
        return v_none();
    }
    BytesVal *nb = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
    nb->data = (unsigned char *)gc_data_alloc(out_len ? out_len : 1, 0);
    if (out_len) memcpy(nb->data, out, out_len);
    free(out);
    nb->len = out_len;
    nb->cap = out_len;
    return v_bytes(nb);
}

static Value bi_bytes_alloc(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "bytes_alloc expects 1 argument");
    int64_t n = arg_int(vm, args, argc, 0, "bytes_alloc");
    if (n < 0) vm_fail_or_warn(vm, "bytes_alloc expects a non-negative size");
    if (n > (int64_t)(256u * 1024u * 1024u)) vm_fail(vm, "bytes_alloc size is too large");
    BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
    b->len = (size_t)n;
    b->data = (unsigned char *)gc_data_alloc(b->len ? b->len : 1, 1);
    b->cap = b->len;
    return v_bytes(b);
}
static Value bi_bytes_resize(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_resize expects 2 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_resize");
    int64_t n = arg_int(vm, args, argc, 1, "bytes_resize");
    if (n < 0) vm_fail_or_warn(vm, "bytes_resize expects a non-negative size");
    if (n > (int64_t)(256u * 1024u * 1024u)) vm_fail(vm, "bytes_resize size is too large");
    bytes_reserve(b, (size_t)n);
    if ((size_t)n > b->len) memset(b->data + b->len, 0, (size_t)n - b->len);
    b->len = (size_t)n;
    return args[0];
}
static Value bi_bytes_append(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_append expects 2 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_append");
    int64_t v = arg_int(vm, args, argc, 1, "bytes_append");
    if (v < 0 || v > 255) vm_fail_or_warn(vm, "bytes values must be integers in 0..255");
    if (b->len > (size_t)(256u * 1024u * 1024u)) vm_fail(vm, "bytes buffer is too large");
    bytes_reserve(b, b->len + 1);
    b->data[b->len++] = (unsigned char)v;
    return args[0];
}
static Value bi_file_exists(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_exists expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "file_exists");
    FILE *f = fopen(path, "rb");
    if (!f) return v_int(0);
    fclose(f);
    return v_int(1);
}
/* v23: file_sha256 / file_sha512 — lowercase hex of a file's digest, or ""
 * when the file cannot be read. */
static unsigned char *fs_read_all(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    unsigned char *buf = (unsigned char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *len_out = (size_t)sz;
    return buf;
}
static Value bi_file_sha256(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_sha256 expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "file_sha256");
    size_t len = 0;
    unsigned char *buf = fs_read_all(path, &len);
    if (!buf) return vm_text(vm, "");
    unsigned char digest[32];
    cosmic_sha256(buf, len, digest);
    free(buf);
    return bytes_hex_text(vm, digest, 32);
}
static Value bi_file_sha512(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_sha512 expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "file_sha512");
    size_t len = 0;
    unsigned char *buf = fs_read_all(path, &len);
    if (!buf) return vm_text(vm, "");
    unsigned char digest[64];
    cosmic_sha512(buf, len, digest);
    free(buf);
    return bytes_hex_text(vm, digest, 64);
}
static Value bi_sha256_hex(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha256_hex expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha256_hex", 1);
    unsigned char digest[32];
    cosmic_sha256(d.data, d.len, digest);
    bin_release(&d);
    return bytes_hex_text(vm, digest, 32);
}
static Value bi_sha256(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha256 expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha256", 1);
    unsigned char digest[32];
    cosmic_sha256(d.data, d.len, digest);
    bin_release(&d);
    return bytes_new(digest, 32);
}
static Value bi_sha512(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha512 expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha512", 1);
    unsigned char digest[64];
    cosmic_sha512(d.data, d.len, digest);
    bin_release(&d);
    return bytes_new(digest, 64);
}
static Value bi_sha512_hex(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha512_hex expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha512_hex", 1);
    unsigned char digest[64];
    cosmic_sha512(d.data, d.len, digest);
    bin_release(&d);
    return bytes_hex_text(vm, digest, 64);
}
static Value bi_sha3_256(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha3_256 expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha3_256", 1);
    unsigned char digest[32];
    cosmic_sha3_256(d.data, d.len, digest);
    bin_release(&d);
    return bytes_new(digest, 32);
}
static Value bi_sha3_256_hex(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha3_256_hex expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha3_256_hex", 1);
    unsigned char digest[32];
    cosmic_sha3_256(d.data, d.len, digest);
    bin_release(&d);
    return bytes_hex_text(vm, digest, 32);
}
static Value bi_hmac_sha256(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "hmac_sha256 expects 2 arguments");
    BinArg key = bin_arg(vm, args, argc, 0, "hmac_sha256", 1);
    BinArg msg = bin_arg(vm, args, argc, 1, "hmac_sha256", 1);
    unsigned char mac[32];
    cosmic_hmac_sha256(key.data, key.len, msg.data, msg.len, mac);
    bin_release(&key);
    bin_release(&msg);
    Value v = bytes_new(mac, 32);
    cosmic_secure_zero(mac, sizeof mac);
    return v;
}
static Value bi_hmac_sha256_hex(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "hmac_sha256_hex expects 2 arguments");
    BinArg key = bin_arg(vm, args, argc, 0, "hmac_sha256_hex", 1);
    BinArg msg = bin_arg(vm, args, argc, 1, "hmac_sha256_hex", 1);
    unsigned char mac[32];
    cosmic_hmac_sha256(key.data, key.len, msg.data, msg.len, mac);
    bin_release(&key);
    bin_release(&msg);
    Value v = bytes_hex_text(vm, mac, 32);
    cosmic_secure_zero(mac, sizeof mac);
    return v;
}
static Value bi_hmac_sha256_verify(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "hmac_sha256_verify expects 3 arguments");
    BinArg key = bin_arg(vm, args, argc, 0, "hmac_sha256_verify", 1);
    BinArg msg = bin_arg(vm, args, argc, 1, "hmac_sha256_verify", 1);
    BinArg tag = bin_arg(vm, args, argc, 2, "hmac_sha256_verify", 0);
    unsigned char mac[32];
    cosmic_hmac_sha256(key.data, key.len, msg.data, msg.len, mac);
    int ok = 0;
    if (tag.len == 32) ok = cosmic_ct_equal(mac, tag.data, 32);
    cosmic_secure_zero(mac, sizeof mac);
    bin_release(&key);
    bin_release(&msg);
    bin_release(&tag);
    return v_int(ok);
}
static Value bi_hkdf_sha256(Vm *vm, Value *args, int argc) {
    if (argc != 4) vm_fail_or_warn(vm, "hkdf_sha256 expects 4 arguments");
    BinArg ikm = bin_arg(vm, args, argc, 0, "hkdf_sha256", 1);
    BinArg salt = bin_arg(vm, args, argc, 1, "hkdf_sha256", 1);
    BinArg info = bin_arg(vm, args, argc, 2, "hkdf_sha256", 1);
    int64_t outlen = arg_int(vm, args, argc, 3, "hkdf_sha256");
    if (outlen < 0 || outlen > 255 * 32) vm_fail_or_warn(vm, "hkdf_sha256 length out of range");
    unsigned char *out = (unsigned char *)xcalloc((size_t)(outlen ? outlen : 1), 1);
    if (outlen > 0 && cosmic_hkdf_sha256(ikm.data, ikm.len, salt.data, salt.len, info.data, info.len, out, (size_t)outlen) != 0) {
        free(out);
        vm_fail(vm, "hkdf_sha256 failed");
    }
    Value v = bytes_new(out, (size_t)outlen);
    cosmic_secure_zero(out, (size_t)outlen);
    free(out);
    bin_release(&ikm);
    bin_release(&salt);
    bin_release(&info);
    return v;
}
static Value bi_pbkdf2_sha256(Vm *vm, Value *args, int argc) {
    if (argc != 4) vm_fail_or_warn(vm, "pbkdf2_sha256 expects 4 arguments");
    BinArg pw = bin_arg(vm, args, argc, 0, "pbkdf2_sha256", 1);
    BinArg salt = bin_arg(vm, args, argc, 1, "pbkdf2_sha256", 1);
    int64_t iterations = arg_int(vm, args, argc, 2, "pbkdf2_sha256");
    int64_t dklen = arg_int(vm, args, argc, 3, "pbkdf2_sha256");
    if (iterations < 1 || iterations > 10000000) vm_fail_or_warn(vm, "pbkdf2_sha256 iterations out of range");
    if (dklen < 1 || dklen > 4096) vm_fail_or_warn(vm, "pbkdf2_sha256 dklen out of range");
    unsigned char out[4096];
    cosmic_pbkdf2_sha256(pw.data, pw.len, salt.data, salt.len, (uint32_t)iterations, out, (size_t)dklen);
    Value v = bytes_new(out, (size_t)dklen);
    cosmic_secure_zero(out, sizeof out);
    bin_release(&pw);
    bin_release(&salt);
    return v;
}
/* ---------- AEAD builtins (v13) ---------- */
enum { AEAD_CHACHA = 0, AEAD_XCHACHA = 1, AEAD_AES128 = 2, AEAD_AES256 = 3 };

static Value aead_encrypt_impl(Vm *vm, Value *args, int argc, const char *who, int kind) {
    if (argc != 4) vm_fail_or_warn(vm, "%s expects 4 arguments", who);
    BinArg key = bin_arg(vm, args, argc, 0, who, 0);
    BinArg nonce = bin_arg(vm, args, argc, 1, who, 0);
    BinArg aad = bin_arg(vm, args, argc, 2, who, 1);
    BinArg pt = bin_arg(vm, args, argc, 3, who, 0);
    size_t keylen = kind == AEAD_AES128 ? 16 : 32;
    size_t nlen = kind == AEAD_XCHACHA ? 24 : 12;
    if (key.len != keylen) { bin_release(&key); bin_release(&nonce); bin_release(&aad); bin_release(&pt);
        vm_fail_or_warn(vm, "%s expects a %d-byte key", who, (int)keylen); }
    if (nonce.len != nlen) { bin_release(&key); bin_release(&nonce); bin_release(&aad); bin_release(&pt);
        vm_fail_or_warn(vm, "%s expects a %d-byte nonce", who, (int)nlen); }
    size_t outlen = pt.len + 16;
    unsigned char *out = (unsigned char *)xcalloc(outlen, 1);
    int rc = 0;
    if (kind == AEAD_CHACHA) rc = cosmic_chacha20_poly1305_encrypt(key.data, nonce.data, aad.data, aad.len, pt.data, pt.len, out);
    else if (kind == AEAD_XCHACHA) rc = cosmic_xchacha20_poly1305_encrypt(key.data, nonce.data, aad.data, aad.len, pt.data, pt.len, out);
    else if (kind == AEAD_AES128) rc = cosmic_aes128_gcm_encrypt(key.data, nonce.data, aad.data, aad.len, pt.data, pt.len, out);
    else rc = cosmic_aes256_gcm_encrypt(key.data, nonce.data, aad.data, aad.len, pt.data, pt.len, out);
    bin_release(&key); bin_release(&nonce); bin_release(&aad); bin_release(&pt);
    if (rc != 0) { free(out); vm_fail(vm, "%s failed", who); }
    Value v = bytes_new(out, outlen);
    cosmic_secure_zero(out, outlen);
    free(out);
    return v;
}

static Value aead_decrypt_impl(Vm *vm, Value *args, int argc, const char *who, int kind) {
    if (argc != 4) vm_fail_or_warn(vm, "%s expects 4 arguments", who);
    BinArg key = bin_arg(vm, args, argc, 0, who, 0);
    BinArg nonce = bin_arg(vm, args, argc, 1, who, 0);
    BinArg aad = bin_arg(vm, args, argc, 2, who, 1);
    BinArg ct = bin_arg(vm, args, argc, 3, who, 0);
    size_t keylen = kind == AEAD_AES128 ? 16 : 32;
    size_t nlen = kind == AEAD_XCHACHA ? 24 : 12;
    if (key.len != keylen) { bin_release(&key); bin_release(&nonce); bin_release(&aad); bin_release(&ct);
        vm_fail_or_warn(vm, "%s expects a %d-byte key", who, (int)keylen); }
    if (nonce.len != nlen) { bin_release(&key); bin_release(&nonce); bin_release(&aad); bin_release(&ct);
        vm_fail_or_warn(vm, "%s expects a %d-byte nonce", who, (int)nlen); }
    if (ct.len < 16) { bin_release(&key); bin_release(&nonce); bin_release(&aad); bin_release(&ct);
        vm_fail_or_warn(vm, "%s ciphertext is truncated", who); }
    size_t ptlen = ct.len - 16;
    unsigned char *out = (unsigned char *)xcalloc(ptlen ? ptlen : 1, 1);
    int rc = 0;
    if (kind == AEAD_CHACHA) rc = cosmic_chacha20_poly1305_decrypt(key.data, nonce.data, aad.data, aad.len, ct.data, ct.len, out);
    else if (kind == AEAD_XCHACHA) rc = cosmic_xchacha20_poly1305_decrypt(key.data, nonce.data, aad.data, aad.len, ct.data, ct.len, out);
    else if (kind == AEAD_AES128) rc = cosmic_aes128_gcm_decrypt(key.data, nonce.data, aad.data, aad.len, ct.data, ct.len, out);
    else rc = cosmic_aes256_gcm_decrypt(key.data, nonce.data, aad.data, aad.len, ct.data, ct.len, out);
    bin_release(&key); bin_release(&nonce); bin_release(&aad); bin_release(&ct);
    if (rc != 0) {
        cosmic_secure_zero(out, ptlen);
        free(out);
        vm_fail(vm, "%s: authentication failed", who);
    }
    Value v = bytes_new(out, ptlen);
    cosmic_secure_zero(out, ptlen);
    free(out);
    return v;
}

static Value bi_chacha20_poly1305_encrypt(Vm *vm, Value *args, int argc) {
    return aead_encrypt_impl(vm, args, argc, "chacha20_poly1305_encrypt", AEAD_CHACHA);
}
static Value bi_chacha20_poly1305_decrypt(Vm *vm, Value *args, int argc) {
    return aead_decrypt_impl(vm, args, argc, "chacha20_poly1305_decrypt", AEAD_CHACHA);
}
static Value bi_xchacha20_poly1305_encrypt(Vm *vm, Value *args, int argc) {
    return aead_encrypt_impl(vm, args, argc, "xchacha20_poly1305_encrypt", AEAD_XCHACHA);
}
static Value bi_xchacha20_poly1305_decrypt(Vm *vm, Value *args, int argc) {
    return aead_decrypt_impl(vm, args, argc, "xchacha20_poly1305_decrypt", AEAD_XCHACHA);
}
static Value bi_aes128_gcm_encrypt(Vm *vm, Value *args, int argc) {
    return aead_encrypt_impl(vm, args, argc, "aes128_gcm_encrypt", AEAD_AES128);
}
static Value bi_aes128_gcm_decrypt(Vm *vm, Value *args, int argc) {
    return aead_decrypt_impl(vm, args, argc, "aes128_gcm_decrypt", AEAD_AES128);
}
static Value bi_aes256_gcm_encrypt(Vm *vm, Value *args, int argc) {
    return aead_encrypt_impl(vm, args, argc, "aes256_gcm_encrypt", AEAD_AES256);
}
static Value bi_aes256_gcm_decrypt(Vm *vm, Value *args, int argc) {
    return aead_decrypt_impl(vm, args, argc, "aes256_gcm_decrypt", AEAD_AES256);
}
/* ---------- curve25519 / scrypt builtins (v13) ---------- */
static Value bi_x25519(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "x25519 expects 2 arguments");
    BinArg scalar = bin_arg(vm, args, argc, 0, "x25519", 0);
    BinArg point = bin_arg(vm, args, argc, 1, "x25519", 0);
    if (scalar.len != 32) { bin_release(&scalar); bin_release(&point); vm_fail_or_warn(vm, "x25519 expects a 32-byte scalar"); }
    if (point.len != 32) { bin_release(&scalar); bin_release(&point); vm_fail_or_warn(vm, "x25519 expects a 32-byte u-coordinate"); }
    unsigned char out[32];
    cosmic_x25519(scalar.data, point.data, out);
    bin_release(&scalar);
    bin_release(&point);
    return bytes_new(out, 32);
}
static Value bi_x25519_base(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "x25519_base expects 1 argument");
    BinArg scalar = bin_arg(vm, args, argc, 0, "x25519_base", 0);
    if (scalar.len != 32) { bin_release(&scalar); vm_fail_or_warn(vm, "x25519_base expects a 32-byte scalar"); }
    unsigned char out[32];
    cosmic_x25519_base(scalar.data, out);
    bin_release(&scalar);
    return bytes_new(out, 32);
}
static Value bi_ed25519_public(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "ed25519_public expects 1 argument");
    BinArg seed = bin_arg(vm, args, argc, 0, "ed25519_public", 1);
    if (seed.len != 32) { bin_release(&seed); vm_fail_or_warn(vm, "ed25519_public expects a 32-byte seed"); }
    unsigned char out[32];
    cosmic_ed25519_public(seed.data, out);
    bin_release(&seed);
    return bytes_new(out, 32);
}
static Value bi_ed25519_sign(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "ed25519_sign expects 2 arguments");
    BinArg seed = bin_arg(vm, args, argc, 0, "ed25519_sign", 1);
    BinArg msg = bin_arg(vm, args, argc, 1, "ed25519_sign", 1);
    if (seed.len != 32) { bin_release(&seed); bin_release(&msg); vm_fail_or_warn(vm, "ed25519_sign expects a 32-byte seed"); }
    unsigned char sig[64];
    cosmic_ed25519_sign(seed.data, msg.data, msg.len, sig);
    bin_release(&seed);
    bin_release(&msg);
    return bytes_new(sig, 64);
}
static Value bi_ed25519_verify(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "ed25519_verify expects 3 arguments");
    BinArg pub = bin_arg(vm, args, argc, 0, "ed25519_verify", 1);
    BinArg msg = bin_arg(vm, args, argc, 1, "ed25519_verify", 1);
    BinArg sig = bin_arg(vm, args, argc, 2, "ed25519_verify", 0);
    if (pub.len != 32 || sig.len != 64) {
        bin_release(&pub); bin_release(&msg); bin_release(&sig);
        vm_fail_or_warn(vm, "ed25519_verify expects a 32-byte public key and a 64-byte signature");
    }
    int ok = cosmic_ed25519_verify(pub.data, msg.data, msg.len, sig.data);
    bin_release(&pub);
    bin_release(&msg);
    bin_release(&sig);
    return v_int(ok);
}
static Value bi_scrypt(Vm *vm, Value *args, int argc) {
    if (argc != 6) vm_fail_or_warn(vm, "scrypt expects 6 arguments");
    BinArg pw = bin_arg(vm, args, argc, 0, "scrypt", 1);
    BinArg salt = bin_arg(vm, args, argc, 1, "scrypt", 1);
    int64_t N = arg_int(vm, args, argc, 2, "scrypt");
    int64_t r = arg_int(vm, args, argc, 3, "scrypt");
    int64_t p = arg_int(vm, args, argc, 4, "scrypt");
    int64_t dklen = arg_int(vm, args, argc, 5, "scrypt");
    if (N < 2 || N > (1 << 20) || (N & (N - 1)) != 0 || r < 1 || r > (1 << 20) || p < 1 || p > (1 << 20) ||
        (uint64_t)r * (uint64_t)p >= (1ull << 30) || dklen < 1 || dklen > 4096) {
        bin_release(&pw); bin_release(&salt);
        vm_fail_or_warn(vm, "scrypt parameters out of range");
    }
    unsigned char *out = (unsigned char *)xcalloc((size_t)dklen, 1);
    int rc = cosmic_scrypt(pw.data, pw.len, salt.data, salt.len, (uint64_t)N, (uint32_t)r, (uint32_t)p, out, (size_t)dklen);
    bin_release(&pw);
    bin_release(&salt);
    if (rc != 0) { free(out); vm_fail(vm, "scrypt failed: invalid parameters or out of memory"); }
    Value v = bytes_new(out, (size_t)dklen);
    cosmic_secure_zero(out, (size_t)dklen);
    free(out);
    return v;
}
static Value bi_f64_bits(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "f64_bits expects 1 argument");
    double d = arg_num(vm, args, argc, 0, "f64_bits");
    int64_t bits = 0;
    memcpy(&bits, &d, 8);
    return v_int(bits);
}
static Value bi_bits_f64(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "bits_f64 expects 1 argument");
    int64_t bits = arg_int(vm, args, argc, 0, "bits_f64");
    double d = 0;
    memcpy(&d, &bits, 8);
    return v_float(d);
}

/* ============================================================
 * v13 generic APIs: encodings, bytes/text, fs, env/time, misc
 * ============================================================ */
static Value bi_base64_encode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base64_encode expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "base64_encode", 1);
    char *out = (char *)xcalloc(4 * ((d.len + 2) / 3) + 1, 1);
    cosmic_base64_encode(d.data, d.len, 0, 1, out);
    bin_release(&d);
    Value v = vm_text(vm, out);
    free(out);
    return v;
}
static Value bi_base64_decode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base64_decode expects 1 argument");
    if (args[0].tag != V_TEXT) vm_fail_or_warn(vm, "base64_decode expects a text argument");
    const char *s = args[0].u.s;
    size_t len = strlen(s);
    unsigned char *out = (unsigned char *)xcalloc(len / 4 * 3 + 3, 1);
    size_t outlen = 0;
    if (cosmic_base64_decode(s, len, 0, 1, out, &outlen) != 0) {
        free(out);
        vm_fail_or_warn(vm, "base64_decode: invalid base64 input");
    }
    Value v = bytes_new(out, outlen);
    free(out);
    return v;
}
static Value bi_base64url_encode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base64url_encode expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "base64url_encode", 1);
    char *out = (char *)xcalloc(4 * ((d.len + 2) / 3) + 1, 1);
    cosmic_base64_encode(d.data, d.len, 1, 0, out);
    bin_release(&d);
    Value v = vm_text(vm, out);
    free(out);
    return v;
}
static Value bi_base64url_decode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base64url_decode expects 1 argument");
    if (args[0].tag != V_TEXT) vm_fail_or_warn(vm, "base64url_decode expects a text argument");
    const char *s = args[0].u.s;
    size_t len = strlen(s);
    unsigned char *out = (unsigned char *)xcalloc(len / 4 * 3 + 3, 1);
    size_t outlen = 0;
    if (cosmic_base64_decode(s, len, 1, 0, out, &outlen) != 0) {
        free(out);
        vm_fail_or_warn(vm, "base64url_decode: invalid base64url input");
    }
    Value v = bytes_new(out, outlen);
    free(out);
    return v;
}
static Value bi_base32_encode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base32_encode expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "base32_encode", 1);
    char *out = (char *)xcalloc(8 * ((d.len + 4) / 5) + 1, 1);
    cosmic_base32_encode(d.data, d.len, out);
    bin_release(&d);
    Value v = vm_text(vm, out);
    free(out);
    return v;
}
static Value bi_base32_decode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base32_decode expects 1 argument");
    if (args[0].tag != V_TEXT) vm_fail_or_warn(vm, "base32_decode expects a text argument");
    const char *s = args[0].u.s;
    size_t len = strlen(s);
    unsigned char *out = (unsigned char *)xcalloc(len / 8 * 5 + 5, 1);
    size_t outlen = 0;
    if (cosmic_base32_decode(s, len, out, &outlen) != 0) {
        free(out);
        vm_fail_or_warn(vm, "base32_decode: invalid base32 input");
    }
    Value v = bytes_new(out, outlen);
    free(out);
    return v;
}
static Value bi_hex_encode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "hex_encode expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "hex_encode", 1);
    char *out = (char *)xcalloc(2 * d.len + 1, 1);
    cosmic_hex_encode(d.data, d.len, out);
    bin_release(&d);
    Value v = vm_text(vm, out);
    free(out);
    return v;
}
static Value bi_hex_decode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "hex_decode expects 1 argument");
    if (args[0].tag != V_TEXT) vm_fail_or_warn(vm, "hex_decode expects a text argument");
    const char *s = args[0].u.s;
    size_t len = strlen(s);
    unsigned char *out = (unsigned char *)xcalloc(len / 2 + 1, 1);
    size_t outlen = 0;
    if (cosmic_hex_decode(s, len, out, &outlen) != 0) {
        free(out);
        vm_fail_or_warn(vm, "hex_decode: invalid hexadecimal input");
    }
    Value v = bytes_new(out, outlen);
    free(out);
    return v;
}
static Value bi_bytes_concat(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_concat expects 2 arguments");
    BinArg a = bin_arg(vm, args, argc, 0, "bytes_concat", 1);
    BinArg b = bin_arg(vm, args, argc, 1, "bytes_concat", 1);
    size_t n = a.len + b.len;
    if (n > 256u * 1024u * 1024u) { bin_release(&a); bin_release(&b); vm_fail(vm, "bytes_concat result is too large"); }
    unsigned char *buf = (unsigned char *)xcalloc(n ? n : 1, 1);
    if (a.len) memcpy(buf, a.data, a.len);
    if (b.len) memcpy(buf + a.len, b.data, b.len);
    bin_release(&a);
    bin_release(&b);
    Value v = bytes_new(buf, n);
    free(buf);
    return v;
}
static Value bi_bytes_slice(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "bytes_slice expects 3 arguments");
    BinArg b = bin_arg(vm, args, argc, 0, "bytes_slice", 1);
    int64_t start = arg_int(vm, args, argc, 1, "bytes_slice");
    int64_t count = arg_int(vm, args, argc, 2, "bytes_slice");
    if (start < 0) start = 0;
    if ((uint64_t)start > b.len) start = (int64_t)b.len;
    if (count < 0) count = 0;
    size_t avail = b.len - (size_t)start;
    size_t take = (uint64_t)count > avail ? avail : (size_t)count;
    Value v = bytes_new(b.data + start, take);
    bin_release(&b);
    return v;
}
static Value bi_bytes_compare(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_compare expects 2 arguments");
    BinArg a = bin_arg(vm, args, argc, 0, "bytes_compare", 1);
    BinArg b = bin_arg(vm, args, argc, 1, "bytes_compare", 1);
    size_t n = a.len < b.len ? a.len : b.len;
    int c = cosmic_ct_compare(a.data, b.data, n);
    if (c == 0) c = a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
    bin_release(&a);
    bin_release(&b);
    return v_int(c);
}
static Value bi_bytes_copy(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "bytes_copy expects 1 argument");
    BinArg b = bin_arg(vm, args, argc, 0, "bytes_copy", 1);
    Value v = bytes_new(b.data, b.len);
    bin_release(&b);
    return v;
}
static Value bi_bytes_repeat(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_repeat expects 2 arguments");
    BinArg b = bin_arg(vm, args, argc, 0, "bytes_repeat", 1);
    int64_t n = arg_int(vm, args, argc, 1, "bytes_repeat");
    if (n < 0) { bin_release(&b); vm_fail_or_warn(vm, "bytes_repeat expects a non-negative repeat count"); }
    if ((uint64_t)n && b.len > (256u * 1024u * 1024u) / (uint64_t)n) {
        bin_release(&b);
        vm_fail(vm, "bytes_repeat result is too large");
    }
    size_t total = b.len * (size_t)n;
    unsigned char *buf = (unsigned char *)xcalloc(total ? total : 1, 1);
    for (size_t i = 0; i < (size_t)n; i++) if (b.len) memcpy(buf + i * b.len, b.data, b.len);
    bin_release(&b);
    Value v = bytes_new(buf, total);
    free(buf);
    return v;
}
static Value bi_mkdir(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "mkdir expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "mkdir");
    return v_int(mkdir_p(path) == 0 ? 1 : 0);
}
static Value bi_list_dir(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail(vm, "list_dir expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "list_dir");
    DirEntry *entries = NULL;
    size_t count = 0;
    if (list_dir(path, &entries, &count) != 0) vm_fail(vm, "list_dir: '%s' is not a directory", path);
    for (size_t i = 1; i < count; i++) {
        DirEntry key = entries[i];
        size_t j = i;
        while (j > 0 && strcmp(entries[j - 1].name, key.name) > 0) {
            entries[j] = entries[j - 1];
            j--;
        }
        entries[j] = key;
    }
    size_t total = 1;
    for (size_t i = 0; i < count; i++) total += strlen(entries[i].name) + 1;
    char *buf = (char *)xcalloc(total, 1);
    size_t pos = 0;
    for (size_t i = 0; i < count; i++) {
        if (i) buf[pos++] = '\n';
        size_t l = strlen(entries[i].name);
        memcpy(buf + pos, entries[i].name, l);
        pos += l;
    }
    free_dir_entries(entries, count);
    Value v = vm_text(vm, buf);
    free(buf);
    return v;
}
static Value bi_file_delete(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_delete expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "file_delete");
    if (!path_is_file(path)) return v_int(0);
    return v_int(remove(path) == 0 ? 1 : 0);
}
static Value bi_file_rename(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "file_rename expects 2 arguments");
    const char *oldp = arg_str(vm, args, argc, 0, "file_rename");
    const char *newp = arg_str(vm, args, argc, 1, "file_rename");
    return v_int(rename(oldp, newp) == 0 ? 1 : 0);
}
static Value bi_file_size(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_size expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "file_size");
    struct stat st;
    if (stat(path, &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) return v_int(-1);
    return v_int((int64_t)st.st_size);
}
static Value bi_getenv(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "getenv expects 1 argument");
    const char *name = arg_str(vm, args, argc, 0, "getenv");
    char *val = env_get(name);
    Value v = vm_text(vm, val ? val : "");
    free(val);
    return v;
}
static Value bi_cwd(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc; (void)vm;
    char *c = get_cwd();
    Value v = vm_text(vm, c ? c : ".");
    free(c);
    return v;
}
static Value bi_time_unix(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc; (void)vm;
    return v_int((int64_t)time(NULL));
}
static Value bi_monotonic_ms(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc; (void)vm;
#ifdef _WIN32
    return v_int((int64_t)GetTickCount64());
#elif defined(CLOCK_MONOTONIC)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return v_int((int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000));
    return v_int((int64_t)time(NULL) * 1000);
#else
    return v_int((int64_t)time(NULL) * 1000);
#endif
}
static Value bi_cpu_cycles(Vm *vm, Value *args, int argc) {
    (void)vm; (void)args; (void)argc;
#if defined(__x86_64__) || defined(_M_X64)
#ifdef _WIN32
    return v_int((int64_t)__rdtsc());
#else
    unsigned lo = 0, hi = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return v_int((int64_t)(((uint64_t)hi << 32) | lo));
#endif
#else
#ifdef _WIN32
    return v_int((int64_t)GetTickCount64() * 1000000LL);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return v_int((int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec);
#endif
#endif
}
static Value bi_clamp(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "clamp expects 3 arguments");
    if (args[0].tag == V_INT && args[1].tag == V_INT && args[2].tag == V_INT) {
        int64_t x = args[0].u.i, lo = args[1].u.i, hi = args[2].u.i;
        if (lo > hi) vm_fail_or_warn(vm, "clamp requires lo <= hi");
        if (x < lo) x = lo;
        if (x > hi) x = hi;
        return v_int(x);
    }
    double x = arg_num(vm, args, argc, 0, "clamp");
    double lo = arg_num(vm, args, argc, 1, "clamp");
    double hi = arg_num(vm, args, argc, 2, "clamp");
    if (lo > hi) vm_fail_or_warn(vm, "clamp requires lo <= hi");
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    return v_float(x);
}
static Value bi_gcd(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "gcd expects 2 arguments");
    int64_t a = arg_int(vm, args, argc, 0, "gcd");
    int64_t b = arg_int(vm, args, argc, 1, "gcd");
    uint64_t ua = a < 0 ? (uint64_t)0 - (uint64_t)a : (uint64_t)a;
    uint64_t ub = b < 0 ? (uint64_t)0 - (uint64_t)b : (uint64_t)b;
    while (ub != 0) {
        uint64_t t = ua % ub;
        ua = ub;
        ub = t;
    }
    return v_int((int64_t)ua);
}
static Value bi_crc32(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "crc32 expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "crc32", 1);
    uint32_t c = crc32_compute(d.data, d.len);
    bin_release(&d);
    return v_int((int64_t)c);
}
/* v14 M2: append src[off..off+len) to dst without a temporary copy (used by the arena). */
static Value bi_bytes_append_slice(Vm *vm, Value *args, int argc) {
    if (argc != 4) vm_fail_or_warn(vm, "bytes_append_slice expects 4 arguments");
    BytesVal *d = arg_bytes(vm, args, argc, 0, "bytes_append_slice");
    BinArg s = bin_arg(vm, args, argc, 1, "bytes_append_slice", 1);
    int64_t off = arg_int(vm, args, argc, 2, "bytes_append_slice");
    int64_t count = arg_int(vm, args, argc, 3, "bytes_append_slice");
    if (off < 0) off = 0;
    if ((uint64_t)off > s.len) off = (int64_t)s.len;
    if (count < 0) count = 0;
    size_t avail = s.len - (size_t)off;
    size_t take = (uint64_t)count > avail ? avail : (size_t)count;
    if (d->len + take > 256u * 1024u * 1024u) { bin_release(&s); vm_fail(vm, "bytes buffer is too large"); }
    if (take) {
        const unsigned char *src = s.data + (size_t)off;
        uintptr_t a = (uintptr_t)src, b = (uintptr_t)d->data;
        int alias = (s.owned == NULL && a >= b && a < b + d->len);
        size_t src_off = alias ? (size_t)(a - b) : 0;
        bytes_reserve(d, d->len + take);
        if (alias) src = d->data + src_off;
        memmove(d->data + d->len, src, take);
        d->len += take;
    }
    bin_release(&s);
    return args[0];
}

/* v14: append a bytes buffer to another bytes buffer in place (same limit as bytes_append). */
static Value bi_bytes_append_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_append_bytes expects 2 arguments");
    BytesVal *d = arg_bytes(vm, args, argc, 0, "bytes_append_bytes");
    BinArg s = bin_arg(vm, args, argc, 1, "bytes_append_bytes", 0);
    if (d->len + s.len > 256u * 1024u * 1024u) { bin_release(&s); vm_fail(vm, "bytes buffer is too large"); }
    if (s.len) {
        size_t src_len = s.len;
        const unsigned char *src = s.data;
        uintptr_t a = (uintptr_t)src, b = (uintptr_t)d->data;
        int alias = (s.owned == NULL && a >= b && a < b + d->len);
        size_t src_off = alias ? (size_t)(a - b) : 0;
        bytes_reserve(d, d->len + src_len);
        if (alias) src = d->data + src_off;
        memmove(d->data + d->len, src, src_len);
        d->len += src_len;
    }
    bin_release(&s);
    return args[0];
}
static Value bi_bytes_write_u32(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "bytes_write_u32 expects 3 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_write_u32");
    int64_t off = arg_int(vm, args, argc, 1, "bytes_write_u32");
    int64_t v = arg_int(vm, args, argc, 2, "bytes_write_u32");
    if (off < 0 || (uint64_t)off + 4 > b->len) vm_fail_or_warn(vm, "bytes_write_u32 offset out of range");
    uint32_t u = (uint32_t)((uint64_t)v & 0xFFFFFFFFULL);
    b->data[off] = (unsigned char)(u & 0xFF);
    b->data[off + 1] = (unsigned char)((u >> 8) & 0xFF);
    b->data[off + 2] = (unsigned char)((u >> 16) & 0xFF);
    b->data[off + 3] = (unsigned char)((u >> 24) & 0xFF);
    return args[0];
}
/* v14: diagnostics/stats output for the self-hosted compiler (stderr, one line). */
static Value bi_eprint(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "eprint expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "eprint");
    FILE *out = vm->errout ? vm->errout : stderr;
    fputs(s, out);
    fputc('\n', out);
    fflush(out);
    return v_none();
}
static Value bi_bytes_to_u32(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_to_u32 expects 2 arguments");
    BinArg b = bin_arg(vm, args, argc, 0, "bytes_to_u32", 1);
    int64_t off = arg_int(vm, args, argc, 1, "bytes_to_u32");
    if (off < 0 || (uint64_t)off + 4 > b.len) {
        bin_release(&b);
        vm_fail_or_warn(vm, "bytes_to_u32 offset out of range");
    }
    uint32_t u = (uint32_t)b.data[off] | ((uint32_t)b.data[off + 1] << 8) |
                 ((uint32_t)b.data[off + 2] << 16) | ((uint32_t)b.data[off + 3] << 24);
    bin_release(&b);
    return v_int((int64_t)(uint64_t)u);
}
static Value bi_u32_to_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "u32_to_bytes expects 1 argument");
    int64_t v = arg_int(vm, args, argc, 0, "u32_to_bytes");
    uint32_t u = (uint32_t)((uint64_t)v & 0xffffffffu);
    unsigned char b[4];
    b[0] = (unsigned char)u;
    b[1] = (unsigned char)(u >> 8);
    b[2] = (unsigned char)(u >> 16);
    b[3] = (unsigned char)(u >> 24);
    return bytes_new(b, 4);
}
static Value bi_bytes_to_u64(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_to_u64 expects 2 arguments");
    BinArg b = bin_arg(vm, args, argc, 0, "bytes_to_u64", 1);
    int64_t off = arg_int(vm, args, argc, 1, "bytes_to_u64");
    if (off < 0 || (uint64_t)off + 8 > b.len) {
        bin_release(&b);
        vm_fail_or_warn(vm, "bytes_to_u64 offset out of range");
    }
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u |= (uint64_t)b.data[off + i] << (8 * i);
    bin_release(&b);
    return v_int((int64_t)u);
}
static Value bi_u64_to_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "u64_to_bytes expects 1 argument");
    int64_t v = arg_int(vm, args, argc, 0, "u64_to_bytes");
    uint64_t u = (uint64_t)v;
    unsigned char b[8];
    for (int i = 0; i < 8; i++) b[i] = (unsigned char)(u >> (8 * i));
    return bytes_new(b, 8);
}

#include "v14_apis_common.inc"
#include "v14_apis_text_array.inc"
#include "v14_apis_math_bytes.inc"
#include "v14_apis_fs.inc"
#include "v14_apis_meta.inc"
#include "v14_apis_crypto.inc"
#include "v17_apis.inc"
#include "v22_apis_https.inc"

/* ============================================================
 * v16: lazy GC policy, tasks, channels, mutexes, atomics, await
 * ============================================================ */
static void v16_sleep_ms(int ms) {
    if (ms <= 0) return;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static Value bi_gc_lazy(Vm *vm, Value *args, int argc) {
    int on = argc > 0 ? (v_truthy(&args[0]) ? 1 : 0) : 1;
    vm->gc_lazy = on;
    return v_int(on);
}
static Value bi_gc_is_lazy(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(vm->gc_lazy ? 1 : 0); }
static Value bi_gc_collect(Vm *vm, Value *args, int argc) {
    (void)args;
    (void)argc;
    vm_gc_collect(vm);
    return v_none();
}
static Value bi_gc_pinned_count(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(vm_gc_pinned_total(vm)); }

static Value bi_await(Vm *vm, Value *args, int argc) {
    int64_t ms = arg_int(vm, args, argc, 0, "await");
    if (ms < 0) ms = 0;
    while (ms > 0) {
        if (vm->stop_requested) { vm->stopped = 1; return v_none(); }
        int slice = ms > 10 ? 10 : (int)ms;
        if (!vm->is_task_worker && d2d_is_open()) d2d_await_pump(slice);
        else v16_sleep_ms(slice);
        audio_poll();
        ms -= slice;
    }
    if (vm->stop_requested) vm->stopped = 1;
    return v_none();
}

static Value bi_task_start(Vm *vm, Value *args, int argc) {
    const char *fn = arg_str(vm, args, argc, 0, "task_start");
    int64_t id = task_api_start(vm, fn, argc > 1 ? args + 1 : NULL, argc > 1 ? argc - 1 : 0);
    return v_int(id);
}
static Value bi_task_wait(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "task_wait");
    int has_timeout = argc >= 2 && args[1].tag != V_NONE;
    int64_t timeout = has_timeout ? arg_int(vm, args, argc, 1, "task_wait") : 0;
    Value out = v_none();
    char err[512];
    int r = task_api_wait(vm, id, has_timeout, timeout, &out, err, sizeof(err));
    if (r == TASK_WAIT_TIMEOUT) return v_none();
    if (r == TASK_WAIT_UNKNOWN) vm_fail(vm, "unknown task handle");
    if (r == TASK_WAIT_FAILED) vm_fail(vm, "task failed: %s", err);
    return out;
}
static Value bi_task_status(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "task_status");
    switch (task_api_status(vm, id)) {
        case TASK_STATUS_RUNNING: return vm_text(vm, "running");
        case TASK_STATUS_DONE: return vm_text(vm, "done");
        case TASK_STATUS_ERROR: return vm_text(vm, "error");
        case TASK_STATUS_STOPPED: return vm_text(vm, "stopped");
        default: return vm_text(vm, "unknown");
    }
}
static Value bi_task_result(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "task_result");
    Value out = v_none();
    return task_api_result(vm, id, &out) ? out : v_none();
}
static Value bi_task_error(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "task_error");
    return vm_text(vm, task_api_error(vm, id));
}
static Value bi_task_cancel(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "task_cancel");
    task_api_cancel(vm, id);
    return v_none();
}
static Value bi_task_release(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "task_release");
    task_api_release(vm, id);
    return v_none();
}
static Value bi_task_count(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(task_api_count(vm)); }

static Value bi_chan_new(Vm *vm, Value *args, int argc) {
    int64_t cap = argc > 0 ? arg_int(vm, args, argc, 0, "chan_new") : 0;
    if (cap < 0 || cap > 4096) vm_fail_or_warn(vm, "chan_new capacity out of range");
    return v_int(chan_api_new(vm, (int)cap));
}
static Value bi_chan_send(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "chan_send");
    if (argc < 2) vm_fail_or_warn(vm, "chan_send expects more arguments");
    chan_api_send(vm, id, &args[1]);
    return v_none();
}
static Value bi_chan_recv(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "chan_recv");
    Value out = v_none();
    int got = chan_api_recv(vm, id, &out);
    return got ? out : v_none();
}
static Value bi_chan_try_recv(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "chan_try_recv");
    Value out = v_none();
    int got = chan_api_try_recv(vm, id, &out);
    return got ? out : v_none();
}
static Value bi_chan_close(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "chan_close");
    chan_api_close(vm, id);
    return v_none();
}
static Value bi_chan_len(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "chan_len");
    return v_int(chan_api_len(vm, id));
}
static Value bi_chan_free(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "chan_free");
    chan_api_free(vm, id);
    return v_none();
}

static Value bi_mutex_new(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(mutex_api_new(vm)); }
static Value bi_mutex_lock(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "mutex_lock");
    mutex_api_lock(vm, id);
    return v_none();
}
static Value bi_mutex_try_lock(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "mutex_try_lock");
    return v_int(mutex_api_try_lock(vm, id));
}
static Value bi_mutex_unlock(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "mutex_unlock");
    mutex_api_unlock(vm, id);
    return v_none();
}
static Value bi_mutex_free(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "mutex_free");
    mutex_api_free(vm, id);
    return v_none();
}

static Value bi_atomic_new(Vm *vm, Value *args, int argc) {
    int64_t init = argc > 0 ? arg_int(vm, args, argc, 0, "atomic_new") : 0;
    return v_int(atomic_api_new(vm, init));
}
static Value bi_atomic_get(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "atomic_get");
    return v_int(atomic_api_get(vm, id));
}
static Value bi_atomic_set(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "atomic_set");
    int64_t v = arg_int(vm, args, argc, 1, "atomic_set");
    atomic_api_set(vm, id, v);
    return v_none();
}
static Value bi_atomic_add(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "atomic_add");
    int64_t d = arg_int(vm, args, argc, 1, "atomic_add");
    return v_int(atomic_api_add(vm, id, d));
}
static Value bi_atomic_cas(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "atomic_cas");
    int64_t expected = arg_int(vm, args, argc, 1, "atomic_cas");
    int64_t desired = arg_int(vm, args, argc, 2, "atomic_cas");
    return v_int(atomic_api_cas(vm, id, expected, desired));
}
static Value bi_atomic_free(Vm *vm, Value *args, int argc) {
    int64_t id = arg_int(vm, args, argc, 0, "atomic_free");
    atomic_api_free(vm, id);
    return v_none();
}
static Value bi_atomic_exchange(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "atomic_exchange expects 2 arguments");
    int64_t id = arg_int(vm, args, argc, 0, "atomic_exchange");
    int64_t v = arg_int(vm, args, argc, 1, "atomic_exchange");
    int64_t old = atomic_api_get(vm, id);
    atomic_api_set(vm, id, v);
    return v_int(old);
}
static Value bi_atomic_sub(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "atomic_sub expects 2 arguments");
    int64_t id = arg_int(vm, args, argc, 0, "atomic_sub");
    int64_t d = arg_int(vm, args, argc, 1, "atomic_sub");
    return v_int(atomic_api_add(vm, id, -d));
}
static Value bi_task_is_done(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "task_is_done expects 1 argument");
    int64_t id = arg_int(vm, args, argc, 0, "task_is_done");
    int st = task_api_status(vm, id);
    return v_int(st == TASK_STATUS_DONE || st == TASK_STATUS_ERROR || st == TASK_STATUS_STOPPED);
}
static Value bi_chan_is_closed(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "chan_is_closed expects 1 argument");
    int64_t id = arg_int(vm, args, argc, 0, "chan_is_closed");
    /* channel len goes negative/closed tracked in task.c? expose via try_recv semantics not public; approximate via api */
    return v_int(chan_api_is_closed(vm, id));
}
static Value bi_mutex_is_locked(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "mutex_is_locked expects 1 argument");
    int64_t id = arg_int(vm, args, argc, 0, "mutex_is_locked");
    return v_int(mutex_api_is_locked(vm, id));
}

/* ============================================================
 * v16: Direct2D / DirectWrite / WIC / audio wrappers
 * ============================================================ */
static float arg_f(Vm *vm, Value *args, int argc, int i, const char *who) {
    return (float)arg_num(vm, args, argc, i, who);
}
static uint32_t arg_color(Vm *vm, Value *args, int argc, int i, const char *who) {
    return (uint32_t)(uint64_t)arg_int(vm, args, argc, i, who);
}
static void d2d_guard(Vm *vm) {
    if (vm->is_task_worker) vm_fail(vm, "Direct2D is only available on the main thread");
}
static void audio_guard(Vm *vm) {
    if (vm->is_task_worker) vm_fail(vm, "Audio is only available on the main thread");
}
static const char *opt_font(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc || args[i].tag == V_NONE) return NULL;
    return arg_str(vm, args, argc, i, who);
}

static Value bi_d2d_rgb(Vm *vm, Value *args, int argc) {
    int64_t r = arg_int(vm, args, argc, 0, "d2d_rgb"), g = arg_int(vm, args, argc, 1, "d2d_rgb"), b = arg_int(vm, args, argc, 2, "d2d_rgb");
    r = r < 0 ? 0 : (r > 255 ? 255 : r); g = g < 0 ? 0 : (g > 255 ? 255 : g); b = b < 0 ? 0 : (b > 255 ? 255 : b);
    return v_int((int64_t)(0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b));
}
static Value bi_d2d_rgba(Vm *vm, Value *args, int argc) {
    int64_t r = arg_int(vm, args, argc, 0, "d2d_rgba"), g = arg_int(vm, args, argc, 1, "d2d_rgba");
    int64_t b = arg_int(vm, args, argc, 2, "d2d_rgba"), a = arg_int(vm, args, argc, 3, "d2d_rgba");
    r = r < 0 ? 0 : (r > 255 ? 255 : r); g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b); a = a < 0 ? 0 : (a > 255 ? 255 : a);
    return v_int((int64_t)(((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b));
}
static Value bi_d2d_open(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    const char *title = arg_str(vm, args, argc, 0, "d2d_open");
    int w = (int)arg_int(vm, args, argc, 1, "d2d_open"), h = (int)arg_int(vm, args, argc, 2, "d2d_open");
    if (!d2d_open(title, w, h)) vm_fail(vm, "d2d_open failed: %s", d2d_last_error());
    return v_int(1);
}
static Value bi_d2d_open_offscreen(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    int w = (int)arg_int(vm, args, argc, 0, "d2d_open_offscreen"), h = (int)arg_int(vm, args, argc, 1, "d2d_open_offscreen");
    if (!d2d_open_offscreen(w, h)) vm_fail(vm, "d2d_open_offscreen failed: %s", d2d_last_error());
    return v_int(1);
}
static Value bi_d2d_close(Vm *vm, Value *args, int argc) { (void)args; (void)argc; d2d_guard(vm); d2d_close(); audio_close(); return v_none(); }
static Value bi_d2d_is_open(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(d2d_is_open()); }
static Value bi_d2d_is_window(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(d2d_is_window()); }
static Value bi_d2d_should_close(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(d2d_should_close()); }
static Value bi_d2d_resize(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    int w = (int)arg_int(vm, args, argc, 0, "d2d_resize"), h = (int)arg_int(vm, args, argc, 1, "d2d_resize");
    return v_int(d2d_resize(w, h));
}
static Value bi_d2d_fullscreen(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    return v_int(d2d_fullscreen(v_truthy(&args[0])));
}
static Value bi_d2d_set_title(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_set_title(arg_str(vm, args, argc, 0, "d2d_set_title"));
    return v_none();
}
static Value bi_d2d_present(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc; d2d_guard(vm);
    int ok = d2d_present();
    audio_poll();
    return v_int(ok);
}
static Value bi_d2d_clear(Vm *vm, Value *args, int argc) { d2d_guard(vm); d2d_clear(arg_color(vm, args, argc, 0, "d2d_clear")); return v_none(); }
static Value bi_d2d_fill_rect(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_fill_rect(arg_f(vm, args, argc, 0, "d2d_fill_rect"), arg_f(vm, args, argc, 1, "d2d_fill_rect"),
                  arg_f(vm, args, argc, 2, "d2d_fill_rect"), arg_f(vm, args, argc, 3, "d2d_fill_rect"),
                  arg_color(vm, args, argc, 4, "d2d_fill_rect"));
    return v_none();
}
static Value bi_d2d_draw_rect(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_draw_rect(arg_f(vm, args, argc, 0, "d2d_draw_rect"), arg_f(vm, args, argc, 1, "d2d_draw_rect"),
                  arg_f(vm, args, argc, 2, "d2d_draw_rect"), arg_f(vm, args, argc, 3, "d2d_draw_rect"),
                  arg_color(vm, args, argc, 4, "d2d_draw_rect"), arg_f(vm, args, argc, 5, "d2d_draw_rect"));
    return v_none();
}
static Value bi_d2d_fill_round_rect(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_fill_round_rect(arg_f(vm, args, argc, 0, "d2d_fill_round_rect"), arg_f(vm, args, argc, 1, "d2d_fill_round_rect"),
                        arg_f(vm, args, argc, 2, "d2d_fill_round_rect"), arg_f(vm, args, argc, 3, "d2d_fill_round_rect"),
                        arg_f(vm, args, argc, 4, "d2d_fill_round_rect"), arg_color(vm, args, argc, 5, "d2d_fill_round_rect"));
    return v_none();
}
static Value bi_d2d_fill_rect_gradient(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_fill_rect_gradient(arg_f(vm, args, argc, 0, "d2d_fill_rect_gradient"), arg_f(vm, args, argc, 1, "d2d_fill_rect_gradient"),
                           arg_f(vm, args, argc, 2, "d2d_fill_rect_gradient"), arg_f(vm, args, argc, 3, "d2d_fill_rect_gradient"),
                           arg_color(vm, args, argc, 4, "d2d_fill_rect_gradient"), arg_color(vm, args, argc, 5, "d2d_fill_rect_gradient"),
                           v_truthy(&args[6]));
    return v_none();
}
static Value bi_d2d_line(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_line(arg_f(vm, args, argc, 0, "d2d_line"), arg_f(vm, args, argc, 1, "d2d_line"),
             arg_f(vm, args, argc, 2, "d2d_line"), arg_f(vm, args, argc, 3, "d2d_line"),
             arg_color(vm, args, argc, 4, "d2d_line"), arg_f(vm, args, argc, 5, "d2d_line"));
    return v_none();
}
static Value bi_d2d_fill_circle(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_fill_circle(arg_f(vm, args, argc, 0, "d2d_fill_circle"), arg_f(vm, args, argc, 1, "d2d_fill_circle"),
                    arg_f(vm, args, argc, 2, "d2d_fill_circle"), arg_color(vm, args, argc, 3, "d2d_fill_circle"));
    return v_none();
}
static Value bi_d2d_stroke_circle(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_stroke_circle(arg_f(vm, args, argc, 0, "d2d_stroke_circle"), arg_f(vm, args, argc, 1, "d2d_stroke_circle"),
                      arg_f(vm, args, argc, 2, "d2d_stroke_circle"), arg_color(vm, args, argc, 3, "d2d_stroke_circle"),
                      arg_f(vm, args, argc, 4, "d2d_stroke_circle"));
    return v_none();
}
static Value bi_d2d_push_clip(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_push_clip(arg_f(vm, args, argc, 0, "d2d_push_clip"), arg_f(vm, args, argc, 1, "d2d_push_clip"),
                  arg_f(vm, args, argc, 2, "d2d_push_clip"), arg_f(vm, args, argc, 3, "d2d_push_clip"));
    return v_none();
}
static Value bi_d2d_pop_clip(Vm *vm, Value *args, int argc) { (void)args; (void)argc; d2d_guard(vm); d2d_pop_clip(); return v_none(); }
static Value bi_d2d_push_transform(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_push_transform(arg_f(vm, args, argc, 0, "d2d_push_transform"), arg_f(vm, args, argc, 1, "d2d_push_transform"),
                       arg_f(vm, args, argc, 2, "d2d_push_transform"), arg_f(vm, args, argc, 3, "d2d_push_transform"));
    return v_none();
}
static Value bi_d2d_pop_transform(Vm *vm, Value *args, int argc) { (void)args; (void)argc; d2d_guard(vm); d2d_pop_transform(); return v_none(); }
static Value bi_d2d_image_load(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    return v_int(d2d_image_load(arg_str(vm, args, argc, 0, "d2d_image_load")));
}
static Value bi_d2d_image_load_bytes(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    BinArg b = bin_arg(vm, args, argc, 0, "d2d_image_load_bytes", 1);
    int handle = d2d_image_load_bytes(b.data, b.len);
    bin_release(&b);
    return v_int(handle);
}
static Value bi_d2d_image_free(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_image_free((int)arg_int(vm, args, argc, 0, "d2d_image_free"));
    return v_none();
}
static Value bi_d2d_image_width(Vm *vm, Value *args, int argc) { return v_int(d2d_image_width((int)arg_int(vm, args, argc, 0, "d2d_image_width"))); }
static Value bi_d2d_image_height(Vm *vm, Value *args, int argc) { return v_int(d2d_image_height((int)arg_int(vm, args, argc, 0, "d2d_image_height"))); }
static Value bi_d2d_draw_image(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    int handle = (int)arg_int(vm, args, argc, 0, "d2d_draw_image");
    float alpha = argc > 5 ? arg_f(vm, args, argc, 5, "d2d_draw_image") : 255.0f;
    d2d_draw_image(handle, arg_f(vm, args, argc, 1, "d2d_draw_image"), arg_f(vm, args, argc, 2, "d2d_draw_image"),
                   arg_f(vm, args, argc, 3, "d2d_draw_image"), arg_f(vm, args, argc, 4, "d2d_draw_image"), alpha / 255.0f);
    return v_none();
}
static Value bi_d2d_draw_image_region(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    int handle = (int)arg_int(vm, args, argc, 0, "d2d_draw_image_region");
    float alpha = argc > 9 ? arg_f(vm, args, argc, 9, "d2d_draw_image_region") : 255.0f;
    d2d_draw_image_region(handle, arg_f(vm, args, argc, 1, "d2d_draw_image_region"), arg_f(vm, args, argc, 2, "d2d_draw_image_region"),
                          arg_f(vm, args, argc, 3, "d2d_draw_image_region"), arg_f(vm, args, argc, 4, "d2d_draw_image_region"),
                          arg_f(vm, args, argc, 5, "d2d_draw_image_region"), arg_f(vm, args, argc, 6, "d2d_draw_image_region"),
                          arg_f(vm, args, argc, 7, "d2d_draw_image_region"), arg_f(vm, args, argc, 8, "d2d_draw_image_region"),
                          alpha / 255.0f);
    return v_none();
}
static Value bi_d2d_text(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_text(arg_str(vm, args, argc, 0, "d2d_text"), arg_f(vm, args, argc, 1, "d2d_text"), arg_f(vm, args, argc, 2, "d2d_text"),
             arg_f(vm, args, argc, 3, "d2d_text"), arg_color(vm, args, argc, 4, "d2d_text"), opt_font(vm, args, argc, 5, "d2d_text"));
    return v_none();
}
static Value bi_d2d_text_wrapped(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_text_wrapped(arg_str(vm, args, argc, 0, "d2d_text_wrapped"), arg_f(vm, args, argc, 1, "d2d_text_wrapped"),
                     arg_f(vm, args, argc, 2, "d2d_text_wrapped"), arg_f(vm, args, argc, 3, "d2d_text_wrapped"),
                     arg_f(vm, args, argc, 4, "d2d_text_wrapped"), arg_f(vm, args, argc, 5, "d2d_text_wrapped"),
                     arg_color(vm, args, argc, 6, "d2d_text_wrapped"), opt_font(vm, args, argc, 7, "d2d_text_wrapped"));
    return v_none();
}
static Value bi_d2d_text_width(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    return v_float(d2d_text_width(arg_str(vm, args, argc, 0, "d2d_text_width"), arg_f(vm, args, argc, 1, "d2d_text_width"),
                                  opt_font(vm, args, argc, 2, "d2d_text_width")));
}
static Value bi_d2d_text_height(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    return v_float(d2d_text_height(arg_str(vm, args, argc, 0, "d2d_text_height"), arg_f(vm, args, argc, 1, "d2d_text_height"),
                                   arg_f(vm, args, argc, 2, "d2d_text_height"), opt_font(vm, args, argc, 3, "d2d_text_height")));
}
static Value bi_d2d_text_align(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    d2d_text_align((int)arg_int(vm, args, argc, 0, "d2d_text_align"));
    return v_none();
}
static Value bi_d2d_mouse_x(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_float(d2d_mouse_x()); }
static Value bi_d2d_mouse_y(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_float(d2d_mouse_y()); }
static Value bi_d2d_mouse_wheel(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(d2d_mouse_wheel()); }
static Value bi_d2d_mouse_down(Vm *vm, Value *args, int argc) { return v_int(d2d_mouse_down((int)arg_int(vm, args, argc, 0, "d2d_mouse_down"))); }
static Value bi_d2d_mouse_clicked(Vm *vm, Value *args, int argc) { return v_int(d2d_mouse_clicked((int)arg_int(vm, args, argc, 0, "d2d_mouse_clicked"))); }
static Value bi_d2d_key_down(Vm *vm, Value *args, int argc) { return v_int(d2d_key_down((int)arg_int(vm, args, argc, 0, "d2d_key_down"))); }
static Value bi_d2d_key_pressed(Vm *vm, Value *args, int argc) { return v_int(d2d_key_pressed((int)arg_int(vm, args, argc, 0, "d2d_key_pressed"))); }
static Value bi_d2d_time(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_float(d2d_time()); }
static Value bi_d2d_dt(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_float(d2d_dt()); }
static Value bi_d2d_fps(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_float(d2d_fps()); }
static Value bi_d2d_frame_count(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return v_int(d2d_frame_count()); }
static Value bi_d2d_screenshot(Vm *vm, Value *args, int argc) {
    d2d_guard(vm);
    return v_int(d2d_screenshot(arg_str(vm, args, argc, 0, "d2d_screenshot")));
}
static Value bi_d2d_last_error(Vm *vm, Value *args, int argc) { (void)vm; (void)args; (void)argc; return vm_text(vm, d2d_last_error()); }

static Value bi_audio_bgm(Vm *vm, Value *args, int argc) {
    audio_guard(vm);
    const char *p = arg_str(vm, args, argc, 0, "audio_bgm");
    int vol = argc > 1 ? (int)arg_int(vm, args, argc, 1, "audio_bgm") : 100;
    return v_int(audio_bgm(p, vol));
}
static Value bi_audio_bgm_stop(Vm *vm, Value *args, int argc) { (void)args; (void)argc; audio_guard(vm); audio_bgm_stop(); return v_none(); }
static Value bi_audio_se(Vm *vm, Value *args, int argc) {
    audio_guard(vm);
    const char *p = arg_str(vm, args, argc, 0, "audio_se");
    int vol = argc > 1 ? (int)arg_int(vm, args, argc, 1, "audio_se") : 100;
    return v_int(audio_se(p, vol));
}
static Value bi_audio_stop_all(Vm *vm, Value *args, int argc) { (void)args; (void)argc; audio_guard(vm); audio_stop_all(); return v_none(); }
static Value bi_audio_set_volume(Vm *vm, Value *args, int argc) {
    audio_guard(vm);
    return v_int(audio_set_volume((int)arg_int(vm, args, argc, 0, "audio_set_volume")));
}
static Value bi_audio_master_volume(Vm *vm, Value *args, int argc) {
    audio_guard(vm);
    return v_int(audio_master_volume((int)arg_int(vm, args, argc, 0, "audio_master_volume")));
}
static Value bi_audio_last_error(Vm *vm, Value *args, int argc) { (void)vm; (void)args; (void)argc; return vm_text(vm, audio_last_error()); }

#include "v23_6_apis_gl.inc"

/* ============================================================
 * Registry
 * ============================================================ */
static const Builtin BUILTINS[] = {
    {"__cbc2_types", bi_cbc2_types}, {"abs", bi_abs}, {"acos", bi_acos}, {"acosh", bi_acosh}, {"adler32", bi_adler32},
    {"aes128_gcm_decrypt", bi_aes128_gcm_decrypt}, {"aes128_gcm_encrypt", bi_aes128_gcm_encrypt}, {"aes256_gcm_decrypt", bi_aes256_gcm_decrypt}, {"aes256_gcm_encrypt", bi_aes256_gcm_encrypt},
    {"append_bytes", bi_append_bytes}, {"append_text", bi_append_text}, {"arch_name", bi_arch_name}, {"args_at", bi_args_at},
    {"args_count", bi_args_count}, {"array_at", bi_array_at}, {"array_concat", bi_array_concat}, {"array_contains", bi_array_contains},
    {"array_copy", bi_array_copy}, {"array_count", bi_array_count}, {"array_enumerate", bi_array_enumerate}, {"array_fill", bi_array_fill},
    {"array_first", bi_array_first}, {"array_flatten", bi_array_flatten}, {"array_index_of", bi_array_index_of}, {"array_insert", bi_array_insert},
    {"array_last", bi_array_last}, {"array_len", bi_array_len}, {"array_max_index", bi_array_max_index}, {"array_min_index", bi_array_min_index},
    {"array_pop", bi_array_pop}, {"array_product", bi_array_product}, {"array_push", bi_array_push}, {"array_range", bi_array_range},
    {"array_remove", bi_array_remove}, {"array_rotate", bi_array_rotate}, {"array_rotate_left", bi_array_rotate_left}, {"array_rotate_right", bi_array_rotate_right},
    {"array_set", bi_array_set}, {"array_shuffle", bi_array_shuffle}, {"array_slice", bi_array_slice}, {"array_sum", bi_array_sum},
    {"array_unique", bi_array_unique}, {"array_zip", bi_array_zip}, {"asin", bi_asin}, {"asinh", bi_asinh},
    {"atan", bi_atan}, {"atan2", bi_atan2}, {"atanh", bi_atanh}, {"atomic_add", bi_atomic_add},
    {"atomic_cas", bi_atomic_cas}, {"atomic_exchange", bi_atomic_exchange}, {"atomic_free", bi_atomic_free}, {"atomic_get", bi_atomic_get},
    {"atomic_new", bi_atomic_new}, {"atomic_set", bi_atomic_set}, {"atomic_sub", bi_atomic_sub}, {"audio_bgm", bi_audio_bgm},
    {"audio_bgm_stop", bi_audio_bgm_stop}, {"audio_last_error", bi_audio_last_error}, {"audio_master_volume", bi_audio_master_volume}, {"audio_se", bi_audio_se},
    {"audio_set_volume", bi_audio_set_volume}, {"audio_stop_all", bi_audio_stop_all}, {"await", bi_await}, {"base32_decode", bi_base32_decode},
    {"base32_encode", bi_base32_encode}, {"base64_decode", bi_base64_decode}, {"base64_encode", bi_base64_encode}, {"base64url_decode", bi_base64url_decode},
    {"base64url_encode", bi_base64url_encode}, {"base85_decode", bi_base85_decode}, {"base85_encode", bi_base85_encode}, {"beta", bi_beta},
    {"bits_f32", bi_bits_f32}, {"bits_f64", bi_bits_f64}, {"blas_dot", bi_dot}, {"bytes_alloc", bi_bytes_alloc},
    {"bytes_append", bi_bytes_append}, {"bytes_append_bytes", bi_bytes_append_bytes}, {"bytes_append_slice", bi_bytes_append_slice}, {"bytes_append_u32", bi_bytes_append_u32},
    {"bytes_append_u64", bi_bytes_append_u64}, {"bytes_compare", bi_bytes_compare}, {"bytes_concat", bi_bytes_concat}, {"bytes_contains", bi_bytes_contains},
    {"bytes_copy", bi_bytes_copy}, {"bytes_ends_with", bi_bytes_ends_with}, {"bytes_fill", bi_bytes_fill}, {"bytes_find", bi_bytes_find},
    {"bytes_from_str", bi_bytes_from_str}, {"bytes_get", bi_bytes_get}, {"bytes_index_of", bi_bytes_index_of}, {"bytes_len", bi_bytes_len},
    {"bytes_repeat", bi_bytes_repeat}, {"bytes_resize", bi_bytes_resize}, {"bytes_reverse", bi_bytes_reverse}, {"bytes_set", bi_bytes_set},
    {"bytes_slice", bi_bytes_slice}, {"bytes_starts_with", bi_bytes_starts_with}, {"bytes_to_u32", bi_bytes_to_u32}, {"bytes_to_u64", bi_bytes_to_u64},
    {"bytes_u16", bi_bytes_u16}, {"bytes_write_u16", bi_bytes_write_u16}, {"bytes_write_u32", bi_bytes_write_u32}, {"bytes_write_u64", bi_bytes_write_u64},
    {"bytes_xor", bi_bytes_xor}, {"cabs", bi_cabs}, {"capitalize", bi_capitalize}, {"cbrt", bi_cbrt},
    {"ceil", bi_ceil}, {"chacha20_poly1305_decrypt", bi_chacha20_poly1305_decrypt}, {"chacha20_poly1305_encrypt", bi_chacha20_poly1305_encrypt}, {"chan_close", bi_chan_close},
    {"chan_free", bi_chan_free}, {"chan_is_closed", bi_chan_is_closed}, {"chan_len", bi_chan_len}, {"chan_new", bi_chan_new},
    {"chan_recv", bi_chan_recv}, {"chan_send", bi_chan_send}, {"chan_try_recv", bi_chan_try_recv}, {"char_at", bi_char_at},
    {"chr", bi_chr}, {"clamp", bi_clamp}, {"comb", bi_comb}, {"complex", bi_complex},
    {"conj", bi_conj}, {"contains_text", bi_contains_text}, {"copy_file", bi_copy_file}, {"correlation", bi_correlation},
    {"cos", bi_cos}, {"cosh", bi_cosh}, {"count_text", bi_count_text}, {"cpu_caps", bi_cpu_caps_mask},
    {"cpu_cycles", bi_cpu_cycles}, {"cpu_tier", bi_cpu_tier}, {"cpu_tier_level", bi_cpu_tier_level},
    {"crc32", bi_crc32}, {"ct_compare_bytes", bi_ct_compare_bytes}, {"ct_equal_bytes", bi_ct_equal_bytes}, {"ct_equal_text", bi_ct_equal_text},
    {"ct_select", bi_ct_select}, {"cwd", bi_cwd}, {"d2d_clear", bi_d2d_clear}, {"d2d_close", bi_d2d_close},
    {"d2d_draw_image", bi_d2d_draw_image}, {"d2d_draw_image_region", bi_d2d_draw_image_region}, {"d2d_draw_rect", bi_d2d_draw_rect}, {"d2d_dt", bi_d2d_dt},
    {"d2d_fill_circle", bi_d2d_fill_circle}, {"d2d_fill_rect", bi_d2d_fill_rect}, {"d2d_fill_rect_gradient", bi_d2d_fill_rect_gradient}, {"d2d_fill_round_rect", bi_d2d_fill_round_rect},
    {"d2d_fps", bi_d2d_fps}, {"d2d_frame_count", bi_d2d_frame_count}, {"d2d_fullscreen", bi_d2d_fullscreen}, {"d2d_image_free", bi_d2d_image_free},
    {"d2d_image_height", bi_d2d_image_height}, {"d2d_image_load", bi_d2d_image_load}, {"d2d_image_load_bytes", bi_d2d_image_load_bytes}, {"d2d_image_width", bi_d2d_image_width},
    {"d2d_is_open", bi_d2d_is_open}, {"d2d_is_window", bi_d2d_is_window}, {"d2d_key_down", bi_d2d_key_down}, {"d2d_key_pressed", bi_d2d_key_pressed},
    {"d2d_last_error", bi_d2d_last_error}, {"d2d_line", bi_d2d_line}, {"d2d_mouse_clicked", bi_d2d_mouse_clicked}, {"d2d_mouse_down", bi_d2d_mouse_down},
    {"d2d_mouse_wheel", bi_d2d_mouse_wheel}, {"d2d_mouse_x", bi_d2d_mouse_x}, {"d2d_mouse_y", bi_d2d_mouse_y}, {"d2d_open", bi_d2d_open},
    {"d2d_open_offscreen", bi_d2d_open_offscreen}, {"d2d_pop_clip", bi_d2d_pop_clip}, {"d2d_pop_transform", bi_d2d_pop_transform}, {"d2d_present", bi_d2d_present},
    {"d2d_push_clip", bi_d2d_push_clip}, {"d2d_push_transform", bi_d2d_push_transform}, {"d2d_resize", bi_d2d_resize}, {"d2d_rgb", bi_d2d_rgb},
    {"d2d_rgba", bi_d2d_rgba}, {"d2d_screenshot", bi_d2d_screenshot}, {"d2d_set_title", bi_d2d_set_title}, {"d2d_should_close", bi_d2d_should_close},
    {"d2d_stroke_circle", bi_d2d_stroke_circle}, {"d2d_text", bi_d2d_text}, {"d2d_text_align", bi_d2d_text_align}, {"d2d_text_height", bi_d2d_text_height},
    {"d2d_text_width", bi_d2d_text_width}, {"d2d_text_wrapped", bi_d2d_text_wrapped}, {"d2d_time", bi_d2d_time}, {"degrees", bi_degrees},
    {"dot", bi_dot}, {"e_digits", bi_e_digits}, {"e_str", bi_e_str}, {"ed25519_public", bi_ed25519_public},
    {"ed25519_sign", bi_ed25519_sign}, {"ed25519_verify", bi_ed25519_verify}, {"ends_with", bi_ends_with}, {"eprint", bi_eprint},
    {"equals_ci", bi_equals_ci}, {"erf", bi_erf}, {"erfc", bi_erfc}, {"err_count", bi_err_count},
    {"exp", bi_exp}, {"exp2", bi_exp2}, {"expm1", bi_expm1}, {"f32_bits", bi_f32_bits},
    {"f32_round", bi_f32_round}, {"f64_bits", bi_f64_bits}, {"factorial", bi_factorial}, {"field", bi_field},
    {"file_append_line", bi_file_append_line}, {"file_delete", bi_file_delete}, {"file_exists", bi_file_exists}, {"file_is_dir", bi_file_is_dir},
    {"file_is_file", bi_file_is_file}, {"file_mtime", bi_file_mtime}, {"file_rename", bi_file_rename}, {"file_sha256", bi_file_sha256},
    {"file_sha512", bi_file_sha512}, {"file_size", bi_file_size},
    {"find", bi_find}, {"floor", bi_floor}, {"fma", bi_fma}, {"fmod", bi_fmod},
    {"fnv1a32", bi_fnv1a32}, {"fnv1a64", bi_fnv1a64}, {"fract", bi_fract}, {"gamma", bi_gamma},
    {"gc_collect", bi_gc_collect}, {"gc_is_lazy", bi_gc_is_lazy}, {"gc_lazy", bi_gc_lazy}, {"gc_pinned_count", bi_gc_pinned_count},
    {"gcd", bi_gcd}, {"getenv", bi_getenv},
    {"gl_available", bi_gl_available}, {"gl_begin", bi_gl_begin}, {"gl_blend_func", bi_gl_blend_func}, {"gl_clear", bi_gl_clear},
    {"gl_clear_color", bi_gl_clear_color}, {"gl_close", bi_gl_close}, {"gl_color", bi_gl_color}, {"gl_color4", bi_gl_color4},
    {"gl_cull_face", bi_gl_cull_face}, {"gl_depth_func", bi_gl_depth_func}, {"gl_depth_write", bi_gl_depth_write}, {"gl_disable", bi_gl_disable},
    {"gl_enable", bi_gl_enable}, {"gl_end", bi_gl_end}, {"gl_finish", bi_gl_finish}, {"gl_flush", bi_gl_flush},
    {"gl_front_face", bi_gl_front_face}, {"gl_frustum", bi_gl_frustum}, {"gl_get_error", bi_gl_get_error}, {"gl_height", bi_gl_height},
    {"gl_is_open", bi_gl_is_open}, {"gl_is_window", bi_gl_is_window}, {"gl_last_error", bi_gl_last_error}, {"gl_line_width", bi_gl_line_width},
    {"gl_load_identity", bi_gl_load_identity}, {"gl_load_matrix", bi_gl_load_matrix}, {"gl_matrix_mode", bi_gl_matrix_mode}, {"gl_mult_matrix", bi_gl_mult_matrix},
    {"gl_normal", bi_gl_normal}, {"gl_open", bi_gl_open}, {"gl_open_offscreen", bi_gl_open_offscreen}, {"gl_ortho", bi_gl_ortho},
    {"gl_point_size", bi_gl_point_size}, {"gl_poll", bi_gl_poll}, {"gl_polygon_mode", bi_gl_polygon_mode}, {"gl_pop_matrix", bi_gl_pop_matrix},
    {"gl_push_matrix", bi_gl_push_matrix}, {"gl_read_pixels", bi_gl_read_pixels}, {"gl_renderer", bi_gl_renderer}, {"gl_resize", bi_gl_resize},
    {"gl_rotate", bi_gl_rotate}, {"gl_scale", bi_gl_scale}, {"gl_screenshot", bi_gl_screenshot}, {"gl_set_title", bi_gl_set_title},
    {"gl_shade_model", bi_gl_shade_model}, {"gl_should_close", bi_gl_should_close}, {"gl_swap", bi_gl_swap}, {"gl_tex_coord", bi_gl_tex_coord},
    {"gl_texture_bind", bi_gl_texture_bind}, {"gl_texture_create", bi_gl_texture_create}, {"gl_texture_delete", bi_gl_texture_delete}, {"gl_texture_env", bi_gl_texture_env},
    {"gl_texture_param", bi_gl_texture_param}, {"gl_texture_upload", bi_gl_texture_upload}, {"gl_translate", bi_gl_translate}, {"gl_vendor", bi_gl_vendor},
    {"gl_version", bi_gl_version}, {"gl_vertex", bi_gl_vertex}, {"gl_vertex3", bi_gl_vertex3}, {"gl_viewport", bi_gl_viewport},
    {"gl_width", bi_gl_width},
    {"gui_close", bi_gui_close}, {"gui_get", bi_gui_get},
    {"gui_load", bi_gui_load}, {"gui_run", bi_gui_run}, {"gui_set", bi_gui_set}, {"gui_show", bi_gui_show},
    {"gzip_compress", bi_gzip_compress}, {"gzip_decompress", bi_gzip_decompress},
    {"hex", bi_hex}, {"hex_decode", bi_hex_decode}, {"hex_encode", bi_hex_encode}, {"hkdf_sha256", bi_hkdf_sha256},
    {"hkdf_sha512", bi_hkdf_sha512}, {"hmac_sha256", bi_hmac_sha256}, {"hmac_sha256_hex", bi_hmac_sha256_hex}, {"hmac_sha256_verify", bi_hmac_sha256_verify},
    {"hmac_sha512", bi_hmac_sha512}, {"hmac_sha512_hex", bi_hmac_sha512_hex}, {"https_download", bi_https_download}, {"https_get", bi_https_get},
    {"https_post", bi_https_post}, {"https_request", bi_https_request}, {"https_session_free", bi_https_session_free}, {"https_session_new", bi_https_session_new},
    {"https_session_request", bi_https_session_request}, {"hypot", bi_hypot}, {"imag", bi_imag},
    {"index_of", bi_index_of}, {"is_alnum", bi_is_alnum}, {"is_alpha", bi_is_alpha}, {"is_array", bi_is_array},
    {"is_bigint", bi_is_bigint}, {"is_bytes", bi_is_bytes}, {"is_complex", bi_is_complex}, {"is_digit", bi_is_digit},
    {"is_finite", bi_is_finite}, {"is_float", bi_is_float}, {"is_inf", bi_is_inf}, {"is_int", bi_is_int},
    {"is_nan", bi_is_nan}, {"is_none", bi_is_none}, {"is_number", bi_is_number}, {"is_prime", bi_is_prime},
    {"is_record", bi_is_record}, {"is_space", bi_is_space}, {"is_text", bi_is_text}, {"json_decode", bi_json_decode},
    {"json_encode", bi_json_encode}, {"lapack_determinant2", bi_matrix2_det}, {"last_index_of", bi_last_index_of}, {"lcm", bi_lcm},
    {"lerp", bi_lerp}, {"lgamma", bi_lgamma}, {"line_at", bi_line_at}, {"line_count", bi_line_count},
    {"list_dir", bi_list_dir}, {"log", bi_log}, {"log10", bi_log10}, {"log1p", bi_log1p},
    {"log2", bi_log2}, {"lower", bi_lower}, {"matrix2_det", bi_matrix2_det}, {"matrix2_inverse", bi_matrix2_inverse},
    {"matrix2_mul_entry", bi_matrix2_mul_entry}, {"matrix3_inverse", bi_matrix3_inverse}, {"matrix_add", bi_matrix_add}, {"matrix_at", bi_matrix_at},
    {"matrix_cols", bi_matrix_cols}, {"matrix_det", bi_matrix_det}, {"matrix_get", bi_matrix_get}, {"matrix_identity", bi_matrix_identity},
    {"matrix_inverse", bi_matrix_inverse}, {"matrix_mul", bi_matrix_mul}, {"matrix_norm", bi_matrix_norm}, {"matrix_rows", bi_matrix_rows},
    {"matrix_scale", bi_matrix_scale}, {"matrix_set", bi_matrix_set}, {"matrix_sub", bi_matrix_sub},
    {"matrix_trace", bi_matrix_trace}, {"matrix_transpose", bi_matrix_transpose}, {"matrix_vec_mul", bi_matrix_vec_mul}, {"max", bi_max}, {"mean", bi_mean},
    {"median", bi_median}, {"min", bi_min}, {"mkdir", bi_mkdir}, {"mod_inverse", bi_mod_inverse},
    {"monotonic_ms", bi_monotonic_ms}, {"mutex_free", bi_mutex_free}, {"mutex_is_locked", bi_mutex_is_locked}, {"mutex_lock", bi_mutex_lock},
    {"mutex_new", bi_mutex_new}, {"mutex_try_lock", bi_mutex_try_lock}, {"mutex_unlock", bi_mutex_unlock}, {"next_prime", bi_next_prime},
    {"now_ms", bi_now_ms}, {"ord", bi_ord}, {"os_name", bi_os_name}, {"pad_left", bi_pad_left},
    {"pad_right", bi_pad_right}, {"path_basename", bi_path_basename}, {"path_dirname", bi_path_dirname}, {"path_extension", bi_path_extension},
    {"path_is_absolute", bi_path_is_absolute}, {"path_is_relative", bi_path_is_relative}, {"path_join", bi_path_join}, {"path_normalize", bi_path_normalize},
    {"path_replace_extension", bi_path_replace_extension}, {"path_stem", bi_path_stem}, {"pbkdf2_sha256", bi_pbkdf2_sha256}, {"pbkdf2_sha512", bi_pbkdf2_sha512},
    {"percentile", bi_percentile}, {"perm", bi_perm}, {"pi_digits", bi_pi_digits}, {"pi_str", bi_pi_str},
    {"pow", builtin_pow}, {"radians", bi_radians}, {"rag_range", bi_rag_range}, {"random_bytes", bi_random_bytes},
    {"random_float", bi_random_float}, {"random_hex", bi_random_hex}, {"random_int", bi_random_int}, {"random_secure", bi_random_secure},
    {"random_u64", bi_random_u64}, {"read_bytes", bi_read_bytes}, {"read_lines", bi_read_lines}, {"read_text", bi_read_text},
    {"real", bi_real}, {"repeat_text", bi_repeat_text}, {"replace", bi_replace}, {"reverse_array", bi_reverse_array},
    {"reverse_text", bi_reverse_text}, {"round", bi_round}, {"scrypt", bi_scrypt}, {"secure_zero", bi_secure_zero},
    {"sha256", bi_sha256}, {"sha256_hex", bi_sha256_hex}, {"sha3_256", bi_sha3_256}, {"sha3_256_hex", bi_sha3_256_hex},
    {"sha3_512", bi_sha3_512}, {"sha3_512_hex", bi_sha3_512_hex}, {"sha512", bi_sha512}, {"sha512_hex", bi_sha512_hex},
    {"shake128", bi_shake128}, {"shake256", bi_shake256}, {"sign", bi_sign}, {"simpson", bi_simpson},
    {"sin", bi_sin}, {"sinh", bi_sinh}, {"smoothstep", bi_smoothstep}, {"solve_linear", bi_solve_linear},
    {"sort_array", bi_sort_array}, {"split_count", bi_split_count}, {"split_text", bi_split_text}, {"sqrt", bi_sqrt},
    {"sqrt2_digits", bi_sqrt2_digits}, {"sqrt2_str", bi_sqrt2_str}, {"starts_with", bi_starts_with}, {"std", bi_std},
    {"step", bi_step}, {"str_from_bytes", bi_str_from_bytes}, {"strlen", bi_strlen}, {"substr_bytes", bi_substr_bytes},
    {"tan", bi_tan}, {"tanh", bi_tanh}, {"tape", bi_tape}, {"task_cancel", bi_task_cancel},
    {"task_count", bi_task_count}, {"task_error", bi_task_error}, {"task_is_done", bi_task_is_done}, {"task_release", bi_task_release},
    {"task_result", bi_task_result}, {"task_start", bi_task_start}, {"task_status", bi_task_status}, {"task_wait", bi_task_wait},
    {"temp_dir", bi_temp_dir}, {"text_center", bi_text_center}, {"text_char_freq", bi_text_char_freq}, {"text_concat", bi_text_concat},
    {"text_ends_with_ci", bi_text_ends_with_ci}, {"text_join", bi_text_join}, {"text_lines", bi_text_lines}, {"text_replace_first", bi_text_replace_first},
    {"text_starts_with_ci", bi_text_starts_with_ci}, {"text_truncate", bi_text_truncate}, {"text_words", bi_text_words}, {"time_unix", bi_time_unix},
    {"title_case", bi_title_case}, {"to_number", bi_to_number}, {"to_text", builtin_to_text}, {"trapz", bi_trapz},
    {"trim", bi_trim}, {"trim_left", bi_trim_left}, {"trim_right", bi_trim_right}, {"trunc", bi_trunc},
    {"type_of", bi_type_of}, {"u32_to_bytes", bi_u32_to_bytes}, {"u64_to_bytes", bi_u64_to_bytes}, {"unhex", bi_unhex},
    {"upper", bi_upper}, {"url_decode", bi_url_decode}, {"url_encode", bi_url_encode}, {"url_parse", bi_url_parse},
    {"utf8_at", bi_utf8_at},
    {"utf8_len", bi_utf8_len}, {"uuid_v4", bi_uuid_v4}, {"variance", bi_variance},
    {"warnings_clear", bi_warnings_clear}, {"warnings_count", bi_warnings_count}, {"warnings_get", bi_warnings_get},
    {"warnings_last", bi_warnings_last}, {"write_bytes", bi_write_bytes},
    {"write_text", bi_write_text}, {"x25519", bi_x25519}, {"x25519_base", bi_x25519_base}, {"xchacha20_poly1305_decrypt", bi_xchacha20_poly1305_decrypt},
    {"xchacha20_poly1305_encrypt", bi_xchacha20_poly1305_encrypt}, {"zeta", bi_zeta},
    {NULL, NULL}
};



static int builtin_name_cmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca < cb ? -1 : 1;
        a++; b++;
    }
    if (*a) return 1;
    if (*b) return -1;
    return 0;
}

BuiltinFn find_builtin(const char *name) {
    int lo = 0, hi = (int)(sizeof(BUILTINS) / sizeof(BUILTINS[0])) - 2;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int c = builtin_name_cmp(BUILTINS[mid].name, name);
        if (c == 0) return BUILTINS[mid].fn;
        if (c < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}
