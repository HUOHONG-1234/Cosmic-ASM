/* v14 Math/Numeric (24) and Bytes/Binary (10) APIs. */

static void v14_random_fill(Vm *vm, void *buf, size_t n, const char *who) {
    if (n && cosmic_random_bytes(buf, n) != 0) vm_fail(vm, "%s: OS entropy source unavailable", who);
}

static uint64_t v14_mulmod_u64(uint64_t a, uint64_t b, uint64_t mod) {
    return (uint64_t)(((__uint128_t)a * (__uint128_t)b) % mod);
}
static uint64_t v14_powmod_u64(uint64_t a, uint64_t e, uint64_t mod) {
    uint64_t r = 1 % mod;
    a %= mod;
    while (e) {
        if (e & 1) r = v14_mulmod_u64(r, a, mod);
        a = v14_mulmod_u64(a, a, mod);
        e >>= 1;
    }
    return r;
}
static int v14_is_prime_u64(uint64_t n) {
    if (n < 2) return 0;
    static const uint64_t small[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};
    for (size_t i = 0; i < sizeof(small) / sizeof(small[0]); i++) {
        if (n == small[i]) return 1;
        if (n % small[i] == 0) return 0;
    }
    uint64_t d = n - 1;
    int s = 0;
    while ((d & 1) == 0) { d >>= 1; s++; }
    static const uint64_t bases[] = {2, 325, 9375, 28178, 450775, 9780504, 1795265022};
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
        uint64_t a = bases[i] % n;
        if (a == 0) continue;
        uint64_t x = v14_powmod_u64(a, d, n);
        if (x == 1 || x == n - 1) continue;
        int witness = 1;
        for (int r = 1; r < s; r++) {
            x = v14_mulmod_u64(x, x, n);
            if (x == n - 1) { witness = 0; break; }
        }
        if (witness) return 0;
    }
    return 1;
}

static Value bi_round(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "round expects 1 argument");
    return v_float(round(arg_num(vm, args, argc, 0, "round")));
}
static Value bi_trunc(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "trunc expects 1 argument");
    return v_float(trunc(arg_num(vm, args, argc, 0, "trunc")));
}
static Value bi_sign(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sign expects 1 argument");
    double x = arg_num(vm, args, argc, 0, "sign");
    if (x > 0) return v_int(1);
    if (x < 0) return v_int(-1);
    return v_int(0);
}
#define V14_UNARY_MATH_C(fnname, cname) \
    static Value bi_##fnname(Vm *vm, Value *args, int argc) { \
        if (argc != 1) vm_fail_or_warn(vm, #fnname " expects 1 argument"); \
        return v_float(cname(arg_num(vm, args, argc, 0, #fnname))); \
    }
V14_UNARY_MATH_C(cbrt, cbrt)
V14_UNARY_MATH_C(expm1, expm1)
V14_UNARY_MATH_C(log1p, log1p)
V14_UNARY_MATH_C(asinh, asinh)
V14_UNARY_MATH_C(acosh, acosh)
V14_UNARY_MATH_C(atanh, atanh)

static Value bi_degrees(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "degrees expects 1 argument");
    return v_float(arg_num(vm, args, argc, 0, "degrees") * (180.0 / 3.14159265358979323846));
}
static Value bi_radians(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "radians expects 1 argument");
    return v_float(arg_num(vm, args, argc, 0, "radians") * (3.14159265358979323846 / 180.0));
}
static Value bi_is_nan(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "is_nan expects 1 argument");
    return v_int(isnan(arg_num(vm, args, argc, 0, "is_nan")) ? 1 : 0);
}
static Value bi_is_inf(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "is_inf expects 1 argument");
    return v_int(isinf(arg_num(vm, args, argc, 0, "is_inf")) ? 1 : 0);
}
static Value bi_is_finite(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "is_finite expects 1 argument");
    return v_int(isfinite(arg_num(vm, args, argc, 0, "is_finite")) ? 1 : 0);
}
static Value bi_lerp(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "lerp expects 3 arguments");
    double a = arg_num(vm, args, argc, 0, "lerp");
    double b = arg_num(vm, args, argc, 1, "lerp");
    double t = arg_num(vm, args, argc, 2, "lerp");
    return v_float(a + (b - a) * t);
}
static Value bi_random_int(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "random_int expects 2 arguments");
    int64_t lo = v14_arg_i64(vm, args, argc, 0, "random_int");
    int64_t hi = v14_arg_i64(vm, args, argc, 1, "random_int");
    if (lo > hi) vm_fail_or_warn(vm, "random_int requires lo <= hi");
    uint64_t span = (uint64_t)hi - (uint64_t)lo + 1ULL;
    if (span == 0) vm_fail(vm, "random_int range is too large");
    uint64_t r = 0;
    if (cosmic_random_uniform(span, &r) != 0) vm_fail(vm, "random_int: OS entropy source unavailable");
    return v_int((int64_t)((uint64_t)lo + r));
}
static Value bi_random_float(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "random_float expects no arguments");
    uint64_t r = 0;
    v14_random_fill(vm, &r, sizeof r, "random_float");
    return v_float((double)(r >> 11) * (1.0 / 9007199254740992.0));
}

/* v23.4: balanced product tree for lo..hi (inclusive); every factor fits u32 */
static BigInt *v14_prod_range(int64_t lo, int64_t hi) {
    if (lo > hi) return bi_from_i64(1);
    if (hi - lo < 24) {
        BigInt *r = bi_from_i64(lo);
        for (int64_t i = lo + 1; i <= hi; i++) r = bi_mul_small(r, (uint32_t)i);
        return r;
    }
    int64_t mid = lo + (hi - lo) / 2;
    BigInt *left = v14_prod_range(lo, mid);
    BigInt *right = v14_prod_range(mid + 1, hi);
    return bi_mul(left, right);
}
static Value bi_factorial(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "factorial expects 1 argument");
    int64_t n = v14_arg_i64(vm, args, argc, 0, "factorial");
    if (n < 0) vm_fail_or_warn(vm, "factorial expects a non-negative integer");
    if (n > 200000) vm_fail(vm, "factorial argument too large");
    if (n <= 20) {
        uint64_t r = 1;
        for (int64_t i = 2; i <= n; i++) r *= (uint64_t)i;
        return v_int((int64_t)r);
    }
    BigInt *r = v14_prod_range(2, n);
    return v14_bigint_value(r);
}
static Value v14_comb_perm(Vm *vm, Value *args, int argc, const char *who, int is_perm) {
    if (argc != 2) vm_fail_or_warn(vm, "%s expects 2 arguments", who);
    int64_t n = v14_arg_i64(vm, args, argc, 0, who);
    int64_t k = v14_arg_i64(vm, args, argc, 1, who);
    if (n < 0 || k < 0) vm_fail_or_warn(vm, "%s expects non-negative arguments", who);
    if (is_perm) {
        if (k > n) vm_fail_or_warn(vm, "%s requires k <= n", who);
    } else {
        if (k > n) vm_fail_or_warn(vm, "%s requires k <= n", who);
        if (k > n - k) k = n - k;
    }
    if (n > 200000 || k > 200000) vm_fail(vm, "%s argument too large", who);
    BigInt *r;
    if (k == 0) r = bi_from_i64(1);
    else if (is_perm) r = v14_prod_range(n - k + 1, n);
    else {
        BigInt *num = v14_prod_range(n - k + 1, n);
        BigInt *den = v14_prod_range(2, k);
        BigInt *rem = NULL;
        r = bi_divmod(num, den, &rem, 0);
    }
    return v14_bigint_value(r);
}
static Value bi_comb(Vm *vm, Value *args, int argc) { return v14_comb_perm(vm, args, argc, "comb", 0); }
static Value bi_perm(Vm *vm, Value *args, int argc) { return v14_comb_perm(vm, args, argc, "perm", 1); }

static BigInt *v14_bigint_from_u64(uint64_t u) {
    char buf[32];
    snprintf(buf, sizeof buf, "%llu", (unsigned long long)u);
    return bi_from_text(buf);
}
static Value bi_lcm(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "lcm expects 2 arguments");
    int64_t a = v14_arg_i64(vm, args, argc, 0, "lcm");
    int64_t b = v14_arg_i64(vm, args, argc, 1, "lcm");
    if (a == 0 || b == 0) return v_int(0);
    uint64_t ua = a < 0 ? (uint64_t)0 - (uint64_t)a : (uint64_t)a;
    uint64_t ub = b < 0 ? (uint64_t)0 - (uint64_t)b : (uint64_t)b;
    uint64_t x = ua, y = ub;
    while (y != 0) { uint64_t t = x % y; x = y; y = t; }
    uint64_t g = x;
    __uint128_t prod = (__uint128_t)(ua / g) * (__uint128_t)ub;
    if (prod <= (__uint128_t)INT64_MAX) return v_int((int64_t)prod);
    BigInt *q = v14_bigint_from_u64(ua);
    BigInt *gd = v14_bigint_from_u64(g);
    BigInt *rem = NULL;
    BigInt *qq = bi_divmod(q, gd, &rem, 1);
    BigInt *bb = v14_bigint_from_u64(ub);
    return v14_bigint_value(bi_mul(qq, bb));
}

static Value bi_is_prime(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "is_prime expects 1 argument");
    int64_t n = v14_arg_i64(vm, args, argc, 0, "is_prime");
    if (n < 2) return v_int(0);
    return v_int(v14_is_prime_u64((uint64_t)n) ? 1 : 0);
}
static Value bi_next_prime(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "next_prime expects 1 argument");
    int64_t n = v14_arg_i64(vm, args, argc, 0, "next_prime");
    if (n < 2) return v_int(2);
    if (n >= INT64_MAX - 2) vm_fail(vm, "next_prime overflow");
    uint64_t x = (uint64_t)n + 1;
    if (x > 2 && (x & 1) == 0) x++;
    while (x <= (uint64_t)INT64_MAX && !v14_is_prime_u64(x)) x += 2;
    if (x > (uint64_t)INT64_MAX) vm_fail(vm, "next_prime overflow");
    return v_int((int64_t)x);
}
static Value bi_mod_inverse(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "mod_inverse expects 2 arguments");
    int64_t a = v14_arg_i64(vm, args, argc, 0, "mod_inverse");
    int64_t m = v14_arg_i64(vm, args, argc, 1, "mod_inverse");
    if (m <= 1) vm_fail_or_warn(vm, "mod_inverse modulus must be > 1");
    int64_t am = a % m;
    if (am < 0) am += m;
    int64_t r0 = m, r1 = am;
    __int128 t0 = 0, t1 = 1;
    while (r1 != 0) {
        int64_t q = r0 / r1;
        int64_t r2 = r0 - q * r1;
        r0 = r1; r1 = r2;
        __int128 t2 = t0 - (__int128)q * t1;
        t0 = t1; t1 = t2;
    }
    if (r0 != 1) vm_fail(vm, "mod_inverse: arguments are not coprime");
    __int128 x = t0 % m;
    if (x < 0) x += m;
    return v_int((int64_t)x);
}

/* ---------- Bytes APIs ---------- */

static Value bi_bytes_write_u64(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "bytes_write_u64 expects 3 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_write_u64");
    int64_t off = v14_arg_i64(vm, args, argc, 1, "bytes_write_u64");
    int64_t val = v14_arg_i64(vm, args, argc, 2, "bytes_write_u64");
    if (off < 0 || (uint64_t)off + 8 > b->len) vm_fail_or_warn(vm, "bytes_write_u64 offset out of range");
    uint64_t u = (uint64_t)val;
    for (int i = 0; i < 8; i++) b->data[off + i] = (unsigned char)(u >> (8 * i));
    return args[0];
}
static Value v14_bytes_append_int(BytesVal *b, uint64_t u, int nbytes) {
    bytes_reserve(b, b->len + (size_t)nbytes);
    for (int i = 0; i < nbytes; i++) b->data[b->len + (size_t)i] = (unsigned char)(u >> (8 * i));
    b->len += (size_t)nbytes;
    return v_none();
}
static Value bi_bytes_append_u32(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_append_u32 expects 2 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_append_u32");
    int64_t val = v14_arg_i64(vm, args, argc, 1, "bytes_append_u32");
    if (b->len + 4 > 256u * 1024u * 1024u) vm_fail(vm, "bytes buffer is too large");
    v14_bytes_append_int(b, (uint32_t)val, 4);
    return args[0];
}
static Value bi_bytes_append_u64(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_append_u64 expects 2 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_append_u64");
    int64_t val = v14_arg_i64(vm, args, argc, 1, "bytes_append_u64");
    if (b->len + 8 > 256u * 1024u * 1024u) vm_fail(vm, "bytes buffer is too large");
    v14_bytes_append_int(b, (uint64_t)val, 8);
    return args[0];
}

static Value bi_bytes_find(Vm *vm, Value *args, int argc) {
    if (argc != 2 && argc != 3) vm_fail_or_warn(vm, "bytes_find expects 2 or 3 arguments");
    BinArg h = bin_arg(vm, args, argc, 0, "bytes_find", 1);
    BinArg n = bin_arg(vm, args, argc, 1, "bytes_find", 1);
    int64_t start = argc == 3 ? v14_arg_i64(vm, args, argc, 2, "bytes_find") : 0;
    if (start < 0) start = 0;
    int64_t res = -1;
    if ((size_t)start <= h.len) {
        if (n.len == 0) res = start;
        else {
            const char *hit = v14_mem_find(h.data + start, h.len - (size_t)start, n.data, n.len);
            if (hit) res = (int64_t)(hit - (const char *)h.data);
        }
    }
    bin_release(&h); bin_release(&n);
    return v_int(res);
}
static Value bi_bytes_contains(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_contains expects 2 arguments");
    BinArg h = bin_arg(vm, args, argc, 0, "bytes_contains", 1);
    BinArg n = bin_arg(vm, args, argc, 1, "bytes_contains", 1);
    int ok = (n.len == 0) ? 1 : (v14_mem_find(h.data, h.len, n.data, n.len) != NULL);
    bin_release(&h); bin_release(&n);
    return v_int(ok);
}
static Value bi_bytes_starts_with(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_starts_with expects 2 arguments");
    BinArg h = bin_arg(vm, args, argc, 0, "bytes_starts_with", 1);
    BinArg n = bin_arg(vm, args, argc, 1, "bytes_starts_with", 1);
    int ok = n.len <= h.len && (n.len == 0 || memcmp(h.data, n.data, n.len) == 0);
    bin_release(&h); bin_release(&n);
    return v_int(ok);
}
static Value bi_bytes_ends_with(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_ends_with expects 2 arguments");
    BinArg h = bin_arg(vm, args, argc, 0, "bytes_ends_with", 1);
    BinArg n = bin_arg(vm, args, argc, 1, "bytes_ends_with", 1);
    int ok = n.len <= h.len && (n.len == 0 || memcmp(h.data + h.len - n.len, n.data, n.len) == 0);
    bin_release(&h); bin_release(&n);
    return v_int(ok);
}
static Value bi_bytes_reverse(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "bytes_reverse expects 1 argument");
    BinArg b = bin_arg(vm, args, argc, 0, "bytes_reverse", 1);
    unsigned char *out = (unsigned char *)xmalloc(b.len ? b.len : 1);
    for (size_t i = 0; i < b.len; i++) out[i] = b.data[b.len - 1 - i];
    Value v = bytes_new(out, b.len);
    free(out);
    bin_release(&b);
    return v;
}
static Value bi_bytes_xor(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_xor expects 2 arguments");
    BinArg a = bin_arg(vm, args, argc, 0, "bytes_xor", 1);
    BinArg b = bin_arg(vm, args, argc, 1, "bytes_xor", 1);
    if (a.len != b.len) { bin_release(&a); bin_release(&b); vm_fail_or_warn(vm, "bytes_xor requires equal lengths"); }
    unsigned char *out = (unsigned char *)xmalloc(a.len ? a.len : 1);
    for (size_t i = 0; i < a.len; i++) out[i] = (unsigned char)(a.data[i] ^ b.data[i]);
    Value v = bytes_new(out, a.len);
    free(out);
    bin_release(&a); bin_release(&b);
    return v;
}
static Value bi_bytes_fill(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_fill expects 2 arguments");
    BinArg b = bin_arg(vm, args, argc, 0, "bytes_fill", 1);
    int64_t val = v14_arg_i64(vm, args, argc, 1, "bytes_fill");
    if (val < 0 || val > 255) { bin_release(&b); vm_fail_or_warn(vm, "bytes_fill value must be in 0..255"); }
    unsigned char *out = (unsigned char *)xmalloc(b.len ? b.len : 1);
    memset(out, (int)val, b.len);
    Value v = bytes_new(out, b.len);
    free(out);
    bin_release(&b);
    return v;
}
