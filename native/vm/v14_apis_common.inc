/* v14 (6.0.0 Nyx) builtin API helpers. Included by builtins.c. */

static int v14_bigint_i64(const BigInt *b, int64_t *out) {
    if (!b || b->sign == 0 || b->len == 0) { *out = 0; return 1; }
    if (b->len > 2) return 0;
    uint64_t mag = b->d[0];
    if (b->len == 2) mag += (uint64_t)b->d[1] * 1000000000ULL;
    if (b->sign > 0) {
        if (mag > (uint64_t)INT64_MAX) return 0;
        *out = (int64_t)mag;
        return 1;
    }
    if (mag > (uint64_t)INT64_MAX + 1ULL) return 0;
    if (mag == (uint64_t)INT64_MAX + 1ULL) *out = INT64_MIN;
    else *out = -(int64_t)mag;
    return 1;
}

static Value v14_bigint_value(BigInt *b) {
    int64_t iv = 0;
    if (v14_bigint_i64(b, &iv)) return v_int(iv);
    return v_bigint(b);
}

static int64_t v14_arg_i64(Vm *vm, Value *args, int argc, int i, const char *who) {
    if (i >= argc) vm_fail_or_warn(vm, "%s expects more arguments", who);
    Value v = args[i];
    if (v.tag == V_INT) return v.u.i;
    if (v.tag == V_BIGINT) {
        int64_t out = 0;
        if (v14_bigint_i64(v.u.big, &out)) return out;
        vm_fail_or_warn(vm, "%s integer out of range", who);
    }
    double d = arg_num(vm, args, argc, i, who);
    if (!(d == d) || d != floor(d)) vm_fail_or_warn(vm, "%s expects integer arguments", who);
    if (d < -9223372036854775808.0 || d >= 9223372036854775808.0) vm_fail_or_warn(vm, "%s integer out of range", who);
    return (int64_t)d;
}

static int v14_is_ws_ascii(unsigned char c) {
    return c == ' ' || (c >= 9 && c <= 13);
}

/* Decode one UTF-8 codepoint; consumes 1..4 bytes. Invalid/truncated input
 * consumes one byte and returns that byte as the codepoint. */
static size_t v14_utf8_decode(const unsigned char *s, size_t avail, uint32_t *cp) {
    if (avail == 0) { *cp = 0; return 0; }
    unsigned char c = s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0 && avail >= 2 && (s[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && avail >= 3 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
        return 3;
    }
    if ((c & 0xF8) == 0xF0 && avail >= 4 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
              ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
        return 4;
    }
    *cp = c;
    return 1;
}

static size_t v14_utf8_put(char *dst, uint32_t cp) {
    if (cp < 0x80) { dst[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        dst[0] = (char)(0xC0 | (cp >> 6));
        dst[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        dst[0] = (char)(0xE0 | (cp >> 12));
        dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        dst[0] = (char)(0xF0 | (cp >> 18));
        dst[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        dst[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

static int v14_hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int v14_ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
    }
    return *a == 0 && *b == 0;
}

static const char *v14_mem_find(const unsigned char *hay, size_t hn, const unsigned char *needle, size_t nn) {
    if (nn == 0) return (const char *)hay;
    if (nn > hn) return NULL;
    for (size_t i = 0; i + nn <= hn; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, nn) == 0) return (const char *)(hay + i);
    }
    return NULL;
}
