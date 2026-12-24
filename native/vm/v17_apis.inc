/* v17: additional text/bytes/path/array builtins. */
static Value bi_capitalize(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "capitalize expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "capitalize");
    size_t n = strlen(s);
    char *out = xmalloc(n + 1);
    memcpy(out, s, n + 1);
    if (n > 0 && out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 32);
    Value v = vm_text(vm, out);
    free(out);
    return v;
}
static Value bi_title_case(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "title_case expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "title_case");
    size_t n = strlen(s);
    char *out = xmalloc(n + 1);
    memcpy(out, s, n + 1);
    int start = 1;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)out[i];
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '-' || ch == '_') { start = 1; continue; }
        if (start) {
            if (ch >= 'a' && ch <= 'z') out[i] = (char)(ch - 32);
            start = 0;
        } else if (ch >= 'A' && ch <= 'Z') {
            out[i] = (char)(ch + 32);
        }
    }
    Value v = vm_text(vm, out);
    free(out);
    return v;
}
static char *v17_utf8_take(const char *s, size_t *bytes_out, int64_t max_chars) {
    size_t n = strlen(s), i = 0;
    int64_t count = 0;
    while (i < n && count < max_chars) {
        unsigned char c = (unsigned char)s[i];
        size_t bl = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        if (i + bl > n) bl = 1;
        i += bl;
        count++;
    }
    *bytes_out = i;
    return xstrndup(s, i);
}
static Value bi_text_center(Vm *vm, Value *args, int argc) {
    if (argc != 2 && argc != 3) vm_fail_or_warn(vm, "text_center expects 2 or 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "text_center");
    int64_t width = arg_int(vm, args, argc, 1, "text_center");
    const char *fill = argc >= 3 ? arg_str(vm, args, argc, 2, "text_center") : " ";
    if (!*fill) vm_fail_or_warn(vm, "text_center fill must not be empty");
    int64_t len = (int64_t)utf8_length(s);
    if (len >= width) return vm_text(vm, s);
    int64_t pad = width - len;
    int64_t left = pad / 2, right = pad - left;
    StrBuf sb; sb_init(&sb);
    for (int64_t i = 0; i < left; i++) sb_adds(&sb, fill);
    sb_adds(&sb, s);
    for (int64_t i = 0; i < right; i++) sb_adds(&sb, fill);
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}
static Value bi_text_truncate(Vm *vm, Value *args, int argc) {
    if (argc != 2 && argc != 3) vm_fail_or_warn(vm, "text_truncate expects 2 or 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "text_truncate");
    int64_t max_chars = arg_int(vm, args, argc, 1, "text_truncate");
    const char *suffix = argc >= 3 ? arg_str(vm, args, argc, 2, "text_truncate") : "";
    if (max_chars < 0) vm_fail_or_warn(vm, "text_truncate max_chars must be non-negative");
    int64_t len = (int64_t)utf8_length(s);
    if (len <= max_chars) return vm_text(vm, s);
    int64_t slen = (int64_t)utf8_length(suffix);
    if (slen >= max_chars) {
        size_t b = 0;
        char *cut = v17_utf8_take(suffix, &b, max_chars);
        Value v = vm_text(vm, cut);
        free(cut);
        return v;
    }
    size_t b = 0;
    char *cut = v17_utf8_take(s, &b, max_chars - slen);
    StrBuf sb; sb_init(&sb);
    sb_add(&sb, cut, b);
    sb_adds(&sb, suffix);
    free(cut);
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}
static Value bi_text_words(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "text_words expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "text_words");
    StrBuf sb; sb_init(&sb);
    int count = 0;
    const char *p = s;
    while (*p) {
        while (*p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
        if (count) sb_addc(&sb, '\n');
        sb_add(&sb, start, (size_t)(p - start));
        count++;
    }
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}
static Value bi_text_replace_first(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "text_replace_first expects 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "text_replace_first");
    const char *old = arg_str(vm, args, argc, 1, "text_replace_first");
    const char *nw = arg_str(vm, args, argc, 2, "text_replace_first");
    if (!*old) return vm_text(vm, s);
    const char *hit = strstr(s, old);
    if (!hit) return vm_text(vm, s);
    size_t ol = strlen(old);
    StrBuf sb; sb_init(&sb);
    sb_add(&sb, s, (size_t)(hit - s));
    sb_adds(&sb, nw);
    sb_adds(&sb, hit + ol);
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}
static Value bi_bytes_u16(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "bytes_u16 expects 2 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_u16");
    int64_t off = arg_int(vm, args, argc, 1, "bytes_u16");
    if (off < 0 || (size_t)(off + 2) > b->len) vm_fail_or_warn(vm, "bytes_u16 offset out of range");
    return v_int((int64_t)b->data[off] | ((int64_t)b->data[off + 1] << 8));
}
static Value bi_bytes_write_u16(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "bytes_write_u16 expects 3 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_write_u16");
    int64_t off = arg_int(vm, args, argc, 1, "bytes_write_u16");
    uint32_t val = (uint32_t)arg_int(vm, args, argc, 2, "bytes_write_u16");
    if (off < 0 || (size_t)(off + 2) > b->len) vm_fail_or_warn(vm, "bytes_write_u16 offset out of range");
    b->data[off] = (unsigned char)(val & 0xFF);
    b->data[off + 1] = (unsigned char)((val >> 8) & 0xFF);
    return args[0];
}
static Value bi_bytes_index_of(Vm *vm, Value *args, int argc) {
    if (argc != 2 && argc != 3) vm_fail_or_warn(vm, "bytes_index_of expects 2 or 3 arguments");
    BytesVal *b = arg_bytes(vm, args, argc, 0, "bytes_index_of");
    BytesVal *sub = arg_bytes(vm, args, argc, 1, "bytes_index_of");
    int64_t start = argc >= 3 ? arg_int(vm, args, argc, 2, "bytes_index_of") : 0;
    if (start < 0) start = 0;
    if ((size_t)start > b->len) return v_int(-1);
    if (sub->len == 0) return v_int(start);
    for (size_t i = (size_t)start; i + sub->len <= b->len; i++) {
        if (memcmp(b->data + i, sub->data, sub->len) == 0) return v_int((int64_t)i);
    }
    return v_int(-1);
}
static Value bi_path_is_relative(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "path_is_relative expects 1 argument");
    return v_int(v14_path_is_abs_str(arg_str(vm, args, argc, 0, "path_is_relative")) ? 0 : 1);
}
static Value bi_path_replace_extension(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "path_replace_extension expects 2 arguments");
    const char *p = arg_str(vm, args, argc, 0, "path_replace_extension");
    const char *ext = arg_str(vm, args, argc, 1, "path_replace_extension");
    size_t n = strlen(p);
    while (n > 1 && v14_path_sep(p[n - 1])) n--;
    size_t start = n;
    while (start > 0 && !v14_path_sep(p[start - 1])) start--;
    size_t dot = n;
    for (size_t i = n; i > start; i--) if (p[i - 1] == '.') { dot = i - 1; break; }
    StrBuf sb; sb_init(&sb);
    sb_add(&sb, p, dot);
    if (*ext) {
        if (*ext != '.') sb_addc(&sb, '.');
        sb_adds(&sb, ext);
    }
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}
static Value bi_path_normalize(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "path_normalize expects 1 argument");
    const char *p = arg_str(vm, args, argc, 0, "path_normalize");
    int lead = (p[0] == '/' || p[0] == '\\') ? 1 : 0;
    size_t n = strlen(p);
    char **parts = (char **)xmalloc((n + 1) * sizeof(char *));
    size_t count = 0;
    size_t i = 0;
    while (i < n) {
        while (i < n && v14_path_sep(p[i])) i++;
        if (i >= n) break;
        size_t st = i;
        while (i < n && !v14_path_sep(p[i])) i++;
        size_t len = i - st;
        if (len == 1 && p[st] == '.') continue;
        if (len == 2 && p[st] == '.' && p[st + 1] == '.') {
            if (count > 0 && !(strcmp(parts[count - 1], "..") == 0)) {
                free(parts[count - 1]);
                count--;
            } else if (!lead) {
                parts[count++] = xstrndup(p + st, len);
            }
            continue;
        }
        parts[count++] = xstrndup(p + st, len);
    }
    StrBuf sb; sb_init(&sb);
    if (lead) sb_addc(&sb, '/');
    for (size_t k = 0; k < count; k++) {
        if (k) sb_addc(&sb, '/');
        sb_adds(&sb, parts[k]);
        free(parts[k]);
    }
    free(parts);
    Value v = vm_text(vm, sb.len ? (sb.data ? sb.data : "") : ".");
    sb_free(&sb);
    return v;
}
static Value bi_file_append_line(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "file_append_line expects 2 arguments");
    const char *path = arg_str(vm, args, argc, 0, "file_append_line");
    const char *line = arg_str(vm, args, argc, 1, "file_append_line");
    FILE *f = fopen(path, "ab");
    if (!f) vm_fail(vm, "file_append_line: cannot open '%s'", path);
    size_t n = strlen(line);
    int need_nl = 1;
    if (n > 0 && line[n - 1] == '\n') need_nl = 0;
    if (n && fwrite(line, 1, n, f) != n) { fclose(f); vm_fail(vm, "file_append_line: write failed for '%s'", path); }
    if (need_nl) {
        char nl = '\n';
        if (fwrite(&nl, 1, 1, f) != 1) { fclose(f); vm_fail(vm, "file_append_line: write failed for '%s'", path); }
    }
    if (fclose(f) != 0) vm_fail(vm, "file_append_line: close failed for '%s'", path);
    return v_int((int64_t)(n + (size_t)need_nl));
}
static Value bi_array_rotate(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_rotate expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_rotate");
    int64_t k = arg_int(vm, args, argc, 1, "array_rotate");
    ArrayVal *r = array_new(a->len);
    if (a->len == 0) return v_array(r);
    int64_t n = (int64_t)a->len;
    int64_t shift = ((k % n) + n) % n;
    for (int64_t i = 0; i < n; i++) r->data[i] = a->data[(size_t)((i + shift) % n)];
    return v_array(r);
}
static Value bi_array_shuffle(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_shuffle expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_shuffle");
    ArrayVal *r = array_new(a->len);
    for (size_t i = 0; i < a->len; i++) r->data[i] = a->data[i];
    if (r->len > 1) {
        for (size_t i = r->len - 1; i > 0; i--) {
            uint64_t pick = 0;
            if (cosmic_random_uniform((uint64_t)(i + 1), &pick) != 0)
                vm_fail(vm, "array_shuffle: OS entropy source unavailable");
            size_t j = (size_t)pick;
            double tmp = r->data[i];
            r->data[i] = r->data[j];
            r->data[j] = tmp;
        }
    }
    return v_array(r);
}
static Value bi_array_rotate_left(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_rotate_left expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_rotate_left");
    ArrayVal *r = array_new(a->len);
    for (size_t i = 0; i < a->len; i++) r->data[i] = a->data[(i + 1) % a->len];
    return v_array(r);
}
static Value bi_array_rotate_right(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_rotate_right expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_rotate_right");
    ArrayVal *r = array_new(a->len);
    for (size_t i = 0; i < a->len; i++) r->data[i] = a->data[(i + a->len - 1) % a->len];
    return v_array(r);
}
static Value bi_text_char_freq(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "text_char_freq expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "text_char_freq");
    const char *needle = arg_str(vm, args, argc, 1, "text_char_freq");
    if (!*needle) vm_fail_or_warn(vm, "text_char_freq needle must not be empty");
    size_t nl = strlen(needle);
    int64_t count = 0;
    const char *p = s;
    while ((p = strstr(p, needle)) != NULL) { count++; p += nl; }
    return v_int(count);
}
static int v17_ascii_ieq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        if (ca != cb) return 0;
    }
    return 1;
}
static Value bi_text_starts_with_ci(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "text_starts_with_ci expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "text_starts_with_ci");
    const char *pre = arg_str(vm, args, argc, 1, "text_starts_with_ci");
    size_t pl = strlen(pre), sl = strlen(s);
    if (pl > sl) return v_int(0);
    return v_int(v17_ascii_ieq_n(s, pre, pl));
}
static Value bi_text_ends_with_ci(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "text_ends_with_ci expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "text_ends_with_ci");
    const char *suf = arg_str(vm, args, argc, 1, "text_ends_with_ci");
    size_t sl = strlen(s), fl = strlen(suf);
    if (fl > sl) return v_int(0);
    return v_int(v17_ascii_ieq_n(s + sl - fl, suf, fl));
}
