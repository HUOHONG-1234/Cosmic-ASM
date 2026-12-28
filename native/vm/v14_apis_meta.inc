/* v14 Meta/JSON/Hash (17) APIs. */

static Value bi_type_of(Vm *vm, Value *args, int argc) {
    (void)vm;
    if (argc != 1) vm_fail_or_warn(vm, "type_of expects 1 argument");
    switch (args[0].tag) {
        case V_NONE: return vm_text(vm, "none");
        case V_INT: return vm_text(vm, "int");
        case V_FLOAT: return vm_text(vm, "float");
        case V_BIGINT: return vm_text(vm, vm->math_mode == MATH_PYINT ? "int" : "bigint");
        case V_TEXT: return vm_text(vm, "text");
        case V_COMPLEX: return vm_text(vm, "complex");
        case V_ARRAY: return vm_text(vm, "array");
        case V_RECORD: return vm_text(vm, "record");
        case V_BYTES: return vm_text(vm, "bytes");
    }
    return vm_text(vm, "unknown");
}
static Value bi_is_none(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_none expects 1 argument"); return v_int(args[0].tag == V_NONE); }
static Value bi_is_int(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_int expects 1 argument"); return v_int(args[0].tag == V_INT || (vm->math_mode == MATH_PYINT && args[0].tag == V_BIGINT)); }
static Value bi_is_float(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_float expects 1 argument"); return v_int(args[0].tag == V_FLOAT); }
static Value bi_is_bigint(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_bigint expects 1 argument"); return v_int(args[0].tag == V_BIGINT && vm->math_mode != MATH_PYINT); }
static Value bi_is_number(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "is_number expects 1 argument");
    VTag t = args[0].tag;
    return v_int(t == V_INT || t == V_FLOAT || t == V_BIGINT);
}
static Value bi_is_text(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_text expects 1 argument"); return v_int(args[0].tag == V_TEXT); }
static Value bi_is_array(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_array expects 1 argument"); return v_int(args[0].tag == V_ARRAY); }
static Value bi_is_record(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_record expects 1 argument"); return v_int(args[0].tag == V_RECORD); }
static Value bi_is_bytes(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_bytes expects 1 argument"); return v_int(args[0].tag == V_BYTES); }
static Value bi_is_complex(Vm *vm, Value *args, int argc) { if (argc != 1) vm_fail_or_warn(vm, "is_complex expects 1 argument"); return v_int(args[0].tag == V_COMPLEX); }

/* ---------- JSON ---------- */
enum { V14_J_NULL = 0, V14_J_BOOL, V14_J_INT, V14_J_BIGINT, V14_J_FLOAT, V14_J_STR, V14_J_ARR, V14_J_OBJ };
typedef struct V14JNode {
    int type;
    int b;
    int64_t i;
    double d;
    BigInt *big;
    char *s;
    struct V14JNode **vals;
    char **keys;
    int n, cap;
} V14JNode;

static void v14_jfree(V14JNode *n) {
    if (!n) return;
    if (n->big) bi_free_raw(n->big);
    free(n->s);
    for (int i = 0; i < n->n; i++) {
        v14_jfree(n->vals[i]);
        if (n->keys) free(n->keys[i]);
    }
    free(n->vals);
    free(n->keys);
    free(n);
}
static V14JNode *v14_jnew(int type) {
    V14JNode *n = (V14JNode *)xcalloc(1, sizeof(V14JNode));
    n->type = type;
    return n;
}
static int v14_jpush(V14JNode *c, char *key, V14JNode *v) {
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 8;
        c->vals = (V14JNode **)xrealloc(c->vals, (size_t)nc * sizeof(V14JNode *));
        if (c->type == V14_J_OBJ)
            c->keys = (char **)xrealloc(c->keys, (size_t)nc * sizeof(char *));
        c->cap = nc;
    }
    c->vals[c->n] = v;
    if (c->type == V14_J_OBJ) c->keys[c->n] = key;
    c->n++;
    return 1;
}
static void v14_json_escape(StrBuf *sb, const char *s) {
    sb_addc(sb, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        switch (c) {
            case '"': sb_adds(sb, "\\\""); break;
            case '\\': sb_adds(sb, "\\\\"); break;
            case '\b': sb_adds(sb, "\\b"); break;
            case '\f': sb_adds(sb, "\\f"); break;
            case '\n': sb_adds(sb, "\\n"); break;
            case '\r': sb_adds(sb, "\\r"); break;
            case '\t': sb_adds(sb, "\\t"); break;
            default:
                if (c < 0x20) sb_addf(sb, "\\u%04x", (unsigned)c);
                else sb_addc(sb, (char)c);
                break;
        }
    }
    sb_addc(sb, '"');
}
static void v14_json_double(StrBuf *sb, double d) {
    if (!isfinite(d)) { sb_adds(sb, "null"); return; }
    char buf[64];
    snprintf(buf, sizeof buf, "%.17g", d);
    sb_adds(sb, buf);
}

static void v14_json_skip_ws(const char **p) {
    while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') (*p)++;
}
static int v14_json_hex4(const char **p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = v14_hex_val((unsigned char)(*p)[i]);
        if (h < 0) return 0;
        v = (v << 4) | (uint32_t)h;
    }
    *p += 4;
    *out = v;
    return 1;
}
static int v14_json_parse_string(const char **p, char **out) {
    if (**p != '"') return 0;
    (*p)++;
    StrBuf sb; sb_init(&sb);
    for (;;) {
        unsigned char c = (unsigned char)**p;
        if (!c) { sb_free(&sb); return 0; }
        (*p)++;
        if (c == '"') break;
        if (c < 0x20) { sb_free(&sb); return 0; }
        if (c == '\\') {
            unsigned char e = (unsigned char)**p;
            if (!e) { sb_free(&sb); return 0; }
            (*p)++;
            switch (e) {
                case '"': sb_addc(&sb, '"'); break;
                case '\\': sb_addc(&sb, '\\'); break;
                case '/': sb_addc(&sb, '/'); break;
                case 'b': sb_addc(&sb, '\b'); break;
                case 'f': sb_addc(&sb, '\f'); break;
                case 'n': sb_addc(&sb, '\n'); break;
                case 'r': sb_addc(&sb, '\r'); break;
                case 't': sb_addc(&sb, '\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!v14_json_hex4(p, &cp)) { sb_free(&sb); return 0; }
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if ((*p)[0] != '\\' || (*p)[1] != 'u') { sb_free(&sb); return 0; }
                        *p += 2;
                        uint32_t lo = 0;
                        if (!v14_json_hex4(p, &lo) || lo < 0xDC00 || lo > 0xDFFF) { sb_free(&sb); return 0; }
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        sb_free(&sb);
                        return 0;
                    }
                    if (cp == 0) { sb_free(&sb); return 0; }
                    char tmp[4];
                    size_t l = v14_utf8_put(tmp, cp);
                    if (!l) { sb_free(&sb); return 0; }
                    sb_add(&sb, tmp, l);
                    break;
                }
                default: sb_free(&sb); return 0;
            }
        } else {
            sb_addc(&sb, (char)c);
        }
    }
    sb_addc(&sb, 0);
    *out = sb_detach(&sb);
    return 1;
}
static V14JNode *v14_json_parse_value(const char **p, int depth, int *ok);
static V14JNode *v14_json_parse_number(const char **p, int *ok) {
    const char *start = *p;
    const char *q = *p;
    if (*q == '-') q++;
    if (*q == '0') {
        q++;
        if (*q >= '0' && *q <= '9') { *ok = 0; return NULL; }
    } else if (*q >= '1' && *q <= '9') {
        while (*q >= '0' && *q <= '9') q++;
    } else { *ok = 0; return NULL; }
    int is_float = 0;
    if (*q == '.') {
        is_float = 1; q++;
        if (!(*q >= '0' && *q <= '9')) { *ok = 0; return NULL; }
        while (*q >= '0' && *q <= '9') q++;
    }
    if (*q == 'e' || *q == 'E') {
        is_float = 1; q++;
        if (*q == '+' || *q == '-') q++;
        if (!(*q >= '0' && *q <= '9')) { *ok = 0; return NULL; }
        while (*q >= '0' && *q <= '9') q++;
    }
    size_t len = (size_t)(q - start);
    if (len >= 1100) { *ok = 0; return NULL; }
    char buf[1100];
    memcpy(buf, start, len);
    buf[len] = 0;
    V14JNode *n = NULL;
    if (!is_float) {
        errno = 0;
        char *end = NULL;
        long long v = strtoll(buf, &end, 10);
        if (errno != ERANGE && end && *end == 0) {
            n = v14_jnew(V14_J_INT);
            n->i = (int64_t)v;
        } else if (errno == ERANGE && end && *end == 0) {
            n = v14_jnew(V14_J_BIGINT);
            /* untracked: v14_jfree frees it with bi_free_raw outside the GC */
            GcHeap *prev_gc = gc_set_current_heap(NULL);
            n->big = bi_from_text(buf);
            gc_set_current_heap(prev_gc);
        } else {
            is_float = 1;
        }
    }
    if (!n && is_float) {
        errno = 0;
        char *end = NULL;
        double d = strtod(buf, &end);
        if (errno == ERANGE || !end || *end || !isfinite(d)) { *ok = 0; return NULL; }
        n = v14_jnew(V14_J_FLOAT);
        n->d = d;
    }
    if (!n) { *ok = 0; return NULL; }
    *p = q;
    return n;
}
static V14JNode *v14_json_parse_value(const char **p, int depth, int *ok) {
    if (depth > 128) { *ok = 0; return NULL; }
    v14_json_skip_ws(p);
    char c = **p;
    if (!c) { *ok = 0; return NULL; }
    if (c == 'n') {
        if (strncmp(*p, "null", 4) != 0) { *ok = 0; return NULL; }
        *p += 4;
        return v14_jnew(V14_J_NULL);
    }
    if (c == 't') {
        if (strncmp(*p, "true", 4) != 0) { *ok = 0; return NULL; }
        *p += 4;
        V14JNode *n = v14_jnew(V14_J_BOOL); n->b = 1; return n;
    }
    if (c == 'f') {
        if (strncmp(*p, "false", 5) != 0) { *ok = 0; return NULL; }
        *p += 5;
        return v14_jnew(V14_J_BOOL);
    }
    if (c == '"') {
        char *s = NULL;
        if (!v14_json_parse_string(p, &s)) { *ok = 0; return NULL; }
        V14JNode *n = v14_jnew(V14_J_STR); n->s = s; return n;
    }
    if (c == '[') {
        (*p)++;
        V14JNode *arr = v14_jnew(V14_J_ARR);
        v14_json_skip_ws(p);
        if (**p == ']') { (*p)++; return arr; }
        for (;;) {
            V14JNode *v = v14_json_parse_value(p, depth + 1, ok);
            if (!*ok || !v) { v14_jfree(arr); return NULL; }
            v14_jpush(arr, NULL, v);
            v14_json_skip_ws(p);
            if (**p == ',') { (*p)++; continue; }
            if (**p == ']') { (*p)++; return arr; }
            *ok = 0; v14_jfree(arr); return NULL;
        }
    }
    if (c == '{') {
        (*p)++;
        V14JNode *obj = v14_jnew(V14_J_OBJ);
        v14_json_skip_ws(p);
        if (**p == '}') { (*p)++; return obj; }
        for (;;) {
            v14_json_skip_ws(p);
            char *key = NULL;
            if (!v14_json_parse_string(p, &key)) { *ok = 0; v14_jfree(obj); return NULL; }
            v14_json_skip_ws(p);
            if (**p != ':') { free(key); *ok = 0; v14_jfree(obj); return NULL; }
            (*p)++;
            V14JNode *v = v14_json_parse_value(p, depth + 1, ok);
            if (!*ok || !v) { free(key); v14_jfree(obj); return NULL; }
            v14_jpush(obj, key, v);
            v14_json_skip_ws(p);
            if (**p == ',') { (*p)++; continue; }
            if (**p == '}') { (*p)++; return obj; }
            *ok = 0; v14_jfree(obj); return NULL;
        }
    }
    if (c == '-' || (c >= '0' && c <= '9')) return v14_json_parse_number(p, ok);
    *ok = 0;
    return NULL;
}
static void v14_jdump(StrBuf *sb, const V14JNode *n) {
    switch (n->type) {
        case V14_J_NULL: sb_adds(sb, "null"); break;
        case V14_J_BOOL: sb_adds(sb, n->b ? "true" : "false"); break;
        case V14_J_INT: sb_addf(sb, "%lld", (long long)n->i); break;
        case V14_J_BIGINT: { char *t = bi_to_text(n->big); sb_adds(sb, t); free(t); break; }
        case V14_J_FLOAT: v14_json_double(sb, n->d); break;
        case V14_J_STR: v14_json_escape(sb, n->s ? n->s : ""); break;
        case V14_J_ARR:
            sb_addc(sb, '[');
            for (int i = 0; i < n->n; i++) { if (i) sb_addc(sb, ','); v14_jdump(sb, n->vals[i]); }
            sb_addc(sb, ']');
            break;
        case V14_J_OBJ:
            sb_addc(sb, '{');
            for (int i = 0; i < n->n; i++) {
                if (i) sb_addc(sb, ',');
                v14_json_escape(sb, n->keys[i] ? n->keys[i] : "");
                sb_addc(sb, ':');
                v14_jdump(sb, n->vals[i]);
            }
            sb_addc(sb, '}');
            break;
    }
}

static void v14_json_encode_value(StrBuf *sb, const Value *v, int depth, int *ok) {
    if (!*ok) return;
    if (depth > 128) { *ok = 0; return; }
    switch (v->tag) {
        case V_NONE: sb_adds(sb, "null"); break;
        case V_INT: sb_addf(sb, "%lld", (long long)v->u.i); break;
        case V_FLOAT: v14_json_double(sb, v->u.f); break;
        case V_TEXT: v14_json_escape(sb, v->u.s ? v->u.s : ""); break;
        case V_BIGINT: { char *t = bi_to_text(v->u.big); sb_adds(sb, t); free(t); break; }
        case V_COMPLEX:
            sb_adds(sb, "{\"re\":"); v14_json_double(sb, v->u.c.re);
            sb_adds(sb, ",\"im\":"); v14_json_double(sb, v->u.c.im); sb_addc(sb, '}');
            break;
        case V_BYTES: {
            size_t n = v->u.bytes->len;
            char *b64 = (char *)xcalloc(4 * ((n + 2) / 3) + 1, 1);
            cosmic_base64_encode(v->u.bytes->data, n, 0, 1, b64);
            sb_adds(sb, "{\"base64\":\""); sb_adds(sb, b64); sb_adds(sb, "\"}");
            free(b64);
            break;
        }
        case V_ARRAY: {
            ArrayVal *a = v->u.arr;
            if (a->is_matrix) {
                sb_addc(sb, '[');
                for (size_t r = 0; r < a->rows; r++) {
                    if (r) sb_addc(sb, ',');
                    sb_addc(sb, '[');
                    for (size_t c = 0; c < a->cols; c++) {
                        if (c) sb_addc(sb, ',');
                        v14_json_double(sb, a->data[r * a->cols + c]);
                    }
                    sb_addc(sb, ']');
                }
                sb_addc(sb, ']');
            } else {
                sb_addc(sb, '[');
                for (size_t i = 0; i < a->len; i++) {
                    if (i) sb_addc(sb, ',');
                    v14_json_double(sb, a->data[i]);
                }
                sb_addc(sb, ']');
            }
            break;
        }
        case V_RECORD: {
            RecordVal *r = v->u.rec;
            sb_addc(sb, '[');
            for (int i = 0; i < r->nfields; i++) {
                if (i) sb_addc(sb, ',');
                v14_json_encode_value(sb, &r->fields[i], depth + 1, ok);
            }
            sb_addc(sb, ']');
            break;
        }
    }
}

static Value bi_json_encode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "json_encode expects 1 argument");
    StrBuf sb; sb_init(&sb);
    int ok = 1;
    v14_json_encode_value(&sb, &args[0], 0, &ok);
    if (!ok) { sb_free(&sb); vm_fail(vm, "json_encode: unsupported value or nesting too deep"); }
    Value v = vm_text(vm, sb.data ? sb.data : "");
    sb_free(&sb);
    return v;
}

static Value bi_json_decode(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "json_decode expects 1 argument");
    const char *s = arg_str(vm, args, argc, 0, "json_decode");
    const char *p = s;
    int ok = 1;
    V14JNode *root = v14_json_parse_value(&p, 0, &ok);
    if (!root || !ok) { v14_jfree(root); vm_fail_or_warn(vm, "json_decode: invalid JSON"); return v_none(); }
    v14_json_skip_ws(&p);
    if (*p) { v14_jfree(root); vm_fail_or_warn(vm, "json_decode: trailing characters after JSON value"); return v_none(); }
    Value out = v_none();
    if (root->type == V14_J_NULL) out = v_none();
    else if (root->type == V14_J_BOOL) out = v_int(root->b ? 1 : 0);
    else if (root->type == V14_J_INT) out = v_int(root->i);
    else if (root->type == V14_J_BIGINT) { out = v_bigint(root->big); root->big = NULL; }
    else if (root->type == V14_J_FLOAT) out = v_float(root->d);
    else if (root->type == V14_J_STR) out = vm_text(vm, root->s ? root->s : "");
    else {
        StrBuf sb; sb_init(&sb);
        v14_jdump(&sb, root);
        out = vm_text(vm, sb.data ? sb.data : "");
        sb_free(&sb);
    }
    v14_jfree(root);
    return out;
}

/* ---------- Hashes / UUID ---------- */
static uint32_t v14_fnv1a32(const unsigned char *d, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= 16777619u; }
    return h;
}
static uint64_t v14_fnv1a64(const unsigned char *d, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= 1099511628211ULL; }
    return h;
}
static uint32_t v14_adler32(const unsigned char *d, size_t n) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; i++) {
        a = (a + d[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}
static Value bi_fnv1a32(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "fnv1a32 expects 1 argument");
    BinArg b = bin_arg(vm, args, argc, 0, "fnv1a32", 1);
    uint32_t h = v14_fnv1a32(b.data, b.len);
    bin_release(&b);
    return v_int((int64_t)h);
}
static Value bi_fnv1a64(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "fnv1a64 expects 1 argument");
    BinArg b = bin_arg(vm, args, argc, 0, "fnv1a64", 1);
    uint64_t h = v14_fnv1a64(b.data, b.len);
    bin_release(&b);
    return v_int((int64_t)h);
}
static Value bi_adler32(Vm *vm, Value *args, int argc) {
    if (argc != 1) vm_fail_or_warn(vm, "adler32 expects 1 argument");
    BinArg b = bin_arg(vm, args, argc, 0, "adler32", 1);
    uint32_t h = v14_adler32(b.data, b.len);
    bin_release(&b);
    return v_int((int64_t)h);
}
static Value bi_uuid_v4(Vm *vm, Value *args, int argc) {
    (void)args;
    if (argc != 0) vm_fail_or_warn(vm, "uuid_v4 expects no arguments");
    unsigned char b[16];
    v14_random_fill(vm, b, sizeof b, "uuid_v4");
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40);
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);
    char out[40];
    snprintf(out, sizeof out,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return vm_text(vm, out);
}
