/* v14 Text (16) and Array/Matrix (24) APIs. */

static Value bi_split_text(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "split_text expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "split_text");
    const char *sep = arg_str(vm, args, argc, 1, "split_text");
    char **parts = NULL;
    int n = split_into(s, sep, &parts);
    StrBuf sb; sb_init(&sb);
    for (int i = 0; i < n; i++) {
        if (i) sb_addc(&sb, '\n');
        sb_adds(&sb, parts[i]);
        free(parts[i]);
    }
    free(parts);
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}

static Value bi_trim_left(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "trim_left expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "trim_left");
    size_t a = 0, b = strlen(s);
    while (a < b && v14_is_ws_ascii((unsigned char)s[a])) a++;
    return vm_text(vm, s + a);
}

static Value bi_trim_right(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "trim_right expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "trim_right");
    size_t b = strlen(s);
    while (b > 0 && v14_is_ws_ascii((unsigned char)s[b - 1])) b--;
    return vm_text(vm, xstrndup(s, b));
}

static Value bi_reverse_text(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "reverse_text expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "reverse_text");
    size_t n = strlen(s);
    size_t *starts = (size_t *)xmalloc((n ? n : 1) * sizeof(size_t));
    size_t *lens = (size_t *)xmalloc((n ? n : 1) * sizeof(size_t));
    size_t count = 0, i = 0;
    const unsigned char *us = (const unsigned char *)s;
    while (i < n) {
        uint32_t cp;
        size_t l = v14_utf8_decode(us + i, n - i, &cp);
        starts[count] = i;
        lens[count] = l;
        count++;
        i += l;
    }
    char *out = (char *)xmalloc(n + 1);
    size_t pos = 0;
    for (size_t k = count; k > 0; k--) {
        memcpy(out + pos, s + starts[k - 1], lens[k - 1]);
        pos += lens[k - 1];
    }
    out[pos] = 0;
    free(starts); free(lens);
    Value v = vm_text(vm, out);
    free(out);
    return v;
}

static Value v14_text_all_class(Vm *vm, Value *args, int argc, const char *who, int kind) {
    if (argc != 1) vm_fail_or_warn(vm, "%s expects 1 argument", who);
    const char *s = arg_str(vm, args, argc, 0, who);
    if (!*s) return v_int(0);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        int ok = 0;
        if (kind == 0) ok = (c >= '0' && c <= '9');
        else if (kind == 1) ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        else if (kind == 2) ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        else ok = v14_is_ws_ascii(c);
        if (!ok) return v_int(0);
    }
    return v_int(1);
}
static Value bi_is_digit(Vm *vm, Value *args, int argc) { return v14_text_all_class(vm, args, argc, "is_digit", 0); }
static Value bi_is_alpha(Vm *vm, Value *args, int argc) { return v14_text_all_class(vm, args, argc, "is_alpha", 1); }
static Value bi_is_alnum(Vm *vm, Value *args, int argc) { return v14_text_all_class(vm, args, argc, "is_alnum", 2); }
static Value bi_is_space(Vm *vm, Value *args, int argc) { return v14_text_all_class(vm, args, argc, "is_space", 3); }

static Value bi_utf8_len(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "utf8_len expects 1 argument");
    return v_int((int64_t)utf8_length(arg_str(vm, args, argc, 0, "utf8_len")));
}

static Value bi_utf8_at(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "utf8_at expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "utf8_at");
    int64_t idx = v14_arg_i64(vm, args, argc, 1, "utf8_at");
    if (idx < 0) vm_fail_or_warn(vm, "utf8_at index out of range");
    size_t n = strlen(s), i = 0;
    int64_t cur = 0;
    const unsigned char *us = (const unsigned char *)s;
    while (i < n) {
        uint32_t cp = 0;
        size_t l = v14_utf8_decode(us + i, n - i, &cp);
        if (cur == idx) return v_int((int64_t)cp);
        cur++;
        i += l;
    }
    vm_fail_or_warn(vm, "utf8_at index out of range");
    return v_none();
}

static Value bi_index_of(Vm *vm, Value *args, int argc) {
    if (argc != 2 && argc != 3) vm_fail_or_warn(vm, "index_of expects 2 or 3 arguments");
    const char *s = arg_str(vm, args, argc, 0, "index_of");
    const char *sub = arg_str(vm, args, argc, 1, "index_of");
    int64_t start = argc == 3 ? v14_arg_i64(vm, args, argc, 2, "index_of") : 0;
    size_t n = strlen(s);
    if (start < 0) start = 0;
    if ((size_t)start > n) return v_int(-1);
    if (!*sub) return v_int(start);
    const char *hit = strstr(s + start, sub);
    return v_int(hit ? (int64_t)(hit - s) : -1);
}

static Value bi_last_index_of(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "last_index_of expects 2 arguments");
    const char *s = arg_str(vm, args, argc, 0, "last_index_of");
    const char *sub = arg_str(vm, args, argc, 1, "last_index_of");
    size_t n = strlen(s), sn = strlen(sub);
    if (sn == 0) return v_int((int64_t)n);
    const char *p = s, *last = NULL;
    while ((p = strstr(p, sub)) != NULL) {
        last = p;
        p++;
    }
    return v_int(last ? (int64_t)(last - s) : -1);
}

static Value bi_url_encode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "url_encode expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "url_encode");
    size_t n = strlen(s);
    char *out = (char *)xmalloc(3 * n + 1);
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hx[c >> 4];
            out[o++] = hx[c & 15];
        }
    }
    out[o] = 0;
    Value v = vm_text(vm, out);
    free(out);
    return v;
}

static Value bi_url_decode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "url_decode expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "url_decode");
    size_t n = strlen(s);
    char *out = (char *)xmalloc(n + 1);
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '+') {
            out[o++] = ' ';
        } else if (c == '%') {
            if (i + 2 >= n) { free(out); vm_fail(vm, "url_decode: incomplete percent escape"); }
            int hi = v14_hex_val((unsigned char)s[i + 1]), lo = v14_hex_val((unsigned char)s[i + 2]);
            if (hi < 0 || lo < 0) { free(out); vm_fail_or_warn(vm, "url_decode: invalid percent escape"); }
            unsigned char b = (unsigned char)((hi << 4) | lo);
            if (b == 0) { free(out); vm_fail(vm, "url_decode: NUL byte is not supported in text"); }
            out[o++] = (char)b;
            i += 2;
        } else {
            out[o++] = c;
        }
    }
    out[o] = 0;
    Value v = vm_text(vm, out);
    free(out);
    return v;
}

static Value bi_text_lines(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "text_lines expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "text_lines");
    size_t n = strlen(s), o = 0;
    char *out = (char *)xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) if (s[i] != '\r') out[o++] = s[i];
    out[o] = 0;
    Value v = vm_text(vm, out);
    free(out);
    return v;
}

static Value bi_equals_ci(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "equals_ci expects 2 arguments");
    return v_int(v14_ascii_ieq(arg_str(vm, args, argc, 0, "equals_ci"), arg_str(vm, args, argc, 1, "equals_ci")));
}

/* ---------- Array APIs ---------- */

static Value bi_array_slice(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "array_slice expects 3 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_slice");
    int64_t start = v14_arg_i64(vm, args, argc, 1, "array_slice");
    int64_t count = v14_arg_i64(vm, args, argc, 2, "array_slice");
    if (start < 0) start = 0;
    if ((size_t)start > a->len) start = (int64_t)a->len;
    if (count < 0) count = 0;
    size_t avail = a->len - (size_t)start;
    size_t take = (uint64_t)count > avail ? avail : (size_t)count;
    ArrayVal *r = array_new(take);
    if (take) memcpy(r->data, a->data + start, take * sizeof(double));
    return v_array(r);
}

static Value bi_array_concat(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_concat expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_concat");
    ArrayVal *b = arg_arr(vm, args, argc, 1, "array_concat");
    ArrayVal *r = array_new(a->len + b->len);
    if (a->len) memcpy(r->data, a->data, a->len * sizeof(double));
    if (b->len) memcpy(r->data + a->len, b->data, b->len * sizeof(double));
    return v_array(r);
}

static Value bi_array_insert(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "array_insert expects 3 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_insert");
    int64_t idx = v14_arg_i64(vm, args, argc, 1, "array_insert");
    double val = arg_num(vm, args, argc, 2, "array_insert");
    if (idx < 0 || (size_t)idx > a->len) vm_fail_or_warn(vm, "array_insert index out of range");
    ArrayVal *r = array_new(a->len + 1);
    if (idx > 0) memcpy(r->data, a->data, (size_t)idx * sizeof(double));
    r->data[idx] = val;
    if (a->len - (size_t)idx) memcpy(r->data + idx + 1, a->data + idx, (a->len - (size_t)idx) * sizeof(double));
    return v_array(r);
}

static Value bi_array_remove(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_remove expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_remove");
    int64_t idx = v14_arg_i64(vm, args, argc, 1, "array_remove");
    if (idx < 0 || (size_t)idx >= a->len) vm_fail_or_warn(vm, "array_remove index out of range");
    ArrayVal *r = array_new(a->len - 1);
    if (idx > 0) memcpy(r->data, a->data, (size_t)idx * sizeof(double));
    if (a->len - (size_t)idx - 1) memcpy(r->data + idx, a->data + idx + 1, (a->len - (size_t)idx - 1) * sizeof(double));
    return v_array(r);
}

static Value bi_array_pop(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_pop expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_pop");
    if (a->len == 0) vm_fail(vm, "array_pop on empty array");
    ArrayVal *r = array_new(a->len - 1);
    if (a->len > 1) memcpy(r->data, a->data, (a->len - 1) * sizeof(double));
    return v_array(r);
}

static Value bi_array_first(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_first expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_first");
    if (a->len == 0) vm_fail(vm, "array_first on empty array");
    return v_float(a->data[0]);
}

static Value bi_array_last(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_last expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_last");
    if (a->len == 0) vm_fail(vm, "array_last on empty array");
    return v_float(a->data[a->len - 1]);
}

static Value bi_array_contains(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_contains expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_contains");
    double v = arg_num(vm, args, argc, 1, "array_contains");
    for (size_t i = 0; i < a->len; i++) if (a->data[i] == v) return v_int(1);
    return v_int(0);
}

static Value bi_array_count(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_count expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_count");
    double v = arg_num(vm, args, argc, 1, "array_count");
    int64_t n = 0;
    for (size_t i = 0; i < a->len; i++) if (a->data[i] == v) n++;
    return v_int(n);
}

static Value bi_array_unique(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_unique expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_unique");
    double *tmp = (double *)xmalloc((a->len ? a->len : 1) * sizeof(double));
    size_t n = 0;
    for (size_t i = 0; i < a->len; i++) {
        int seen = 0;
        for (size_t j = 0; j < n; j++) if (tmp[j] == a->data[i]) { seen = 1; break; }
        if (!seen) tmp[n++] = a->data[i];
    }
    ArrayVal *r = array_new(n);
    if (n) memcpy(r->data, tmp, n * sizeof(double));
    free(tmp);
    return v_array(r);
}

static Value bi_array_range(Vm *vm, Value *args, int argc) {
    if (argc != 2 && argc != 3) vm_fail_or_warn(vm, "array_range expects 2 or 3 arguments");
    double start = arg_num(vm, args, argc, 0, "array_range");
    double stop = arg_num(vm, args, argc, 1, "array_range");
    double step = argc == 3 ? arg_num(vm, args, argc, 2, "array_range") : 1.0;
    if (step == 0.0 || !isfinite(step) || !isfinite(start) || !isfinite(stop)) vm_fail_or_warn(vm, "array_range step must be finite and non-zero");
    size_t cap = 16, n = 0;
    double *tmp = (double *)xmalloc(cap * sizeof(double));
    double x = start;
    while (step > 0 ? x < stop : x > stop) {
        if (n == cap) {
            if (cap >= 10000000) { free(tmp); vm_fail(vm, "array_range result is too large"); }
            cap *= 2;
            tmp = (double *)xrealloc(tmp, cap * sizeof(double));
        }
        tmp[n++] = x;
        x += step;
    }
    ArrayVal *r = array_new(n);
    if (n) memcpy(r->data, tmp, n * sizeof(double));
    free(tmp);
    return v_array(r);
}

static Value bi_array_flatten(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_flatten expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_flatten");
    ArrayVal *r = array_new(a->len);
    if (a->len) memcpy(r->data, a->data, a->len * sizeof(double));
    return v_array(r);
}

static Value bi_array_zip(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "array_zip expects 2 arguments");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_zip");
    ArrayVal *b = arg_arr(vm, args, argc, 1, "array_zip");
    size_t n = a->len < b->len ? a->len : b->len;
    ArrayVal *r = array_new(2 * n);
    for (size_t i = 0; i < n; i++) {
        r->data[2 * i] = a->data[i];
        r->data[2 * i + 1] = b->data[i];
    }
    return v_array(r);
}

static Value bi_array_enumerate(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_enumerate expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_enumerate");
    ArrayVal *r = array_new(2 * a->len);
    for (size_t i = 0; i < a->len; i++) {
        r->data[2 * i] = (double)i;
        r->data[2 * i + 1] = a->data[i];
    }
    return v_array(r);
}

static Value bi_array_min_index(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_min_index expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_min_index");
    if (a->len == 0) vm_fail_or_warn(vm, "array_min_index on empty array");
    size_t best = 0;
    for (size_t i = 1; i < a->len; i++) if (a->data[i] < a->data[best]) best = i;
    return v_int((int64_t)best);
}

static Value bi_array_max_index(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_max_index expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_max_index");
    if (a->len == 0) vm_fail_or_warn(vm, "array_max_index on empty array");
    size_t best = 0;
    for (size_t i = 1; i < a->len; i++) if (a->data[i] > a->data[best]) best = i;
    return v_int((int64_t)best);
}

static Value bi_array_product(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "array_product expects 1 argument");
    ArrayVal *a = arg_arr(vm, args, argc, 0, "array_product");
    double p = 1.0;
    for (size_t i = 0; i < a->len; i++) p *= a->data[i];
    return v_float(p);
}

/* ---------- Matrix APIs ---------- */

static ArrayVal *v14_matrix_new(size_t rows, size_t cols) {
    ArrayVal *m = array_new(rows * cols);
    m->rows = rows;
    m->cols = cols;
    m->is_matrix = 1;
    return m;
}

/* v23.5: result matrix whose data buffer is not zero-filled first; only for
 * builtins that overwrite every element (matrix_add/sub/scale). */
static ArrayVal *v14_matrix_new_uninit(size_t rows, size_t cols) {
    size_t len = rows * cols;
    ArrayVal *m = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
    m->len = len;
    m->rows = rows;
    m->cols = cols;
    m->is_matrix = 1;
    m->data = (double *)gc_data_alloc((len ? len : 1) * sizeof(double), 0);
    return m;
}

static Value bi_matrix_identity(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "matrix_identity expects 1 argument");
    int64_t n = v14_arg_i64(vm, args, argc, 0, "matrix_identity");
    if (n < 0 || n > 10000) vm_fail_or_warn(vm, "matrix_identity size out of range");
    ArrayVal *m = v14_matrix_new((size_t)n, (size_t)n);
    for (int64_t i = 0; i < n; i++) m->data[(size_t)i * (size_t)n + (size_t)i] = 1.0;
    return v_array(m);
}

static Value v14_matrix_pair(Vm *vm, Value *args, int argc, const char *who, int op) {
    if (argc != 2) vm_fail_or_warn(vm, "%s expects 2 arguments", who);
    ArrayVal *a = need_matrix(vm, args, argc, 0, who);
    ArrayVal *b = need_matrix(vm, args, argc, 1, who);
    if (a->rows != b->rows || a->cols != b->cols) vm_fail_or_warn(vm, "%s dimensions do not match", who);
    ArrayVal *r = v14_matrix_new_uninit(a->rows, a->cols);
    if (op == 0) kd_vec_add(r->data, a->data, b->data, a->len);
    else kd_vec_sub(r->data, a->data, b->data, a->len);
    return v_array(r);
}
static Value bi_matrix_add(Vm *vm, Value *args, int argc) { return v14_matrix_pair(vm, args, argc, "matrix_add", 0); }
static Value bi_matrix_sub(Vm *vm, Value *args, int argc) { return v14_matrix_pair(vm, args, argc, "matrix_sub", 1); }

static Value bi_matrix_scale(Vm *vm, Value *args, int argc) {
    if (argc != 2) vm_fail_or_warn(vm, "matrix_scale expects 2 arguments");
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_scale");
    double k = arg_num(vm, args, argc, 1, "matrix_scale");
    ArrayVal *r = v14_matrix_new_uninit(a->rows, a->cols);
    kd_vec_scale(r->data, a->data, k, a->len);
    return v_array(r);
}

static Value bi_matrix_trace(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "matrix_trace expects 1 argument");
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_trace");
    if (a->rows != a->cols) vm_fail_or_warn(vm, "matrix_trace requires a square matrix");
    double s = 0;
    for (size_t i = 0; i < a->rows; i++) s += a->data[i * a->cols + i];
    return v_float(s);
}

static Value bi_matrix_get(Vm *vm, Value *args, int argc) {
    if (argc != 3) vm_fail_or_warn(vm, "matrix_get expects 3 arguments");
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_get");
    int64_t r = v14_arg_i64(vm, args, argc, 1, "matrix_get");
    int64_t c = v14_arg_i64(vm, args, argc, 2, "matrix_get");
    if (r < 0 || (size_t)r >= a->rows || c < 0 || (size_t)c >= a->cols) vm_fail_or_warn(vm, "matrix_get index out of range");
    return v_float(a->data[(size_t)r * a->cols + (size_t)c]);
}

static Value bi_matrix_set(Vm *vm, Value *args, int argc) {
    if (argc != 4) vm_fail_or_warn(vm, "matrix_set expects 4 arguments");
    ArrayVal *a = need_matrix(vm, args, argc, 0, "matrix_set");
    int64_t r = v14_arg_i64(vm, args, argc, 1, "matrix_set");
    int64_t c = v14_arg_i64(vm, args, argc, 2, "matrix_set");
    double v = arg_num(vm, args, argc, 3, "matrix_set");
    if (r < 0 || (size_t)r >= a->rows || c < 0 || (size_t)c >= a->cols) vm_fail_or_warn(vm, "matrix_set index out of range");
    ArrayVal *out = v14_matrix_new(a->rows, a->cols);
    if (a->len) memcpy(out->data, a->data, a->len * sizeof(double));
    out->data[(size_t)r * out->cols + (size_t)c] = v;
    return v_array(out);
}
