/* v14 File/Path/OS (16) APIs. */

static int v14_path_sep(char c) { return c == '/' || c == '\\'; }

static int v14_path_is_abs_str(const char *p) {
    if (!p || !*p) return 0;
    if (p[0] == '/' || p[0] == '\\') return 1;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') return 1;
    return 0;
}

static Value bi_path_join(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "path_join expects 2 arguments");
    const char *a = arg_str(vm, args, argc, 0, "path_join");
    const char *b = arg_str(vm, args, argc, 1, "path_join");
    if (!*a) return vm_text(vm, b);
    if (!*b) return vm_text(vm, a);
    if (v14_path_is_abs_str(b)) return vm_text(vm, b);
    size_t la = strlen(a);
    char sep = '/';
#ifdef _WIN32
    sep = '\\';
#endif
    StrBuf sb; sb_init(&sb);
    sb_adds(&sb, a);
    if (!v14_path_sep(a[la - 1])) sb_addc(&sb, sep);
    sb_adds(&sb, b);
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}

static Value bi_path_basename(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "path_basename expects 1 argument");
    const char *p = arg_str(vm, args, argc, 0, "path_basename");
    size_t n = strlen(p);
    while (n > 1 && v14_path_sep(p[n - 1])) n--;
    size_t i = n;
    while (i > 0 && !v14_path_sep(p[i - 1])) i--;
    return vm_text(vm, xstrndup(p + i, n - i));
}

static Value bi_path_dirname(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "path_dirname expects 1 argument");
    const char *p = arg_str(vm, args, argc, 0, "path_dirname");
    size_t n = strlen(p);
    if (n == 0) return vm_text(vm, ".");
    while (n > 1 && v14_path_sep(p[n - 1])) n--;
    size_t i = n;
    while (i > 0 && !v14_path_sep(p[i - 1])) i--;
    if (i == 0) return vm_text(vm, ".");
    size_t e = i;
    while (e > 1 && v14_path_sep(p[e - 1])) e--;
    if (e == 1) return vm_text(vm, p[0] == '\\' ? "\\" : "/");
    if (e == 2 && p[1] == ':') return vm_text(vm, xstrndup(p, 3));
    return vm_text(vm, xstrndup(p, e));
}

static Value bi_path_extension(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "path_extension expects 1 argument");
    const char *p = arg_str(vm, args, argc, 0, "path_extension");
    size_t n = strlen(p);
    while (n > 1 && v14_path_sep(p[n - 1])) n--;
    size_t start = n;
    while (start > 0 && !v14_path_sep(p[start - 1])) start--;
    size_t dot = n;
    for (size_t i = n; i > start; i--) if (p[i - 1] == '.') { dot = i - 1; break; }
    if (dot == n || dot == start) return vm_text(vm, "");
    return vm_text(vm, p + dot);
}

static Value bi_path_stem(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "path_stem expects 1 argument");
    const char *p = arg_str(vm, args, argc, 0, "path_stem");
    size_t n = strlen(p);
    while (n > 1 && v14_path_sep(p[n - 1])) n--;
    size_t start = n;
    while (start > 0 && !v14_path_sep(p[start - 1])) start--;
    size_t dot = n;
    for (size_t i = n; i > start; i--) if (p[i - 1] == '.') { dot = i - 1; break; }
    if (dot == n || dot == start) return vm_text(vm, xstrndup(p + start, n - start));
    return vm_text(vm, xstrndup(p + start, dot - start));
}

static Value bi_path_is_absolute(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "path_is_absolute expects 1 argument");
    return v_int(v14_path_is_abs_str(arg_str(vm, args, argc, 0, "path_is_absolute")));
}

static Value bi_read_lines(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "read_lines expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "read_lines");
    char *text = read_file_text(path, NULL);
    if (!text) vm_fail(vm, "read_lines: cannot read '%s'", path);
    size_t n = strlen(text), o = 0;
    for (size_t i = 0; i < n; i++) if (text[i] != '\r') text[o++] = text[i];
    text[o] = 0;
    Value v = vm_text(vm, text);
    free(text);
    return v;
}

static Value bi_append_text(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "append_text expects 2 arguments");
    const char *path = arg_str(vm, args, argc, 0, "append_text");
    const char *text = arg_str(vm, args, argc, 1, "append_text");
    FILE *f = fopen(path, "ab");
    if (!f) vm_fail(vm, "append_text: cannot open '%s'", path);
    size_t n = strlen(text);
    if (n && fwrite(text, 1, n, f) != n) { fclose(f); vm_fail(vm, "append_text: write failed for '%s'", path); }
    if (fclose(f) != 0) vm_fail(vm, "append_text: close failed for '%s'", path);
    return v_int((int64_t)n);
}

static Value bi_append_bytes(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "append_bytes expects 2 arguments");
    const char *path = arg_str(vm, args, argc, 0, "append_bytes");
    BinArg b = bin_arg(vm, args, argc, 1, "append_bytes", 1);
    FILE *f = fopen(path, "ab");
    if (!f) { bin_release(&b); vm_fail(vm, "append_bytes: cannot open '%s'", path); }
    if (b.len && fwrite(b.data, 1, b.len, f) != b.len) { fclose(f); bin_release(&b); vm_fail(vm, "append_bytes: write failed for '%s'", path); }
    if (fclose(f) != 0) { bin_release(&b); vm_fail(vm, "append_bytes: close failed for '%s'", path); }
    size_t n = b.len;
    bin_release(&b);
    return v_int((int64_t)n);
}

static Value bi_copy_file(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "copy_file expects 2 arguments");
    const char *src = arg_str(vm, args, argc, 0, "copy_file");
    const char *dst = arg_str(vm, args, argc, 1, "copy_file");
    FILE *in = fopen(src, "rb");
    if (!in) vm_fail(vm, "copy_file: cannot read '%s'", src);
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); vm_fail(vm, "copy_file: cannot write '%s'", dst); }
    unsigned char buf[65536];
    int64_t total = 0;
    for (;;) {
        size_t got = fread(buf, 1, sizeof buf, in);
        if (got > 0) {
            if (fwrite(buf, 1, got, out) != got) { fclose(in); fclose(out); vm_fail(vm, "copy_file: write failed for '%s'", dst); }
            total += (int64_t)got;
        }
        if (got < sizeof buf) {
            if (ferror(in)) { fclose(in); fclose(out); vm_fail(vm, "copy_file: read failed for '%s'", src); }
            break;
        }
    }
    fclose(in);
    if (fclose(out) != 0) vm_fail(vm, "copy_file: close failed for '%s'", dst);
    return v_int(total);
}

static Value bi_file_mtime(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_mtime expects 1 argument");
    const char *path = arg_str(vm, args, argc, 0, "file_mtime");
    struct stat st;
    if (stat(path, &st) != 0) return v_int(-1);
    return v_int((int64_t)st.st_mtime);
}

static Value bi_file_is_dir(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_is_dir expects 1 argument");
    struct stat st;
    if (stat(arg_str(vm, args, argc, 0, "file_is_dir"), &st) != 0) return v_int(0);
    return v_int((st.st_mode & S_IFMT) == S_IFDIR ? 1 : 0);
}
static Value bi_file_is_file(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "file_is_file expects 1 argument");
    struct stat st;
    if (stat(arg_str(vm, args, argc, 0, "file_is_file"), &st) != 0) return v_int(0);
    return v_int((st.st_mode & S_IFMT) == S_IFREG ? 1 : 0);
}

static Value bi_temp_dir(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "temp_dir expects no arguments");
    const char *t = getenv("TMPDIR");
    if (!t || !*t) t = getenv("TEMP");
    if (!t || !*t) t = getenv("TMP");
    if (!t || !*t) t = "/tmp";
    return vm_text(vm, t);
}
static Value bi_os_name(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "os_name expects no arguments");
#ifdef _WIN32
    return vm_text(vm, "windows");
#elif defined(__APPLE__)
    return vm_text(vm, "macos");
#elif defined(__linux__)
    return vm_text(vm, "linux");
#else
    return vm_text(vm, "other");
#endif
}
static Value bi_arch_name(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "arch_name expects no arguments");
#if defined(__x86_64__) || defined(_M_X64)
    return vm_text(vm, "x86_64");
#elif defined(__aarch64__) || defined(_M_ARM64)
    return vm_text(vm, "aarch64");
#elif defined(__i386__) || defined(_M_IX86)
    return vm_text(vm, "x86");
#else
    return vm_text(vm, "unknown");
#endif
}
