#include "internal.h"
#include "opt.h"
#include "cbc.h"
#include "typeinfo.h"
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <stdarg.h>

/* v12.1: 0 = portable bytecode (default), 1 = stamp the host platform. */
static int g_host_target;
void cosmic_compile_set_host_target(int host_target) { g_host_target = host_target ? 1 : 0; }
int cosmic_compile_host_target(void) { return g_host_target; }
/* v18.1: CPU tier header hint (0 = auto, 1..4 = v1..v2a). */
static int g_cpu_tier;
void cosmic_compile_set_cpu_tier(int tier) { g_cpu_tier = tier > 0 ? tier : 0; }
int cosmic_compile_cpu_tier(void) { return g_cpu_tier; }

/* ============================================================
 * Compiler structures
 * ============================================================ */
typedef struct {
    int kind;
    int64_t i;
    double f;
    char *text;
} Const;

typedef struct {
    char *name;
    uint32_t entry;
    uint32_t argc;
    uint32_t locals;
    uint32_t flags;
    uint32_t parent_func;
} Func;

typedef struct {
    char *name;
    int nfields;
    char **fields;
    int *is_text;
    char *ops[4]; /* + - * / operator field expression lists (comma separated) */
} RecordDef;

typedef struct { char *alias; char *target; } Alias;

#define MAX_LOCALS 256

typedef struct Scope Scope;
typedef struct { char *name; int record_id; } LocalVar;

struct Scope {
    Scope *parent;
    LocalVar locals[MAX_LOCALS];
    unsigned char init[MAX_LOCALS]; /* v14 strict: definitely-initialized local slots */
    int nlocals;
    int is_function;
    int func_index;
    struct { char *name; char *target; } nested[32];
    int nnested;
};

typedef struct StopCtx {
    size_t *patches; int n, cap;
    struct StopCtx *prev;
} StopCtx;

typedef struct LoopCtx {
    size_t *breaks; int nbreaks, cbreaks;
    size_t *conts; int nconts, cconts;
    size_t continue_pc;
    struct LoopCtx *prev;
} LoopCtx;

typedef struct {
    LineList lines;
    int idx;
    unsigned char *code; size_t code_len, code_cap;
    Const *consts; int nconsts, ccap;
    Func *funcs; int nfuncs, fcap;
    struct { uint32_t pc; uint32_t line; } *lt; int nlt, ltcap;
    RecordDef *records; int nrecords, rcap;
    Alias *aliases; int naliases, acap;
    struct { char *name; int rid; } *freturns; int nfreturns, frcap;
    char *namespace_;
    int default_mode;
    int precision;
    FrontDiag *diag;
    int error;
    int pending_inherit;
    int cur_line;
    StopCtx *stop_ctx;
    LoopCtx *loop_ctx;
    int cur_func;
    int anonymous_blocks;
    int local_max;
    int caps;
    /* v14: #%no-precompute / #%no-precompute-next records for the optimiser */
    char **frozen_names; int nfrozen, cfrozen;
    int *freeze_next; int nfreeze_next, cfreeze_next;
    /* v14 strict mode (static checks + CBC_FLAG_STRICT header flag) */
    int strict;
    int expr_mode;
    /* v18.1: #%fma = on (CBC_FLAG_FMA header flag) */
    int fma_on;
    /* v18: #%reassoc = on (CBC_FLAG_REASSOC): allow JIT/AOT float reduction reordering */
    int reassoc_on;
    /* v22.4: #%fold = on (CBC_FLAG_FOLD): allow closed-form loop folding (requires reassoc) */
    int fold_on;
    /* v22.3: #%threads = N (0 = auto): worker threads for builtin parallelism */
    int threads_req;
    /* v21: #%tolerant = on|php (CBC_FLAG_TOLERANT): PHP-style warnings + fallbacks */
    int tolerant;
    /* v22.2: collected #export declarations (never emitted into CBC2) */
    FrontExports *exports;
} Compiler;

void front_exports_free(FrontExports *ex) {
    if (!ex) return;
    for (int i = 0; i < ex->n; i++) {
        free(ex->v[i].name);
        free(ex->v[i].params);
        free(ex->v[i].ret);
        free(ex->v[i].export_name);
    }
    free(ex->v);
    ex->v = NULL;
    ex->n = ex->cap = 0;
}

void front_exports_add(FrontExports *ex, const char *name, const char *params,
                       const char *ret, const char *export_name, int line) {
    if (!ex) return;
    if (ex->n == ex->cap) {
        ex->cap = ex->cap ? ex->cap * 2 : 8;
        ex->v = (CosmicExport *)xrealloc(ex->v, (size_t)ex->cap * sizeof(ex->v[0]));
    }
    CosmicExport *e = &ex->v[ex->n++];
    e->name = xstrdup(name ? name : "");
    e->params = xstrdup(params ? params : "");
    e->ret = xstrdup(ret ? ret : "INT");
    e->export_name = xstrdup(export_name ? export_name : (name ? name : ""));
    e->line = line;
}

/* v18.1: #%fma = on is a file-level flag like strict; scan the source lines
 * before compilation so forward declarations work regardless of order. */
static int scan_fma_source(const LineList *ll) {
    for (int i = 0; i < ll->n; i++) {
        const char *t = ll->v[i].text;
        if (strncmp(t, "#%", 2) != 0) continue;
        const char *p = t + 2;
        while (*p == ' ' || *p == '\t') p++;
        if (!str_starts_ci(p, "fma")) continue;
        const char *q = p + 3;
        if (!(*q == 0 || *q == ' ' || *q == '\t' || *q == '=')) continue;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        q++;
        while (*q == ' ' || *q == '\t') q++;
        const char *vs = q;
        while (*q && *q != ' ' && *q != '\t' && *q != '\r') q++;
        size_t n = (size_t)(q - vs);
        if (n == 2 && (vs[0] == 'o' || vs[0] == 'O') && (vs[1] == 'n' || vs[1] == 'N')) return 1;
    }
    return 0;
}

/* v18: #%reassoc = on - file-level flag (CBC_FLAG_REASSOC). */
static int scan_reassoc_source(const LineList *ll) {
    for (int i = 0; i < ll->n; i++) {
        const char *t = ll->v[i].text;
        if (strncmp(t, "#%", 2) != 0) continue;
        const char *p = t + 2;
        while (*p == ' ' || *p == '\t') p++;
        if (!str_starts_ci(p, "reassoc")) continue;
        const char *q = p + 7;
        if (!(*q == 0 || *q == ' ' || *q == '\t' || *q == '=')) continue;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        q++;
        while (*q == ' ' || *q == '\t') q++;
        const char *vs = q;
        while (*q && *q != ' ' && *q != '\t' && *q != '\r') q++;
        size_t n = (size_t)(q - vs);
        if (n == 2 && (vs[0] == 'o' || vs[0] == 'O') && (vs[1] == 'n' || vs[1] == 'N')) return 1;
    }
    return 0;
}

/* v22.5: #%fastfloat = on - convenience: strict IEEE off for the whole file,
 * i.e. the same flags as #%reassoc = on plus #%fma = on (no new CBC flag). */
static int scan_fastfloat_source(const LineList *ll) {
    for (int i = 0; i < ll->n; i++) {
        const char *t = ll->v[i].text;
        if (strncmp(t, "#%", 2) != 0) continue;
        const char *p = t + 2;
        while (*p == ' ' || *p == '\t') p++;
        if (!str_starts_ci(p, "fastfloat")) continue;
        const char *q = p + 9;
        if (!(*q == 0 || *q == ' ' || *q == '\t' || *q == '=')) continue;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        q++;
        while (*q == ' ' || *q == '\t') q++;
        const char *vs = q;
        while (*q && *q != ' ' && *q != '\t' && *q != '\r') q++;
        size_t n = (size_t)(q - vs);
        if (n == 2 && (vs[0] == 'o' || vs[0] == 'O') && (vs[1] == 'n' || vs[1] == 'N')) return 1;
    }
    return 0;
}

/* v22.4: #%fold = on - file-level flag (CBC_FLAG_FOLD) for closed-form folding. */
static int scan_fold_source(const LineList *ll) {
    for (int i = 0; i < ll->n; i++) {
        const char *t = ll->v[i].text;
        if (strncmp(t, "#%", 2) != 0) continue;
        const char *p = t + 2;
        while (*p == ' ' || *p == '\t') p++;
        if (!str_starts_ci(p, "fold")) continue;
        const char *q = p + 4;
        if (!(*q == 0 || *q == ' ' || *q == '\t' || *q == '=')) continue;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        q++;
        while (*q == ' ' || *q == '\t') q++;
        const char *vs = q;
        while (*q && *q != ' ' && *q != '\t' && *q != '\r') q++;
        size_t n = (size_t)(q - vs);
        if (n == 2 && (vs[0] == 'o' || vs[0] == 'O') && (vs[1] == 'n' || vs[1] == 'N')) return 1;
    }
    return 0;
}

/* v14: optimisation level selected by the caller (cosmicc / cosmic). 0 by default. */
static int g_opt_level;
void cosmic_compile_set_opt_level(int level) { g_opt_level = level; }
int cosmic_compile_opt_level(void) { return g_opt_level; }
static int g_cli_strict;
void cosmic_compile_set_strict(int on) { g_cli_strict = on ? 1 : 0; }
int cosmic_compile_strict(void) { return g_cli_strict; }
static int g_cli_tolerant;
void cosmic_compile_set_tolerant(int on) { g_cli_tolerant = on ? 1 : 0; }
int cosmic_compile_tolerant(void) { return g_cli_tolerant; }

/* v21: #%tolerant = on|php - file-level flag (CBC_FLAG_TOLERANT). */
static int scan_tolerant_source(const LineList *ll) {
    for (int i = 0; i < ll->n; i++) {
        const char *t = ll->v[i].text;
        if (strncmp(t, "#%", 2) != 0) continue;
        const char *p = t + 2;
        while (*p == ' ' || *p == '\t') p++;
        if (!str_starts_ci(p, "tolerant")) continue;
        const char *q = p + 8;
        if (!(*q == 0 || *q == ' ' || *q == '\t' || *q == '=')) continue;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        q++;
        while (*q == ' ' || *q == '\t') q++;
        const char *vs = q;
        while (*q && *q != ' ' && *q != '\t' && *q != '\r') q++;
        size_t n = (size_t)(q - vs);
        if ((n == 2 && (vs[0] == 'o' || vs[0] == 'O') && (vs[1] == 'n' || vs[1] == 'N')) ||
            (n == 3 && (vs[0] == 'p' || vs[0] == 'P') && (vs[1] == 'h' || vs[1] == 'H') &&
             (vs[2] == 'p' || vs[2] == 'P')))
            return 1;
    }
    return 0;
}
static double g_last_opt_ms, g_last_ser_ms;
double cosmic_compile_last_opt_ms(void) { return g_last_opt_ms; }
double cosmic_compile_last_serialize_ms(void) { return g_last_ser_ms; }
static double now_ms_c(void) { return (double)clock() * 1000.0 / (double)CLOCKS_PER_SEC; }

static void comp_error(Compiler *c, int line, const char *fmt, ...) {
    if (c->error) return;
    c->error = 1;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    front_diag_set(c->diag, line ? line : c->cur_line, buf);
}

/* ---- code emit ---- */
static void code_add(Compiler *c, const void *p, size_t n) {
    if (c->code_len + n > c->code_cap) {
        size_t cap = c->code_cap ? c->code_cap * 2 : 4096;
        while (cap < c->code_len + n) cap *= 2;
        c->code = xrealloc(c->code, cap);
        c->code_cap = cap;
    }
    memcpy(c->code + c->code_len, p, n);
    c->code_len += n;
}
static void add_line_entry(Compiler *c, uint32_t pc, int line) {
    if (c->nlt > 0 && c->lt[c->nlt - 1].line == (uint32_t)line) return;
    if (c->nlt == c->ltcap) { c->ltcap = c->ltcap ? c->ltcap * 2 : 256; c->lt = xrealloc(c->lt, (size_t)c->ltcap * sizeof(c->lt[0])); }
    c->lt[c->nlt].pc = pc;
    c->lt[c->nlt].line = (uint32_t)line;
    c->nlt++;
}
static size_t emit_op(Compiler *c, int op) {
    size_t at = c->code_len;
    add_line_entry(c, (uint32_t)at, c->cur_line);
    uint8_t b = (uint8_t)op;
    code_add(c, &b, 1);
    return at;
}
static void emit_u8(Compiler *c, uint8_t v) { code_add(c, &v, 1); }
static void emit_u32(Compiler *c, uint32_t v) {
    unsigned char b[4] = { (unsigned char)(v & 0xFF), (unsigned char)((v >> 8) & 0xFF),
                           (unsigned char)((v >> 16) & 0xFF), (unsigned char)((v >> 24) & 0xFF) };
    code_add(c, b, 4);
}
static void emit_i64(Compiler *c, int64_t v) {
    uint64_t u = (uint64_t)v;
    unsigned char b[8];
    for (int i = 0; i < 8; i++) b[i] = (unsigned char)((u >> (8 * i)) & 0xFF);
    code_add(c, b, 8);
}
static void emit_f64(Compiler *c, double d) {
    int64_t bits;
    memcpy(&bits, &d, 8);
    emit_i64(c, bits);
}
static void patch_u32(Compiler *c, size_t at, uint32_t v) {
    c->code[at] = (unsigned char)(v & 0xFF);
    c->code[at + 1] = (unsigned char)((v >> 8) & 0xFF);
    c->code[at + 2] = (unsigned char)((v >> 16) & 0xFF);
    c->code[at + 3] = (unsigned char)((v >> 24) & 0xFF);
}

/* ---- const pool ---- */
static uint32_t const_add(Compiler *c, Const k) {
    if (c->nconsts == c->ccap) { c->ccap = c->ccap ? c->ccap * 2 : 128; c->consts = xrealloc(c->consts, (size_t)c->ccap * sizeof(Const)); }
    c->consts[c->nconsts] = k;
    return (uint32_t)(c->nconsts++);
}
static uint32_t add_text_const(Compiler *c, const char *s) {
    for (int i = 0; i < c->nconsts; i++) {
        if (c->consts[i].kind == CONST_TEXT && c->consts[i].text && strcmp(c->consts[i].text, s) == 0) return (uint32_t)i;
    }
    Const k; memset(&k, 0, sizeof(k));
    k.kind = CONST_TEXT; k.text = xstrdup(s);
    return const_add(c, k);
}
static uint32_t add_f64_const(Compiler *c, double d) {
    Const k; memset(&k, 0, sizeof(k));
    k.kind = CONST_F64; k.f = d;
    return const_add(c, k);
}
static uint32_t add_bigint_const(Compiler *c, const char *digits) {
    Const k; memset(&k, 0, sizeof(k));
    k.kind = CONST_BIGINT; k.text = xstrdup(digits);
    return const_add(c, k);
}

/* ---- functions table ---- */
static int add_func(Compiler *c, const char *name, uint32_t entry, uint32_t argc, uint32_t locals, uint32_t flags, uint32_t parent) {
    size_t n = strlen(name);
    char *lower = xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) lower[i] = (char)tolower((unsigned char)name[i]);
    lower[n] = 0;
    if (c->nfuncs == c->fcap) { c->fcap = c->fcap ? c->fcap * 2 : 64; c->funcs = xrealloc(c->funcs, (size_t)c->fcap * sizeof(Func)); }
    Func f;
    f.name = lower; f.entry = entry; f.argc = argc; f.locals = locals; f.flags = flags; f.parent_func = parent;
    c->funcs[c->nfuncs] = f;
    if ((int)locals > c->local_max) c->local_max = (int)locals;
    return c->nfuncs++;
}

/* ---- records ---- */
static int find_record(Compiler *c, const char *name) {
    for (int i = 0; i < c->nrecords; i++) if (strcmp(c->records[i].name, name) == 0) return i;
    return -1;
}
static int find_field(RecordDef *r, const char *name) {
    for (int i = 0; i < r->nfields; i++) if (strcmp(r->fields[i], name) == 0) return i;
    return -1;
}

static void add_func_return(Compiler *c, const char *name, int rid) {
    for (int i = 0; i < c->nfreturns; i++) {
        if (c->freturns[i].name && str_ieq(c->freturns[i].name, name)) { c->freturns[i].rid = rid; return; }
    }
    if (c->nfreturns == c->frcap) { c->frcap = c->frcap ? c->frcap * 2 : 16; c->freturns = xrealloc(c->freturns, (size_t)c->frcap * sizeof(c->freturns[0])); }
    c->freturns[c->nfreturns].name = xstrdup(name);
    c->freturns[c->nfreturns].rid = rid;
    c->nfreturns++;
}
/* v22.3: builtins that return a record.  The record type itself has to be
 * declared by the program (its field order is the positional layout the
 * builtin fills in), so the index is only known when such a record exists. */
static int builtin_record_return(Compiler *c, const char *name) {
    static const struct { const char *fn; const char *rec; } tab[] = {
        { "https_request", "HttpResponse" },
        { "https_get", "HttpResponse" },
        { "https_post", "HttpResponse" },
        { "https_session_request", "HttpResponse" },
        { "https_download", "HttpDownload" },
        { "url_parse", "UrlInfo" },
        { NULL, NULL }
    };
    for (int i = 0; tab[i].fn; i++) {
        if (str_ieq(tab[i].fn, name)) {
            int rid = find_record(c, tab[i].rec);
            if (rid >= 0) return rid;
        }
    }
    return -1;
}

static int find_func_return(Compiler *c, const char *name) {
    for (int i = 0; i < c->nfreturns; i++) if (c->freturns[i].name && str_ieq(c->freturns[i].name, name)) return c->freturns[i].rid;
    return builtin_record_return(c, name);
}

/* ---- scope ---- */
static int scope_add_local(Scope *s, const char *name, int record_id) {
    if (s->nlocals >= MAX_LOCALS) return -1;
    s->locals[s->nlocals].name = xstrdup(name);
    s->locals[s->nlocals].record_id = record_id;
    s->init[s->nlocals] = 0;
    return s->nlocals++;
}
static Scope *scope_at_depth(Scope *s, int depth) {
    Scope *cur = s;
    while (cur && depth > 0) { cur = cur->parent; depth--; }
    return cur;
}
static void scope_snapshot_init(Scope *s, unsigned char *out) {
    if (!s) { memset(out, 0, MAX_LOCALS); return; }
    memcpy(out, s->init, MAX_LOCALS);
}
static void scope_restore_init(Scope *s, const unsigned char *in) {
    if (s) memcpy(s->init, in, MAX_LOCALS);
}
static void scope_merge_init(Scope *s, const unsigned char *a, const unsigned char *b) {
    if (!s) return;
    for (int i = 0; i < MAX_LOCALS; i++) s->init[i] = (unsigned char)(a[i] && b[i]);
}
static void emit_math_mode(Compiler *c, int mode) {
    emit_op(c, OP_MATH_MODE);
    emit_u8(c, (uint8_t)mode);
    c->expr_mode = mode;
}
static int scope_find_local(Scope *s, const char *name) {
    for (int i = s->nlocals - 1; i >= 0; i--) if (s->locals[i].name && strcmp(s->locals[i].name, name) == 0) return i;
    return -1;
}
static int scope_alloc_temp(Scope *s) {
    if (s->nlocals >= MAX_LOCALS) return -1;
    s->locals[s->nlocals].name = NULL;
    s->locals[s->nlocals].record_id = -1;
    return s->nlocals++;
}
static Scope *scope_new(Scope *parent) {
    Scope *s = xcalloc(1, sizeof(Scope));
    s->parent = parent;
    s->func_index = -1;
    return s;
}
static void scope_free(Scope *s) {
    for (int i = 0; i < s->nlocals; i++) free(s->locals[i].name);
    for (int i = 0; i < s->nnested; i++) { free(s->nested[i].name); free(s->nested[i].target); }
    free(s);
}

/* ============================================================
 * Expression parser
 * ============================================================ */
typedef struct {
    Compiler *c;
    const char *p;
    Scope *scope;
    int line;
    int error;
    int soft;
    int op_active;
    int op_left_slot, op_right_slot, op_record;
    int lit_kind;    /* v14 strict: 0 none, 1 int literal, 2 text literal */
    int64_t lit_i64;
} EP;

static void ep_error(EP *e, const char *msg) {
    if (e->error) return;
    e->error = 1;
    comp_error(e->c, e->line, "%s", msg);
}
static void ep_skip(EP *e) { while (*e->p == ' ' || *e->p == '\t') e->p++; }
static int ep_ident_start(char ch) { return isalpha((unsigned char)ch) || ch == '_'; }
static int ep_ident_char(char ch) { return isalnum((unsigned char)ch) || ch == '_'; }
static int ep_is_word(EP *e, const char *word) {
    size_t n = strlen(word);
    if (strncmp(e->p, word, n) != 0) return 0;
    return !ep_ident_char(e->p[n]);
}
static int parse_expr(EP *e);

static int scope_lookup(Scope *s, const char *name, int *slot, int *record_id) {
    int depth = 0;
    for (Scope *cur = s; cur; cur = cur->parent, depth++) {
        int idx = scope_find_local(cur, name);
        if (idx >= 0) {
            *slot = idx;
            *record_id = cur->locals[idx].record_id;
            return depth;
        }
    }
    return -1;
}

static const char *find_nested_target(Scope *s, const char *name) {
    for (Scope *cur = s; cur; cur = cur->parent) {
        for (int i = cur->nnested - 1; i >= 0; i--) {
            if (strcmp(cur->nested[i].name, name) == 0) return cur->nested[i].target;
        }
    }
    return NULL;
}

static char *parse_string_literal(EP *e) {
    if (*e->p != '"') { ep_error(e, "expected string literal"); return NULL; }
    e->p++;
    StrBuf sb; sb_init(&sb);
    while (*e->p && *e->p != '"') {
        char ch = *e->p++;
        if (ch == '\\' && *e->p) {
            char esc = *e->p++;
            switch (esc) {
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
                    for (int i = 0; i < 4 && *e->p; i++) {
                        char h = *e->p++;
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
                default: sb_addc(&sb, esc); break;
            }
        } else {
            sb_addc(&sb, ch);
        }
    }
    if (*e->p != '"') { sb_free(&sb); ep_error(e, "unterminated string literal"); return NULL; }
    e->p++;
    return sb_detach(&sb);
}

static int parse_braced(EP *e) {
    Compiler *c = e->c;
    e->p++; /* { */
    e->lit_kind = 0;
    ep_skip(e);
    if (*e->p == '"') {
        const char *start = e->p;
        const char *q = e->p + 1;
        while (*q && *q != '"') { if (*q == '\\' && q[1]) q += 2; else q++; }
        if (*q != '"') { ep_error(e, "unterminated string literal in braces"); return -1; }
        char *raw = xstrndup(start + 1, (size_t)(q - start - 1));
        char *text = unescape_json_string(raw, strlen(raw));
        free(raw);
        e->p = q + 1;
        ep_skip(e);
        if (*e->p != '}') { ep_error(e, "missing closing brace"); free(text); return -1; }
        e->p++;
        emit_op(c, OP_PUSH_TEXT); emit_u32(c, add_text_const(c, text));
        e->lit_kind = 2;
        e->lit_i64 = 0;
        free(text);
        return -1;
    }
    if (*e->p == '(') {
        const char *q = e->p + 1;
        while (*q == ' ') q++;
        if (str_starts_ci(q, "in")) {
            q += 2;
            while (*q == ' ') q++;
            if (*q == '=') {
                q++;
                while (*q == ' ') q++;
                if (str_starts_ci(q, "up")) {
                    q += 2;
                    while (*q == ' ') q++;
                    if (*q == ')') { q++; while (*q == ' ') q++; }
                    if (*q == '}') {
                        e->p = q + 1;
                        emit_op(c, OP_LOAD_LAST);
                        e->lit_kind = 0;
                        return -1;
                    }
                }
            }
        }
    }
    if (!ep_ident_start(*e->p)) { ep_error(e, "braces must contain a variable name or quoted string"); return -1; }
    const char *start = e->p;
    while (ep_ident_char(*e->p)) e->p++;
    char *name = xstrndup(start, (size_t)(e->p - start));
    ep_skip(e);
    if (*e->p != '}') { ep_error(e, "missing closing brace"); free(name); return -1; }
    e->p++;
    int slot = 0, rid = -1;
    int depth = e->scope ? scope_lookup(e->scope, name, &slot, &rid) : -1;
    if (depth == 0) {
        Scope *owner = scope_at_depth(e->scope, 0);
        if (c->strict && owner && !owner->init[slot]) {
            comp_error(c, e->line, "strict: local variable '%s' may be uninitialized", name);
            e->error = 1;
        }
        emit_op(c, OP_LOAD_LOCAL); emit_u32(c, (uint32_t)slot); free(name); return rid;
    }
    if (depth == 1) { emit_op(c, OP_LOAD_UPVAL); emit_u32(c, (uint32_t)slot); free(name); return rid; }
    if (e->op_active && strcmp(name, "left") == 0) { emit_op(c, OP_LOAD_LOCAL); emit_u32(c, (uint32_t)e->op_left_slot); free(name); return e->op_record; }
    if (e->op_active && strcmp(name, "right") == 0) { emit_op(c, OP_LOAD_LOCAL); emit_u32(c, (uint32_t)e->op_right_slot); free(name); return e->op_record; }
    emit_op(c, (e->soft && !c->strict) ? OP_LOAD_GLOBAL_SOFT : OP_LOAD_GLOBAL);
    emit_u32(c, add_text_const(c, name));
    e->lit_kind = 0;
    free(name);
    return -1;
}

static int parse_call_args(EP *e, int *argc, int *last_record) {
    int n = 0;
    int rec = -1;
    if (*e->p != '(') { ep_error(e, "expected '('"); return -1; }
    e->p++;
    ep_skip(e);
    if (*e->p == ')') { e->p++; *argc = 0; if (last_record) *last_record = -1; return 0; }
    for (;;) {
        ep_skip(e);
        int r = parse_expr(e);
        if (e->error) return -1;
        rec = r;
        n++;
        ep_skip(e);
        if (*e->p == ',') { e->p++; continue; }
        if (*e->p == ')') { e->p++; break; }
        ep_error(e, "expected ',' or ')' in argument list");
        return -1;
    }
    *argc = n;
    if (last_record) *last_record = rec;
    return 0;
}

/* forward for record operator compilation */
static void compile_record_op(EP *e, int rec_id, char op, int left_slot, int right_slot);
static int parse_primary(EP *e);

static int strict_mode_is_int(int mode) {
    return mode == MATH_INT32 || mode == MATH_INT64 || mode == MATH_UINT32 ||
           mode == MATH_BIGINT || mode == MATH_PYINT;
}
static int strict_to_number_literal(EP *e, const char *lower) {
    Compiler *c = e->c;
    if (!c->strict || strcmp(lower, "to_number") != 0) return 0;
    const char *q = e->p;
    if (*q != '(') return 0;
    q++;
    while (*q == ' ' || *q == '\t') q++;
    if (*q != '"') return 0;
    const char *s = q + 1;
    q++;
    while (*q && *q != '"') { if (*q == '\\' && q[1]) q += 2; else q++; }
    if (*q != '"') return 0;
    const char *endq = q;
    q++;
    while (*q == ' ' || *q == '\t') q++;
    if (*q != ')') return 0;
    char *raw = xstrndup(s, (size_t)(endq - s));
    char *text = unescape_json_string(raw, strlen(raw));
    free(raw);
    char *t = str_trim(text);
    char *endp = NULL;
    errno = 0;
    strtoll(t, &endp, 10);
    int ok = (endp && *endp == 0 && endp != t && errno != ERANGE);
    if (!ok) {
        endp = NULL;
        errno = 0;
        strtod(t, &endp);
        ok = (endp && *endp == 0 && endp != t);
    }
    if (!ok) {
        comp_error(c, e->line, "strict: to_number literal is not numeric");
        e->error = 1;
    }
    free(t);
    free(text);
    return 1;
}
static void strict_text_check(EP *e, int lk, int rk, const char *opname) {
    (void)opname;
    if (!e->c->strict) return;
    if (lk == 2 || rk == 2) {
        comp_error(e->c, e->line, "strict: text literal used in arithmetic or bitwise expression");
        e->error = 1;
    }
}
static void strict_bit_mode_check(EP *e, const char *opname) {
    (void)opname;
    if (!e->c->strict) return;
    int mode = e->c->expr_mode;
    if (!strict_mode_is_int(mode)) {
        comp_error(e->c, e->line, "strict: bitwise operator requires an integer math mode");
        e->error = 1;
    }
}

static int parse_identifier_expr(EP *e) {
    Compiler *c = e->c;
    const char *start = e->p;
    while (ep_ident_char(*e->p)) e->p++;
    char *name = xstrndup(start, (size_t)(e->p - start));
    e->lit_kind = 0;
    if (e->p[0] == ':' && e->p[1] == ':') {
        e->p += 2;
        const char *s2 = e->p;
        while (ep_ident_char(*e->p)) e->p++;
        char *name2 = xstrndup(s2, (size_t)(e->p - s2));
        char *joined = xmalloc(strlen(name) + strlen(name2) + 4);
        sprintf(joined, "%s__%s", name, name2);
        free(name); free(name2);
        name = joined;
    }
    ep_skip(e);
    if (*e->p == '(' && str_ieq(name, "tape")) {
        const char *q = e->p + 1;
        while (*q == ' ') q++;
        const char *is = q;
        while (ep_ident_char(*q)) q++;
        if (q > is) {
            const char *after = q;
            while (*after == ' ') after++;
            if (*after == ')') {
                char *tname = xstrndup(is, (size_t)(q - is));
                emit_op(c, OP_TAPE_READ); emit_u32(c, add_text_const(c, tname));
                free(tname); free(name);
                e->p = after + 1;
                return -1;
            }
        }
    }
    if (*e->p == '(') {
        int rec_id = find_record(c, name);
        if (rec_id >= 0) {
            int argc = 0, rec = -1;
            if (parse_call_args(e, &argc, &rec) != 0) { free(name); return -1; }
            if (argc != c->records[rec_id].nfields) {
                comp_error(c, e->line, "record '%s' expects %d field(s), got %d", name, c->records[rec_id].nfields, argc);
                e->error = 1; free(name); return -1;
            }
            emit_op(c, OP_RECORD_NEW); emit_u32(c, (uint32_t)argc);
            e->lit_kind = 0;
            free(name);
            return rec_id;
        }
        char *lower = xstrdup(name);
        for (char *q = lower; *q; q++) *q = (char)tolower((unsigned char)*q);
        if (strcmp(lower, "choose") == 0) {
            e->p++;
            ep_skip(e);
            parse_expr(e);
            ep_skip(e);
            if (*e->p != ',') { ep_error(e, "choose expects 3 arguments"); free(name); free(lower); return -1; }
            e->p++;
            size_t jfalse = emit_op(c, OP_JMP_IF_FALSE);
            emit_u32(c, 0);
            ep_skip(e);
            parse_expr(e);
            ep_skip(e);
            if (*e->p != ',') { ep_error(e, "choose expects 3 arguments"); free(name); free(lower); return -1; }
            e->p++;
            size_t jend = emit_op(c, OP_JMP);
            emit_u32(c, 0);
            patch_u32(c, jfalse + 1, (uint32_t)c->code_len);
            ep_skip(e);
            parse_expr(e);
            ep_skip(e);
            if (*e->p != ')') { ep_error(e, "choose expects 3 arguments"); free(name); free(lower); return -1; }
            e->p++;
            patch_u32(c, jend + 1, (uint32_t)c->code_len);
            free(name); free(lower);
            return -1;
        }
        if (strcmp(lower, "rag") == 0) {
            e->p++; /* ( */
            ep_skip(e);
            if (!str_starts_ci(e->p, "max")) { ep_error(e, "rag syntax must specify 'max : expression'"); free(name); free(lower); return -1; }
            e->p += 3; ep_skip(e);
            if (*e->p != ':') { ep_error(e, "rag syntax must specify 'max : expression'"); free(name); free(lower); return -1; }
            e->p++;
            const char *vstart = e->p;
            int depth = 0;
            while (*e->p) {
                if (*e->p == '(') depth++;
                else if (*e->p == ')') { if (depth == 0) break; depth--; }
                e->p++;
            }
            if (*e->p != ')') { ep_error(e, "rag max argument is missing ')'"); free(name); free(lower); return -1; }
            char *max_expr = xstrndup(vstart, (size_t)(e->p - vstart));
            e->p++;
            ep_skip(e);
            if (*e->p != '(') { ep_error(e, "rag syntax must be rag (max : expression) (min : expression)"); free(max_expr); free(name); free(lower); return -1; }
            e->p++;
            ep_skip(e);
            if (!str_starts_ci(e->p, "min")) { ep_error(e, "rag syntax must specify 'min : expression'"); free(max_expr); free(name); free(lower); return -1; }
            e->p += 3; ep_skip(e);
            if (*e->p != ':') { ep_error(e, "rag syntax must specify 'min : expression'"); free(max_expr); free(name); free(lower); return -1; }
            e->p++;
            vstart = e->p;
            depth = 0;
            while (*e->p) {
                if (*e->p == '(') depth++;
                else if (*e->p == ')') { if (depth == 0) break; depth--; }
                e->p++;
            }
            if (*e->p != ')') { ep_error(e, "rag min argument is missing ')'"); free(max_expr); free(name); free(lower); return -1; }
            char *min_expr = xstrndup(vstart, (size_t)(e->p - vstart));
            e->p++;
            EP sub = *e;
            sub.p = max_expr; sub.op_active = 0;
            parse_expr(&sub);
            if (!sub.error && *sub.p) { ep_error(&sub, "invalid rag max expression"); }
            if (sub.error) e->error = 1;
            EP sub2 = *e;
            sub2.p = min_expr; sub2.op_active = 0;
            parse_expr(&sub2);
            if (!sub2.error && *sub2.p) { ep_error(&sub2, "invalid rag min expression"); }
            if (sub2.error) e->error = 1;
            free(max_expr); free(min_expr);
            emit_op(c, OP_CALL); emit_u32(c, add_text_const(c, "rag_range")); emit_u32(c, 2);
            free(name); free(lower);
            return -1;
        }
        if (strict_to_number_literal(e, lower)) {
            if (e->error) { free(name); free(lower); return -1; }
        }
        int target_name = add_text_const(c, lower);
        int argc = 0, rec = -1;
        if (parse_call_args(e, &argc, &rec) != 0) { free(name); free(lower); return -1; }
        e->lit_kind = 0;
        const char *nested = e->scope ? find_nested_target(e->scope, lower) : NULL;
        int call_rid = find_func_return(c, lower);
        if (nested && strcmp(nested, lower) != 0) {
            target_name = add_text_const(c, nested);
            call_rid = find_func_return(c, nested);
        } else {
            for (int ai = 0; ai < c->naliases; ai++) {
                if (c->aliases[ai].alias && str_ieq(c->aliases[ai].alias, lower)) {
                    target_name = add_text_const(c, c->aliases[ai].target);
                    call_rid = find_func_return(c, c->aliases[ai].target);
                    break;
                }
            }
        }
        emit_op(c, OP_CALL); emit_u32(c, (uint32_t)target_name); emit_u32(c, (uint32_t)argc);
        free(name); free(lower);
        return call_rid;
    }
    if (strcmp(name, "pi") == 0) { emit_op(c, OP_PUSH_F64); emit_u32(c, add_f64_const(c, 3.14159265358979323846)); e->lit_kind = 0; free(name); return -1; }
    if (strcmp(name, "e") == 0) { emit_op(c, OP_PUSH_F64); emit_u32(c, add_f64_const(c, 2.71828182845904523536)); e->lit_kind = 0; free(name); return -1; }
    if (strcmp(name, "tau") == 0) { emit_op(c, OP_PUSH_F64); emit_u32(c, add_f64_const(c, 6.28318530717958647692)); e->lit_kind = 0; free(name); return -1; }
    if (e->op_active && strcmp(name, "left") == 0) {
        emit_op(c, OP_LOAD_LOCAL); emit_u32(c, (uint32_t)e->op_left_slot);
        free(name); return e->op_record;
    }
    if (e->op_active && strcmp(name, "right") == 0) {
        emit_op(c, OP_LOAD_LOCAL); emit_u32(c, (uint32_t)e->op_right_slot);
        free(name); return e->op_record;
    }
    int slot = 0, rid = -1;
    int depth = e->scope ? scope_lookup(e->scope, name, &slot, &rid) : -1;
    if (depth == 0) {
        Scope *owner = scope_at_depth(e->scope, 0);
        if (c->strict && owner && !owner->init[slot]) {
            comp_error(c, e->line, "strict: local variable '%s' may be uninitialized", name);
            e->error = 1;
        }
        emit_op(c, OP_LOAD_LOCAL); emit_u32(c, (uint32_t)slot); free(name); return rid;
    }
    if (depth == 1) { emit_op(c, OP_LOAD_UPVAL); emit_u32(c, (uint32_t)slot); free(name); return rid; }
    if (depth > 1) { ep_error(e, "nested function cannot reach locals two levels up"); free(name); return -1; }
    emit_op(c, (e->soft && !c->strict) ? OP_LOAD_GLOBAL_SOFT : OP_LOAD_GLOBAL);
    emit_u32(c, add_text_const(c, name));
    e->lit_kind = 0;
    free(name);
    return -1;
}

static int parse_primary(EP *e) {
    Compiler *c = e->c;
    ep_skip(e);
    char ch = *e->p;
    if (!ch) { ep_error(e, "unexpected end of expression"); return -1; }
    if (ch == '(') {
        e->p++;
        int r = parse_expr(e);
        ep_skip(e);
        if (*e->p != ')') { ep_error(e, "missing ')'"); return -1; }
        e->p++;
        return r;
    }
    if (ch == '{') return parse_braced(e);
    if (ch == '"') {
        char *text = parse_string_literal(e);
        if (!text) return -1;
        emit_op(c, OP_PUSH_TEXT); emit_u32(c, add_text_const(c, text));
        e->lit_kind = 2;
        e->lit_i64 = 0;
        free(text);
        return -1;
    }
    if (ch == '[') {
        e->p++;
        ep_skip(e);
        if (*e->p == '[') {
            int rows = 0;
            for (;;) {
                ep_skip(e);
                if (*e->p != '[') { ep_error(e, "matrix rows must be arrays"); return -1; }
                e->p++;
                int cols = 0;
                ep_skip(e);
                if (*e->p != ']') {
                    for (;;) {
                        ep_skip(e);
                        parse_expr(e);
                        if (e->error) return -1;
                        cols++;
                        ep_skip(e);
                        if (*e->p == ',') { e->p++; continue; }
                        break;
                    }
                }
                ep_skip(e);
                if (*e->p != ']') { ep_error(e, "missing ']' in matrix row"); return -1; }
                e->p++;
                emit_op(c, OP_ARRAY); emit_u32(c, (uint32_t)cols);
                e->lit_kind = 0;
                rows++;
                ep_skip(e);
                if (*e->p == ',') { e->p++; continue; }
                break;
            }
            ep_skip(e);
            if (*e->p != ']') { ep_error(e, "missing ']' in matrix literal"); return -1; }
            e->p++;
            emit_op(c, OP_MATRIX); emit_u32(c, (uint32_t)rows);
            e->lit_kind = 0;
            return -1;
        }
        int n = 0;
        if (*e->p != ']') {
            for (;;) {
                ep_skip(e);
                parse_expr(e);
                if (e->error) return -1;
                n++;
                ep_skip(e);
                if (*e->p == ',') { e->p++; continue; }
                break;
            }
        }
        ep_skip(e);
        if (*e->p != ']') { ep_error(e, "missing ']' in array literal"); return -1; }
        e->p++;
        emit_op(c, OP_ARRAY); emit_u32(c, (uint32_t)n);
        e->lit_kind = 0;
        return -1;
    }
    if (isdigit((unsigned char)ch) || (ch == '.' && isdigit((unsigned char)e->p[1]))) {
        const char *start = e->p;
        int is_float = 0;
        if (e->p[0] == '0' && (e->p[1] == 'x' || e->p[1] == 'X')) {
            e->p += 2;
            const char *hs = e->p;
            while (isxdigit((unsigned char)*e->p)) e->p++;
            char *raw = xstrndup(hs, (size_t)(e->p - hs));
            long long v = strtoll(raw, NULL, 16);
            free(raw);
            emit_op(c, OP_PUSH_I64); emit_i64(c, (int64_t)v);
            e->lit_kind = 1;
            e->lit_i64 = (int64_t)v;
            return -1;
        }
        while (isdigit((unsigned char)*e->p)) e->p++;
        if (*e->p == '.' && isdigit((unsigned char)e->p[1])) { is_float = 1; e->p++; while (isdigit((unsigned char)*e->p)) e->p++; }
        if (*e->p == 'e' || *e->p == 'E') {
            const char *q = e->p + 1;
            if (*q == '+' || *q == '-') q++;
            if (isdigit((unsigned char)*q)) { is_float = 1; e->p = q; while (isdigit((unsigned char)*e->p)) e->p++; }
        }
        char *raw = xstrndup(start, (size_t)(e->p - start));
        if (is_float) {
            double d = strtod(raw, NULL);
            emit_op(c, OP_PUSH_F64); emit_u32(c, add_f64_const(c, d));
            e->lit_kind = 0;
        } else {
            errno = 0;
            strtoll(raw, NULL, 10);
            if (errno == ERANGE) {
                emit_op(c, OP_PUSH_BIGINT); emit_u32(c, add_bigint_const(c, raw));
                e->lit_kind = 0;
            } else {
                long long v = strtoll(raw, NULL, 10);
                emit_op(c, OP_PUSH_I64); emit_i64(c, (int64_t)v);
                e->lit_kind = 1;
                e->lit_i64 = (int64_t)v;
            }
        }
        free(raw);
        return -1;
    }
    if (ep_ident_start(ch) || (unsigned char)ch >= 0x80) return parse_identifier_expr(e);
    ep_error(e, "unexpected token in expression");
    return -1;
}

static int parse_postfix(EP *e) {
    int r = parse_primary(e);
    for (;;) {
        ep_skip(e);
        if (*e->p == '.' && ep_ident_start(e->p[1])) {
            if (r < 0) { ep_error(e, "field access on a non-record value"); return -1; }
            e->p++;
            const char *start = e->p;
            while (ep_ident_char(*e->p)) e->p++;
            char *field = xstrndup(start, (size_t)(e->p - start));
            int idx = find_field(&e->c->records[r], field);
            if (idx < 0) { comp_error(e->c, e->line, "record '%s' has no field '%s'", e->c->records[r].name, field); e->error = 1; free(field); return -1; }
            free(field);
            emit_op(e->c, OP_FIELD_GET); emit_u32(e->c, (uint32_t)idx);
            e->lit_kind = 0;
            r = -1;
            continue;
        }
        if (*e->p == '[') {
            e->p++;
            parse_expr(e);
            if (e->error) return -1;
            ep_skip(e);
            if (*e->p != ']') { ep_error(e, "missing ']' in index expression"); return -1; }
            e->p++;
            emit_op(e->c, OP_LOAD_INDEX);
            e->lit_kind = 0;
            r = -1;
            continue;
        }
        break;
    }
    return r;
}

static int parse_unary(EP *e);
static int parse_power(EP *e) {
    int left = parse_postfix(e);
    ep_skip(e);
    if (e->p[0] == '*' && e->p[1] == '*') {
        e->p += 2;
        int lk = e->lit_kind;
        parse_unary(e);
        int rk = e->lit_kind;
        strict_text_check(e, lk, rk, "**");
        emit_op(e->c, OP_POW);
        e->lit_kind = 0;
        return -1;
    }
    return left;
}
static int parse_unary(EP *e) {
    ep_skip(e);
    if (*e->p == '-') {
        e->p++;
        parse_unary(e);
        if (e->c->strict && e->lit_kind == 2) {
            comp_error(e->c, e->line, "strict: text literal used in arithmetic or bitwise expression");
            e->error = 1;
        }
        if (e->lit_kind == 1) e->lit_i64 = -e->lit_i64;
        else e->lit_kind = 0;
        emit_op(e->c, OP_NEG);
        return -1;
    }
    if (*e->p == '+') { e->p++; return parse_unary(e); }
    if (*e->p == '~') {
        e->p++;
        parse_unary(e);
        int lk = e->lit_kind;
        int rk = 0;
        strict_text_check(e, lk, rk, "~");
        strict_bit_mode_check(e, "~");
        emit_op(e->c, OP_BITNOT);
        e->lit_kind = 0;
        return -1;
    }
    return parse_power(e);
}

static int parse_multiplicative(EP *e) {
    int left = parse_unary(e);
    for (;;) {
        ep_skip(e);
        int lk = e->lit_kind;
        int64_t lv = e->lit_i64;
        (void)lv;
        if (e->p[0] == '/' && e->p[1] == '/') {
            e->p += 2;
            parse_unary(e);
            int rk = e->lit_kind;
            int64_t rv = e->lit_i64;
            strict_text_check(e, lk, rk, "//");
            if (e->c->strict && rk == 1 && rv == 0) {
                comp_error(e->c, e->line, "strict: division by literal zero");
                e->error = 1;
            }
            emit_op(e->c, OP_IDIV);
            e->lit_kind = 0;
            left = -1;
        } else if (*e->p == '*') {
            e->p++;
            char op = '*';
            int opsel = (left >= 0 && e->c->records[left].ops[2] && e->scope) ? 2 : -1;
            int tempL = -1;
            if (opsel >= 0) { tempL = scope_alloc_temp(e->scope); e->scope->init[tempL] = 1; emit_op(e->c, OP_STORE_LOCAL); emit_u32(e->c, (uint32_t)tempL); }
            int r = parse_unary(e);
            if (e->error) return -1;
            int rk = e->lit_kind;
            strict_text_check(e, lk, rk, "*");
            if (opsel >= 0) {
                if (r != left) { ep_error(e, "record operator requires both operands to be the same record type"); return -1; }
                int tempR = scope_alloc_temp(e->scope);
                e->scope->init[tempR] = 1;
                emit_op(e->c, OP_STORE_LOCAL); emit_u32(e->c, (uint32_t)tempR);
                compile_record_op(e, left, op, tempL, tempR);
            } else {
                emit_op(e->c, OP_MUL);
                left = -1;
            }
            e->lit_kind = 0;
        } else if (*e->p == '/') {
            e->p++;
            parse_unary(e);
            int rk = e->lit_kind;
            int64_t rv = e->lit_i64;
            strict_text_check(e, lk, rk, "/");
            if (e->c->strict && rk == 1 && rv == 0) {
                comp_error(e->c, e->line, "strict: division by literal zero");
                e->error = 1;
            }
            if (e->c->strict && e->c->expr_mode == MATH_BIGINT) {
                comp_error(e->c, e->line, "strict: '/' is not allowed in bigint mode");
                e->error = 1;
            }
            emit_op(e->c, OP_DIV);
            e->lit_kind = 0;
            left = -1;
        } else if (*e->p == '%') {
            e->p++;
            parse_unary(e);
            int rk = e->lit_kind;
            int64_t rv = e->lit_i64;
            strict_text_check(e, lk, rk, "%");
            if (e->c->strict && rk == 1 && rv == 0) {
                comp_error(e->c, e->line, "strict: division by literal zero");
                e->error = 1;
            }
            emit_op(e->c, OP_MOD);
            e->lit_kind = 0;
            left = -1;
        } else break;
        if (e->error) return -1;
    }
    return left;
}

static int parse_additive(EP *e) {
    int left = parse_multiplicative(e);
    for (;;) {
        ep_skip(e);
        int lk = e->lit_kind;
        if ((e->p[0] == '+' || e->p[0] == '-') && e->p[1] != '=') {
            char op = e->p[0];
            e->p++;
            int opidx = op == '+' ? 0 : 1;
            int opsel = (left >= 0 && e->c->records[left].ops[opidx] && e->scope) ? opidx : -1;
            int tempL = -1;
            if (opsel >= 0) { tempL = scope_alloc_temp(e->scope); e->scope->init[tempL] = 1; emit_op(e->c, OP_STORE_LOCAL); emit_u32(e->c, (uint32_t)tempL); }
            int r = parse_multiplicative(e);
            if (e->error) return -1;
            int rk = e->lit_kind;
            strict_text_check(e, lk, rk, op == '+' ? "+" : "-");
            if (opsel >= 0) {
                if (r != left) { ep_error(e, "record operator requires both operands to be the same record type"); return -1; }
                int tempR = scope_alloc_temp(e->scope);
                e->scope->init[tempR] = 1;
                emit_op(e->c, OP_STORE_LOCAL); emit_u32(e->c, (uint32_t)tempR);
                compile_record_op(e, left, op, tempL, tempR);
            } else {
                emit_op(e->c, op == '+' ? OP_ADD : OP_SUB);
                left = -1;
            }
            e->lit_kind = 0;
            continue;
        }
        break;
    }
    return left;
}

static int parse_shift(EP *e) {
    int left = parse_additive(e);
    for (;;) {
        ep_skip(e);
        int lk = e->lit_kind;
        if (e->p[0] == '<' && e->p[1] == '<') {
            e->p += 2;
            parse_additive(e);
            int rk = e->lit_kind;
            int64_t rv = e->lit_i64;
            strict_text_check(e, lk, rk, "<<");
            strict_bit_mode_check(e, "<<");
            if (e->c->strict && rk == 1 && (rv < 0 || rv > 63)) {
                comp_error(e->c, e->line, "strict: shift count literal out of range");
                e->error = 1;
            }
            emit_op(e->c, OP_SHL);
            e->lit_kind = 0;
            left = -1;
        } else if (e->p[0] == '>' && e->p[1] == '>') {
            e->p += 2;
            parse_additive(e);
            int rk = e->lit_kind;
            int64_t rv = e->lit_i64;
            strict_text_check(e, lk, rk, ">>");
            strict_bit_mode_check(e, ">>");
            if (e->c->strict && rk == 1 && (rv < 0 || rv > 63)) {
                comp_error(e->c, e->line, "strict: shift count literal out of range");
                e->error = 1;
            }
            emit_op(e->c, OP_SHR);
            e->lit_kind = 0;
            left = -1;
        } else break;
        if (e->error) return -1;
    }
    return left;
}
static int parse_bitand(EP *e) {
    int left = parse_shift(e);
    for (;;) {
        ep_skip(e);
        int lk = e->lit_kind;
        if (e->p[0] == '&' && e->p[1] != '&') {
            e->p++;
            parse_shift(e);
            int rk = e->lit_kind;
            strict_text_check(e, lk, rk, "&");
            strict_bit_mode_check(e, "&");
            emit_op(e->c, OP_BITAND);
            e->lit_kind = 0;
            left = -1;
        } else break;
        if (e->error) return -1;
    }
    return left;
}
static int parse_bitxor(EP *e) {
    int left = parse_bitand(e);
    for (;;) {
        ep_skip(e);
        int lk = e->lit_kind;
        if (e->p[0] == '^') {
            e->p++;
            parse_bitand(e);
            int rk = e->lit_kind;
            strict_text_check(e, lk, rk, "^");
            strict_bit_mode_check(e, "^");
            emit_op(e->c, OP_BITXOR);
            e->lit_kind = 0;
            left = -1;
        } else break;
        if (e->error) return -1;
    }
    return left;
}
static int parse_bitor(EP *e) {
    int left = parse_bitxor(e);
    for (;;) {
        ep_skip(e);
        int lk = e->lit_kind;
        if (e->p[0] == '|' && e->p[1] != '|') {
            e->p++;
            parse_bitxor(e);
            int rk = e->lit_kind;
            strict_text_check(e, lk, rk, "|");
            strict_bit_mode_check(e, "|");
            emit_op(e->c, OP_BITOR);
            e->lit_kind = 0;
            left = -1;
        } else break;
        if (e->error) return -1;
    }
    return left;
}
static int parse_comparison(EP *e) {
    int left = parse_bitor(e);
    int compared = 0;
    for (;;) {
        ep_skip(e);
        int op = -1;
        const char *q = e->p;
        if (q[0] == '=' && q[1] == '=') { op = OP_EQ; e->p += 2; }
        else if (q[0] == '!' && q[1] == '=') { op = OP_NE; e->p += 2; }
        else if (q[0] == '<' && q[1] == '=') { op = OP_LE; e->p += 2; }
        else if (q[0] == '>' && q[1] == '=') { op = OP_GE; e->p += 2; }
        else if (q[0] == '<' && q[1] != '<') { op = OP_LT; e->p += 1; }
        else if (q[0] == '>' && q[1] != '>') { op = OP_GT; e->p += 1; }
        if (op < 0) break;
        parse_bitor(e);
        emit_op(e->c, op);
        e->lit_kind = 0;
        if (e->error) return -1;
        compared = 1;
    }
    return compared ? -1 : left;
}
static int parse_not(EP *e) {
    ep_skip(e);
    if (ep_is_word(e, "not")) {
        e->p += 3;
        parse_not(e);
        emit_op(e->c, OP_NOT);
        e->lit_kind = 0;
        return -1;
    }
    return parse_comparison(e);
}
static int parse_and(EP *e) {
    int left = parse_not(e);
    for (;;) {
        ep_skip(e);
        if (ep_is_word(e, "and")) {
            e->p += 3;
            emit_op(e->c, OP_DUP);
            size_t jend = emit_op(e->c, OP_JMP_IF_FALSE);
            emit_u32(e->c, 0);
            emit_op(e->c, OP_POP);
            parse_not(e);
            patch_u32(e->c, jend + 1, (uint32_t)e->c->code_len);
            e->lit_kind = 0;
            left = -1;
        } else break;
        if (e->error) return -1;
    }
    return left;
}
static int parse_or(EP *e) {
    int left = parse_and(e);
    for (;;) {
        ep_skip(e);
        if (ep_is_word(e, "or")) {
            e->p += 2;
            emit_op(e->c, OP_DUP);
            size_t jend = emit_op(e->c, OP_JMP_IF_TRUE);
            emit_u32(e->c, 0);
            emit_op(e->c, OP_POP);
            parse_and(e);
            patch_u32(e->c, jend + 1, (uint32_t)e->c->code_len);
            e->lit_kind = 0;
            left = -1;
        } else break;
        if (e->error) return -1;
    }
    return left;
}
static int parse_expr(EP *e) { return parse_or(e); }

/* split comma separated top-level expressions */
static int split_top_level(const char *text, char sep, char ***out) {
    char **v = NULL;
    int n = 0, cap = 0;
    const char *p = text;
    while (*p) {
        const char *start = p;
        int depth = 0, in_string = 0;
        while (*p) {
            if (in_string) { if (*p == '\\' && p[1]) p += 2; else { if (*p == '"') in_string = 0; p++; } continue; }
            if (*p == '"') { in_string = 1; p++; continue; }
            if (*p == '(' || *p == '[' || *p == '{') depth++;
            else if (*p == ')' || *p == ']' || *p == '}') depth--;
            else if (depth == 0 && *p == sep) break;
            p++;
        }
        char *part = str_trim(xstrndup(start, (size_t)(p - start)));
        if (*part) {
            if (n == cap) { cap = cap ? cap * 2 : 8; v = xrealloc(v, (size_t)cap * sizeof(char *)); }
            v[n++] = part;
        } else free(part);
        if (*p == sep) p++;
    }
    *out = v;
    return n;
}

static void compile_record_op(EP *e, int rec_id, char op, int left_slot, int right_slot) {
    Compiler *c = e->c;
    RecordDef *r = &c->records[rec_id];
    int op_index = op == '+' ? 0 : op == '-' ? 1 : op == '*' ? 2 : 3;
    const char *exprs = r->ops[op_index];
    if (!exprs) { ep_error(e, "record operator is not declared"); return; }
    char **fields = NULL;
    int nf = split_top_level(exprs, ',', &fields);
    if (nf != r->nfields) {
        comp_error(c, e->line, "operator '%c' for record '%s' must produce %d value(s), got %d", op, r->name, r->nfields, nf);
        e->error = 1;
    } else {
        for (int i = 0; i < nf; i++) {
            EP sub = *e;
            sub.p = fields[i];
            sub.op_active = 1;
            sub.op_left_slot = left_slot;
            sub.op_right_slot = right_slot;
            sub.op_record = rec_id;
            parse_expr(&sub);
            ep_skip(&sub);
            if (!sub.error && *sub.p) { comp_error(c, e->line, "invalid operator expression for field '%s'", r->fields[i]); sub.error = 1; }
            if (sub.error) e->error = 1;
        }
        emit_op(c, OP_RECORD_NEW);
        emit_u32(c, (uint32_t)nf);
    }
    for (int i = 0; i < nf; i++) free(fields[i]);
    free(fields);
}

static int compile_expr(Compiler *c, Scope *scope, const char *expr, int line) {
    EP e;
    memset(&e, 0, sizeof(e));
    e.c = c; e.p = expr; e.scope = scope; e.line = line;
    int r = parse_expr(&e);
    ep_skip(&e);
    if (!e.error && *e.p) {
        comp_error(c, line, "unexpected trailing token in expression: %.40s", e.p);
        e.error = 1;
    }
    if (e.error) c->error = 1;
    return r;
}

/* ============================================================
 * Value spec compiler (push / print parts)
 * ============================================================ */
static char **split_and_parts(const char *text, int *count) {
    char **parts = NULL;
    int n = 0, cap = 0;
    const char *p = text;
    while (*p) {
        const char *start = p;
        int depth = 0, in_string = 0;
        while (*p) {
            if (in_string) { if (*p == '\\' && p[1]) p += 2; else { if (*p == '"') in_string = 0; p++; } continue; }
            if (*p == '"') { in_string = 1; p++; continue; }
            if (depth == 0 && str_starts_ci(p, "(and)")) break;
            if (*p == '(' || *p == '{' || *p == '[') depth++;
            else if (*p == ')' || *p == '}' || *p == ']') depth--;
            p++;
        }
        char *part = str_trim(xstrndup(start, (size_t)(p - start)));
        if (*part) {
            if (n == cap) { cap = cap ? cap * 2 : 8; parts = xrealloc(parts, (size_t)cap * sizeof(char *)); }
            parts[n++] = part;
        } else free(part);
        if (depth == 0 && str_starts_ci(p, "(and)")) p += 5;
        else if (*p) p++;
    }
    *count = n;
    return parts;
}

static int is_braced_part(const char *part) {
    size_t n = strlen(part);
    return n >= 2 && part[0] == '{' && part[n - 1] == '}';
}

/* compile a value spec; returns encoding name (malloc) or NULL */
static char *compile_value(Compiler *c, Scope *scope, const char *text, int line, int soft) {
    char *enc = NULL;
    char *body = xstrdup(text);
    {
        size_t n = strlen(body);
        while (n > 0 && isspace((unsigned char)body[n - 1])) body[--n] = 0;
        size_t i = n;
        while (i > 0 && !isspace((unsigned char)body[i - 1])) i--;
        if (i > 0 && body[i] == '-' && i + 1 < n) {
            int valid = 1;
            for (size_t k = i + 1; k < n; k++) {
                unsigned char ch = (unsigned char)body[k];
                if (!(isalnum(ch) || ch == '_' || ch == '-')) { valid = 0; break; }
            }
            if (valid) {
                enc = xstrdup(body + i + 1);
                while (i > 0 && isspace((unsigned char)body[i - 1])) i--;
                body[i] = 0;
            }
        }
    }
    char *trimmed = str_trim(body);
    free(body);
    int count = 0;
    char **parts = split_and_parts(trimmed, &count);
    if (count == 0) {
        comp_error(c, line, "empty value expression");
        free(parts); free(trimmed);
        return enc;
    }
    int emitted = 0;
    for (int i = 0; i < count && !c->error; i++) {
        char *part = parts[i];
        if (part[0] == '{') {
            /* one or more {..} values optionally separated by (and) */
            const char *q = part;
            while (*q && !c->error) {
                while (*q && isspace((unsigned char)*q)) q++;
                if (!*q) break;
                if (*q != '{') { comp_error(c, line, "unexpected text in value: %.30s", q); break; }
                const char *start = q;
                int in_string = 0;
                q++;
                while (*q) {
                    if (in_string) {
                        if (*q == '\\' && q[1]) { q += 2; continue; }
                        if (*q == '"') in_string = 0;
                        q++;
                        continue;
                    }
                    if (*q == '"') { in_string = 1; q++; continue; }
                    if (*q == '}') { q++; break; }
                    q++;
                }
                char *one = xstrndup(start, (size_t)(q - start));
                EP e; memset(&e, 0, sizeof(e));
                e.c = c; e.p = one; e.scope = scope; e.line = line; e.soft = soft;
                parse_braced(&e);
                if (e.error) c->error = 1;
                free(one);
                emitted++;
                while (*q && isspace((unsigned char)*q)) q++;
                if (str_starts_ci(q, "(and)")) q += 5;
            }
        } else {
            compile_expr(c, scope, part, line);
            emitted++;
        }
    }
    if (!c->error && emitted > 1) { emit_op(c, OP_CONCAT); emit_u32(c, (uint32_t)emitted); }
    for (int i = 0; i < count; i++) free(parts[i]);
    free(parts);
    free(trimmed);
    return enc;
}

/* ============================================================
 * Statement compiler (declarations of helpers used by both paths)
 * ============================================================ */
static void compile_statement_top(Compiler *c, const Line *ln);
static void compile_func_body(Compiler *c, Scope *scope);
static void compile_top_sequence(Compiler *c, int in_block);

/* extract content between s[start]=='(' and matching ')'; returns malloc content, sets next pos */
static char *extract_parens(const char *s, size_t start, size_t *next_pos) {
    size_t i = start;
    if (s[i] != '(') return NULL;
    i++;
    size_t begin = i;
    int depth = 0, in_string = 0;
    while (s[i]) {
        char ch = s[i];
        if (in_string) { if (ch == '\\' && s[i + 1]) i += 2; else { if (ch == '"') in_string = 0; i++; } continue; }
        if (ch == '"') { in_string = 1; i++; continue; }
        if (ch == '(') depth++;
        else if (ch == ')') { if (depth == 0) { if (next_pos) *next_pos = i + 1; return xstrndup(s + begin, i - begin); } depth--; }
        i++;
    }
    return NULL;
}

static char *extract_braces(const char *s, size_t start, size_t *next_pos) {
    size_t i = start;
    if (s[i] != '{') return NULL;
    i++;
    size_t begin = i;
    while (s[i] && s[i] != '}') i++;
    if (s[i] != '}') return NULL;
    if (next_pos) *next_pos = i + 1;
    return xstrndup(s + begin, i - begin);
}

/* parse `push ({name} = value [-enc])` content (the inside of the outer parens) */
static void compile_push_content(Compiler *c, Scope *scope, const char *content, int line) {
    const char *p = content;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '{') { comp_error(c, line, "push expects {name} = value"); return; }
    p++;
    const char *ns = p;
    while (*p && *p != '}') p++;
    if (*p != '}') { comp_error(c, line, "push expects {name} = value"); return; }
    char *name = str_trim(xstrndup(ns, (size_t)(p - ns)));
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '=') { comp_error(c, line, "push expects {name} = value"); free(name); return; }
    p++;
    char *value_text = str_trim(xstrdup(p));
    char *enc = compile_value(c, scope, value_text, line, 0);
    if (!c->error) {
        emit_op(c, OP_STORE_GLOBAL);
        emit_u32(c, add_text_const(c, name));
        if (enc) {
            emit_op(c, OP_SET_ENCODING);
            emit_u32(c, add_text_const(c, name));
            emit_u32(c, add_text_const(c, enc));
        }
    }
    free(enc);
    free(value_text);
    free(name);
}

/* content between the first '(' and the last ')' (matches the loose regex the
 * Python front uses, so `goto (push ({x} = {(in = up}))` without a balanced
 * inner paren still parses the same way). */
static char *extract_loose_parens(const char *s) {
    const char *open = strchr(s, '(');
    if (!open) return NULL;
    const char *close = strrchr(open, ')');
    if (!close || close <= open) return NULL;
    return xstrndup(open + 1, (size_t)(close - open - 1));
}

/* compile `if up [ {selector} ] = (expected) goto (target)` */
static void compile_if_up(Compiler *c, Scope *scope, const char *line, int line_no) {
    const char *p = line;
    while (*p == ' ') p++;
    p += 2; /* if */
    while (*p == ' ') p++;
    if (!str_starts_ci(p, "up")) { comp_error(c, line_no, "invalid if/goto expression"); return; }
    p += 2;
    while (*p == ' ') p++;
    char *selector = NULL;
    if (*p == '{') {
        size_t next = 0;
        selector = extract_braces(p, 0, &next);
        p += next;
    }
    if (!selector) selector = xstrdup("status");
    while (*p == ' ') p++;
    if (*p != '=') { comp_error(c, line_no, "invalid if/goto expression"); free(selector); return; }
    p++;
    while (*p == ' ') p++;
    size_t next = 0;
    char *expected = extract_parens(p, 0, &next);
    if (!expected) { comp_error(c, line_no, "invalid if/goto expected value"); free(selector); return; }
    p += next;
    while (*p == ' ') p++;
    if (!str_starts_ci(p, "goto")) { comp_error(c, line_no, "invalid if/goto expression"); free(selector); free(expected); return; }
    p += 4;
    while (*p == ' ') p++;
    char *target = extract_loose_parens(p);
    if (!target) { comp_error(c, line_no, "invalid if/goto target"); free(selector); free(expected); return; }
    char *sel_trim = str_trim(selector);
    char *exp_trim = str_trim(expected);
    char *tgt_trim = str_trim(target);
    if (strcmp(sel_trim, "*") == 0) {
        emit_op(c, OP_MATCH_LAST_VALUE); emit_u32(c, add_text_const(c, exp_trim));
    } else if (strcmp(sel_trim, "status") == 0) {
        emit_op(c, OP_MATCH_STATUS); emit_u32(c, add_text_const(c, exp_trim));
    } else {
        size_t n = strlen(sel_trim);
        char *vname;
        if (n >= 2 && sel_trim[0] == '{' && sel_trim[n - 1] == '}') vname = xstrndup(sel_trim + 1, n - 2);
        else vname = xstrdup(sel_trim);
        emit_op(c, OP_MATCH_GLOBAL);
        emit_u32(c, add_text_const(c, vname));
        emit_u32(c, add_text_const(c, exp_trim));
        free(vname);
    }
    size_t jfalse = emit_op(c, OP_JMP_IF_FALSE);
    emit_u32(c, 0);
    /* target */
    if (str_starts_ci(tgt_trim, "to")) {
        const char *q = tgt_trim + 2;
        while (*q == ' ') q++;
        if (*q == '=') { q++; while (*q == ' ') q++; }
        if (str_starts_ci(q, "stop")) {
            emit_op(c, OP_SET_LAST_STATUS); emit_u8(c, LAST_STOP);
            size_t jend = emit_op(c, OP_JMP);
            emit_u32(c, 0);
            if (c->stop_ctx) {
                StopCtx *st = c->stop_ctx;
                if (st->n == st->cap) { st->cap = st->cap ? st->cap * 2 : 8; st->patches = xrealloc(st->patches, (size_t)st->cap * sizeof(size_t)); }
                st->patches[st->n++] = jend + 1;
            } else {
                comp_error(c, line_no, "goto stop is only valid inside an execution block");
            }
        } else {
            comp_error(c, line_no, "unsupported goto target");
        }
    } else if (str_starts_ci(tgt_trim, "push")) {
        const char *q = tgt_trim + 4;
        while (*q == ' ') q++;
        char *content = extract_loose_parens(q);
        if (!content) { comp_error(c, line_no, "invalid goto push target"); }
        else { compile_push_content(c, scope, content, line_no); free(content); }
    } else {
        comp_error(c, line_no, "unsupported goto target: %s", tgt_trim);
    }
    size_t jend2 = emit_op(c, OP_JMP);
    emit_u32(c, 0);
    patch_u32(c, jfalse + 1, (uint32_t)c->code_len);
    emit_op(c, OP_SET_LAST_NONE);
    patch_u32(c, jend2 + 1, (uint32_t)c->code_len);
    free(sel_trim); free(exp_trim); free(tgt_trim);
    free(selector); free(expected); free(target);
}

/* math_run expression = ? [-mode] */
static void compile_math_run(Compiler *c, Scope *scope, const char *line, int line_no) {
    const char *p = line + 8; /* after "math_run" */
    char *rest = str_trim(xstrdup(p));
    /* find last '?' */
    char *qmark = strrchr(rest, '?');
    if (!qmark) { comp_error(c, line_no, "invalid math_run expression"); free(rest); return; }
    *qmark = 0;
    char *expr = str_trim(rest);
    /* strip trailing '=' */
    size_t el = strlen(expr);
    while (el > 0 && isspace((unsigned char)expr[el - 1])) expr[--el] = 0;
    if (el > 0 && expr[el - 1] == '=') { expr[--el] = 0; while (el > 0 && isspace((unsigned char)expr[el - 1])) expr[--el] = 0; }
    int mode = c->default_mode;
    char *mode_text = str_trim(qmark + 1);
    if (*mode_text == '-') {
        char *m = str_trim(mode_text + 1);
        if (str_ieq(m, "int32")) mode = MATH_INT32;
        else if (str_ieq(m, "int64")) mode = MATH_INT64;
        else if (str_ieq(m, "uint32")) mode = MATH_UINT32;
        else if (str_ieq(m, "float64")) mode = MATH_FLOAT64;
        else if (str_ieq(m, "float32")) mode = MATH_FLOAT32;
        else if (str_ieq(m, "complex")) mode = MATH_COMPLEX;
        else if (str_ieq(m, "bigint")) mode = MATH_BIGINT;
        else if (str_ieq(m, "int") || str_ieq(m, "pyint")) mode = MATH_PYINT;
        else { comp_error(c, line_no, "unknown math mode '%s'", m); }
        free(m);
    } else if (*mode_text) {
        comp_error(c, line_no, "invalid math_run suffix: %s", mode_text);
    }
    free(mode_text);
    if (!c->error) {
        emit_math_mode(c, mode);
        compile_expr(c, scope, expr, line_no);
        emit_op(c, OP_SET_LAST);
    }
    free(expr);
    free(rest);
}

/* parse and compile print statement */
static void compile_print(Compiler *c, Scope *scope, const char *line, int line_no) {
    const char *p = line + 5; /* print */
    while (*p == ' ') p++;
    char *enc = NULL;
    if (*p == '(') {
        size_t next = 0;
        char *inside = extract_parens(p, 0, &next);
        if (!inside) { comp_error(c, line_no, "invalid print expression"); return; }
        p += next;
        char *ins = str_trim(inside);
        free(inside);
        /* inside should be <...> */
        size_t n = strlen(ins);
        if (n >= 2 && ins[0] == '<' && ins[n - 1] == '>') {
            char *inner = xstrndup(ins + 1, n - 2);
            /* trailing -ENC */
            while (*p == ' ') p++;
            if (*p == '-' && p[1]) enc = str_trim(xstrdup(p + 1));
            char *v_enc = compile_value(c, scope, inner, line_no, 1);
            if (!enc && v_enc) enc = v_enc; else free(v_enc);
            if (!c->error) {
                emit_op(c, OP_PRINT);
                emit_u32(c, enc ? add_text_const(c, enc) : 0xFFFFFFFFu);
                emit_u32(c, 1);
            }
            free(inner);
        } else {
            /* plain expression inside parens */
            compile_expr(c, scope, ins, line_no);
            while (*p == ' ') p++;
            if (*p == '-' && p[1]) enc = str_trim(xstrdup(p + 1));
            if (!c->error) {
                emit_op(c, OP_PRINT);
                emit_u32(c, enc ? add_text_const(c, enc) : 0xFFFFFFFFu);
                emit_u32(c, 1);
            }
        }
        free(ins);
    } else {
        comp_error(c, line_no, "invalid print expression");
    }
    free(enc);
}

/* parse a param list "a, b : text, c : Point" */
static int parse_params(Compiler *c, const char *params_text, char ***names, int *record_ids, int *out_n) {
    if (!params_text || !*params_text) { *out_n = 0; return 0; }
    char **parts = NULL;
    int n = split_top_level(params_text, ',', &parts);
    char **name_list = xcalloc((size_t)(n ? n : 1), sizeof(char *));
    for (int i = 0; i < n; i++) {
        char *part = parts[i];
        char *colon = strchr(part, ':');
        char *pname;
        int rid = -1;
        if (colon) {
            *colon = 0;
            pname = str_trim(part);
            char *type = str_trim(colon + 1);
            int r = find_record(c, type);
            if (r >= 0) rid = r;
            free(type);
        } else {
            pname = str_trim(part);
        }
        name_list[i] = pname;
        record_ids[i] = rid;
    }
    *names = name_list;
    *out_n = n;
    for (int i = 0; i < n; i++) free(parts[i]);
    free(parts);
    return 0;
}

/* compile function definition line (single-expression or statement-body). */
static void compile_function_def(Compiler *c, Scope *enclosing, const char *line, int line_no) {
    const char *p = line;
    if (str_starts_ci(p, "generic")) { p += 7; while (*p == ' ') p++; }
    if (!str_starts_ci(p, "function")) { comp_error(c, line_no, "invalid function declaration"); return; }
    p += 8;
    while (*p == ' ') p++;
    const char *ns = p;
    while (ep_ident_char(*p)) p++;
    if (p == ns) { comp_error(c, line_no, "invalid function name"); return; }
    char *fname = xstrndup(ns, (size_t)(p - ns));
    while (*p == ' ') p++;
    if (*p != '(') { comp_error(c, line_no, "expected '(' after function name"); free(fname); return; }
    size_t next = 0;
    char *params_text = extract_parens(p, 0, &next);
    if (!params_text) { comp_error(c, line_no, "invalid function parameter list"); free(fname); return; }
    p += next;
    while (*p == ' ') p++;
    char *ret_type = NULL;
    if (p[0] == '-' && p[1] == '>') {
        p += 2;
        while (*p == ' ') p++;
        const char *ts = p;
        while (ep_ident_char(*p)) p++;
        ret_type = xstrndup(ts, (size_t)(p - ts));
        while (*p == ' ') p++;
    }
    char *body_expr = NULL;
    if (*p == '=') {
        p++;
        body_expr = str_trim(xstrdup(p));
    } else if (*p) {
        comp_error(c, line_no, "invalid function declaration");
        free(params_text); free(fname);
        return;
    }
    /* build internal name */
    char *internal;
    if (enclosing) {
        const char *pname = c->funcs[enclosing->func_index].name;
        internal = xmalloc(strlen(pname) + strlen(fname) + 4);
        sprintf(internal, "%s$%s", pname, fname);
    } else if (c->namespace_) {
        internal = xmalloc(strlen(c->namespace_) + strlen(fname) + 4);
        sprintf(internal, "%s__%s", c->namespace_, fname);
        for (char *q = internal; *q; q++) *q = (char)tolower((unsigned char)*q);
    } else {
        internal = xstrdup(fname);
    }
    /* params */
    char **param_names = NULL;
    int *param_rids = xcalloc(64, sizeof(int));
    int nparams = 0;
    parse_params(c, params_text, &param_names, param_rids, &nparams);
    free(params_text);
    if (ret_type) {
        int rrid = find_record(c, ret_type);
        if (rrid >= 0) {
            add_func_return(c, internal, rrid);
            if (!c->namespace_) add_func_return(c, fname, rrid);
        }
        free(ret_type);
    }
    /* register function table entry (locals updated later) */
    int func_index = add_func(c, internal, 0, (uint32_t)nparams, 0, enclosing ? FUNC_FLAG_NESTED : 0,
                              enclosing ? (uint32_t)enclosing->func_index : 0xFFFFFFFFu);
    if (enclosing) {
        if (enclosing->nnested < 32) {
            char *ln = xstrdup(fname);
            for (char *q = ln; *q; q++) *q = (char)tolower((unsigned char)*q);
            enclosing->nested[enclosing->nnested].name = ln;
            enclosing->nested[enclosing->nnested].target = xstrdup(internal);
            enclosing->nnested++;
        }
    }
    size_t jskip = emit_op(c, OP_JMP);
    emit_u32(c, 0);
    uint32_t entry = (uint32_t)c->code_len;
    Scope *fs = scope_new(enclosing);
    fs->is_function = 1;
    fs->func_index = func_index;
    for (int i = 0; i < nparams; i++) {
        scope_add_local(fs, param_names[i], param_rids[i]);
        fs->init[i] = 1;
    }
    int save_expr_mode = c->expr_mode;
    c->expr_mode = c->default_mode;
    if (body_expr) {
        compile_expr(c, fs, body_expr, line_no);
        emit_op(c, OP_RET);
        free(body_expr);
    } else {
        /* statement body: expect next line "{" */
        if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) {
            comp_error(c, line_no, "expected '{' after function declaration");
        } else {
            c->idx++;
            compile_func_body(c, fs);
            emit_op(c, OP_RET_NONE);
        }
    }
    c->expr_mode = save_expr_mode;
    patch_u32(c, jskip + 1, (uint32_t)c->code_len);
    c->funcs[func_index].entry = entry;
    c->funcs[func_index].locals = (uint32_t)fs->nlocals;
    if (fs->nlocals > c->local_max) c->local_max = fs->nlocals;
    if (!enclosing) {
        emit_op(c, OP_PUSH_TEXT); emit_u32(c, add_text_const(c, internal));
        emit_op(c, OP_SET_LAST);
    }
    for (int i = 0; i < nparams; i++) free(param_names[i]);
    free(param_names);
    free(param_rids);
    free(fname);
    free(internal);
    scope_free(fs);
}

/* compile record declaration */
static void compile_record_decl(Compiler *c, const char *line, int line_no) {
    const char *p = line + 6; /* record */
    while (*p == ' ') p++;
    const char *ns = p;
    while (ep_ident_char(*p)) p++;
    char *name = xstrndup(ns, (size_t)(p - ns));
    while (*p == ' ') p++;
    if (*p != '{') { comp_error(c, line_no, "invalid record; expected record Name { field, ... }"); free(name); return; }
    size_t next = 0;
    char *fields_text = extract_braces(p, 0, &next);
    if (!fields_text) { comp_error(c, line_no, "invalid record declaration"); free(name); return; }
    if (find_record(c, name) >= 0) { comp_error(c, line_no, "record '%s' is already declared", name); free(name); free(fields_text); return; }
    if (c->nrecords == c->rcap) { c->rcap = c->rcap ? c->rcap * 2 : 8; c->records = xrealloc(c->records, (size_t)c->rcap * sizeof(RecordDef)); }
    RecordDef *r = &c->records[c->nrecords];
    memset(r, 0, sizeof(*r));
    r->name = name;
    char **parts = NULL;
    int n = split_top_level(fields_text, ',', &parts);
    if (n == 0) { comp_error(c, line_no, "record must declare at least one field"); free(fields_text); return; }
    r->fields = xcalloc((size_t)n, sizeof(char *));
    r->is_text = xcalloc((size_t)n, sizeof(int));
    r->nfields = n;
    for (int i = 0; i < n; i++) {
        char *part = parts[i];
        char *colon = strchr(part, ':');
        if (colon) {
            *colon = 0;
            r->fields[i] = str_trim(part);
            char *type = str_trim(colon + 1);
            if (str_ieq(type, "text")) r->is_text[i] = 1;
            free(type);
        } else {
            r->fields[i] = str_trim(part);
        }
    }
    for (int i = 0; i < n; i++) free(parts[i]);
    free(parts);
    free(fields_text);
    c->nrecords++;
}

static void compile_operator_decl(Compiler *c, const char *line, int line_no) {
    const char *p = line + 8; /* operator */
    while (*p == ' ') p++;
    char op = *p;
    if (op != '+' && op != '-' && op != '*' && op != '/') { comp_error(c, line_no, "invalid operator declaration"); return; }
    p++;
    while (*p == ' ') p++;
    const char *ns = p;
    while (ep_ident_char(*p)) p++;
    char *rname = xstrndup(ns, (size_t)(p - ns));
    int rid = find_record(c, rname);
    if (rid < 0) { comp_error(c, line_no, "unknown record '%s'", rname); free(rname); return; }
    while (*p == ' ') p++;
    if (*p != '=') { comp_error(c, line_no, "invalid operator declaration"); free(rname); return; }
    p++;
    while (*p == ' ') p++;
    size_t next = 0;
    char *fields = extract_braces(p, 0, &next);
    if (!fields) { comp_error(c, line_no, "invalid operator declaration"); free(rname); return; }
    int op_index = op == '+' ? 0 : op == '-' ? 1 : op == '*' ? 2 : 3;
    free(c->records[rid].ops[op_index]);
    c->records[rid].ops[op_index] = str_trim(fields);
    free(fields);
    free(rname);
}

/* compile `start(normal|loop) = {name}` plus body */
static void compile_start_block(Compiler *c, const char *line, int line_no) {
    const char *p = line + 5;
    while (*p == ' ') p++;
    if (*p != '(') { comp_error(c, line_no, "invalid start declaration"); return; }
    size_t next = 0;
    char *mode = extract_parens(p, 0, &next);
    if (!mode) { comp_error(c, line_no, "invalid start declaration"); return; }
    p += next;
    while (*p == ' ') p++;
    if (*p != '=') { comp_error(c, line_no, "invalid start declaration"); free(mode); return; }
    p++;
    while (*p == ' ') p++;
    char *name = extract_braces(p, 0, &next);
    if (!name) { comp_error(c, line_no, "invalid start declaration"); free(mode); return; }
    char *mode_t = str_trim(mode);
    int is_loop = str_ieq(mode_t, "loop");
    free(mode_t); free(mode);
    /* next line must be { */
    if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) {
        comp_error(c, line_no, "expected '{' after start declaration");
        free(name);
        return;
    }
    c->idx++;
    int inherit = c->pending_inherit;
    c->pending_inherit = 0;
    size_t jskip = emit_op(c, OP_JMP);
    emit_u32(c, 0);
    uint32_t entry = (uint32_t)c->code_len;
    StopCtx st;
    memset(&st, 0, sizeof(st));
    st.prev = c->stop_ctx;
    c->stop_ctx = &st;
    uint32_t flags = FUNC_FLAG_BLOCK | (is_loop ? FUNC_FLAG_LOOP : 0) | (inherit ? FUNC_FLAG_INHERIT : 0);
    int bidx = add_func(c, name, entry, 0, 0, flags, 0xFFFFFFFFu);
    compile_top_sequence(c, 1);
    for (int i = 0; i < st.n; i++) patch_u32(c, st.patches[i], (uint32_t)c->code_len);
    free(st.patches);
    c->stop_ctx = st.prev;
    emit_op(c, OP_BLOCK_END);
    patch_u32(c, jskip + 1, (uint32_t)c->code_len);
    c->funcs[bidx].entry = entry;
    emit_op(c, OP_START_BLOCK);
    emit_u32(c, (uint32_t)bidx);
    free(name);
}

/* compile a top-level if (cond) { ... } [else { ... }] */
/* v12.2: conditions keep the program's integer math mode (so `#%math = uint32` /
 * `int64` programs can use bitwise ops inside if/while); float64/complex stay
 * pinned to float64 exactly like before. */
static int cond_math_mode(const Compiler *c) {
    int m = c->default_mode;
    if (m == MATH_FLOAT32) return MATH_FLOAT32;
    return (m == MATH_INT32 || m == MATH_INT64 || m == MATH_UINT32 || m == MATH_BIGINT ||
            m == MATH_PYINT) ? m : MATH_FLOAT64;
}

static void compile_if_block(Compiler *c, Scope *scope, int in_func, const char *cond, int line_no) {
    int cond_mode = cond_math_mode(c);
    emit_math_mode(c, cond_mode);
    compile_expr(c, scope, cond, line_no);
    size_t jfalse = emit_op(c, OP_JMP_IF_FALSE);
    emit_u32(c, 0);
    if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) {
        comp_error(c, line_no, "expected '{' after if condition");
        return;
    }
    int strict_on = c->strict && scope != NULL;
    unsigned char snap0[MAX_LOCALS], snap1[MAX_LOCALS], snap2[MAX_LOCALS];
    if (strict_on) scope_snapshot_init(scope, snap0);
    int mode0 = c->expr_mode;
    c->idx++;
    if (in_func) compile_func_body(c, scope); else compile_top_sequence(c, 1);
    int mode_then = c->expr_mode;
    if (strict_on) scope_snapshot_init(scope, snap1);
    int has_else = 0;
    if (c->idx < c->lines.n) {
        const char *nxt = c->lines.v[c->idx].text;
        if (str_ieq(nxt, "else") || (str_starts_ci(nxt, "else") && (nxt[4] == ' ' || nxt[4] == '{' || nxt[4] == 0))) {
            has_else = 1;
        }
    }
    if (has_else) {
        size_t jend = emit_op(c, OP_JMP);
        emit_u32(c, 0);
        patch_u32(c, jfalse + 1, (uint32_t)c->code_len);
        c->idx++; /* consume else line */
        if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) {
            comp_error(c, line_no, "expected '{' after else");
            return;
        }
        if (strict_on) scope_restore_init(scope, snap0);
        c->expr_mode = mode0;
        c->idx++;
        if (in_func) compile_func_body(c, scope); else compile_top_sequence(c, 1);
        int mode_else = c->expr_mode;
        if (strict_on) {
            scope_snapshot_init(scope, snap2);
            scope_merge_init(scope, snap1, snap2);
        }
        c->expr_mode = (mode_then == mode_else) ? mode_then : -1;
        patch_u32(c, jend + 1, (uint32_t)c->code_len);
    } else {
        if (strict_on) scope_merge_init(scope, snap1, snap0);
        c->expr_mode = (mode_then == mode0) ? mode_then : -1;
        patch_u32(c, jfalse + 1, (uint32_t)c->code_len);
    }
}

/* compile a while loop; in_func selects function-body statement compiler */
static void compile_while(Compiler *c, Scope *scope, int in_func, const char *cond, int line_no) {
    size_t loop_start = c->code_len;
    int cond_mode = cond_math_mode(c);
    emit_math_mode(c, cond_mode);
    compile_expr(c, scope, cond, line_no);
    size_t jfalse = emit_op(c, OP_JMP_IF_FALSE);
    emit_u32(c, 0);
    if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) {
        comp_error(c, line_no, "expected '{' after while condition");
        return;
    }
    int strict_on = c->strict && scope != NULL;
    unsigned char snap0[MAX_LOCALS];
    if (strict_on) scope_snapshot_init(scope, snap0);
    c->idx++;
    LoopCtx lc;
    memset(&lc, 0, sizeof(lc));
    lc.prev = c->loop_ctx;
    lc.continue_pc = loop_start;
    c->loop_ctx = &lc;
    if (in_func) compile_func_body(c, scope); else compile_top_sequence(c, 1);
    c->loop_ctx = lc.prev;
    int mode_body = c->expr_mode;
    if (strict_on) scope_restore_init(scope, snap0);
    c->expr_mode = (mode_body == cond_mode) ? cond_mode : -1;
    emit_op(c, OP_JMP); emit_u32(c, (uint32_t)loop_start);
    patch_u32(c, jfalse + 1, (uint32_t)c->code_len);
    for (int i = 0; i < lc.nbreaks; i++) patch_u32(c, lc.breaks[i], (uint32_t)c->code_len);
    for (int i = 0; i < lc.nconts; i++) patch_u32(c, lc.conts[i], (uint32_t)lc.continue_pc);
    free(lc.breaks); free(lc.conts);
}

/* dog statement */
static void compile_dog(Compiler *c, const char *line, int line_no) {
    const char *p = line + 3;
    while (*p == ' ') p++;
    size_t next = 0;
    char *name = extract_parens(p, 0, &next);
    if (!name) { comp_error(c, line_no, "invalid dog declaration"); return; }
    char *nm = str_trim(name);
    free(name);
    p += next;
    while (*p == ' ') p++;
    if (*p != '=') { comp_error(c, line_no, "invalid dog declaration"); free(nm); return; }
    p++;
    while (*p == ' ') p++;
    uint32_t map_const = 0xFFFFFFFFu;
    uint32_t cond_const = 0xFFFFFFFFu;
    if (*p == '{') {
        char *cond = extract_braces(p, 0, &next);
        if (!cond) { comp_error(c, line_no, "invalid dog declaration"); free(nm); return; }
        char *ct = str_trim(cond);
        cond_const = add_text_const(c, ct);
        free(ct); free(cond);
    } else if (*p == '(') {
        StrBuf sb; sb_init(&sb);
        while (*p == ' ' || *p == '(') {
            while (*p == ' ') p++;
            if (*p == '(') {
                char *pair = extract_parens(p, 0, &next);
                if (!pair) break;
                p += next;
                /* pair "a : b" */
                char *colon = strchr(pair, ':');
                if (colon) {
                    *colon = 0;
                    char *left = str_trim(pair);
                    char *right = str_trim(colon + 1);
                    if (sb.len) sb_addc(&sb, ',');
                    sb_adds(&sb, left);
                    sb_addc(&sb, ':');
                    sb_adds(&sb, right);
                    free(left); free(right);
                }
                free(pair);
                while (*p == ' ') p++;
            } else break;
        }
        if (sb.len == 0) { comp_error(c, line_no, "dog whitelist must contain at least one status mapping"); free(nm); return; }
        map_const = add_text_const(c, sb.data);
        sb_free(&sb);
    } else {
        comp_error(c, line_no, "invalid dog declaration or status whitelist");
        free(nm);
        return;
    }
    if (!c->error) {
        emit_op(c, OP_DOG);
        emit_u32(c, add_text_const(c, nm));
        emit_u32(c, map_const);
        emit_u32(c, cond_const);
    }
    free(nm);
}

/* parse `name = (... bash = cmd ...)` */
static int try_compile_bash(Compiler *c, const char *line, int line_no) {
    const char *eq = strchr(line, '=');
    if (!eq) return 0;
    /* RHS must contain "bash" followed by '=' */
    const char *b = eq + 1;
    while (*b) {
        if (str_starts_ci(b, "bash")) {
            const char *q = b + 4;
            while (*q == ' ') q++;
            if (*q == '=') break;
        }
        b++;
    }
    if (!*b) return 0;
    char *name = str_trim(xstrndup(line, (size_t)(eq - line)));
    const char *q = b + 4;
    while (*q == ' ') q++;
    q++;
    char *cmd = str_trim(xstrdup(q));
    size_t n = strlen(cmd);
    while (n > 0 && (cmd[n - 1] == ')' || isspace((unsigned char)cmd[n - 1]))) cmd[--n] = 0;
    emit_op(c, OP_BASH);
    emit_u32(c, add_text_const(c, name));
    emit_u32(c, add_text_const(c, cmd));
    free(cmd); free(name);
    return 1;
}

/* top-level statement dispatcher (single line) */
static void compile_statement_top(Compiler *c, const Line *ln) {
    const char *line = ln->text;
    int line_no = ln->number;
    if (!*line) return;
    if (strncmp(line, "#%", 2) == 0) {
        /* directive */
        const char *p = line + 2;
        while (*p == ' ') p++;
        if (str_starts_ci(p, "strict")) {
            const char *q = p + 6;
            if (*q == 0 || *q == ' ' || *q == '\t' || *q == '=') return;
        }
        if (c->strict && str_starts_ci(p, "memory")) {
            const char *q = p + 6;
            while (*q == ' ') q++;
            if (*q == '=') {
                q++;
                char *v = str_trim(xstrdup(q));
                for (char *x = v; *x; x++) *x = (char)tolower((unsigned char)*x);
                if (strcmp(v, "arena") == 0 || strcmp(v, "static") == 0)
                    comp_error(c, line_no, "strict: #%%memory = %s is forbidden", v);
                free(v);
            }
            return;
        }
        if (c->strict && str_starts_ci(p, "gc")) {
            const char *q = p + 2;
            while (*q == ' ') q++;
            if (*q == '=') {
                q++;
                char *v = str_trim(xstrdup(q));
                if (str_ieq(v, "none")) comp_error(c, line_no, "strict: #gc = none is forbidden");
                free(v);
            }
            return;
        }
        if (str_starts_ci(p, "fastfloat")) {
            const char *q = p + 9;
            if (*q == 0 || *q == ' ' || *q == '\t' || *q == '=') {
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '=') {
                    q++; while (*q == ' ') q++;
                    char *v = str_trim(q);
                    for (char *x = v; *x; x++) *x = (char)tolower((unsigned char)*x);
                    if (strcmp(v, "on") == 0) { c->fma_on = 1; c->reassoc_on = 1; }
                    else if (strcmp(v, "off") == 0) { c->fma_on = 0; c->reassoc_on = 0; }
                    else comp_error(c, line_no, "unknown fastfloat setting '%s' (expected on or off)", v);
                    free(v);
                }
                return;
            }
        }
        if (str_starts_ci(p, "fma")) {
            const char *q = p + 3;
            if (*q == 0 || *q == ' ' || *q == '\t' || *q == '=') {
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '=') {
                    q++; while (*q == ' ') q++;
                    char *v = str_trim(q);
                    for (char *x = v; *x; x++) *x = (char)tolower((unsigned char)*x);
                    if (strcmp(v, "on") == 0) c->fma_on = 1;
                    else if (strcmp(v, "off") == 0) c->fma_on = 0;
                    else comp_error(c, line_no, "unknown fma setting '%s' (expected on or off)", v);
                    free(v);
                }
                return;
            }
        }
        if (str_starts_ci(p, "reassoc")) {
            const char *q = p + 7;
            if (*q == 0 || *q == ' ' || *q == '\t' || *q == '=') {
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '=') {
                    q++; while (*q == ' ') q++;
                    char *v = str_trim(q);
                    for (char *x = v; *x; x++) *x = (char)tolower((unsigned char)*x);
                    if (strcmp(v, "on") == 0) c->reassoc_on = 1;
                    else if (strcmp(v, "off") == 0) c->reassoc_on = 0;
                    else comp_error(c, line_no, "unknown reassoc setting '%s' (expected on or off)", v);
                    free(v);
                }
                return;
            }
        }
        if (str_starts_ci(p, "fold")) {
            const char *q = p + 4;
            if (*q == 0 || *q == ' ' || *q == '\t' || *q == '=') {
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '=') {
                    q++; while (*q == ' ') q++;
                    char *v = str_trim(q);
                    for (char *x = v; *x; x++) *x = (char)tolower((unsigned char)*x);
                    if (strcmp(v, "on") == 0) c->fold_on = 1;
                    else if (strcmp(v, "off") == 0) c->fold_on = 0;
                    else comp_error(c, line_no, "unknown fold setting '%s' (expected on or off)", v);
                    free(v);
                }
                return;
            }
        }
        if (str_starts_ci(p, "threads")) {
            const char *q = p + 7;
            if (*q == 0 || *q == ' ' || *q == '\t' || *q == '=') {
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '=') {
                    q++; while (*q == ' ') q++;
                    char *v = str_trim(q);
                    char *endp = NULL;
                    long n = strtol(v, &endp, 10);
                    if (!v[0] || (endp && *endp) || n < 0 || n > 64)
                        comp_error(c, line_no, "unknown threads setting '%s' (expected 0..64, 0 = auto)", v);
                    else
                        c->threads_req = (int)n;
                    free(v);
                }
                return;
            }
        }
        if (str_starts_ci(p, "tolerant")) {
            const char *q = p + 8;
            if (*q == 0 || *q == ' ' || *q == '\t' || *q == '=') {
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '=') {
                    q++; while (*q == ' ') q++;
                    char *v = str_trim(q);
                    for (char *x = v; *x; x++) *x = (char)tolower((unsigned char)*x);
                    if (strcmp(v, "on") == 0 || strcmp(v, "php") == 0) {
                        if (c->strict) comp_error(c, line_no, "strict and tolerant are mutually exclusive");
                        c->tolerant = 1;
                    } else if (strcmp(v, "off") == 0) {
                        if (!g_cli_tolerant) c->tolerant = 0;
                    } else {
                        comp_error(c, line_no, "unknown tolerant setting '%s' (expected on, off or php)", v);
                    }
                    free(v);
                }
                return;
            }
        }
        if (str_starts_ci(p, "math")) {
            const char *q = p + 4;
            while (*q == ' ') q++;
            if (*q == '=') {
                q++; while (*q == ' ') q++;
                char *m = str_trim(q);
                if (str_ieq(m, "int32")) c->default_mode = MATH_INT32;
                else if (str_ieq(m, "int64")) c->default_mode = MATH_INT64;
                else if (str_ieq(m, "uint32")) c->default_mode = MATH_UINT32;
                else if (str_ieq(m, "float64")) c->default_mode = MATH_FLOAT64;
                else if (str_ieq(m, "float32")) c->default_mode = MATH_FLOAT32;
                else if (str_ieq(m, "complex")) c->default_mode = MATH_COMPLEX;
                else if (str_ieq(m, "bigint")) c->default_mode = MATH_BIGINT;
                else if (str_ieq(m, "int") || str_ieq(m, "pyint")) c->default_mode = MATH_PYINT;
                else comp_error(c, line_no, "unknown math mode '%s'", m);
                c->expr_mode = c->default_mode;
                free(m);
            }
            return;
        }
        if (str_starts_ci(p, "precision")) {
            const char *q = p + 9;
            while (*q == ' ') q++;
            if (*q == '=') {
                int v = atoi(q + 1);
                if (v >= 1 && v <= 17) c->precision = v;
                else comp_error(c, line_no, "precision must be between 1 and 17");
            }
            return;
        }
        if (str_starts_ci(p, "namespace")) {
            const char *q = p + 9;
            while (*q == ' ') q++;
            if (*q == '=') {
                q++; while (*q == ' ') q++;
                char *nm = str_trim(q);
                for (char *x = nm; *x; x++) *x = (char)tolower((unsigned char)*x);
                free(c->namespace_);
                if (str_ieq(nm, "global") || str_ieq(nm, "main")) c->namespace_ = NULL;
                else c->namespace_ = xstrdup(nm);
                free(nm);
            }
            return;
        }
        if (str_starts_ci(p, "use")) {
            const char *q = p + 3;
            while (*q == ' ') q++;
            if (*q == '=') {
                q++; while (*q == ' ') q++;
                /* ns.fn as alias */
                char *rest = str_trim(q);
                char *as = strstr(rest, " as ");
                if (as) {
                    *as = 0;
                    char *target = str_trim(rest);
                    char *alias = str_trim(as + 4);
                    char *dot = strchr(target, '.');
                    char *full;
                    if (dot) {
                        *dot = 0;
                        full = xmalloc(strlen(target) + strlen(dot + 1) + 4);
                        sprintf(full, "%s__%s", target, dot + 1);
                    } else full = xstrdup(target);
                    for (char *x = full; *x; x++) *x = (char)tolower((unsigned char)*x);
                    if (c->naliases == c->acap) { c->acap = c->acap ? c->acap * 2 : 8; c->aliases = xrealloc(c->aliases, (size_t)c->acap * sizeof(Alias)); }
                    c->aliases[c->naliases].alias = xstrdup(alias);
                    c->aliases[c->naliases].target = full;
                    c->naliases++;
                    free(target);
                    free(alias);
                } else comp_error(c, line_no, "invalid #%use declaration");
                free(rest);
            }
            return;
        }
        if (str_starts_ci(p, "target")) {
            const char *q = p + 6;
            while (*q == ' ') q++;
            if (*q == '=') {
                q++; while (*q == ' ') q++;
                char *t = str_trim(q);
                if (str_ieq(t, "win-x64") || str_ieq(t, "win64") || str_ieq(t, "x86_64-windows-gnu") ||
                    str_ieq(t, "linux-x64") || str_ieq(t, "linux64") || str_ieq(t, "x86_64-linux-gnu") || str_ieq(t, "host") || str_ieq(t, "native")) {
                    /* ok */
                } else {
                    comp_error(c, line_no, "v11 bytecode targets Windows x64 / Linux x64 only; unsupported target '%s'", t);
                }
                free(t);
            }
            return;
        }
        if (str_starts_ci(p, "no-precompute-next")) {
            const char *q = p + 18;
            if (*q == 0 || *q == ' ' || *q == '\t') {
                if (c->nfreeze_next == c->cfreeze_next) {
                    c->cfreeze_next = c->cfreeze_next ? c->cfreeze_next * 2 : 8;
                    c->freeze_next = xrealloc(c->freeze_next, (size_t)c->cfreeze_next * sizeof(int));
                }
                c->freeze_next[c->nfreeze_next++] = line_no;
                return;
            }
        }
        if (str_starts_ci(p, "no-precompute")) {
            const char *q = p + 13;
            if (*q == 0 || *q == ' ' || *q == '\t') {
                while (*q) {
                    while (*q == ' ' || *q == '\t' || *q == ',') q++;
                    if (!*q) break;
                    const char *s = q;
                    while (*q && (isalnum((unsigned char)*q) || *q == '_')) q++;
                    if (q > s) {
                        size_t n = (size_t)(q - s);
                        char *nm = xmalloc(n + 1);
                        for (size_t i = 0; i < n; i++) nm[i] = (char)tolower((unsigned char)s[i]);
                        nm[n] = 0;
                        if (c->nfrozen == c->cfrozen) {
                            c->cfrozen = c->cfrozen ? c->cfrozen * 2 : 8;
                            c->frozen_names = xrealloc(c->frozen_names, (size_t)c->cfrozen * sizeof(char *));
                        }
                        c->frozen_names[c->nfrozen++] = nm;
                    } else {
                        q++; /* skip unexpected separator */
                    }
                }
                return;
            }
        }
        if (str_starts_ci(p, "asm")) {
            comp_error(c, line_no, "inline assembly is not supported by the native compiler");
            return;
        }
        /* unknown directives (memory/gc/features/maxlen/...) are ignored */
        return;
    }
    if (ln->hash_prefix) {
        /* imports / extern / link / encoding */
        if (c->strict && str_starts_ci(line, "dll")) {
            comp_error(c, line_no, "strict: #dll is forbidden");
            return;
        }
        if (c->strict && str_starts_ci(line, "memory")) {
            const char *eq = strchr(line, '=');
            if (eq) {
                char *v = str_trim(xstrdup(eq + 1));
                for (char *x = v; *x; x++) *x = (char)tolower((unsigned char)*x);
                if (strcmp(v, "arena") == 0 || strcmp(v, "static") == 0)
                    comp_error(c, line_no, "strict: #%%memory = %s is forbidden", v);
                free(v);
            }
            return;
        }
        if (c->strict && str_starts_ci(line, "gc")) {
            const char *eq = strchr(line, '=');
            if (eq) {
                char *v = str_trim(xstrdup(eq + 1));
                if (str_ieq(v, "none")) comp_error(c, line_no, "strict: #gc = none is forbidden");
                free(v);
            }
            return;
        }
        if (str_ieq(line, "execute") || str_ieq(line, "math") || str_ieq(line, "atom") || str_ieq(line, "dll")) return;
        if (str_ieq(line, "gui")) { c->caps |= CAP_GUI; return; }
        if (str_starts_ci(line, "link")) return;
        if (str_starts_ci(line, "export")) {
            /* v22.2: #export <fn> (TYPES) -> TYPE [as SYM]; recorded only,
             * never emitted into CBC2 (interpreter/VM unchanged). */
            const char *p = line + 6;
            while (*p == ' ') p++;
            const char *ns = p;
            while (ep_ident_char(*p)) p++;
            if (p == ns) { comp_error(c, line_no, "invalid export declaration"); return; }
            char *name = xstrndup(ns, (size_t)(p - ns));
            for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
            while (*p == ' ') p++;
            size_t next = 0;
            char *params = p[0] == '(' ? extract_parens(p, 0, &next) : NULL;
            if (!params) { comp_error(c, line_no, "invalid export declaration"); free(name); return; }
            p += next;
            while (*p == ' ') p++;
            if (!(p[0] == '-' && p[1] == '>')) {
                comp_error(c, line_no, "invalid export declaration");
                free(name); free(params);
                return;
            }
            p += 2;
            while (*p == ' ') p++;
            const char *rs = p;
            while (ep_ident_char(*p)) p++;
            char *ret = xstrndup(rs, (size_t)(p - rs));
            for (char *q = ret; *q; q++) *q = (char)toupper((unsigned char)*q);
            while (*p == ' ') p++;
            char *sym = NULL;
            if (str_starts_ci(p, "as")) {
                p += 2;
                while (*p == ' ') p++;
                const char *ss = p;
                while (ep_ident_char(*p)) p++;
                if (p > ss) sym = xstrndup(ss, (size_t)(p - ss));
            }
            if (!sym) sym = xstrdup(name);
            char *up = xstrdup(params);
            for (char *q = up; *q; q++) *q = (char)toupper((unsigned char)*q);
            if (c->exports) front_exports_add(c->exports, name, up, ret, sym, line_no);
            free(up); free(params); free(name); free(ret); free(sym);
            return;
        }
        if (str_starts_ci(line, "extern")) {
            if (c->strict) { comp_error(c, line_no, "strict: extern is forbidden"); return; }
            const char *p = line + 6;
            while (*p == ' ') p++;
            const char *ns = p;
            while (ep_ident_char(*p)) p++;
            if (p == ns) { comp_error(c, line_no, "invalid extern declaration"); return; }
            char *name = xstrndup(ns, (size_t)(p - ns));
            for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
            while (*p == ' ') p++;
            size_t next = 0;
            char *params = p[0] == '(' ? extract_parens(p, 0, &next) : NULL;
            if (!params) { comp_error(c, line_no, "invalid extern declaration"); free(name); return; }
            p += next;
            while (*p == ' ') p++;
            if (!(p[0] == '-' && p[1] == '>')) { comp_error(c, line_no, "invalid extern declaration"); free(name); free(params); return; }
            p += 2;
            while (*p == ' ') p++;
            const char *rs = p;
            while (ep_ident_char(*p)) p++;
            char *ret = xstrndup(rs, (size_t)(p - rs));
            for (char *q = ret; *q; q++) *q = (char)toupper((unsigned char)*q);
            while (*p == ' ') p++;
            char *sym = NULL;
            if (str_starts_ci(p, "as")) {
                p += 2;
                while (*p == ' ') p++;
                const char *ss = p;
                while (ep_ident_char(*p)) p++;
                if (p > ss) sym = xstrndup(ss, (size_t)(p - ss));
            }
            if (!sym) sym = xstrdup(name);
            char *up = xstrdup(params);
            for (char *q = up; *q; q++) *q = (char)toupper((unsigned char)*q);
            emit_op(c, OP_EXTERN);
            emit_u32(c, add_text_const(c, name));
            emit_u32(c, add_text_const(c, up));
            emit_u32(c, add_text_const(c, ret));
            emit_u32(c, add_text_const(c, sym));
            free(up); free(params); free(name); free(ret); free(sym);
            return;
        }
        if (str_starts_ci(line, "asm")) { comp_error(c, line_no, "inline assembly is not supported by the native compiler"); return; }
        /* encoding declaration: name = ENC */
        const char *eq = strchr(line, '=');
        if (eq) {
            char *nm = str_trim(xstrndup(line, (size_t)(eq - line)));
            char *enc = str_trim(xstrdup(eq + 1));
            emit_op(c, OP_SET_ENCODING);
            emit_u32(c, add_text_const(c, nm));
            emit_u32(c, add_text_const(c, enc));
            free(nm); free(enc);
            return;
        }
        comp_error(c, line_no, "unknown directive '%s'", line);
        return;
    }
    if (strcmp(line, "{") == 0) {
        /* anonymous block */
        char name[64];
        snprintf(name, sizeof(name), "anonymous_%d", c->anonymous_blocks++);
        size_t jskip = emit_op(c, OP_JMP);
        emit_u32(c, 0);
        uint32_t entry = (uint32_t)c->code_len;
        StopCtx st; memset(&st, 0, sizeof(st));
        st.prev = c->stop_ctx; c->stop_ctx = &st;
        int bidx = add_func(c, name, entry, 0, 0, FUNC_FLAG_BLOCK, 0xFFFFFFFFu);
        compile_top_sequence(c, 1);
        for (int i = 0; i < st.n; i++) patch_u32(c, st.patches[i], (uint32_t)c->code_len);
        free(st.patches);
        c->stop_ctx = st.prev;
        emit_op(c, OP_BLOCK_END);
        patch_u32(c, jskip + 1, (uint32_t)c->code_len);
        c->funcs[bidx].entry = entry;
        emit_op(c, OP_START_BLOCK); emit_u32(c, (uint32_t)bidx);
        return;
    }
    if (str_starts_ci(line, "record")) { compile_record_decl(c, line, line_no); return; }
    if (str_starts_ci(line, "operator")) { compile_operator_decl(c, line, line_no); return; }
    if (str_starts_ci(line, "var")) {
        const char *eq = strchr(line, '=');
        if (!eq) { comp_error(c, line_no, "invalid variable declaration"); return; }
        char *nm = str_trim(xstrndup(line + 3, (size_t)(eq - line - 3)));
        char *val = str_trim(xstrdup(eq + 1));
        compile_value(c, NULL, val, line_no, 0);
        if (!c->error) { emit_op(c, OP_STORE_GLOBAL); emit_u32(c, add_text_const(c, nm)); }
        free(nm); free(val);
        return;
    }
    if (str_starts_ci(line, "start")) { compile_start_block(c, line, line_no); return; }
    if (str_starts_ci(line, "try")) {
        /* try {} [catch {}] [finally {}] */
        const char *p = line + 3;
        while (*p == ' ') p++;
        size_t next = 0;
        (void)next;
        if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) { comp_error(c, line_no, "expected '{' after try"); return; }
        c->idx++;
        size_t jtry = emit_op(c, OP_TRY_ENTER);
        emit_u32(c, 0); emit_u32(c, 0xFFFFFFFFu); /* placeholders */
        compile_top_sequence(c, 1);
        emit_op(c, OP_TRY_LEAVE);
        size_t jtry_done = emit_op(c, OP_JMP);
        emit_u32(c, 0);
        uint32_t catch_pc = 0xFFFFFFFFu;
        uint32_t finally_pc = 0xFFFFFFFFu;
        int has_catch = 0, has_finally = 0;
        size_t jcatch_done = 0;
        if (c->idx < c->lines.n && str_starts_ci(c->lines.v[c->idx].text, "catch")) {
            c->idx++;
            if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) { comp_error(c, line_no, "expected '{' after catch"); return; }
            c->idx++;
            catch_pc = (uint32_t)c->code_len;
            compile_top_sequence(c, 1);
            has_catch = 1;
        }
        if (c->idx < c->lines.n && str_starts_ci(c->lines.v[c->idx].text, "finally")) {
            if (has_catch) {
                /* the catch body must also run the finally block */
                jcatch_done = emit_op(c, OP_JMP);
                emit_u32(c, 0);
            }
            c->idx++;
            if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) { comp_error(c, line_no, "expected '{' after finally"); return; }
            c->idx++;
            finally_pc = (uint32_t)c->code_len;
            compile_top_sequence(c, 1);
            has_finally = 1;
        }
        /* normal completion of try (and catch) falls into the finally block when present */
        patch_u32(c, jtry_done + 1, has_finally ? finally_pc : (uint32_t)c->code_len);
        if (has_catch && has_finally) patch_u32(c, jcatch_done + 1, finally_pc);
        patch_u32(c, jtry + 1, catch_pc);
        patch_u32(c, jtry + 5, finally_pc);
        return;
    }
    if (str_starts_ci(line, "lock")) {
        const char *p = line + 4;
        while (*p == ' ') p++;
        size_t next = 0;
        char *nm = extract_braces(p, 0, &next);
        if (!nm) { comp_error(c, line_no, "invalid lock; expected lock {block} [-timeout N]"); return; }
        p += next;
        uint32_t timeout_ms = 0xFFFFFFFFu;
        while (*p == ' ') p++;
        if (str_starts_ci(p, "-timeout")) {
            p += 8; while (*p == ' ') p++;
            timeout_ms = (uint32_t)(atof(p) * 1000.0);
        }
        if (c->idx >= c->lines.n || strcmp(c->lines.v[c->idx].text, "{") != 0) { comp_error(c, line_no, "expected '{' after lock"); free(nm); return; }
        c->idx++;
        emit_op(c, OP_LOCK_BEGIN); emit_u32(c, add_text_const(c, nm)); emit_u32(c, timeout_ms);
        compile_top_sequence(c, 1);
        emit_op(c, OP_LOCK_END);
        free(nm);
        return;
    }
    if (str_starts_ci(line, "n-bomb")) {
        const char *p = line + 6;
        while (*p == ' ') p++;
        size_t next = 0;
        char *nm = extract_braces(p, 0, &next);
        if (!nm) { comp_error(c, line_no, "invalid n-bomb"); return; }
        char *t = str_trim(nm);
        emit_op(c, OP_NBOMB); emit_u32(c, add_text_const(c, t)); emit_u8(c, (uint8_t)(str_ieq(t, "all") ? 1 : 0));
        free(t); free(nm);
        return;
    }
    if (str_starts_ci(line, "neutron")) {
        const char *p = line + 7;
        while (*p == ' ') p++;
        size_t next = 0;
        char *parent = extract_braces(p, 0, &next);
        if (!parent) { comp_error(c, line_no, "invalid neutron"); return; }
        p += next; while (*p == ' ') p++;
        if (*p != '=') { comp_error(c, line_no, "invalid neutron"); free(parent); return; }
        p++; while (*p == ' ') p++;
        char *child = extract_braces(p, 0, &next);
        if (!child) { comp_error(c, line_no, "invalid neutron"); free(parent); return; }
        emit_op(c, OP_NEUTRON); emit_u32(c, add_text_const(c, parent)); emit_u32(c, add_text_const(c, child));
        free(parent); free(child);
        return;
    }
    if (str_starts_ci(line, "proton")) {
        const char *p = line + 6;
        while (*p == ' ') p++;
        size_t next = 0;
        char *chain = extract_braces(p, 0, &next);
        if (!chain) { comp_error(c, line_no, "invalid proton"); return; }
        p += next; while (*p == ' ') p++;
        if (*p != '=') { comp_error(c, line_no, "invalid proton"); free(chain); return; }
        p++;
        StrBuf blocks; sb_init(&blocks);
        char *rest = str_trim(xstrdup(p));
        char *save = rest;
        while (*rest) {
            while (*rest == ' ') rest++;
            if (*rest == '{') {
                char *b = extract_braces(rest, 0, &next);
                if (!b) break;
                char *bt = str_trim(b);
                if (blocks.len) sb_addc(&blocks, ',');
                sb_adds(&blocks, bt);
                free(bt); free(b);
                rest += next;
            } else break;
            while (*rest == ' ') rest++;
            if (rest[0] == '-' && rest[1] == '>') rest += 2; else break;
        }
        emit_op(c, OP_PROTON); emit_u32(c, add_text_const(c, chain)); emit_u32(c, add_text_const(c, blocks.data ? blocks.data : ""));
        sb_free(&blocks); free(save);
        free(chain);
        return;
    }
    if (str_starts_ci(line, "nuclear_reactor")) {
        const char *p = line + 15;
        while (*p == ' ') p++;
        size_t next = 0;
        char *parent = extract_braces(p, 0, &next);
        if (!parent) { comp_error(c, line_no, "invalid nuclear_reactor"); return; }
        p += next; while (*p == ' ') p++;
        if (*p != '=') { comp_error(c, line_no, "invalid nuclear_reactor"); free(parent); return; }
        p++; while (*p == ' ') p++;
        char *chain = extract_braces(p, 0, &next);
        if (!chain) { comp_error(c, line_no, "invalid nuclear_reactor"); free(parent); return; }
        emit_op(c, OP_NUCLEAR_REACTOR); emit_u32(c, add_text_const(c, parent)); emit_u32(c, add_text_const(c, chain));
        free(parent); free(chain);
        return;
    }
    if (str_starts_ci(line, "calldll")) {
        if (c->strict) { comp_error(c, line_no, "strict: calldll is forbidden"); return; }
        const char *p = strchr(line, '(');
        if (!p) { comp_error(c, line_no, "invalid calldll"); return; }
        size_t next = 0;
        char *lib = extract_parens(p, 0, &next);
        if (!lib) { comp_error(c, line_no, "invalid calldll"); return; }
        emit_op(c, OP_CALLDLL); emit_u32(c, add_text_const(c, lib));
        free(lib);
        return;
    }
    if (str_starts_ci(line, "cdll")) {
        if (c->strict) { comp_error(c, line_no, "strict: cdll is forbidden"); return; }
        /* cdll = status/out/come (library) [(function) (arg)...] */
        const char *p = line + 4;
        while (*p == ' ') p++;
        if (*p != '=') { comp_error(c, line_no, "invalid cdll statement"); return; }
        p++;
        while (*p == ' ') p++;
        const char *os = p;
        while (isalpha((unsigned char)*p)) p++;
        char *opname = xstrndup(os, (size_t)(p - os));
        while (*p == ' ') p++;
        size_t next = 0;
        char *lib = p[0] == '(' ? extract_parens(p, 0, &next) : NULL;
        if (!lib) { comp_error(c, line_no, "invalid cdll statement"); free(opname); return; }
        char *libname = str_trim(lib);
        free(lib);
        p += next;
        int dll_op = str_ieq(opname, "come") ? 1 : str_ieq(opname, "out") ? 2 : 0;
        char *func = NULL;
        int dargc = 0;
        if (dll_op == 1) {
            while (*p == ' ') p++;
            char *fn = p[0] == '(' ? extract_parens(p, 0, &next) : NULL;
            if (!fn) { comp_error(c, line_no, "cdll = come expects (library) (function)"); free(libname); free(opname); return; }
            func = str_trim(fn);
            for (char *q = func; *q; q++) *q = (char)tolower((unsigned char)*q);
            free(fn);
            p += next;
            while (*p == ' ') p++;
            while (p[0] == '(' && !c->error) {
                char *arg = extract_parens(p, 0, &next);
                if (!arg) break;
                char *at = str_trim(arg);
                compile_expr(c, NULL, at, line_no);
                free(at); free(arg);
                p += next;
                while (*p == ' ') p++;
                dargc++;
            }
        }
        if (!c->error) {
            emit_op(c, OP_CDLL);
            emit_u8(c, (uint8_t)dll_op);
            emit_u32(c, add_text_const(c, libname));
            emit_u32(c, add_text_const(c, func ? func : ""));
            emit_u32(c, (uint32_t)dargc);
        }
        free(func); free(libname); free(opname);
        return;
    }
    if (str_starts_ci(line, "while")) {
        const char *p = line + 5;
        while (*p == ' ') p++;
        size_t next = 0;
        char *cond = extract_parens(p, 0, &next);
        if (!cond) { comp_error(c, line_no, "invalid while condition"); return; }
        char *ct = str_trim(cond);
        free(cond);
        compile_while(c, NULL, 0, ct, line_no);
        free(ct);
        return;
    }
    if (str_starts_ci(line, "if")) {
        if (str_starts_ci(line, "if up") || (line[2] == ' ' && str_starts_ci(line + 3, "up"))) {
            compile_if_up(c, NULL, line, line_no);
            return;
        }
        const char *p = line + 2;
        while (*p == ' ') p++;
        if (*p == '(') {
            size_t next = 0;
            char *cond = extract_parens(p, 0, &next);
            if (!cond) { comp_error(c, line_no, "invalid if condition"); return; }
            char *ct = str_trim(cond);
            free(cond);
            compile_if_block(c, NULL, 0, ct, line_no);
            free(ct);
            return;
        }
        comp_error(c, line_no, "invalid if/goto expression");
        return;
    }
    if (str_starts_ci(line, "dog")) { compile_dog(c, line, line_no); return; }
    if (str_starts_ci(line, "jump")) {
        const char *p = line + 4;
        while (*p == ' ') p++;
        size_t next = 0;
        char *n = extract_parens(p, 0, &next);
        if (!n) { comp_error(c, line_no, "invalid jump; expected jump(source_line)"); return; }
        emit_op(c, OP_JUMP); emit_u32(c, (uint32_t)atoi(n));
        free(n);
        return;
    }
    if (str_starts_ci(line, "call")) {
        /* call = (component) */
        const char *p = strchr(line, '(');
        if (p) {
            size_t next = 0;
            char *comp = extract_parens(p, 0, &next);
            if (comp) {
                char *ct = str_trim(comp);
                if (str_ieq(ct, "gui")) c->caps |= CAP_GUI;
                if (str_ieq(ct, "dll")) c->caps |= CAP_DLL;
                if (str_ieq(ct, "atom")) c->caps |= CAP_THREADS;
                free(ct);
                free(comp);
            }
        }
        emit_op(c, OP_NOP);
        return;
    }
    if (str_starts_ci(line, "father")) {
        c->pending_inherit = 1;
        emit_op(c, OP_NOP);
        return;
    }
    if (str_starts_ci(line, "require_ok")) {
        const char *p = line + 10;
        while (*p == ' ') p++;
        int step = atoi(p);
        emit_op(c, OP_REQUIRE_OK); emit_u32(c, (uint32_t)step);
        return;
    }
    if (str_starts_ci(line, "if")) { comp_error(c, line_no, "invalid if/goto expression"); return; }
    /* bare identifier line -> nop */
    {
        int all_ident = 1;
        for (const char *p = line; *p; p++) if (!ep_ident_char(*p)) { all_ident = 0; break; }
        if (all_ident) { emit_op(c, OP_NOP); return; }
    }
    if (str_starts_ci(line, "push")) {
        const char *p = line + 4;
        while (*p == ' ') p++;
        if (*p == '(') {
            size_t next = 0;
            char *content = extract_parens(p, 0, &next);
            if (!content) { comp_error(c, line_no, "invalid push expression"); return; }
            compile_push_content(c, NULL, content, line_no);
            free(content);
            return;
        }
        comp_error(c, line_no, "invalid push expression");
        return;
    }
    if (str_starts_ci(line, "math_run")) { compile_math_run(c, NULL, line, line_no); return; }
    if (str_starts_ci(line, "bytes ")) {
        const char *eq = strchr(line, '=');
        if (!eq) { comp_error(c, line_no, "invalid bytes declaration"); return; }
        char *nm = str_trim(xstrndup(line + 6, (size_t)(eq - line - 6)));
        char *expr = str_trim(xstrdup(eq + 1));
        emit_math_mode(c, c->default_mode);
        compile_expr(c, NULL, expr, line_no);
        if (!c->error) { emit_op(c, OP_STORE_GLOBAL); emit_u32(c, add_text_const(c, nm)); }
        free(nm); free(expr);
        return;
    }
    if (str_starts_ci(line, "bytes_set") || str_starts_ci(line, "bytes_get") || str_starts_ci(line, "bytes_len")) {
        emit_math_mode(c, c->default_mode);
        compile_expr(c, NULL, line, line_no);
        if (!c->error) emit_op(c, OP_SET_LAST);
        return;
    }
    if (str_starts_ci(line, "array ")) {
        const char *eq = strchr(line, '=');
        if (!eq) { comp_error(c, line_no, "invalid array declaration"); return; }
        char *nm = str_trim(xstrndup(line + 6, (size_t)(eq - line - 6)));
        char *expr = str_trim(xstrdup(eq + 1));
        emit_math_mode(c, c->default_mode);
        compile_expr(c, NULL, expr, line_no);
        if (!c->error) { emit_op(c, OP_STORE_GLOBAL); emit_u32(c, add_text_const(c, nm)); }
        free(nm); free(expr);
        return;
    }
    if (str_starts_ci(line, "generic ") || str_starts_ci(line, "function")) {
        compile_function_def(c, NULL, line, line_no);
        return;
    }
    if (str_starts_ci(line, "tape_create")) {
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *nm = p ? extract_parens(p, 0, &next) : NULL;
        if (!nm) { comp_error(c, line_no, "invalid tape_create"); return; }
        char *t = str_trim(nm);
        emit_op(c, OP_TAPE_CREATE); emit_u32(c, add_text_const(c, t));
        free(t); free(nm);
        return;
    }
    if (str_starts_ci(line, "tape_write")) {
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *nm = p ? extract_parens(p, 0, &next) : NULL;
        if (!nm) { comp_error(c, line_no, "invalid tape_write"); return; }
        char *t = str_trim(nm);
        p += next;
        const char *eq = strchr(p, '=');
        if (!eq) { comp_error(c, line_no, "invalid tape_write"); free(t); free(nm); return; }
        char *val = str_trim(xstrdup(eq + 1));
        size_t vl = strlen(val);
        if (vl >= 2 && val[0] == '{' && val[vl - 1] == '}') {
            char *inner = str_trim(xstrndup(val + 1, vl - 2));
            char *endp = NULL;
            long long sym = strtoll(inner, &endp, 10);
            if (inner[0] && endp && *endp == 0) { emit_op(c, OP_PUSH_I64); emit_i64(c, (int64_t)sym); }
            else comp_error(c, line_no, "tape cells currently accept integer symbols");
            free(inner);
        } else {
            compile_value(c, NULL, val, line_no, 0);
        }
        if (!c->error) { emit_op(c, OP_TAPE_WRITE); emit_u32(c, add_text_const(c, t)); }
        free(val); free(t); free(nm);
        return;
    }
    if (str_starts_ci(line, "tape_read")) {
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *nm = p ? extract_parens(p, 0, &next) : NULL;
        if (!nm) { comp_error(c, line_no, "invalid tape_read"); return; }
        char *t = str_trim(nm);
        emit_op(c, OP_TAPE_READ); emit_u32(c, add_text_const(c, t));
        emit_op(c, OP_SET_LAST);
        free(t); free(nm);
        return;
    }
    if (str_starts_ci(line, "tape_move")) {
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *nm = p ? extract_parens(p, 0, &next) : NULL;
        if (!nm) { comp_error(c, line_no, "invalid tape_move"); return; }
        char *t = str_trim(nm);
        p += next;
        const char *eq = strchr(p, '=');
        int dir = 0;
        if (eq) {
            const char *q = strchr(eq, '(');
            size_t n2 = 0;
            char *d = q ? extract_parens(q, 0, &n2) : NULL;
            if (d) { char *dt = str_trim(d); dir = str_ieq(dt, "right") ? 1 : 0; free(dt); free(d); }
        }
        emit_op(c, OP_TAPE_MOVE);
        emit_u32(c, add_text_const(c, t));
        emit_u8(c, (uint8_t)dir);
        free(t); free(nm);
        return;
    }
    if (str_starts_ci(line, "gc_pin") || str_starts_ci(line, "gc_unpin")) {
        if (c->strict) {
            comp_error(c, line_no, str_starts_ci(line, "gc_unpin") ? "strict: gc_unpin is forbidden" : "strict: gc_pin is forbidden");
            return;
        }
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *nm = p ? extract_parens(p, 0, &next) : NULL;
        if (!nm) { comp_error(c, line_no, "invalid gc_pin"); return; }
        char *t = str_trim(nm);
        if (t[0] == '{') { size_t n = strlen(t); if (n >= 2 && t[n - 1] == '}') { memmove(t, t + 1, n - 2); t[n - 2] = 0; } }
        emit_op(c, str_starts_ci(line, "gc_unpin") ? OP_GC_UNPIN : OP_GC_PIN);
        emit_u32(c, add_text_const(c, t));
        free(t); free(nm);
        return;
    }
    if (str_starts_ci(line, "The_world")) {
        if (c->strict) { comp_error(c, line_no, "strict: The_world is forbidden"); return; }
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *arg = p ? extract_parens(p, 0, &next) : NULL;
        if (!arg) { comp_error(c, line_no, "invalid The_world"); return; }
        char *at = str_trim(arg);
        int op = str_ieq(at, "stop") ? 0 : str_ieq(at, "force") ? 1 : 2;
        emit_op(c, OP_THE_WORLD); emit_u8(c, (uint8_t)op);
        free(at); free(arg);
        return;
    }
    if (str_starts_ci(line, "ask")) {
        /* `ask ({name})` or `ask ({name}) (<{prompt}>)`; v12.1: the variable name used
         * to be dropped (OP_ASK got an empty name), mirroring the Python parser now. */
        const char *p = strchr(line, '{');
        const char *q = p ? strchr(p, '}') : NULL;
        if (!p || !q) {
            comp_error(c, line_no, "invalid ask; expected ask ({name}) or ask ({name}) (<{prompt}>)");
            return;
        }
        char *nm = str_trim(xstrndup(p + 1, (size_t)(q - p - 1)));
        emit_op(c, OP_ASK);
        emit_u32(c, add_text_const(c, nm));
        emit_u32(c, 0xFFFFFFFFu);
        emit_u8(c, 0);
        free(nm);
        return;
    }
    if (str_starts_ci(line, "print")) { compile_print(c, NULL, line, line_no); return; }
    if (str_starts_ci(line, "kill")) {
        if (c->strict) { comp_error(c, line_no, "strict: kill is forbidden"); return; }
        const char *p = strchr(line, '{');
        if (!p) { comp_error(c, line_no, "invalid kill expression"); return; }
        const char *q = strchr(p, '}');
        if (!q) { comp_error(c, line_no, "invalid kill expression"); return; }
        char *nm = str_trim(xstrndup(p + 1, (size_t)(q - p - 1)));
        int force = strstr(q, "force") != NULL;
        emit_op(c, OP_KILL); emit_u32(c, add_text_const(c, nm)); emit_u8(c, (uint8_t)force);
        free(nm);
        return;
    }
    if (str_starts_ci(line, "sleep")) {
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *arg = p ? extract_parens(p, 0, &next) : NULL;
        if (!arg) { comp_error(c, line_no, "invalid sleep"); return; }
        double seconds = atof(arg);
        emit_op(c, OP_SLEEP); emit_f64(c, seconds);
        free(arg);
        return;
    }
    if (str_starts_ci(line, "exit")) {
        const char *p = strchr(line, '(');
        size_t next = 0;
        char *arg = p ? extract_parens(p, 0, &next) : NULL;
        if (!arg) { comp_error(c, line_no, "invalid exit"); return; }
        emit_op(c, OP_EXIT); emit_u32(c, (uint32_t)atoi(arg));
        free(arg);
        return;
    }
    if (try_compile_bash(c, line, line_no)) return;
    /* bare call statement at top level, e.g. gc_lazy(1) or gal_init() */
    {
        const char *q = line;
        while (ep_ident_char(*q)) q++;
        const char *after = q;
        while (*after == ' ') after++;
        if (q > line && *after == '(') {
            compile_expr(c, NULL, line, line_no);
            if (!c->error) emit_op(c, OP_POP);
            return;
        }
    }
    /* encoding statement: name = GBK */
    {
        const char *eq = strchr(line, '=');
        if (eq && eq[1] != '=' && eq[-1] != '!' && eq[-1] != '<' && eq[-1] != '>') {
            char *nm = str_trim(xstrndup(line, (size_t)(eq - line)));
            char *rhs = str_trim(xstrdup(eq + 1));
            int ok_ident = *nm != 0;
            for (char *q = nm; *q; q++) if (!ep_ident_char(*q)) { ok_ident = 0; break; }
            int ok_enc = *rhs != 0;
            for (char *q = rhs; *q; q++) if (!(isalnum((unsigned char)*q) || *q == '_' || *q == '-')) { ok_enc = 0; break; }
            if (ok_ident && ok_enc) {
                emit_op(c, OP_SET_ENCODING);
                emit_u32(c, add_text_const(c, nm));
                emit_u32(c, add_text_const(c, rhs));
                free(nm); free(rhs);
                return;
            }
            free(nm); free(rhs);
        }
    }
    comp_error(c, line_no, "unrecognized statement: %.60s", line);
}

/* top-level sequence; consumes until '}' when in_block */
static void compile_top_sequence(Compiler *c, int in_block) {
    while (c->idx < c->lines.n && !c->error) {
        Line *ln = &c->lines.v[c->idx++];
        c->cur_line = ln->number;
        if (strcmp(ln->text, "}") == 0) {
            if (in_block) return;
            comp_error(c, ln->number, "unexpected closing brace");
            return;
        }
        if (strcmp(ln->text, "{") == 0 && in_block) {
            /* stray nested block: treat as anonymous block */
            c->idx--;
            compile_statement_top(c, ln);
            continue;
        }
        compile_statement_top(c, ln);
    }
    if (!c->error && in_block) comp_error(c, c->cur_line, "unterminated block");
}

/* function-body sequence; scope holds locals; consumes until '}' */
static void compile_func_body(Compiler *c, Scope *scope) {
    while (c->idx < c->lines.n && !c->error) {
        Line *ln = &c->lines.v[c->idx++];
        c->cur_line = ln->number;
        const char *text = ln->text;
        int line_no = ln->number;
        if (!*text) continue;
        if (strcmp(text, "}") == 0) return;
        if (str_starts_ci(text, "let ")) {
            const char *eq = strchr(text, '=');
            if (!eq) { comp_error(c, line_no, "invalid let statement"); return; }
            char *nm = str_trim(xstrndup(text + 4, (size_t)(eq - text - 4)));
            char *expr = str_trim(xstrdup(eq + 1));
            int rid = compile_expr(c, scope, expr, line_no);
            int slot = scope_add_local(scope, nm, rid);
            if (slot < 0) { comp_error(c, line_no, "too many locals"); }
            else { scope->init[slot] = 1; emit_op(c, OP_STORE_LOCAL); emit_u32(c, (uint32_t)slot); }
            free(nm); free(expr);
            continue;
        }
        if (str_starts_ci(text, "set ")) {
            const char *eq = strchr(text, '=');
            if (!eq) { comp_error(c, line_no, "invalid set statement"); return; }
            char *target = str_trim(xstrndup(text + 4, (size_t)(eq - text - 4)));
            char *expr = str_trim(xstrdup(eq + 1));
            char *lb = strchr(target, '[');
            char *dot = strchr(target, '.');
            if (lb && (!dot || lb < dot)) {
                size_t n = strlen(target);
                if (n < 2 || target[n - 1] != ']') {
                    comp_error(c, line_no, "invalid set statement");
                    free(target); free(expr);
                    continue;
                }
                *lb = 0;
                char *base = str_trim(target);
                char *idx_text = xstrndup(lb + 1, n - (size_t)(lb - target) - 2);
                int slot = 0, rid = -1;
                int depth = scope_lookup(scope, base, &slot, &rid);
                if (depth < 0 || depth > 1) comp_error(c, line_no, "unknown local '%s'", base);
                else {
                    if (c->strict && depth == 0) {
                        Scope *owner = scope_at_depth(scope, 0);
                        if (owner && !owner->init[slot]) comp_error(c, line_no, "strict: local variable '%s' may be uninitialized", base);
                    }
                    if (!c->error) {
                        emit_op(c, depth == 0 ? OP_LOAD_LOCAL : OP_LOAD_UPVAL);
                        emit_u32(c, (uint32_t)slot);
                        char *it = str_trim(idx_text);
                        compile_expr(c, scope, it, line_no);
                        free(it);
                        compile_expr(c, scope, expr, line_no);
                        if (!c->error) emit_op(c, OP_STORE_INDEX);
                    }
                }
                free(base); free(idx_text);
            } else if (dot) {
                *dot = 0;
                char *base = str_trim(target);
                char *field = str_trim(dot + 1);
                int slot = 0, rid = -1;
                int depth = scope_lookup(scope, base, &slot, &rid);
                if (depth != 0) { comp_error(c, line_no, "unknown record local '%s'", base); }
                else {
                    Scope *owner = scope_at_depth(scope, 0);
                    if (c->strict && owner && !owner->init[slot]) {
                        comp_error(c, line_no, "strict: local variable '%s' may be uninitialized", base);
                    }
                    int idx = find_field(&c->records[rid], field);
                    if (idx < 0) comp_error(c, line_no, "record '%s' has no field '%s'", c->records[rid].name, field);
                    else if (!c->error) {
                        emit_op(c, OP_LOAD_LOCAL); emit_u32(c, (uint32_t)slot);
                        compile_expr(c, scope, expr, line_no);
                        emit_op(c, OP_SET_FIELD); emit_u32(c, (uint32_t)idx);
                        emit_op(c, OP_STORE_LOCAL); emit_u32(c, (uint32_t)slot);
                    }
                }
                free(base); free(field);
            } else {
                int slot = 0, rid = -1;
                int depth = scope_lookup(scope, target, &slot, &rid);
                compile_expr(c, scope, expr, line_no);
                if (depth == 0) {
                    Scope *owner = scope_at_depth(scope, 0);
                    if (owner && slot >= 0 && slot < MAX_LOCALS) owner->init[slot] = 1;
                    emit_op(c, OP_STORE_LOCAL); emit_u32(c, (uint32_t)slot);
                }
                else if (depth == 1) { emit_op(c, OP_STORE_UPVAL); emit_u32(c, (uint32_t)slot); }
                else comp_error(c, line_no, "unknown local '%s'", target);
            }
            free(target); free(expr);
            continue;
        }
        if (str_starts_ci(text, "return")) {
            const char *p = text + 6;
            while (*p == ' ') p++;
            if (!*p) { emit_op(c, OP_RET_NONE); continue; }
            char *expr = str_trim(xstrdup(p));
            compile_expr(c, scope, expr, line_no);
            emit_op(c, OP_RET);
            free(expr);
            continue;
        }
        if (str_ieq(text, "break")) {
            if (!c->loop_ctx) { comp_error(c, line_no, "break outside loop"); continue; }
            LoopCtx *lc = c->loop_ctx;
            size_t j = emit_op(c, OP_JMP);
            emit_u32(c, 0);
            if (lc->nbreaks == lc->cbreaks) { lc->cbreaks = lc->cbreaks ? lc->cbreaks * 2 : 4; lc->breaks = xrealloc(lc->breaks, (size_t)lc->cbreaks * sizeof(size_t)); }
            lc->breaks[lc->nbreaks++] = j + 1;
            continue;
        }
        if (str_ieq(text, "continue")) {
            if (!c->loop_ctx) { comp_error(c, line_no, "continue outside loop"); continue; }
            LoopCtx *lc = c->loop_ctx;
            size_t j = emit_op(c, OP_JMP);
            emit_u32(c, 0);
            if (lc->nconts == lc->cconts) {
                lc->cconts = lc->cconts ? lc->cconts * 2 : 4;
                lc->conts = xrealloc(lc->conts, (size_t)lc->cconts * sizeof(size_t));
            }
            lc->conts[lc->nconts++] = j + 1;
            continue;
        }
        if (str_starts_ci(text, "function") || str_starts_ci(text, "generic function")) {
            compile_function_def(c, scope, text, line_no);
            continue;
        }
        if (str_starts_ci(text, "while")) {
            const char *p = text + 5;
            while (*p == ' ') p++;
            size_t next = 0;
            char *cond = extract_parens(p, 0, &next);
            if (!cond) { comp_error(c, line_no, "invalid while condition"); return; }
            char *ct = str_trim(cond);
            free(cond);
            compile_while(c, scope, 1, ct, line_no);
            free(ct);
            continue;
        }
        if (str_starts_ci(text, "if")) {
            const char *p = text + 2;
            while (*p == ' ') p++;
            size_t next = 0;
            char *cond = p[0] == '(' ? extract_parens(p, 0, &next) : NULL;
            if (!cond) { comp_error(c, line_no, "invalid if condition"); return; }
            char *ct = str_trim(cond);
            free(cond);
            compile_if_block(c, scope, 1, ct, line_no);
            free(ct);
            continue;
        }
        if (str_starts_ci(text, "print")) { compile_print(c, scope, text, line_no); continue; }
        /* bare call statement, e.g. gui_set("label", value) */
        {
            const char *q = text;
            while (ep_ident_char(*q)) q++;
            const char *after = q;
            while (*after == ' ') after++;
            if (q > text && *after == '(') {
                compile_expr(c, scope, text, line_no);
                if (!c->error) emit_op(c, OP_POP);
                continue;
            }
        }
        compile_statement_top(c, ln);
    }
    if (!c->error) comp_error(c, c->cur_line, "unterminated function body");
}

/* ============================================================
 * Serialization
 * ============================================================ */
typedef struct { unsigned char *data; size_t len, cap; } Bytes;
static void bytes_add(Bytes *b, const void *p, size_t n) {
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->len + n) cap *= 2;
        b->data = xrealloc(b->data, cap);
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}
static void bytes_u8(Bytes *b, uint8_t v) { bytes_add(b, &v, 1); }
static void bytes_u16(Bytes *b, uint16_t v) { unsigned char x[2] = { (unsigned char)(v & 0xFF), (unsigned char)(v >> 8) }; bytes_add(b, x, 2); }
static void bytes_u32(Bytes *b, uint32_t v) {
    unsigned char x[4] = { (unsigned char)(v & 0xFF), (unsigned char)((v >> 8) & 0xFF), (unsigned char)((v >> 16) & 0xFF), (unsigned char)((v >> 24) & 0xFF) };
    bytes_add(b, x, 4);
}
static void bytes_i64(Bytes *b, int64_t v) {
    uint64_t u = (uint64_t)v;
    unsigned char x[8];
    for (int i = 0; i < 8; i++) x[i] = (unsigned char)((u >> (8 * i)) & 0xFF);
    bytes_add(b, x, 8);
}
static void bytes_f64(Bytes *b, double d) { int64_t bits; memcpy(&bits, &d, 8); bytes_i64(b, bits); }

static int serialize(Compiler *c, unsigned char **out, size_t *outlen) {
    Bytes b; memset(&b, 0, sizeof(b));
    /* v21: CBC2 header (96 bytes) + 4-entry section table (64 bytes) placeholder */
    unsigned char header[CBC2_HEADER_SIZE + 4 * CBC2_SECTION_ENTRY_SIZE];
    memset(header, 0, sizeof(header));
    bytes_add(&b, header, sizeof(header));
    /* pre-add function names into the const pool before writing it */
    uint32_t *func_name_consts = xcalloc((size_t)(c->nfuncs ? c->nfuncs : 1), sizeof(uint32_t));
    for (int i = 0; i < c->nfuncs; i++) func_name_consts[i] = add_text_const(c, c->funcs[i].name);
    /* const pool */
    uint32_t const_off = (uint32_t)b.len;
    for (int i = 0; i < c->nconsts; i++) {
        Const *k = &c->consts[i];
        bytes_u8(&b, (uint8_t)k->kind);
        if (k->kind == CONST_I64) bytes_i64(&b, k->i);
        else if (k->kind == CONST_F64) bytes_f64(&b, k->f);
        else {
            uint32_t n = (uint32_t)strlen(k->text ? k->text : "");
            bytes_u32(&b, n);
            bytes_add(&b, k->text ? k->text : "", n);
        }
    }
    /* function table */
    uint32_t func_off = (uint32_t)b.len;
    for (int i = 0; i < c->nfuncs; i++) {
        Func *f = &c->funcs[i];
        bytes_u32(&b, func_name_consts[i]);
        bytes_u32(&b, f->entry);
        bytes_u32(&b, f->argc);
        bytes_u32(&b, f->locals);
        bytes_u32(&b, f->flags);
        bytes_u32(&b, f->parent_func);
    }
    free(func_name_consts);
    /* line table */
    uint32_t line_off = (uint32_t)b.len;
    for (int i = 0; i < c->nlt; i++) {
        bytes_u32(&b, c->lt[i].pc);
        bytes_u32(&b, c->lt[i].line);
    }
    /* code */
    uint32_t code_off = (uint32_t)b.len;
    bytes_add(&b, c->code, c->code_len);
    /* v21: fill CBC2 header + section table + CRC32 */
    Cbc2HeaderFields hf;
    memset(&hf, 0, sizeof(hf));
    hf.flags = (uint16_t)((c->strict ? CBC_FLAG_STRICT : 0) | (c->fma_on ? CBC_FLAG_FMA : 0) |
                          (c->reassoc_on ? CBC_FLAG_REASSOC : 0) | (c->tolerant ? CBC_FLAG_TOLERANT : 0) |
                          (c->fold_on ? CBC_FLAG_FOLD : 0));
    hf.threads = (uint16_t)(c->threads_req < 0 ? 0 : (c->threads_req > 64 ? 64 : c->threads_req));
    hf.caps = c->caps | CAP_FILESYSTEM | CAP_SUBPROCESS | CAP_THREADS;
    hf.target = TARGET_PORTABLE;
    if (g_host_target) {
#ifdef _WIN32
        hf.target = TARGET_WIN64;
#else
        hf.target = TARGET_LINUX64;
#endif
    }
    hf.math_mode = (uint8_t)c->default_mode;
    hf.precision = (uint8_t)c->precision;
    hf.cpu_tier = (uint8_t)g_cpu_tier;
    hf.entry_pc = 0;
    hf.const_count = (uint32_t)c->nconsts;
    hf.code_count = (uint32_t)c->code_len;
    hf.local_max = (uint32_t)c->local_max;
    hf.stack_max = 1024;
    hf.func_count = (uint32_t)c->nfuncs;
    hf.line_table_off = line_off;
    hf.line_count = (uint32_t)c->nlt;
    hf.const_off = const_off;
    hf.code_off = code_off;
    hf.func_off = func_off;
    char *werr = NULL;
    if (cbc2_fill_header(b.data, b.len, &hf, &werr) != 0) {
        free(werr);
        free(b.data);
        return -1;
    }
    /* v22: append the deterministic TYP1 static type/flag blob. */
    unsigned char *typed = NULL;
    size_t typed_len = 0;
    if (typeinfo_attach_cbc2(b.data, b.len, &typed, &typed_len, &werr) != 0) {
        free(werr);
        free(b.data);
        return -1;
    }
    free(b.data);
    *out = typed;
    *outlen = typed_len;
    return 0;
}

/* ============================================================
 * Entry points
 * ============================================================ */
static uint32_t opt_cb_add_text(void *ud, const char *s) { return add_text_const((Compiler *)ud, s); }
static uint32_t opt_cb_add_f64_bits(void *ud, uint64_t bits) {
    Compiler *c = (Compiler *)ud;
    Const k; memset(&k, 0, sizeof(k));
    k.kind = CONST_F64;
    memcpy(&k.f, &bits, 8);
    return const_add(c, k);
}
static const char *opt_cb_text(void *ud, uint32_t idx) {
    Compiler *c = (Compiler *)ud;
    if (idx >= (uint32_t)c->nconsts) return NULL;
    if (c->consts[idx].kind != CONST_TEXT) return NULL;
    return c->consts[idx].text;
}
static int opt_cb_f64_bits(void *ud, uint32_t idx, uint64_t *bits) {
    Compiler *c = (Compiler *)ud;
    if (idx >= (uint32_t)c->nconsts) return 0;
    if (c->consts[idx].kind != CONST_F64) return 0;
    memcpy(bits, &c->consts[idx].f, 8);
    return 1;
}
static int opt_cb_has_func(void *ud, const char *name) {
    Compiler *c = (Compiler *)ud;
    for (int i = 0; i < c->nfuncs; i++) {
        if (c->funcs[i].name && str_ieq(c->funcs[i].name, name)) return 1;
    }
    return 0;
}

static void run_stage0_optimizer(Compiler *c) {
    if (g_opt_level <= 0 || c->error || !c->code || c->code_len == 0) return;
    OptInput in;
    memset(&in, 0, sizeof(in));
    in.ud = c;
    in.initial_mode = c->default_mode;
    in.strict = c->strict;
    in.add_text_const = opt_cb_add_text;
    in.add_f64_bits = opt_cb_add_f64_bits;
    in.const_text_at = opt_cb_text;
    in.const_f64_bits_at = opt_cb_f64_bits;
    in.has_func = opt_cb_has_func;
    in.nfuncs = c->nfuncs;
    uint32_t *entries = xcalloc((size_t)(c->nfuncs ? c->nfuncs : 1), sizeof(uint32_t));
    for (int i = 0; i < c->nfuncs; i++) entries[i] = c->funcs[i].entry;
    in.func_entries = entries;
    in.nconsts = c->nconsts;
    uint32_t *lpc = xcalloc((size_t)(c->nlt ? c->nlt : 1), sizeof(uint32_t));
    uint32_t *lnum = xcalloc((size_t)(c->nlt ? c->nlt : 1), sizeof(uint32_t));
    for (int i = 0; i < c->nlt; i++) { lpc[i] = c->lt[i].pc; lnum[i] = c->lt[i].line; }
    in.line_pc = lpc; in.line_num = lnum; in.nlt = c->nlt;
    OptSourceLine *sl = xcalloc((size_t)(c->lines.n ? c->lines.n : 1), sizeof(OptSourceLine));
    for (int i = 0; i < c->lines.n; i++) { sl[i].number = c->lines.v[i].number; sl[i].text = c->lines.v[i].text; }
    in.lines = sl; in.nlines = c->lines.n;
    in.frozen_names = (const char **)c->frozen_names;
    in.nfrozen_names = c->nfrozen;
    in.freeze_next_lines = c->freeze_next;
    in.nfreeze_next_lines = c->nfreeze_next;
    unsigned char *old_code = c->code;
    size_t old_len = c->code_len;
    uint32_t *new_lpc = NULL, *new_lnum = NULL;
    int new_nlt = 0;
    in.new_line_pc = &new_lpc;
    in.new_line_num = &new_lnum;
    in.new_nlt = &new_nlt;
    in.code = &c->code;
    in.code_len = &c->code_len;
    int replaced = cosmic_optimize_code(&in, g_opt_level);
    if (replaced) {
        free(old_code);
        free(c->lt);
        c->lt = NULL;
        c->nlt = new_nlt;
        c->ltcap = new_nlt;
        if (new_nlt > 0) {
            c->lt = xrealloc(NULL, (size_t)new_nlt * sizeof(c->lt[0]));
            for (int i = 0; i < new_nlt; i++) {
                c->lt[i].pc = new_lpc[i];
                c->lt[i].line = new_lnum[i];
            }
        }
        free(new_lpc);
        free(new_lnum);
    }
    (void)old_len;
    for (int i = 0; i < c->nfuncs; i++) c->funcs[i].entry = entries[i];
    free(entries); free(lpc); free(lnum); free(sl);
}

static uint32_t front_operand_bytes(unsigned char op) {
    return cbc_operand_bytes(op);
}
static int front_line_for_pc(const Compiler *c, uint32_t pc) {
    int line = 0;
    for (int i = 0; i < c->nlt; i++) {
        if (c->lt[i].pc <= pc) line = (int)c->lt[i].line;
    }
    return line;
}
static int strict_verify_globals(Compiler *c) {
    size_t n = c->code_len;
    uint32_t *defs = NULL;
    int ndefs = 0, cap = 0;
    for (size_t pc = 0; pc < n;) {
        unsigned char op = c->code[pc];
        uint32_t bytes = front_operand_bytes(op);
        if (pc + 1 + bytes > n) break;
        if ((op == OP_STORE_GLOBAL || op == OP_SET_ENCODING || op == OP_BASH || op == OP_ASK) && bytes >= 4) {
            uint32_t idx = cbc_get_u32(c->code + pc + 1);
            int seen = 0;
            for (int i = 0; i < ndefs; i++) if (defs[i] == idx) { seen = 1; break; }
            if (!seen) {
                if (ndefs == cap) { cap = cap ? cap * 2 : 32; defs = xrealloc(defs, (size_t)cap * sizeof(uint32_t)); }
                defs[ndefs++] = idx;
            }
        }
        pc += 1 + bytes;
    }
    int ok = 1;
    for (size_t pc = 0; pc < n && ok;) {
        unsigned char op = c->code[pc];
        uint32_t bytes = front_operand_bytes(op);
        if (pc + 1 + bytes > n) break;
        if (op == OP_LOAD_GLOBAL && bytes >= 4) {
            uint32_t idx = cbc_get_u32(c->code + pc + 1);
            int seen = 0;
            for (int i = 0; i < ndefs; i++) if (defs[i] == idx) { seen = 1; break; }
            if (!seen) {
                const char *name = "?";
                if ((int)idx < c->nconsts && c->consts[idx].kind == CONST_TEXT && c->consts[idx].text) name = c->consts[idx].text;
                comp_error(c, front_line_for_pc(c, (uint32_t)pc), "strict: global variable '%s' is read but never assigned", name);
                ok = 0;
            }
        }
        pc += 1 + bytes;
    }
    free(defs);
    return ok;
}
static int scan_strict_source(const LineList *ll, int *out_val, int *bad_line) {
    int val = 0;
    for (int i = 0; i < ll->n; i++) {
        const char *t = ll->v[i].text;
        if (strncmp(t, "#%", 2) != 0) continue;
        const char *p = t + 2;
        while (*p == ' ' || *p == '\t') p++;
        if (!str_starts_ci(p, "strict")) continue;
        const char *q = p + 6;
        if (!(*q == 0 || *q == ' ' || *q == '\t' || *q == '=')) continue;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') { if (bad_line) *bad_line = ll->v[i].number; return -1; }
        q++;
        char *v = str_trim(xstrdup(q));
        if (str_ieq(v, "on")) val = 1;
        else if (str_ieq(v, "off")) val = 0;
        else { free(v); if (bad_line) *bad_line = ll->v[i].number; return -1; }
        free(v);
    }
    *out_val = val;
    return 0;
}

/* v22.2: #export signature validation (C-ABI scalar types only). */
static int export_type_valid(const char *t) {
    static const char *const ok[] = {
        "VOID", "INT", "INT64", "I64", "INT32", "I32", "UINT", "UINT64", "U64",
        "UINT32", "U32", "BOOL", "DOUBLE", "FLOAT", "FLOAT32", "F32", "STR",
        "LPCSTR", "PTR", "PTR64", NULL
    };
    for (int i = 0; ok[i]; i++) if (str_ieq(t, ok[i])) return 1;
    return 0;
}

static int export_params_valid(const char *params, int *count_out) {
    int count = 0;
    const char *p = params ? params : "";
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if (end > start) {
            char t[32];
            size_t n = (size_t)(end - start);
            if (n >= sizeof(t)) return 0;
            memcpy(t, start, n);
            t[n] = 0;
            if (!export_type_valid(t) || str_ieq(t, "VOID")) return 0;
            count++;
        }
        if (*p != ',') break;
        p++;
    }
    *count_out = count;
    return 1;
}

static void validate_exports(Compiler *c, FrontExports *ex) {
    for (int i = 0; i < ex->n && !c->error; i++) {
        CosmicExport *e = &ex->v[i];
        if (!export_type_valid(e->ret)) {
            comp_error(c, e->line, "export: unknown return type '%s'", e->ret);
            return;
        }
        if (str_ieq(e->ret, "STR") || str_ieq(e->ret, "LPCSTR")) {
            /* allowed: returns a borrowed UTF-8 pointer valid until the next call */
        }
        int want = 0;
        if (!export_params_valid(e->params, &want)) {
            comp_error(c, e->line, "export: invalid parameter type list (%s)", e->params);
            return;
        }
        int fi = -1;
        for (int k = 0; k < c->nfuncs; k++)
            if (str_ieq(c->funcs[k].name, e->name)) { fi = k; break; }
        if (fi < 0) {
            comp_error(c, e->line, "export: unknown function '%s'", e->name);
            return;
        }
        if ((int)c->funcs[fi].argc != want) {
            comp_error(c, e->line, "export: '%s' takes %u argument(s), signature has %d",
                       e->name, c->funcs[fi].argc, want);
            return;
        }
        for (int k = 0; k < i; k++) {
            if (str_ieq(ex->v[k].export_name, e->export_name)) {
                comp_error(c, e->line, "export: duplicate symbol '%s'", e->export_name);
                return;
            }
            if (str_ieq(ex->v[k].name, e->name)) {
                comp_error(c, e->line, "export: '%s' is exported twice", e->name);
                return;
            }
        }
    }
}

static int compile_source_impl(const char *source, const char *path, unsigned char **out,
                               size_t *outlen, FrontDiag *diag, FrontExports *exports) {
    (void)path;
    Compiler c;
    memset(&c, 0, sizeof(c));
    c.exports = exports;
    c.lines = split_lines(source);
    c.default_mode = MATH_FLOAT64;
    c.expr_mode = MATH_FLOAT64;
    c.precision = 15;
    c.diag = diag;
    c.cur_func = -1;
    c.caps = 0;
    int strict_val = 0, strict_bad = 0;
    if (scan_strict_source(&c.lines, &strict_val, &strict_bad) != 0) {
        front_diag_set(diag, strict_bad, "invalid #%strict value");
        free_lines(&c.lines);
        return -1;
    }
    c.strict = g_cli_strict || strict_val;
    c.fma_on = scan_fma_source(&c.lines);
    c.reassoc_on = scan_reassoc_source(&c.lines);
    if (scan_fastfloat_source(&c.lines)) { c.fma_on = 1; c.reassoc_on = 1; }
    c.fold_on = scan_fold_source(&c.lines);
    if (c.fold_on && !c.reassoc_on) {
        front_diag_set(diag, 1, "'#%fold = on' requires '#%reassoc = on'");
        free_lines(&c.lines);
        return -1;
    }
    c.tolerant = g_cli_tolerant || scan_tolerant_source(&c.lines);
    if (c.strict && c.tolerant) {
        front_diag_set(diag, 1, "strict and tolerant are mutually exclusive");
        free_lines(&c.lines);
        return -1;
    }
    compile_top_sequence(&c, 0);
    if (!c.error && exports) validate_exports(&c, exports);
    if (!c.error && c.strict) strict_verify_globals(&c);
    int rc = -1;
    g_last_opt_ms = 0; g_last_ser_ms = 0;
    if (!c.error) {
        double t0 = now_ms_c();
        run_stage0_optimizer(&c);
        double t1 = now_ms_c();
        rc = serialize(&c, out, outlen);
        double t2 = now_ms_c();
        g_last_opt_ms = t1 - t0;
        g_last_ser_ms = t2 - t1;
    }
    /* free */
    for (int i = 0; i < c.nconsts; i++) free(c.consts[i].text);
    free(c.consts);
    for (int i = 0; i < c.nfuncs; i++) free(c.funcs[i].name);
    free(c.funcs);
    free(c.lt);
    for (int i = 0; i < c.nrecords; i++) {
        free(c.records[i].name);
        for (int k = 0; k < c.records[i].nfields; k++) free(c.records[i].fields[k]);
        free(c.records[i].fields);
        free(c.records[i].is_text);
        for (int k = 0; k < 4; k++) free(c.records[i].ops[k]);
    }
    free(c.records);
    for (int i = 0; i < c.naliases; i++) { free(c.aliases[i].alias); free(c.aliases[i].target); }
    free(c.aliases);
    for (int i = 0; i < c.nfreturns; i++) free(c.freturns[i].name);
    free(c.freturns);
    free(c.namespace_);
    for (int i = 0; i < c.nfrozen; i++) free(c.frozen_names[i]);
    free(c.frozen_names);
    free(c.freeze_next);
    free(c.code);
    free_lines(&c.lines);
    return rc;
}

int cosmic_compile_source(const char *source, const char *path, unsigned char **out,
                          size_t *outlen, FrontDiag *diag) {
    return compile_source_impl(source, path, out, outlen, diag, NULL);
}

int cosmic_compile_source_exports(const char *source, const char *path, unsigned char **out,
                                  size_t *outlen, FrontDiag *diag, FrontExports *exports) {
    return compile_source_impl(source, path, out, outlen, diag, exports);
}

int cosmic_compile_path(const char *path, unsigned char **out, size_t *outlen, FrontDiag *diag) {
    char *loaded = front_load_source(path, diag);
    if (!loaded) return -1;
    char *expanded = front_expand_hop(loaded, diag);
    free(loaded);
    if (!expanded) return -1;
    int rc = cosmic_compile_source(expanded, path, out, outlen, diag);
    free(expanded);
    return rc;
}

int cosmic_compile_path_exports(const char *path, unsigned char **out, size_t *outlen,
                                FrontDiag *diag, FrontExports *exports) {
    char *loaded = front_load_source(path, diag);
    if (!loaded) return -1;
    char *expanded = front_expand_hop(loaded, diag);
    free(loaded);
    if (!expanded) return -1;
    int rc = compile_source_impl(expanded, path, out, outlen, diag, exports);
    free(expanded);
    return rc;
}

/* v15/IDE: mapped compile. Diagnostics are translated from expanded line numbers
 * back to original file/line; the expanded-line map is returned for runtime
 * error mapping. */
int cosmic_compile_path_mapped(const char *path, unsigned char **out, size_t *outlen,
                               FrontDiag *diag, FrontLineMap *out_map) {
    FrontLineMap loaded_map = { NULL, 0, 0 };
    char *loaded = front_load_source_mapped(path, diag, &loaded_map);
    if (!loaded) return -1;
    FrontLineMap expanded_map = { NULL, 0, 0 };
    char *expanded = front_expand_hop_mapped(loaded, diag, &loaded_map, &expanded_map);
    front_line_map_free(&loaded_map);
    if (!expanded) return -1;
    int rc = cosmic_compile_source(expanded, path, out, outlen, diag);
    free(expanded);
    if (rc != 0) {
        if (diag && diag->line > 0) {
            int gen = diag->line;
            const char *origin_file = NULL;
            int origin_line = gen;
            front_line_map_resolve(&expanded_map, gen, &origin_file, &origin_line);
            free(diag->file);
            diag->file = origin_file ? xstrdup(origin_file) : xstrdup(path);
            diag->line = origin_line;
        }
        front_line_map_free(&expanded_map);
        return rc;
    }
    if (out_map) {
        front_line_map_free(out_map);
        *out_map = expanded_map;
    } else {
        front_line_map_free(&expanded_map);
    }
    return rc;
}
