/* v14 Crypto extra (12) APIs. */

static Value bi_sha3_512(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha3_512 expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha3_512", 1);
    unsigned char digest[64];
    cosmic_sha3_512(d.data, d.len, digest);
    bin_release(&d);
    return bytes_new(digest, 64);
}
static Value bi_sha3_512_hex(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "sha3_512_hex expects 1 argument");
    BinArg d = bin_arg(vm, args, argc, 0, "sha3_512_hex", 1);
    unsigned char digest[64];
    cosmic_sha3_512(d.data, d.len, digest);
    bin_release(&d);
    return bytes_hex_text(vm, digest, 64);
}

static Value v14_shake_impl(Vm *vm, Value *args, int argc, const char *who, int is128) {
    if (argc != 2) vm_fail_or_warn(vm, "%s expects 2 arguments", who);
    BinArg d = bin_arg(vm, args, argc, 0, who, 1);
    int64_t outlen = v14_arg_i64(vm, args, argc, 1, who);
    if (outlen < 0 || outlen > 1048576) { bin_release(&d); vm_fail_or_warn(vm, "%s output length out of range", who); }
    unsigned char *out = (unsigned char *)xcalloc((size_t)(outlen ? outlen : 1), 1);
    if (is128) cosmic_shake128(d.data, d.len, out, (size_t)outlen);
    else cosmic_shake256(d.data, d.len, out, (size_t)outlen);
    Value v = bytes_new(out, (size_t)outlen);
    free(out);
    bin_release(&d);
    return v;
}
static Value bi_shake128(Vm *vm, Value *args, int argc) { return v14_shake_impl(vm, args, argc, "shake128", 1); }
static Value bi_shake256(Vm *vm, Value *args, int argc) { return v14_shake_impl(vm, args, argc, "shake256", 0); }

static Value bi_hmac_sha512(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "hmac_sha512 expects 2 arguments");
    BinArg key = bin_arg(vm, args, argc, 0, "hmac_sha512", 1);
    BinArg msg = bin_arg(vm, args, argc, 1, "hmac_sha512", 1);
    unsigned char mac[64];
    cosmic_hmac_sha512(key.data, key.len, msg.data, msg.len, mac);
    bin_release(&key); bin_release(&msg);
    Value v = bytes_new(mac, 64);
    cosmic_secure_zero(mac, sizeof mac);
    return v;
}
static Value bi_hmac_sha512_hex(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "hmac_sha512_hex expects 2 arguments");
    BinArg key = bin_arg(vm, args, argc, 0, "hmac_sha512_hex", 1);
    BinArg msg = bin_arg(vm, args, argc, 1, "hmac_sha512_hex", 1);
    unsigned char mac[64];
    cosmic_hmac_sha512(key.data, key.len, msg.data, msg.len, mac);
    bin_release(&key); bin_release(&msg);
    Value v = bytes_hex_text(vm, mac, 64);
    cosmic_secure_zero(mac, sizeof mac);
    return v;
}
static Value bi_hkdf_sha512(Vm *vm, Value *args, int argc) {
    if (argc != 4) vm_fail_or_warn(vm, "hkdf_sha512 expects 4 arguments");
    BinArg ikm = bin_arg(vm, args, argc, 0, "hkdf_sha512", 1);
    BinArg salt = bin_arg(vm, args, argc, 1, "hkdf_sha512", 1);
    BinArg info = bin_arg(vm, args, argc, 2, "hkdf_sha512", 1);
    int64_t outlen = v14_arg_i64(vm, args, argc, 3, "hkdf_sha512");
    if (outlen < 0 || outlen > 255 * 64) {
        bin_release(&ikm); bin_release(&salt); bin_release(&info);
        vm_fail_or_warn(vm, "hkdf_sha512 length out of range");
    }
    unsigned char *out = (unsigned char *)xcalloc((size_t)(outlen ? outlen : 1), 1);
    if (outlen > 0 && cosmic_hkdf_sha512(ikm.data, ikm.len, salt.data, salt.len, info.data, info.len, out, (size_t)outlen) != 0) {
        free(out); bin_release(&ikm); bin_release(&salt); bin_release(&info);
        vm_fail(vm, "hkdf_sha512 failed");
    }
    Value v = bytes_new(out, (size_t)outlen);
    cosmic_secure_zero(out, (size_t)outlen);
    free(out);
    bin_release(&ikm); bin_release(&salt); bin_release(&info);
    return v;
}
static Value bi_pbkdf2_sha512(Vm *vm, Value *args, int argc) {
    if (argc != 4) vm_fail_or_warn(vm, "pbkdf2_sha512 expects 4 arguments");
    BinArg pw = bin_arg(vm, args, argc, 0, "pbkdf2_sha512", 1);
    BinArg salt = bin_arg(vm, args, argc, 1, "pbkdf2_sha512", 1);
    int64_t iterations = v14_arg_i64(vm, args, argc, 2, "pbkdf2_sha512");
    int64_t dklen = v14_arg_i64(vm, args, argc, 3, "pbkdf2_sha512");
    if (iterations < 1 || iterations > 10000000 || dklen < 1 || dklen > 4096) {
        bin_release(&pw); bin_release(&salt);
        vm_fail_or_warn(vm, "pbkdf2_sha512 parameters out of range");
    }
    unsigned char out[4096];
    cosmic_pbkdf2_sha512(pw.data, pw.len, salt.data, salt.len, (uint32_t)iterations, out, (size_t)dklen);
    Value v = bytes_new(out, (size_t)dklen);
    cosmic_secure_zero(out, sizeof out);
    bin_release(&pw); bin_release(&salt);
    return v;
}
static Value bi_random_hex(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "random_hex expects 1 argument");
    int64_t n = v14_arg_i64(vm, args, argc, 0, "random_hex");
    if (n < 0 || n > 1048576) vm_fail_or_warn(vm, "random_hex length out of range");
    unsigned char *buf = (unsigned char *)xcalloc((size_t)(n ? n : 1), 1);
    v14_random_fill(vm, buf, (size_t)n, "random_hex");
    char *out = (char *)xmalloc((size_t)n * 2 + 1);
    static const char hx[] = "0123456789abcdef";
    for (int64_t i = 0; i < n; i++) {
        out[2 * i] = hx[buf[i] >> 4];
        out[2 * i + 1] = hx[buf[i] & 15];
    }
    out[2 * n] = 0;
    cosmic_secure_zero(buf, (size_t)n);
    free(buf);
    Value v = vm_text(vm, out);
    free(out);
    return v;
}
static Value bi_random_u64(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "random_u64 expects no arguments");
    unsigned char b[8];
    v14_random_fill(vm, b, sizeof b, "random_u64");
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u |= (uint64_t)b[i] << (8 * i);
    cosmic_secure_zero(b, sizeof b);
    return v_int((int64_t)u);
}

/* Adobe ASCII85 (RFC 1924-compatible subset): encoder compresses all-zero
 * groups as 'z', optional <~ ~> delimiters accepted by the decoder. */
static Value bi_base85_encode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base85_encode expects 1 argument");
    BinArg b = bin_arg(vm, args, argc, 0, "base85_encode", 1);
    size_t cap = (b.len / 4 + 1) * 5 + 1;
    char *out = (char *)xmalloc(cap);
    static const uint32_t pow85[5] = {52200625u, 614125u, 7225u, 85u, 1u};
    size_t i = 0, o = 0;
    while (i + 4 <= b.len) {
        uint32_t v = ((uint32_t)b.data[i] << 24) | ((uint32_t)b.data[i + 1] << 16) |
                     ((uint32_t)b.data[i + 2] << 8) | (uint32_t)b.data[i + 3];
        if (v == 0) out[o++] = 'z';
        else for (int k = 0; k < 5; k++) out[o++] = (char)('!' + (v / pow85[k]) % 85u);
        i += 4;
    }
    size_t rem = b.len - i;
    if (rem) {
        uint32_t v = 0;
        for (size_t k = 0; k < 4; k++) v = (v << 8) | (k < rem ? b.data[i + k] : 0);
        for (size_t k = 0; k < rem + 1; k++) out[o++] = (char)('!' + (v / pow85[k]) % 85u);
    }
    out[o] = 0;
    Value v = vm_text(vm, out);
    free(out);
    bin_release(&b);
    return v;
}
static Value bi_base85_decode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "base85_decode expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "base85_decode");
    size_t n = strlen(s), i = 0;
    int had_open = 0;
    while (i < n && v14_is_ws_ascii((unsigned char)s[i])) i++;
    if (i + 1 < n && s[i] == '<' && s[i + 1] == '~') { i += 2; had_open = 1; }
    unsigned char *out = (unsigned char *)xmalloc(n * 4 + 16);
    size_t o = 0;
    uint64_t tuple = 0;
    int count = 0, done = 0;
    for (; i < n && !done; i++) {
        unsigned char c = (unsigned char)s[i];
        if (v14_is_ws_ascii(c)) continue;
        if (c == '~' && i + 1 < n && s[i + 1] == '>') { i += 2; done = 1; break; }
        if (c == 'z' && count == 0) {
            for (int k = 0; k < 4; k++) out[o++] = 0;
            continue;
        }
        if (c < '!' || c > 'u') { free(out); vm_fail_or_warn(vm, "base85_decode: invalid character"); }
        tuple = tuple * 85u + (uint64_t)(c - '!');
        count++;
        if (count == 5) {
            if (tuple > 0xFFFFFFFFULL) { free(out); vm_fail(vm, "base85_decode: tuple overflow"); }
            out[o++] = (unsigned char)(tuple >> 24);
            out[o++] = (unsigned char)(tuple >> 16);
            out[o++] = (unsigned char)(tuple >> 8);
            out[o++] = (unsigned char)tuple;
            tuple = 0;
            count = 0;
        }
    }
    if (done) {
        while (i < n && v14_is_ws_ascii((unsigned char)s[i])) i++;
        if (i != n) { free(out); vm_fail(vm, "base85_decode: trailing characters after ~>"); }
    } else if (had_open) {
        free(out);
        vm_fail(vm, "base85_decode: unterminated <~ delimiter");
    }
    if (count == 1) { free(out); vm_fail(vm, "base85_decode: incomplete final tuple"); }
    if (count > 1) {
        int need = 5 - count;
        for (int k = 0; k < need; k++) tuple = tuple * 85u + 84u;
        if (tuple > 0xFFFFFFFFULL) { free(out); vm_fail(vm, "base85_decode: tuple overflow"); }
        int emit = count - 1;
        for (int k = 0; k < emit; k++) out[o++] = (unsigned char)(tuple >> (24 - 8 * k));
    }
    Value v = bytes_new(out, o);
    free(out);
    return v;
}
