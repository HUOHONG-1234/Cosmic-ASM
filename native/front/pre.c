#include "internal.h"
#include <ctype.h>

/* ============================================================
 * Diagnostics
 * ============================================================ */
void front_diag_free(FrontDiag *diag) {
    if (!diag) return;
    free(diag->message);
    free(diag->file);
    diag->message = NULL;
    diag->file = NULL;
    diag->line = 0;
}
void front_diag_set(FrontDiag *diag, int line, const char *message) {
    if (!diag || diag->message) return;
    diag->line = line;
    diag->message = xstrdup(message ? message : "error");
}
void front_diag_set_origin(FrontDiag *diag, const char *file, int line, const char *message) {
    if (!diag || diag->message) return;
    diag->line = line;
    diag->file = file ? xstrdup(file) : NULL;
    diag->message = xstrdup(message ? message : "error");
}

/* ---------- v15/IDE source line map ---------- */
void front_line_map_free(FrontLineMap *map) {
    if (!map) return;
    for (int i = 0; i < map->n; i++) free(map->v[i].file);
    free(map->v);
    map->v = NULL;
    map->n = 0;
    map->cap = 0;
}

static void flm_push(FrontLineMap *map, const char *file, int line) {
    if (!map) return;
    if (map->n == map->cap) {
        map->cap = map->cap ? map->cap * 2 : 128;
        map->v = xrealloc(map->v, (size_t)map->cap * sizeof(FrontLineOrigin));
    }
    map->v[map->n].file = file ? xstrdup(file) : NULL;
    map->v[map->n].line = line;
    map->n++;
}

void front_line_map_copy(FrontLineMap *dst, const FrontLineMap *src) {
    if (!dst) return;
    if (!src) return;
    for (int i = 0; i < src->n; i++) flm_push(dst, src->v[i].file, src->v[i].line);
}

void front_line_map_resolve(const FrontLineMap *map, int gen_line, const char **file_out, int *line_out) {
    if (file_out) *file_out = NULL;
    if (line_out) *line_out = gen_line;
    if (!map || gen_line < 1 || gen_line > map->n) return;
    if (file_out) *file_out = map->v[gen_line - 1].file;
    if (line_out) *line_out = map->v[gen_line - 1].line;
}

/* ============================================================
 * Line splitting / small helpers
 * ============================================================ */
char *trim_dup(const char *s) { return str_trim(s); }

LineList split_lines(const char *source) {
    LineList ll = { NULL, 0 };
    int cap = 0;
    int number = 0;
    const char *p = source;
    while (*p || number == 0) {
        const char *start = p;
        while (*p && *p != '\n') p++;
        size_t len = (size_t)(p - start);
        if (len > 0 && start[len - 1] == '\r') len--;
        number++;
        char *trimmed = str_trim(xstrndup(start, len));
        Line line;
        line.number = number;
        line.hash_prefix = 0;
        if (trimmed[0] == '#' && trimmed[1] != '%' && (isalpha((unsigned char)trimmed[1]) || trimmed[1] == '_')) {
            line.hash_prefix = 1;
            char *stripped = str_trim(xstrdup(trimmed + 1));
            free(trimmed);
            trimmed = stripped;
        }
        line.text = trimmed;
        if (ll.n == cap) { cap = cap ? cap * 2 : 128; ll.v = xrealloc(ll.v, (size_t)cap * sizeof(Line)); }
        ll.v[ll.n++] = line;
        if (!*p) break;
        p++;
    }
    return ll;
}

void free_lines(LineList *ll) {
    for (int i = 0; i < ll->n; i++) free(ll->v[i].text);
    free(ll->v);
    ll->v = NULL; ll->n = 0;
}

char *unescape_json_string(const char *s, size_t n) {
    StrBuf sb; sb_init(&sb);
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\\' && i + 1 < n) {
            char e = s[++i];
            switch (e) {
                case 'n': sb_addc(&sb, '\n'); break;
                case 't': sb_addc(&sb, '\t'); break;
                case 'r': sb_addc(&sb, '\r'); break;
                case 'b': sb_addc(&sb, '\b'); break;
                case 'f': sb_addc(&sb, '\f'); break;
                case '"': sb_addc(&sb, '"'); break;
                case '\\': sb_addc(&sb, '\\'); break;
                case '/': sb_addc(&sb, '/'); break;
                case 'u': {
                    unsigned cp = 0;
                    for (int k = 0; k < 4 && i + 1 < n; k++) {
                        char h = s[++i];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                    }
                    if (cp < 0x80) sb_addc(&sb, (char)cp);
                    else if (cp < 0x800) {
                        sb_addc(&sb, (char)(0xC0 | (cp >> 6)));
                        sb_addc(&sb, (char)(0x80 | (cp & 0x3F)));
                    } else {
                        sb_addc(&sb, (char)(0xE0 | (cp >> 12)));
                        sb_addc(&sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
                        sb_addc(&sb, (char)(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: sb_addc(&sb, e); break;
            }
        } else {
            sb_addc(&sb, c);
        }
    }
    return sb_detach(&sb);
}

/* ============================================================
 * #%include expansion
 * ============================================================ */
typedef struct { char **v; int n, cap; } StrList;
static void sl_push(StrList *l, const char *s) {
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 128; l->v = xrealloc(l->v, (size_t)l->cap * sizeof(char *)); }
    l->v[l->n++] = xstrdup(s);
}

typedef struct {
    FrontDiag *diag;
    char *math_val;
    char *precision_val;
    char *target_val;
    int failed;
} Loader;

static int parse_global_directive(const char *line, char **key_out, char **value_out) {
    const char *p = line;
    if (strncmp(p, "#%", 2) != 0) return 0;
    p += 2;
    while (*p == ' ' || *p == '\t') p++;
    const char *ks = p;
    while (*p && isalpha((unsigned char)*p)) p++;
    size_t klen = (size_t)(p - ks);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '=') return 0;
    p++;
    char *val = str_trim(p);
    char *key = xstrndup(ks, klen);
    for (char *q = key; *q; q++) *q = (char)tolower((unsigned char)*q);
    *key_out = key;
    *value_out = val;
    return 1;
}

static int is_absolute_path(const char *path) {
    if (!path || !*path) return 1;
    if (path[0] == '/' || path[0] == '\\') return 1;
    if (isalpha((unsigned char)path[0]) && path[1] == ':') return 1;
    return 0;
}

static void load_emit(StrList *out, FrontLineMap *map, const char *file, int line, const char *text) {
    sl_push(out, text);
    if (map) flm_push(map, file, line);
}

static void load_recursive(const char *path, StrList *out, FrontLineMap *map, int depth,
                           const char **stack, int stack_n, Loader *ld) {
    if (ld->failed) return;
    if (depth > 16) { front_diag_set_origin(ld->diag, path, 1, "include depth exceeds 16"); ld->failed = 1; return; }
    char *abs = path_absolute(path);
    for (int i = 0; i < stack_n; i++) {
        if (strcmp(stack[i], abs) == 0) {
            char buf[256]; snprintf(buf, sizeof(buf), "include cycle detected: %s", path);
            front_diag_set_origin(ld->diag, abs, 1, buf);
            ld->failed = 1;
            free(abs);
            return;
        }
    }
    char *text = read_file_text(path, NULL);
    if (!text) {
        char buf[512]; snprintf(buf, sizeof(buf), "cannot read source file '%s'", path);
        front_diag_set_origin(ld->diag, abs[0] ? abs : path, 1, buf);
        ld->failed = 1;
        free(abs);
        return;
    }
    LineList ll = split_lines(text);
    free(text);
    const char *next_stack[32];
    for (int i = 0; i < stack_n && i < 31; i++) next_stack[i] = stack[i];
    if (stack_n < 31) next_stack[stack_n] = abs;
    char *dir = path_dirname(path);
    int skip_include_marker = 0;
    for (int i = 0; i < ll.n; i++) {
        const char *line = ll.v[i].text;
        if (skip_include_marker) { skip_include_marker = 0; if (str_ieq(line, "#include")) continue; }
        char *key = NULL, *val = NULL;
        if (parse_global_directive(line, &key, &val)) {
            if (strcmp(key, "math") == 0 || strcmp(key, "precision") == 0 || strcmp(key, "target") == 0) {
                char **slot = strcmp(key, "math") == 0 ? &ld->math_val
                            : strcmp(key, "precision") == 0 ? &ld->precision_val : &ld->target_val;
                if (!*slot) *slot = xstrdup(val);
                else if (strcmp(*slot, val) != 0) {
                    char buf[256];
                    snprintf(buf, sizeof(buf), "conflicting #%%%s declaration", key);
                    front_diag_set_origin(ld->diag, abs, ll.v[i].number, buf);
                    ld->failed = 1;
                }
                free(key); free(val);
                load_emit(out, map, abs, ll.v[i].number, line);
                continue;
            }
            free(key); free(val);
        }
        if (str_starts_ci(line, "#%")) {
            const char *p = line + 2;
            while (*p == ' ' || *p == '\t') p++;
            if (str_starts_ci(p, "include")) {
                p += 7;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '=') {
                    p++;
                    while (*p == ' ' || *p == '\t') p++;
                    if (*p == '"') {
                        p++;
                        const char *start = p;
                        while (*p && *p != '"') p++;
                        char *inc = unescape_json_string(start, (size_t)(p - start));
                        if (is_absolute_path(inc)) {
                            front_diag_set_origin(ld->diag, abs, ll.v[i].number, "include path must be relative");
                            ld->failed = 1;
                            free(inc);
                            break;
                        }
                        char *full = path_join(dir, inc);
                        free(inc);
                        load_recursive(full, out, map, depth + 1, next_stack, stack_n < 31 ? stack_n + 1 : 31, ld);
                        free(full);
                        skip_include_marker = 1;
                        continue;
                    }
                }
            }
        }
        if (ll.v[i].hash_prefix) {
            char *prefixed = xmalloc(strlen(line) + 2);
            prefixed[0] = '#';
            strcpy(prefixed + 1, line);
            load_emit(out, map, abs, ll.v[i].number, prefixed);
            free(prefixed);
            continue;
        }
        load_emit(out, map, abs, ll.v[i].number, line);
    }
    free(dir);
    free_lines(&ll);
    free(abs);
}

char *front_load_source_mapped(const char *path, FrontDiag *diag, FrontLineMap *map) {
    StrList out = { NULL, 0, 0 };
    FrontLineMap local = { NULL, 0, 0 };
    Loader ld = { diag, NULL, NULL, NULL, 0 };
    const char *stack[32];
    load_recursive(path, &out, map ? &local : NULL, 0, stack, 0, &ld);
    free(ld.math_val); free(ld.precision_val); free(ld.target_val);
    if (ld.failed) {
        for (int i = 0; i < out.n; i++) free(out.v[i]);
        free(out.v);
        front_line_map_free(&local);
        return NULL;
    }
    StrBuf sb; sb_init(&sb);
    for (int i = 0; i < out.n; i++) { sb_adds(&sb, out.v[i]); sb_addc(&sb, '\n'); free(out.v[i]); }
    free(out.v);
    if (map) {
        front_line_map_free(map);
        *map = local;
    } else {
        front_line_map_free(&local);
    }
    return sb_detach(&sb);
}

char *front_load_source(const char *path, FrontDiag *diag) {
    return front_load_source_mapped(path, diag, NULL);
}

/* ============================================================
 * HOP verb layer + Chinese identifier mangling
 * ============================================================ */
typedef struct {
    const char *name;
    int arity;
    const char *builtin;
    int kind; /* 0 string, 1 numeric, 2 array, 3 statement */
    int array_argument;
} HopVerb;

static const HopVerb HOP_VERBS[] = {
    {"打开", 1, "read_text", 0, 0}, {"写入", 2, "write_text", 3, 0},
    {"文本长度", 1, "strlen", 1, 0}, {"查找位置", 2, "find", 1, 0},
    {"替换文本", 3, "replace", 0, 0}, {"去空白", 1, "trim", 0, 0},
    {"转大写", 1, "upper", 0, 0}, {"转小写", 1, "lower", 0, 0},
    {"截取字节", 3, "substr_bytes", 0, 0}, {"行数", 1, "line_count", 1, 0},
    {"数组长度", 1, "array_len", 1, 1}, {"数组求和", 1, "array_sum", 1, 1},
    {"数组均值", 1, "mean", 1, 1}, {"取元素", 2, "array_at", 1, 1},
    {"追加元素", 2, "array_push", 2, 1}, {"填充", 2, "array_fill", 2, 0},
    {"平方根", 1, "sqrt", 1, 0}, {"绝对值", 1, "abs", 1, 0},
    {"幂", 2, "pow", 1, 0}, {"向下取整", 1, "floor", 1, 0},
    {"向上取整", 1, "ceil", 1, 0}, {"正弦", 1, "sin", 1, 0},
    {"余弦", 1, "cos", 1, 0}, {"对数", 2, "log", 1, 0},
    {"open_file", 1, "read_text", 0, 0}, {"write_file", 2, "write_text", 3, 0},
    {"text_length", 1, "strlen", 1, 0}, {"find_index", 2, "find", 1, 0},
    {"replace_text", 3, "replace", 0, 0}, {"trim_text", 1, "trim", 0, 0},
    {"upper_text", 1, "upper", 0, 0}, {"lower_text", 1, "lower", 0, 0},
    {"slice_bytes", 3, "substr_bytes", 0, 0}, {"count_lines", 1, "line_count", 1, 0},
    {"array_length", 1, "array_len", 1, 1}, {"array_total", 1, "array_sum", 1, 1},
    {"array_mean", 1, "mean", 1, 1}, {"at_index", 2, "array_at", 1, 1},
    {"push_item", 2, "array_push", 2, 1}, {"fill_array", 2, "array_fill", 2, 0},
    {"square_root", 1, "sqrt", 1, 0}, {"absolute_value", 1, "abs", 1, 0},
    {"power_of", 2, "pow", 1, 0}, {"floor_of", 1, "floor", 1, 0},
    {"ceil_of", 1, "ceil", 1, 0}, {"sine_of", 1, "sin", 1, 0},
    {"cosine_of", 1, "cos", 1, 0}, {"log_of", 2, "log", 1, 0},
    {NULL, 0, NULL, 0, 0}
};

static const char *HOP_PARTICLES[] = { "里的", "为", "到", "用", "把", NULL };

static int hop_tokenize(const char *text, char tokens[][512], int max_tokens) {
    int n = 0;
    StrBuf cur; sb_init(&cur);
    int depth = 0, in_string = 0;
    for (const char *p = text; *p; p++) {
        char ch = *p;
        if (in_string) {
            sb_addc(&cur, ch);
            if (ch == '"') in_string = 0;
            continue;
        }
        if (ch == '"') { in_string = 1; sb_addc(&cur, ch); continue; }
        if (ch == '{' || ch == '(') depth++;
        else if ((ch == '}' || ch == ')') && depth > 0) depth--;
        if (isspace((unsigned char)ch) && depth == 0) {
            if (cur.len > 0) {
                if (n < max_tokens) { snprintf(tokens[n], 512, "%s", cur.data); n++; }
                sb_clear(&cur);
            }
            continue;
        }
        sb_addc(&cur, ch);
    }
    if (cur.len > 0 && n < max_tokens) { snprintf(tokens[n], 512, "%s", cur.data); n++; }
    sb_free(&cur);
    return n;
}

static int is_bare_identifier(const char *s) {
    if (!*s) return 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c >= 0x80) continue;
        if (!(isalnum(c) || c == '_')) return 0;
    }
    int all_digits = 1;
    for (const char *p = s; *p; p++) if (!isdigit((unsigned char)*p)) { all_digits = 0; break; }
    return !all_digits;
}

static const char *hop_brace(const char *arg, char *buf, size_t cap) {
    while (*arg == ' ') arg++;
    char *t = str_trim(arg);
    const char *result = arg;
    if (is_bare_identifier(t)) {
        snprintf(buf, cap, "{%s}", t);
        result = buf;
    }
    free(t);
    return result;
}

typedef struct { char **v; int n, cap; } OutLines;
static void ol_push(OutLines *o, const char *s) {
    if (o->n == o->cap) { o->cap = o->cap ? o->cap * 2 : 128; o->v = xrealloc(o->v, (size_t)o->cap * sizeof(char *)); }
    o->v[o->n++] = xstrdup(s);
}

static int hop_try_expand(const char *line, int line_no, OutLines *out, FrontDiag *diag) {
    char tokens[32][512];
    int nt = hop_tokenize(line, tokens, 32);
    if (nt == 0) return 0;
    const HopVerb *verb = NULL;
    for (int i = 0; HOP_VERBS[i].name; i++) {
        if (strcmp(HOP_VERBS[i].name, tokens[0]) == 0) { verb = &HOP_VERBS[i]; break; }
    }
    if (!verb) return 0;
    char *rest[32];
    int nr = 0;
    for (int i = 1; i < nt; i++) {
        int drop = 0;
        for (int k = 0; HOP_PARTICLES[k]; k++) if (strcmp(tokens[i], HOP_PARTICLES[k]) == 0) { drop = 1; break; }
        if (!drop) rest[nr++] = tokens[i];
    }
    int needs_target = verb->kind != 3;
    char *args[16]; int nargs = 0;
    char *target = NULL;
    if (needs_target) {
        int kidx = -1;
        for (int i = 0; i < nr; i++) {
            if (strcmp(rest[i], "存") == 0 || strcmp(rest[i], "to") == 0 || strcmp(rest[i], "into") == 0) { kidx = i; break; }
        }
        if (kidx < 0) {
            char buf[256]; snprintf(buf, sizeof(buf), "'%s' needs a target: write 'to <variable>' or '存 <variable>'", verb->name);
            front_diag_set(diag, line_no, buf);
            return -1;
        }
        for (int i = 0; i < kidx; i++) args[nargs++] = rest[i];
        if (nr - kidx - 1 != 1) {
            char buf[256]; snprintf(buf, sizeof(buf), "'%s' must be followed by exactly one variable name", verb->name);
            front_diag_set(diag, line_no, buf);
            return -1;
        }
        char *t = str_trim(rest[kidx + 1]);
        size_t tl = strlen(t);
        if (tl >= 2 && t[0] == '{' && t[tl - 1] == '}') { memmove(t, t + 1, tl - 2); t[tl - 2] = 0; }
        target = t;
    } else {
        for (int i = 0; i < nr; i++) args[nargs++] = rest[i];
    }
    if (nargs != verb->arity) {
        char buf[256]; snprintf(buf, sizeof(buf), "'%s' expects %d argument(s), got %d", verb->name, verb->arity, nargs);
        front_diag_set(diag, line_no, buf);
        return -1;
    }
    StrBuf call; sb_init(&call);
    sb_adds(&call, verb->builtin); sb_addc(&call, '(');
    for (int i = 0; i < nargs; i++) {
        char tmp[512];
        if (i > 0) sb_adds(&call, ", ");
        if (verb->array_argument && i == 0) sb_adds(&call, args[i]);
        else sb_adds(&call, hop_brace(args[i], tmp, sizeof(tmp)));
    }
    sb_addc(&call, ')');
    char buf[1024];
    if (verb->kind == 3) {
        snprintf(buf, sizeof(buf), "math_run %s = ?", call.data);
        ol_push(out, buf);
    } else if (verb->kind == 2) {
        snprintf(buf, sizeof(buf), "array %s = %s", target ? target : "", call.data);
        ol_push(out, buf);
    } else {
        snprintf(buf, sizeof(buf), "math_run %s = ?", call.data);
        ol_push(out, buf);
        snprintf(buf, sizeof(buf), "if up = (ok) goto (push ({%s} = {(in = up)}))", target ? target : "");
        ol_push(out, buf);
    }
    sb_free(&call);
    free(target);
    return 1;
}

static int is_ident_start_byte(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static int is_ident_char_byte(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

static void collect_chinese_names(const char *line, StrList *names) {
    int in_string = 0;
    for (const char *p = line; *p; ) {
        if (*p == '"') { in_string = !in_string; p++; continue; }
        if (in_string) { p++; continue; }
        unsigned char c = (unsigned char)*p;
        if (c >= 0x80 && is_ident_start_byte(c)) {
            const char *s = p;
            while (*p && is_ident_char_byte((unsigned char)*p)) p++;
            int exists = 0;
            for (int i = 0; i < names->n; i++) if (strlen(names->v[i]) == (size_t)(p - s) && strncmp(names->v[i], s, (size_t)(p - s)) == 0) { exists = 1; break; }
            if (!exists) sl_push(names, xstrndup(s, (size_t)(p - s)));
            continue;
        }
        p++;
    }
}

static char *mangle_name(const char *name) {
    char hex[65];
    sha256_hex(name, strlen(name), hex);
    char *out = xmalloc(strlen(name) + 16);
    sprintf(out, "zh_%.10s", hex);
    return out;
}

static char *apply_mangling(const char *line, StrList *names) {
    if (names->n == 0) return xstrdup(line);
    StrBuf sb; sb_init(&sb);
    int in_string = 0;
    for (const char *p = line; *p; ) {
        if (*p == '"') { in_string = !in_string; sb_addc(&sb, *p++); continue; }
        if (in_string) { sb_addc(&sb, *p++); continue; }
        unsigned char c = (unsigned char)*p;
        if (is_ident_start_byte(c)) {
            const char *s = p;
            while (*p && is_ident_char_byte((unsigned char)*p)) p++;
            size_t len = (size_t)(p - s);
            int found = 0;
            for (int i = 0; i < names->n; i++) {
                if (strlen(names->v[i]) == len && strncmp(names->v[i], s, len) == 0) {
                    char *m = mangle_name(names->v[i]);
                    sb_adds(&sb, m);
                    free(m);
                    found = 1;
                    break;
                }
            }
            if (!found) sb_add(&sb, s, len);
            continue;
        }
        sb_addc(&sb, *p++);
    }
    return sb_detach(&sb);
}

static void hop_emit(OutLines *o, FrontLineMap *map, const char *file, int line, const char *s) {
    ol_push(o, s);
    if (map) flm_push(map, file, line);
}

static void hop_diag_origin(FrontDiag *diag, const FrontLineMap *in_map, int i, int fallback_line) {
    if (!diag) return;
    if (in_map && i >= 0 && i < in_map->n) {
        free(diag->file);
        diag->file = in_map->v[i].file ? xstrdup(in_map->v[i].file) : NULL;
        diag->line = in_map->v[i].line;
    } else if (diag->line == 0) {
        diag->line = fallback_line;
    }
}

char *front_expand_hop_mapped(const char *source, FrontDiag *diag,
                              const FrontLineMap *in_map, FrontLineMap *out_map) {
    LineList ll = split_lines(source);
    OutLines out = { NULL, 0, 0 };
    FrontLineMap local_map = { NULL, 0, 0 };
    FrontLineMap *map = out_map ? &local_map : NULL;
    int changed = 0, prev_hop = 0, step = 0;
    StrList names = { NULL, 0, 0 };
    for (int i = 0; i < ll.n; i++) {
        const char *line = ll.v[i].text;
        const char *ori_file = NULL;
        int ori_line = ll.v[i].number;
        if (in_map && i < in_map->n) {
            ori_file = in_map->v[i].file;
            ori_line = in_map->v[i].line;
        }
        if (!*line) { hop_emit(&out, map, ori_file, ori_line, ""); prev_hop = 0; step = 0; continue; }
        if (ll.v[i].hash_prefix) {
            /* keep the leading '#' so the compiler still sees a directive line */
            char *prefixed = xmalloc(strlen(line) + 2);
            prefixed[0] = '#';
            strcpy(prefixed + 1, line);
            hop_emit(&out, map, ori_file, ori_line, prefixed);
            free(prefixed);
            prev_hop = 0;
            step = 0;
            continue;
        }
        if (line[0] != '#') {
            OutLines tmp = { NULL, 0, 0 };
            int expanded = hop_try_expand(line, ll.v[i].number, &tmp, diag);
            if (expanded < 0) {
                hop_diag_origin(diag, in_map, i, ll.v[i].number);
                for (int k = 0; k < tmp.n; k++) free(tmp.v[k]);
                free(tmp.v);
                for (int k = 0; k < out.n; k++) free(out.v[k]);
                free(out.v);
                front_line_map_free(&local_map);
                for (int k = 0; k < names.n; k++) free(names.v[k]);
                free(names.v);
                free_lines(&ll);
                return NULL;
            }
            if (expanded) {
                changed = 1;
                step++;
                if (prev_hop && step > 1) {
                    char buf[64]; snprintf(buf, sizeof(buf), "require_ok %d", step);
                    hop_emit(&out, map, ori_file, ori_line, buf);
                }
                for (int k = 0; k < tmp.n; k++) { hop_emit(&out, map, ori_file, ori_line, tmp.v[k]); free(tmp.v[k]); }
                free(tmp.v);
                prev_hop = 1;
                continue;
            }
            free(tmp.v);
            prev_hop = 0;
            step = 0;
        } else {
            prev_hop = 0;
        }
        hop_emit(&out, map, ori_file, ori_line, line);
    }
    free_lines(&ll);
    if (!changed) {
        for (int k = 0; k < out.n; k++) free(out.v[k]);
        free(out.v);
        front_line_map_free(&local_map);
        for (int k = 0; k < names.n; k++) free(names.v[k]);
        free(names.v);
        if (out_map) {
            front_line_map_free(out_map);
            front_line_map_copy(out_map, in_map);
        }
        return xstrdup(source);
    }
    for (int k = 0; k < out.n; k++) {
        char *t = str_trim(out.v[k]);
        if (t[0] && t[0] != '#') collect_chinese_names(out.v[k], &names);
        free(t);
    }
    StrBuf sb; sb_init(&sb);
    for (int k = 0; k < out.n; k++) {
        char *line = out.v[k];
        char *t = str_trim(line);
        if (t[0] == '#') sb_adds(&sb, line);
        else { char *m = apply_mangling(line, &names); sb_adds(&sb, m); free(m); }
        free(t);
        sb_addc(&sb, '\n');
        free(line);
    }
    free(out.v);
    for (int k = 0; k < names.n; k++) free(names.v[k]);
    free(names.v);
    if (out_map) {
        front_line_map_free(out_map);
        *out_map = local_map;
    } else {
        front_line_map_free(&local_map);
    }
    return sb_detach(&sb);
}

char *front_expand_hop(const char *source, FrontDiag *diag) {
    return front_expand_hop_mapped(source, diag, NULL, NULL);
}
