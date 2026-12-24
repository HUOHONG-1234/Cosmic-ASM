/* v22: CBC2 TYPES (TYP1) static type analysis, serialization and validation. */
#include "typeinfo.h"
#include "cb.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static uint32_t trd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void twr32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}
static void twr16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static int tset_err(char **err, const char *fmt, ...) {
    if (err) {
        char buf[320];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        free(*err);
        *err = xstrdup(buf);
    }
    return 0;
}

static int ttype_err(char **err, const char *fmt, ...) {
    if (err) {
        char inner[256];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(inner, sizeof(inner), fmt, ap);
        va_end(ap);
        char buf[320];
        snprintf(buf, sizeof(buf), "corrupt CBC2 types: %s", inner);
        free(*err);
        *err = xstrdup(buf);
    }
    return 0;
}

const char *typeinfo_type_name(uint8_t type) {
    switch (type) {
        case BT_UNKNOWN: return "unknown";
        case BT_NONE: return "none";
        case BT_INT: return "int";
        case BT_BIGINT: return "bigint";
        case BT_FLOAT32: return "float32";
        case BT_FLOAT64: return "float64";
        case BT_NUM: return "num";
        case BT_COMPLEX: return "complex";
        case BT_TEXT: return "text";
        case BT_BYTES: return "bytes";
        case BT_ARRAY: return "array";
        case BT_RECORD: return "record";
        case BT_ANY: return "any";
        default: return "?";
    }
}

static int bt_is_numeric(int t) { return t >= BT_INT && t <= BT_COMPLEX; }
static int bt_is_intlike(int t) { return t == BT_INT || t == BT_BIGINT; }

int typeinfo_join(int a, int b) {
    if (a == BT_UNKNOWN) return b;
    if (b == BT_UNKNOWN) return a;
    if (a == b) return a;
    if (a == BT_ANY || b == BT_ANY) return BT_ANY;
    if (bt_is_numeric(a) && bt_is_numeric(b)) {
        if (a == BT_COMPLEX || b == BT_COMPLEX) return BT_COMPLEX;
        return BT_NUM;
    }
    return BT_ANY;
}

void typeinfo_init(TypeInfo *ti) {
    if (ti) memset(ti, 0, sizeof(*ti));
}

void typeinfo_free(TypeInfo *ti) {
    if (!ti) return;
    for (uint32_t i = 0; i < ti->nfuncs; i++) {
        free(ti->funcs[i].locals);
        free(ti->funcs[i].sites);
    }
    free(ti->funcs);
    free(ti->globals);
    memset(ti, 0, sizeof(*ti));
}

const TypeFuncInfo *typeinfo_find_func(const TypeInfo *ti, uint32_t func_index) {
    if (!ti) return NULL;
    for (uint32_t i = 0; i < ti->nfuncs; i++)
        if (ti->funcs[i].func_index == func_index) return &ti->funcs[i];
    return NULL;
}

const TypeSite *typeinfo_find_site(const TypeFuncInfo *fi, uint32_t pc) {
    if (!fi) return NULL;
    for (uint32_t i = 0; i < fi->nsite; i++)
        if (fi->sites[i].pc == pc) return &fi->sites[i];
    return NULL;
}

const TypeGlobalInfo *typeinfo_find_global(const TypeInfo *ti, uint32_t name_const) {
    if (!ti) return NULL;
    for (uint32_t i = 0; i < ti->nglobals; i++)
        if (ti->globals[i].name_const == name_const) return &ti->globals[i];
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Constant pool / function table views                                */
/* ------------------------------------------------------------------ */

typedef struct ConstView {
    uint8_t tag;
    uint32_t off; /* absolute offset into img->data for TEXT/BIGINT payload */
    uint32_t len;
} ConstView;

typedef struct FuncMeta {
    uint32_t name_const;
    uint32_t entry;
    uint32_t argc;
    uint32_t locals;
    uint32_t flags;
    uint32_t parent;
} FuncMeta;

static int build_const_views(const CbcImage *img, ConstView **out, char **err) {
    if (!img || !img->data || img->version != 2) return tset_err(err, "typeinfo: CBC2 image required");
    if (img->const_count > (1u << 24)) return tset_err(err, "typeinfo: constant pool too large");
    ConstView *cv = (ConstView *)xcalloc(img->const_count ? img->const_count : 1, sizeof(ConstView));
    size_t pos = img->const_off;
    for (uint32_t i = 0; i < img->const_count; i++) {
        if (pos >= img->len) { free(cv); return tset_err(err, "typeinfo: truncated constant pool"); }
        unsigned char tag = img->data[pos++];
        cv[i].tag = tag;
        if (tag == CONST_I64 || tag == CONST_F64) {
            if (img->len - pos < 8) { free(cv); return tset_err(err, "typeinfo: truncated constant pool"); }
            pos += 8;
        } else if (tag == CONST_TEXT || tag == CONST_BIGINT) {
            if (img->len - pos < 4) { free(cv); return tset_err(err, "typeinfo: truncated constant pool"); }
            uint32_t n = trd32(img->data + pos);
            pos += 4;
            if (n > img->len - pos) { free(cv); return tset_err(err, "typeinfo: constant length out of range"); }
            cv[i].off = (uint32_t)pos;
            cv[i].len = n;
            pos += n;
        } else {
            free(cv);
            return tset_err(err, "typeinfo: invalid constant tag %u", (unsigned)tag);
        }
    }
    *out = cv;
    return 1;
}

static int const_text_eq(const CbcImage *img, const ConstView *cv, uint32_t a, uint32_t b) {
    if (a >= img->const_count || b >= img->const_count) return 0;
    if (cv[a].tag != CONST_TEXT || cv[b].tag != CONST_TEXT) return 0;
    if (cv[a].len != cv[b].len) return 0;
    return memcmp(img->data + cv[a].off, img->data + cv[b].off, cv[a].len) == 0;
}

static int read_func_metas(const CbcImage *img, FuncMeta **out, char **err) {
    FuncMeta *fm = (FuncMeta *)xcalloc(img->func_count ? img->func_count : 1, sizeof(FuncMeta));
    if ((size_t)img->func_off + (size_t)img->func_count * 24 > img->len) {
        free(fm);
        return tset_err(err, "typeinfo: function table out of range");
    }
    for (uint32_t i = 0; i < img->func_count; i++) {
        const unsigned char *p = img->data + img->func_off + (size_t)i * 24;
        fm[i].name_const = trd32(p);
        fm[i].entry = trd32(p + 4);
        fm[i].argc = trd32(p + 8);
        fm[i].locals = trd32(p + 12);
        fm[i].flags = trd32(p + 16);
        fm[i].parent = trd32(p + 20);
    }
    *out = fm;
    return 1;
}

static int resolve_call_target(const CbcImage *img, const ConstView *cv, const FuncMeta *fm,
                               uint32_t nfuncs, uint32_t name_const, int *found) {
    *found = -1;
    if (name_const >= img->const_count || cv[name_const].tag != CONST_TEXT) return 1;
    uint32_t fallback = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < nfuncs; i++) {
        if (fm[i].name_const >= img->const_count || cv[fm[i].name_const].tag != CONST_TEXT) continue;
        if (!const_text_eq(img, cv, name_const, fm[i].name_const)) continue;
        if (!(fm[i].flags & FUNC_FLAG_BLOCK)) { *found = (int)i; return 1; }
        if (fallback == 0xFFFFFFFFu) fallback = i;
    }
    if (fallback != 0xFFFFFFFFu) *found = (int)fallback;
    return 1;
}

/* ------------------------------------------------------------------ */
/* CFG helpers and structural pre-scan                                 */
/* ------------------------------------------------------------------ */

static int cfg_successors(const CbcImage *img, uint32_t pc, unsigned char op,
                          const unsigned char *ip, uint32_t next, uint32_t out[3]) {
    (void)pc;
    uint32_t code_count = img->code_count;
    int n = 0;
    switch (op) {
        case OP_JMP: {
            uint32_t t = trd32(ip);
            if (t < code_count) out[n++] = t;
            return n;
        }
        case OP_JMP_IF_FALSE:
        case OP_JMP_IF_TRUE: {
            uint32_t t = trd32(ip);
            if (t < code_count) out[n++] = t;
            if (next < code_count) out[n++] = next;
            return n;
        }
        case OP_TRY_ENTER: {
            uint32_t c = trd32(ip), f = trd32(ip + 4);
            if (c != 0xFFFFFFFFu && c < code_count) out[n++] = c;
            if (f != 0xFFFFFFFFu && f < code_count) out[n++] = f;
            if (next < code_count) out[n++] = next;
            return n;
        }
        case OP_RET:
        case OP_RET_NONE:
        case OP_BLOCK_END:
        case OP_EXIT:
            return 0;
        default:
            if (next < code_count) out[n++] = next;
            return n;
    }
}

typedef struct FuncShape {
    uint32_t insns;
    uint32_t bytes;
    int pure;
    int numeric;
    int has_ret;
    int has_ret_none;
    int has_call;
    int has_index;
    int has_alloc;
    int has_global;
} FuncShape;

typedef struct PcStack {
    uint32_t *v;
    size_t n, cap;
} PcStack;

static void pcstack_push(PcStack *s, uint32_t pc) {
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 64;
        s->v = (uint32_t *)xrealloc(s->v, s->cap * sizeof(uint32_t));
    }
    s->v[s->n++] = pc;
}

static void prescan_func(const CbcImage *img, const FuncMeta *fm, uint32_t fi,
                         uint32_t *seen_gen, uint32_t gen, FuncShape *shape) {
    memset(shape, 0, sizeof(*shape));
    shape->pure = 1;
    shape->numeric = 1;
    if (fm->flags & FUNC_FLAG_BLOCK) { shape->pure = 0; shape->numeric = 0; }
    if (fm->entry >= img->code_count) { shape->pure = 0; shape->numeric = 0; return; }
    const unsigned char *code = img->data + img->code_off;
    PcStack st;
    memset(&st, 0, sizeof(st));
    pcstack_push(&st, fm->entry);
    int all_pure = 1, all_numeric = 1;
    while (st.n) {
        uint32_t pc = st.v[--st.n];
        if (pc >= img->code_count || seen_gen[pc] == gen) continue;
        seen_gen[pc] = gen;
        unsigned char op = code[pc];
        uint32_t ob = cbc_operand_bytes(op);
        if (pc + 1 + ob > img->code_count) break;
        const unsigned char *ip = code + pc + 1;
        uint32_t next = pc + 1 + ob;
        shape->insns++;
        shape->bytes += 1 + ob;
        switch (op) {
            case OP_PUSH_I64:
            case OP_PUSH_F64:
            case OP_PUSH_BIGINT:
            case OP_LOAD_LOCAL:
            case OP_STORE_LOCAL:
            case OP_POP:
            case OP_DUP:
            case OP_SWAP:
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD: case OP_POW:
            case OP_NEG: case OP_BITAND: case OP_BITOR: case OP_BITXOR: case OP_SHL: case OP_SHR: case OP_BITNOT:
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
            case OP_AND: case OP_OR: case OP_NOT:
            case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
            case OP_MATH_MODE:
                break;
            case OP_RET:
                shape->has_ret = 1;
                break;
            case OP_PUSH_TEXT:
            case OP_PUSH_NONE:
            case OP_RET_NONE:
                all_numeric = 0;
                if (op == OP_RET_NONE) shape->has_ret_none = 1;
                break;
            default:
                all_pure = 0;
                all_numeric = 0;
                if (op == OP_CALL) shape->has_call = 1;
                if (op == OP_LOAD_INDEX || op == OP_STORE_INDEX) shape->has_index = 1;
                if (op == OP_ARRAY || op == OP_MATRIX || op == OP_RECORD_NEW) shape->has_alloc = 1;
                if (op == OP_LOAD_GLOBAL || op == OP_STORE_GLOBAL || op == OP_DELETE_GLOBAL ||
                    op == OP_LOAD_GLOBAL_SOFT)
                    shape->has_global = 1;
                break;
        }
        uint32_t succ[3];
        int ns = cfg_successors(img, pc, op, ip, next, succ);
        for (int i = 0; i < ns; i++)
            if (seen_gen[succ[i]] != gen) pcstack_push(&st, succ[i]);
    }
    free(st.v);
    shape->pure = shape->pure && all_pure;
    shape->numeric = shape->pure && all_numeric && shape->has_ret && !shape->has_ret_none;
    (void)fi;
}

/* ------------------------------------------------------------------ */
/* Type transfer helpers                                               */
/* ------------------------------------------------------------------ */

static int bt_is_type(uint8_t t) { return t < BT_COUNT; }
static int bt_is_concrete(uint8_t t) { return t != BT_UNKNOWN && t != BT_ANY; }

static void stack_effect(unsigned char op, const unsigned char *ip, int *need, int *delta) {
    int nd = 0, dl = 0;
    switch (op) {
        case OP_PUSH_I64: case OP_PUSH_F64: case OP_PUSH_TEXT: case OP_PUSH_BIGINT: case OP_PUSH_NONE:
        case OP_LOAD_LOCAL: case OP_LOAD_GLOBAL: case OP_LOAD_UPVAL: case OP_LOAD_LAST:
        case OP_LOAD_TAPE: case OP_LOAD_GLOBAL_SOFT: case OP_TAPE_READ:
        case OP_MATCH_STATUS: case OP_MATCH_LAST_VALUE: case OP_MATCH_GLOBAL:
            nd = 0; dl = 1; break;
        case OP_POP: nd = 1; dl = -1; break;
        case OP_DUP: nd = 1; dl = 1; break;
        case OP_SWAP: nd = 2; dl = 0; break;
        case OP_STORE_LOCAL: case OP_STORE_GLOBAL: case OP_STORE_UPVAL: case OP_TAPE_WRITE:
        case OP_SET_LAST: case OP_RET:
            nd = 1; dl = -1; break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD: case OP_POW:
        case OP_BITAND: case OP_BITOR: case OP_BITXOR: case OP_SHL: case OP_SHR:
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
        case OP_AND: case OP_OR:
            nd = 2; dl = -1; break;
        case OP_NEG: case OP_BITNOT: case OP_NOT:
            nd = 1; dl = 0; break;
        case OP_CALL: {
            uint32_t argc = trd32(ip + 4);
            nd = (int)(argc > 4096 ? 4097 : argc);
            dl = 1 - nd;
            break;
        }
        case OP_PRINT: {
            uint32_t n = trd32(ip + 4);
            nd = (int)(n > 4096 ? 4097 : n);
            dl = -nd;
            break;
        }
        case OP_ARRAY: case OP_RECORD_NEW: case OP_CONCAT: {
            uint32_t n = trd32(ip);
            nd = (int)(n > 4096 ? 4097 : n);
            dl = 1 - nd;
            break;
        }
        case OP_MATRIX: {
            uint32_t n = trd32(ip);
            nd = (int)(n > 4096 ? 4097 : n);
            dl = 1 - nd;
            break;
        }
        case OP_FIELD_GET: nd = 1; dl = 0; break;
        case OP_SET_FIELD: nd = 2; dl = -1; break;
        case OP_CDLL: {
            uint32_t argc = trd32(ip + 9);
            nd = (int)(argc > 4096 ? 4097 : argc);
            dl = -nd;
            break;
        }
        case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: nd = 1; dl = -1; break;
        case OP_LOAD_INDEX: nd = 2; dl = -1; break;
        case OP_STORE_INDEX: nd = 3; dl = -3; break;
        default: nd = 0; dl = 0; break;
    }
    *need = nd;
    *delta = dl;
}

static int bt_mode_default(uint8_t mode) {
    switch (mode) {
        case MATH_INT32: case MATH_INT64: case MATH_UINT32: return BT_INT;
        case MATH_FLOAT32: return BT_FLOAT32;
        case MATH_FLOAT64: return BT_FLOAT64;
        case MATH_COMPLEX: return BT_COMPLEX;
        case MATH_BIGINT: case MATH_PYINT: return BT_BIGINT;
        default: return BT_NUM;
    }
}

static int bt_arith_result(int op, uint8_t a, uint8_t b, uint8_t mode) {
    if (a == BT_ANY || b == BT_ANY) return BT_ANY;
    if (a == BT_UNKNOWN) a = b;
    if (b == BT_UNKNOWN) b = a;
    if ((a != BT_UNKNOWN && !bt_is_numeric(a)) || (b != BT_UNKNOWN && !bt_is_numeric(b)))
        return BT_ANY;
    if (a == BT_COMPLEX || b == BT_COMPLEX || mode == MATH_COMPLEX) return BT_COMPLEX;
    if (op == OP_DIV) {
        if (mode == MATH_FLOAT32 || a == BT_FLOAT32 || b == BT_FLOAT32) return BT_FLOAT32;
        return BT_FLOAT64;
    }
    if (a == BT_BIGINT || b == BT_BIGINT) {
        if (op == OP_POW) return BT_NUM;
        if (op == OP_DIV) return mode == MATH_FLOAT32 ? BT_FLOAT32 : BT_FLOAT64;
        return BT_BIGINT;
    }
    if (a == BT_FLOAT32 || b == BT_FLOAT32) {
        if (mode == MATH_FLOAT32) return BT_FLOAT32;
        if (mode == MATH_FLOAT64) return BT_FLOAT64;
        return BT_FLOAT64;
    }
    if (a == BT_FLOAT64 || b == BT_FLOAT64) {
        if (mode == MATH_FLOAT32) return BT_FLOAT32;
        return BT_FLOAT64;
    }
    if (a == BT_INT && b == BT_INT) {
        if (mode == MATH_FLOAT32) return BT_FLOAT32;
        if (mode == MATH_FLOAT64) return op == OP_POW ? BT_FLOAT64 : BT_INT;
        if (mode == MATH_BIGINT || mode == MATH_PYINT) return BT_BIGINT;
        if (mode == MATH_COMPLEX) return BT_COMPLEX;
        return BT_INT;
    }
    if (mode == MATH_FLOAT32) return BT_FLOAT32;
    if (mode == MATH_FLOAT64) return BT_FLOAT64;
    if (mode == MATH_INT32 || mode == MATH_INT64 || mode == MATH_UINT32) return BT_INT;
    if (mode == MATH_BIGINT || mode == MATH_PYINT) return BT_BIGINT;
    if (a != BT_UNKNOWN && a == b) return a;
    return BT_NUM;
}

static int bt_neg_result(uint8_t a, uint8_t mode) {
    if (a == BT_ANY) return BT_ANY;
    if (a == BT_COMPLEX || mode == MATH_COMPLEX) return BT_COMPLEX;
    if (a == BT_BIGINT) return BT_BIGINT;
    if (a == BT_INT) {
        if (mode == MATH_FLOAT32) return BT_FLOAT32;
        if (mode == MATH_FLOAT64) return BT_INT;
        if (mode == MATH_BIGINT || mode == MATH_PYINT) return BT_BIGINT;
        return BT_INT;
    }
    if (a == BT_FLOAT32 || mode == MATH_FLOAT32) return BT_FLOAT32;
    if (a == BT_FLOAT64 || mode == MATH_FLOAT64) return BT_FLOAT64;
    if (a == BT_UNKNOWN) return bt_mode_default(mode);
    if (!bt_is_numeric(a)) return BT_ANY;
    return BT_NUM;
}

static int bt_bit_result(int op, uint8_t a, uint8_t b, uint8_t mode) {
    (void)op;
    if (a == BT_ANY || b == BT_ANY) return BT_ANY;
    if (a == BT_UNKNOWN) a = b;
    if (b == BT_UNKNOWN) b = a;
    if ((a != BT_UNKNOWN && !bt_is_intlike(a)) || (b != BT_UNKNOWN && !bt_is_intlike(b))) return BT_ANY;
    if (a == BT_BIGINT || b == BT_BIGINT || mode == MATH_BIGINT || mode == MATH_PYINT) return BT_BIGINT;
    if (mode == MATH_INT32 || mode == MATH_INT64 || mode == MATH_UINT32 || a == BT_INT || b == BT_INT)
        return BT_INT;
    return BT_INT;
}

static int bt_bitnot_result(uint8_t a, uint8_t mode) {
    if (a == BT_ANY) return BT_ANY;
    if (a != BT_UNKNOWN && !bt_is_intlike(a)) return BT_ANY;
    if (a == BT_BIGINT || mode == MATH_BIGINT || mode == MATH_PYINT) return BT_BIGINT;
    return BT_INT;
}

/* ------------------------------------------------------------------ */
/* Analyzer                                                            */
/* ------------------------------------------------------------------ */

typedef struct PcState {
    uint8_t *local;
    uint8_t *stack;
    uint32_t sp;
    uint8_t mode;
    int owner;
    uint8_t queued;
} PcState;

typedef struct LocalStat {
    uint8_t assigned;
    uint8_t first_type;
    int stored;
    int uniform;
} LocalStat;

typedef struct PcVec {
    uint32_t *v;
    uint32_t n, cap;
} PcVec;

static void pcvec_add(PcVec *pv, uint32_t pc) {
    if (pv->n == pv->cap) {
        pv->cap = pv->cap ? pv->cap * 2 : 16;
        pv->v = (uint32_t *)xrealloc(pv->v, (size_t)pv->cap * sizeof(uint32_t));
    }
    pv->v[pv->n++] = pc;
}

static int pc_cmp(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

typedef struct Worklist {
    uint32_t *v;
    size_t head, tail, cap;
} Worklist;

static void wl_push(Worklist *w, uint32_t pc) {
    if (w->tail == w->cap) {
        size_t ncap = w->cap ? w->cap * 2 : 64;
        uint32_t *nv = (uint32_t *)xcalloc(ncap, sizeof(uint32_t));
        if (w->head) memcpy(nv, w->v + w->head, (w->tail - w->head) * sizeof(uint32_t));
        w->tail -= w->head;
        w->head = 0;
        free(w->v);
        w->v = nv;
        w->cap = ncap;
    }
    w->v[w->tail++] = pc;
}

typedef struct GlobalName {
    uint32_t name_const;
    uint32_t stores;
    uint32_t deletes;
} GlobalName;

typedef struct GlobalVec {
    GlobalName *v;
    uint32_t n, cap;
} GlobalVec;

static int gvec_find(const CbcImage *img, const ConstView *cv, const GlobalVec *gv, uint32_t name_const) {
    for (uint32_t i = 0; i < gv->n; i++)
        if (const_text_eq(img, cv, gv->v[i].name_const, name_const)) return (int)i;
    return -1;
}

static void gvec_add(GlobalVec *gv, uint32_t name_const) {
    if (gv->n == gv->cap) {
        gv->cap = gv->cap ? gv->cap * 2 : 16;
        gv->v = (GlobalName *)xrealloc(gv->v, (size_t)gv->cap * sizeof(GlobalName));
    }
    gv->v[gv->n].name_const = name_const;
    gv->v[gv->n].stores = 0;
    gv->v[gv->n].deletes = 0;
    gv->n++;
}

static int global_cmp(const void *a, const void *b) {
    const GlobalName *x = (const GlobalName *)a, *y = (const GlobalName *)b;
    return (x->name_const > y->name_const) - (x->name_const < y->name_const);
}

/* Merge an outgoing state into a successor pc; returns 1 when enqueued. */
static int merge_state(const CbcImage *img, PcState *st, Worklist *wl, PcVec *pcvec,
                       uint32_t pc, int owner, const uint8_t *locals, uint32_t nlocals,
                       const uint8_t *stack, uint32_t sp, uint8_t mode) {
    if (pc >= img->code_count) return 0;
    PcState *s = &st[pc];
    if (s->owner == -1) {
        s->owner = owner;
        s->local = (uint8_t *)xmalloc(nlocals ? nlocals : 1);
        if (nlocals) memcpy(s->local, locals, nlocals);
        s->stack = sp ? (uint8_t *)xmalloc(sp) : NULL;
        if (sp) memcpy(s->stack, stack, sp);
        s->sp = sp;
        s->mode = mode;
        pcvec_add(&pcvec[owner], pc);
        if (!s->queued) { s->queued = 1; wl_push(wl, pc); }
        return 1;
    }
    if (s->owner != owner) {
        /* Compiler-generated function bodies are disjoint.  If a shared
         * instruction is encountered, leave its owner's state untouched. */
        return 0;
    }
    int changed = 0;
    if (s->mode != mode) {
        uint8_t nm = (s->mode == 0xFF || mode == 0xFF) ? 0xFF : 0xFF;
        if (s->mode != nm) { s->mode = nm; changed = 1; }
    }
    for (uint32_t i = 0; i < nlocals; i++) {
        uint8_t j = (uint8_t)typeinfo_join(s->local[i], locals[i]);
        if (j != s->local[i]) { s->local[i] = j; changed = 1; }
    }
    if (s->sp != sp) {
        /* Should not happen on verified bytecode; be conservative. */
        return 0;
    }
    for (uint32_t i = 0; i < sp; i++) {
        uint8_t j = (uint8_t)typeinfo_join(s->stack[i], stack[i]);
        if (j != s->stack[i]) { s->stack[i] = j; changed = 1; }
    }
    if (changed && !s->queued) { s->queued = 1; wl_push(wl, pc); }
    return changed;
}

static int analyze_image_impl(const CbcImage *img, TypeInfo *out, char **err) {
    typeinfo_init(out);
    if (!img || !img->data || img->version != 2)
        return tset_err(err, "typeinfo: CBC2 image required");
    if (img->code_count == 0)
        return tset_err(err, "typeinfo: empty code section");

    ConstView *cv = NULL;
    if (!build_const_views(img, &cv, err)) return 0;
    FuncMeta *fm = NULL;
    if (!read_func_metas(img, &fm, err)) { free(cv); return 0; }

    uint32_t *seen_gen = (uint32_t *)xcalloc(img->code_count, sizeof(uint32_t));
    FuncShape *shapes = (FuncShape *)xcalloc(fm ? img->func_count : 1, sizeof(FuncShape));
    uint32_t gen = 0;
    for (uint32_t i = 0; i < img->func_count; i++) {
        gen++;
        if (gen == 0) { memset(seen_gen, 0, (size_t)img->code_count * sizeof(uint32_t)); gen = 1; }
        prescan_func(img, &fm[i], i, seen_gen, gen, &shapes[i]);
    }
    free(seen_gen);

    /* Whole-code global name census. */
    GlobalVec gv;
    memset(&gv, 0, sizeof(gv));
    const unsigned char *code = img->data + img->code_off;
    {
        uint32_t pos = 0;
        while (pos < img->code_count) {
            unsigned char op = code[pos];
            uint32_t ob = cbc_operand_bytes(op);
            if (pos + 1 + ob > img->code_count) break;
            const unsigned char *ip = code + pos + 1;
            uint32_t name_idx = 0xFFFFFFFFu;
            int is_store = 0, is_del = 0;
            if (op == OP_LOAD_GLOBAL || op == OP_STORE_GLOBAL || op == OP_DELETE_GLOBAL ||
                op == OP_LOAD_GLOBAL_SOFT) {
                name_idx = trd32(ip);
                is_store = (op == OP_STORE_GLOBAL);
                is_del = (op == OP_DELETE_GLOBAL);
            }
            if (name_idx != 0xFFFFFFFFu && name_idx < img->const_count &&
                cv[name_idx].tag == CONST_TEXT) {
                int gi = gvec_find(img, cv, &gv, name_idx);
                if (gi < 0) {
                    gvec_add(&gv, name_idx);
                    gi = (int)gv.n - 1;
                } else if (name_idx < gv.v[gi].name_const) {
                    gv.v[gi].name_const = name_idx;
                }
                if (is_store) gv.v[gi].stores++;
                if (is_del) gv.v[gi].deletes++;
            }
            pos += 1 + ob;
        }
    }
    if (gv.n > 1) qsort(gv.v, gv.n, sizeof(GlobalName), global_cmp);

    out->nfuncs = img->func_count;
    out->nglobals = gv.n;
    out->funcs = (TypeFuncInfo *)xcalloc(out->nfuncs ? out->nfuncs : 1, sizeof(TypeFuncInfo));
    out->globals = (TypeGlobalInfo *)xcalloc(out->nglobals ? out->nglobals : 1, sizeof(TypeGlobalInfo));
    for (uint32_t i = 0; i < out->nglobals; i++) {
        out->globals[i].name_const = gv.v[i].name_const;
        out->globals[i].flags = (gv.v[i].stores == 1 && gv.v[i].deletes == 0) ? TF_SINGLE_WRITER : 0;
    }

    PcState *st = (PcState *)xcalloc(img->code_count, sizeof(PcState));
    for (uint32_t i = 0; i < img->code_count; i++) st[i].owner = -1;
    uint8_t *site_has = (uint8_t *)xcalloc(img->code_count, 1);
    TypeSite *site_at = (TypeSite *)xcalloc(img->code_count, sizeof(TypeSite));
    PcVec *pcvec = (PcVec *)xcalloc(out->nfuncs ? out->nfuncs : 1, sizeof(PcVec));
    LocalStat **lstats = (LocalStat **)xcalloc(out->nfuncs ? out->nfuncs : 1, sizeof(LocalStat *));
    uint8_t *ret_type = (uint8_t *)xcalloc(out->nfuncs ? out->nfuncs : 1, 1);
    uint8_t *ret_seen = (uint8_t *)xcalloc(out->nfuncs ? out->nfuncs : 1, 1);
    for (uint32_t i = 0; i < out->nfuncs; i++) {
        uint32_t nl = fm[i].locals;
        lstats[i] = (LocalStat *)xcalloc(nl ? nl : 1, sizeof(LocalStat));
        for (uint32_t s = 0; s < nl; s++) {
            lstats[i][s].assigned = BT_UNKNOWN;
            lstats[i][s].first_type = BT_UNKNOWN;
            lstats[i][s].uniform = 1;
        }
    }

    Worklist wl;
    memset(&wl, 0, sizeof(wl));
    for (uint32_t i = 0; i < out->nfuncs; i++) {
        uint32_t entry = fm[i].entry;
        if (entry >= img->code_count) continue;
        if (st[entry].owner != -1) continue;
        PcState *s = &st[entry];
        s->owner = (int)i;
        s->local = (uint8_t *)xmalloc(fm[i].locals ? fm[i].locals : 1);
        for (uint32_t k = 0; k < fm[i].locals; k++) {
            if (k < fm[i].argc)
                s->local[k] = shapes[i].numeric ? BT_NUM : BT_ANY;
            else
                s->local[k] = BT_NONE;
        }
        s->sp = 0;
        s->stack = NULL;
        s->mode = img->math_mode;
        pcvec_add(&pcvec[i], entry);
        if (!s->queued) { s->queued = 1; wl_push(&wl, entry); }
    }

    while (wl.head < wl.tail) {
        uint32_t pc = wl.v[wl.head++];
        PcState *s = &st[pc];
        s->queued = 0;
        if (pc >= img->code_count) continue;
        int fi = s->owner;
        if (fi < 0) continue;
        uint32_t nlocals = fm[fi].locals;
        uint8_t *lbuf = (uint8_t *)xmalloc(nlocals ? nlocals : 1);
        if (nlocals) memcpy(lbuf, s->local, nlocals);
        uint32_t sp0 = s->sp;
        uint8_t *sbuf = (uint8_t *)xmalloc((size_t)sp0 + 8);
        if (sp0) memcpy(sbuf, s->stack, sp0);
        uint32_t sp = sp0;
        uint8_t mode = s->mode;

        unsigned char op = code[pc];
        uint32_t ob = cbc_operand_bytes(op);
        if (pc + 1 + ob > img->code_count) { free(lbuf); free(sbuf); break; }
        const unsigned char *ip = code + pc + 1;
        uint32_t next = pc + 1 + ob;

        int need = 0, delta = 0;
        stack_effect(op, ip, &need, &delta);
        int handled = 1;
        uint32_t old_sp = sp;

        switch (op) {
            case OP_PUSH_I64: sbuf[sp++] = BT_INT; break;
            case OP_PUSH_F64:
                sbuf[sp++] = (mode == MATH_FLOAT32) ? BT_FLOAT32 : BT_FLOAT64;
                break;
            case OP_PUSH_TEXT: sbuf[sp++] = BT_TEXT; break;
            case OP_PUSH_BIGINT: sbuf[sp++] = BT_BIGINT; break;
            case OP_PUSH_NONE: sbuf[sp++] = BT_NONE; break;
            case OP_POP: sp--; break;
            case OP_DUP: {
                uint8_t a = sbuf[--sp];
                sbuf[sp++] = a;
                sbuf[sp++] = a;
                break;
            }
            case OP_SWAP: {
                uint8_t b = sbuf[--sp];
                uint8_t a = sbuf[--sp];
                sbuf[sp++] = b;
                sbuf[sp++] = a;
                break;
            }
            case OP_LOAD_LOCAL: {
                uint32_t slot = trd32(ip);
                uint8_t t = slot < nlocals ? lbuf[slot] : BT_UNKNOWN;
                sbuf[sp++] = t;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_LOAD_LOCAL;
                site_at[pc].in_type = t;
                site_at[pc].out_type = t;
                site_at[pc].flags = 0;
                site_at[pc].aux = slot;
                break;
            }
            case OP_STORE_LOCAL: {
                uint32_t slot = trd32(ip);
                uint8_t t = sbuf[--sp];
                if (slot < nlocals) {
                    lbuf[slot] = t;
                    LocalStat *ls = &lstats[fi][slot];
                    if (!ls->stored) {
                        ls->stored = 1;
                        ls->assigned = t;
                        ls->first_type = t;
                    } else {
                        ls->assigned = (uint8_t)typeinfo_join(ls->assigned, t);
                        if (ls->first_type != t) ls->uniform = 0;
                    }
                    if (t == BT_ANY || t == BT_UNKNOWN) ls->uniform = 0;
                }
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_STORE_LOCAL;
                site_at[pc].in_type = t;
                site_at[pc].out_type = t;
                site_at[pc].flags = bt_is_concrete(t) ? TF_STABLE : 0;
                site_at[pc].aux = slot;
                break;
            }
            case OP_LOAD_GLOBAL:
            case OP_LOAD_GLOBAL_SOFT: {
                uint32_t name = trd32(ip);
                sbuf[sp++] = BT_ANY;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_GLOBAL_LOAD;
                site_at[pc].in_type = BT_ANY;
                site_at[pc].out_type = BT_ANY;
                site_at[pc].flags = 0;
                site_at[pc].aux = name;
                break;
            }
            case OP_STORE_GLOBAL: {
                uint32_t name = trd32(ip);
                uint8_t t = sbuf[--sp];
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_GLOBAL_STORE;
                site_at[pc].in_type = t;
                site_at[pc].out_type = BT_NONE;
                site_at[pc].flags = 0;
                site_at[pc].aux = name;
                break;
            }
            case OP_LOAD_UPVAL: sbuf[sp++] = BT_ANY; break;
            case OP_STORE_UPVAL: sp--; break;
            case OP_LOAD_LAST: sbuf[sp++] = BT_ANY; break;
            case OP_LOAD_TAPE: sbuf[sp++] = BT_ANY; break;
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD: case OP_POW: {
                uint8_t b = sbuf[--sp], a = sbuf[--sp];
                uint8_t r = (uint8_t)bt_arith_result(op, a, b, mode);
                sbuf[sp++] = r;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_BINARY;
                site_at[pc].in_type = (uint8_t)typeinfo_join(a, b);
                site_at[pc].out_type = r;
                site_at[pc].flags = 0;
                site_at[pc].aux = op;
                break;
            }
            case OP_NEG: {
                uint8_t a = sbuf[--sp];
                uint8_t r = (uint8_t)bt_neg_result(a, mode);
                sbuf[sp++] = r;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_BINARY;
                site_at[pc].in_type = a;
                site_at[pc].out_type = r;
                site_at[pc].flags = 0;
                site_at[pc].aux = op;
                break;
            }
            case OP_BITAND: case OP_BITOR: case OP_BITXOR: case OP_SHL: case OP_SHR: {
                uint8_t b = sbuf[--sp], a = sbuf[--sp];
                uint8_t r = (uint8_t)bt_bit_result(op, a, b, mode);
                sbuf[sp++] = r;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_BINARY;
                site_at[pc].in_type = (uint8_t)typeinfo_join(a, b);
                site_at[pc].out_type = r;
                site_at[pc].flags = 0;
                site_at[pc].aux = op;
                break;
            }
            case OP_BITNOT: {
                uint8_t a = sbuf[--sp];
                uint8_t r = (uint8_t)bt_bitnot_result(a, mode);
                sbuf[sp++] = r;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_BINARY;
                site_at[pc].in_type = a;
                site_at[pc].out_type = r;
                site_at[pc].flags = 0;
                site_at[pc].aux = op;
                break;
            }
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                uint8_t b = sbuf[--sp], a = sbuf[--sp];
                sbuf[sp++] = BT_INT;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_COMPARE;
                site_at[pc].in_type = (uint8_t)typeinfo_join(a, b);
                site_at[pc].out_type = BT_INT;
                site_at[pc].flags = 0;
                site_at[pc].aux = op;
                break;
            }
            case OP_AND: case OP_OR: {
                uint8_t b = sbuf[--sp], a = sbuf[--sp];
                sbuf[sp++] = BT_INT;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_COMPARE;
                site_at[pc].in_type = (uint8_t)typeinfo_join(a, b);
                site_at[pc].out_type = BT_INT;
                site_at[pc].flags = 0;
                site_at[pc].aux = op;
                break;
            }
            case OP_NOT: {
                uint8_t a = sbuf[--sp];
                sbuf[sp++] = BT_INT;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_COMPARE;
                site_at[pc].in_type = a;
                site_at[pc].out_type = BT_INT;
                site_at[pc].flags = 0;
                site_at[pc].aux = op;
                break;
            }
            case OP_CALL: {
                uint32_t name = trd32(ip);
                uint32_t argc = trd32(ip + 4);
                uint8_t in_join = BT_UNKNOWN;
                for (uint32_t i = 0; i < argc; i++) {
                    uint8_t t = sbuf[--sp];
                    in_join = (uint8_t)typeinfo_join(in_join, t);
                }
                int callee = -1;
                resolve_call_target(img, cv, fm, out->nfuncs, name, &callee);
                uint8_t r = BT_ANY;
                if (callee >= 0 && shapes[callee].numeric) r = BT_NUM;
                sbuf[sp++] = r;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_CALL;
                site_at[pc].in_type = in_join;
                site_at[pc].out_type = r;
                site_at[pc].flags = 0;
                site_at[pc].aux = callee >= 0 ? (uint32_t)callee : 0xFFFFFFFFu;
                break;
            }
            case OP_JMP: break;
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: sp--; break;
            case OP_RET: {
                uint8_t t = sbuf[--sp];
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_RETURN;
                site_at[pc].in_type = t;
                site_at[pc].out_type = t;
                site_at[pc].flags = 0;
                site_at[pc].aux = 0;
                ret_type[fi] = ret_seen[fi] ? (uint8_t)typeinfo_join(ret_type[fi], t) : t;
                ret_seen[fi] = 1;
                break;
            }
            case OP_RET_NONE: {
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_RETURN;
                site_at[pc].in_type = BT_NONE;
                site_at[pc].out_type = BT_NONE;
                site_at[pc].flags = 0;
                site_at[pc].aux = 0;
                ret_type[fi] = ret_seen[fi] ? (uint8_t)typeinfo_join(ret_type[fi], BT_NONE) : BT_NONE;
                ret_seen[fi] = 1;
                break;
            }
            case OP_SET_LAST: sp--; break;
            case OP_PRINT: {
                uint32_t n = trd32(ip + 4);
                if (n > sp) { handled = 0; break; }
                sp -= n;
                break;
            }
            case OP_ARRAY: case OP_MATRIX: {
                uint32_t n = trd32(ip);
                if (n > sp) { handled = 0; break; }
                sp -= n;
                sbuf[sp++] = BT_ARRAY;
                break;
            }
            case OP_RECORD_NEW: {
                uint32_t n = trd32(ip);
                if (n > sp) { handled = 0; break; }
                sp -= n;
                sbuf[sp++] = BT_RECORD;
                break;
            }
            case OP_FIELD_GET: {
                sp--;
                sbuf[sp++] = BT_ANY;
                break;
            }
            case OP_SET_FIELD: {
                sp--; /* value */
                uint8_t rec = sbuf[sp - 1];
                sbuf[sp++] = (rec == BT_RECORD) ? BT_RECORD : BT_ANY;
                break;
            }
            case OP_CONCAT: {
                uint32_t n = trd32(ip);
                if (n > sp) { handled = 0; break; }
                sp -= n;
                sbuf[sp++] = BT_TEXT;
                break;
            }
            case OP_MATH_MODE: mode = ip[0]; break;
            case OP_MATCH_STATUS: case OP_MATCH_LAST_VALUE: case OP_MATCH_GLOBAL:
                sbuf[sp++] = BT_INT;
                break;
            case OP_LOAD_INDEX: {
                sp--; /* index */
                uint8_t av = sbuf[--sp];
                uint8_t r = (av == BT_ARRAY) ? BT_FLOAT64 : BT_ANY;
                sbuf[sp++] = r;
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_LOAD_INDEX;
                site_at[pc].in_type = av;
                site_at[pc].out_type = r;
                site_at[pc].flags = 0;
                site_at[pc].aux = 0;
                break;
            }
            case OP_STORE_INDEX: {
                uint8_t vv = sbuf[--sp];
                sp--; /* index */
                sp--; /* array */
                site_has[pc] = 1;
                site_at[pc].pc = pc;
                site_at[pc].kind = TSITE_STORE_INDEX;
                site_at[pc].in_type = vv;
                site_at[pc].out_type = BT_NONE;
                site_at[pc].flags = 0;
                site_at[pc].aux = 0;
                break;
            }
            default:
                handled = 0;
                break;
        }

        if (!handled) {
            sp = old_sp;
            for (int i = 0; i < need && sp > 0; i++) sp--;
            int pushn = need + delta;
            for (int i = 0; i < pushn && sp < sp0 + 8; i++) sbuf[sp++] = BT_ANY;
        }
        uint32_t expected = (uint32_t)((int)old_sp + delta);
        if (sp != expected) {
            /* Defensive fallback: keep stack depth aligned with the verified
             * bytecode even if a transfer rule was incomplete. */
            sp = expected;
            if (sp > sp0 + 8) sp = sp0 + 8;
        }

        uint32_t succ[3];
        int ns = cfg_successors(img, pc, op, ip, next, succ);
        for (int i = 0; i < ns; i++)
            merge_state(img, st, &wl, pcvec, succ[i], fi, lbuf, nlocals, sbuf, sp, mode);

        free(lbuf);
        free(sbuf);
    }

    /* Finalize per-function locals, flags and sites. */
    for (uint32_t i = 0; i < out->nfuncs; i++) {
        TypeFuncInfo *ti = &out->funcs[i];
        ti->func_index = i;
        ti->entry_pc = fm[i].entry;
        ti->nlocals = fm[i].locals;
        uint32_t ff = 0;
        if (!(fm[i].flags & FUNC_FLAG_BLOCK)) {
            if (shapes[i].pure) ff |= TF_PURE_LEAF;
            if (shapes[i].numeric) ff |= TF_NUMERIC_LEAF;
            if (shapes[i].pure && shapes[i].bytes <= TYP1_INLINE_MAX_BYTES &&
                shapes[i].insns <= TYP1_INLINE_MAX_INSNS)
                ff |= TF_INLINABLE;
        }
        ti->func_flags = ff;
        ti->return_type = ret_seen[i] ? ret_type[i] : BT_UNKNOWN;
        ti->nlocals = fm[i].locals;
        ti->locals = (TypeLocal *)xcalloc(ti->nlocals ? ti->nlocals : 1, sizeof(TypeLocal));
        for (uint32_t s = 0; s < ti->nlocals; s++) {
            LocalStat *ls = &lstats[i][s];
            TypeLocal *tl = &ti->locals[s];
            if (s < fm[i].argc) {
                tl->type = (uint8_t)(shapes[i].numeric ? BT_NUM : BT_ANY);
                tl->flags = TF_PARAM;
            } else if (!ls->stored) {
                tl->type = BT_NONE;
                tl->flags = TF_STABLE | TF_READONLY;
            } else {
                tl->type = ls->assigned;
                tl->flags = (ls->uniform && bt_is_concrete(ls->assigned)) ? TF_STABLE : 0;
            }
        }
        if (pcvec[i].n > 1) qsort(pcvec[i].v, pcvec[i].n, sizeof(uint32_t), pc_cmp);
        uint32_t nsite = 0;
        for (uint32_t k = 0; k < pcvec[i].n; k++)
            if (site_has[pcvec[i].v[k]]) nsite++;
        ti->nsite = nsite;
        ti->sites = (TypeSite *)xcalloc(nsite ? nsite : 1, sizeof(TypeSite));
        uint32_t si = 0;
        for (uint32_t k = 0; k < pcvec[i].n; k++) {
            uint32_t pc = pcvec[i].v[k];
            if (!site_has[pc]) continue;
            TypeSite site = site_at[pc];
            if (site.kind == TSITE_LOAD_LOCAL || site.kind == TSITE_STORE_LOCAL) {
                if (site.aux < ti->nlocals) {
                    if (site.kind == TSITE_LOAD_LOCAL)
                        site.flags = ti->locals[site.aux].flags;
                    else
                        site.flags = (ti->locals[site.aux].flags & TF_STABLE) ? TF_STABLE : 0;
                }
            } else if (site.kind == TSITE_GLOBAL_LOAD || site.kind == TSITE_GLOBAL_STORE) {
                int gi = -1;
                if (site.aux < img->const_count && cv[site.aux].tag == CONST_TEXT) {
                    for (uint32_t g = 0; g < out->nglobals; g++) {
                        if (const_text_eq(img, cv, out->globals[g].name_const, site.aux)) {
                            gi = (int)g;
                            break;
                        }
                    }
                }
                site.flags = 0;
                if (gi >= 0) site.flags = out->globals[gi].flags & TF_SINGLE_WRITER;
            } else if (site.kind != TSITE_CALL) {
                site.flags = (bt_is_concrete(site.in_type) && bt_is_concrete(site.out_type))
                                 ? TF_STABLE
                                 : 0;
            } else {
                site.flags = 0;
            }
            ti->sites[si++] = site;
        }
    }

    /* Cleanup. */
    for (uint32_t pc = 0; pc < img->code_count; pc++) {
        if (st[pc].owner != -1) {
            free(st[pc].local);
            free(st[pc].stack);
        }
    }
    free(st);
    free(site_has);
    free(site_at);
    for (uint32_t i = 0; i < out->nfuncs; i++) {
        free(pcvec[i].v);
        free(lstats[i]);
    }
    free(pcvec);
    free(lstats);
    free(ret_type);
    free(ret_seen);
    free(wl.v);
    free(gv.v);
    free(shapes);
    free(fm);
    free(cv);
    return 1;
}

int typeinfo_analyze_image(const CbcImage *img, TypeInfo *out, char **err) {
    if (err) *err = NULL;
    if (!analyze_image_impl(img, out, err)) {
        typeinfo_free(out);
        return 0;
    }
    return 1;
}

int typeinfo_analyze_cbc2(const unsigned char *data, size_t len, TypeInfo *out, char **err) {
    if (err) *err = NULL;
    CbcImage img;
    char *e = NULL;
    if (!cbc_open(data, len, &img, &e)) {
        if (err) *err = e; else free(e);
        typeinfo_init(out);
        return 0;
    }
    return typeinfo_analyze_image(&img, out, err);
}

int typeinfo_attach_cbc2(const unsigned char *data, size_t len,
                         unsigned char **out, size_t *out_len, char **err) {
    if (err) *err = NULL;
    if (!data || !out || !out_len) return tset_err(err, "typeinfo: invalid attach arguments") ? 0 : -1;
    CbcImage img;
    char *e = NULL;
    if (!cbc_open(data, len, &img, &e)) {
        if (err) *err = e; else free(e);
        return -1;
    }
    if (img.has_types) {
        unsigned char *copy = (unsigned char *)xmalloc(len);
        memcpy(copy, data, len);
        *out = copy;
        *out_len = len;
        return 0;
    }
    TypeInfo ti;
    if (!analyze_image_impl(&img, &ti, &e)) {
        typeinfo_free(&ti);
        if (err) *err = e; else free(e);
        return -1;
    }
    unsigned char *blob = NULL;
    size_t blob_len = 0;
    if (typeinfo_serialize(&ti, &blob, &blob_len, &e) != 0) {
        typeinfo_free(&ti);
        if (err) *err = e; else free(e);
        return -1;
    }
    typeinfo_free(&ti);
    if (len > (size_t)-1 - blob_len) {
        free(blob);
        return tset_err(err, "typeinfo: CBC2 file too large") ? 0 : -1;
    }
    size_t total = len + blob_len;
    unsigned char *buf = (unsigned char *)xmalloc(total);
    memcpy(buf, data, len);
    memcpy(buf + len, blob, blob_len);
    free(blob);
    /* Patch required_features (keep base bits), types_off/types_size, CRC. */
    uint32_t feat = trd32(buf + 76) | CBC2_FEAT_TYPES;
    twr32(buf + 76, feat);
    twr32(buf + 80, (uint32_t)len);
    twr32(buf + 84, (uint32_t)blob_len);
    twr32(buf + 88, 0);
    twr32(buf + 92, 0);
    twr32(buf + 60, 0);
    uint32_t crc = crc32_compute(buf, total);
    twr32(buf + 60, crc);
    char *verr = NULL;
    if (!cbc_verify2(buf, total, &verr)) {
        if (err) *err = verr; else free(verr);
        free(buf);
        return -1;
    }
    *out = buf;
    *out_len = total;
    return 0;
}

/* ------------------------------------------------------------------ */
/* TYP1 serialization                                                  */
/* ------------------------------------------------------------------ */

int typeinfo_serialize(const TypeInfo *ti, unsigned char **out, size_t *out_len, char **err) {
    if (!ti || !out || !out_len) return tset_err(err, "typeinfo: invalid serializer arguments") ? 0 : -1;
    uint64_t total = TYP1_HEADER_SIZE;
    for (uint32_t i = 0; i < ti->nfuncs; i++) {
        const TypeFuncInfo *f = &ti->funcs[i];
        total += TYP1_FUNC_HEADER_SIZE;
        total += (uint64_t)f->nlocals * TYP1_LOCAL_SIZE;
        total += (uint64_t)f->nsite * TYP1_SITE_SIZE;
    }
    total += (uint64_t)ti->nglobals * TYP1_GLOBAL_SIZE;
    if (total > 0xFFFFFFFFu) return tset_err(err, "typeinfo: TYP1 blob too large") ? 0 : -1;
    unsigned char *buf = (unsigned char *)xcalloc(1, (size_t)total);
    size_t pos = 0;
    twr32(buf + pos, TYP1_MAGIC); pos += 4;
    twr16(buf + pos, TYP1_VERSION); pos += 2;
    twr16(buf + pos, 0); pos += 2;
    twr32(buf + pos, ti->nfuncs); pos += 4;
    twr32(buf + pos, ti->nglobals); pos += 4;
    twr32(buf + pos, 0); pos += 4;
    for (uint32_t i = 0; i < ti->nfuncs; i++) {
        const TypeFuncInfo *f = &ti->funcs[i];
        twr32(buf + pos, f->func_index); pos += 4;
        twr32(buf + pos, f->entry_pc); pos += 4;
        twr32(buf + pos, f->nlocals); pos += 4;
        twr32(buf + pos, f->nlocals * TYP1_LOCAL_SIZE); pos += 4;
        twr32(buf + pos, f->nsite); pos += 4;
        twr32(buf + pos, f->nsite * TYP1_SITE_SIZE); pos += 4;
        twr32(buf + pos, f->func_flags); pos += 4;
        twr32(buf + pos, 0); pos += 4;
        for (uint32_t l = 0; l < f->nlocals; l++) {
            buf[pos++] = f->locals[l].type;
            buf[pos++] = f->locals[l].flags;
            buf[pos++] = 0;
            buf[pos++] = 0;
        }
        for (uint32_t s = 0; s < f->nsite; s++) {
            const TypeSite *st = &f->sites[s];
            twr32(buf + pos, st->pc); pos += 4;
            buf[pos++] = st->kind;
            buf[pos++] = st->in_type;
            buf[pos++] = st->out_type;
            buf[pos++] = st->flags;
            twr32(buf + pos, st->aux); pos += 4;
        }
    }
    for (uint32_t g = 0; g < ti->nglobals; g++) {
        twr32(buf + pos, ti->globals[g].name_const); pos += 4;
        twr32(buf + pos, ti->globals[g].flags); pos += 4;
        twr32(buf + pos, 0); pos += 4;
    }
    if (pos != total) { free(buf); return tset_err(err, "typeinfo: internal TYP1 size mismatch") ? 0 : -1; }
    *out = buf;
    *out_len = (size_t)total;
    return 0;
}

/* ------------------------------------------------------------------ */
/* TYP1 parsing / validation                                           */
/* ------------------------------------------------------------------ */

static int validate_blob_impl(const unsigned char *blob, size_t blob_len, const CbcImage *img,
                              TypeInfo *out, char **err) {
    if (out) typeinfo_init(out);
    if (!blob || !img || !img->data) return ttype_err(err, "missing TYP1 data");
    if (blob_len < TYP1_HEADER_SIZE) return ttype_err(err, "truncated header");
    if (trd32(blob) != TYP1_MAGIC) return ttype_err(err, "bad magic");
    uint16_t version = (uint16_t)(blob[4] | ((uint16_t)blob[5] << 8));
    uint16_t tflags = (uint16_t)(blob[6] | ((uint16_t)blob[7] << 8));
    if (version != TYP1_VERSION) return ttype_err(err, "unsupported TYP1 version %u", (unsigned)version);
    if (tflags != 0) return ttype_err(err, "reserved flags non-zero");
    uint32_t nfuncs = trd32(blob + 8);
    uint32_t nglobals = trd32(blob + 12);
    uint32_t reserved = trd32(blob + 16);
    if (reserved != 0) return ttype_err(err, "reserved header field non-zero");
    if (nfuncs != img->func_count)
        return ttype_err(err, "function count %u does not match bytecode (%u)", (unsigned)nfuncs,
                         (unsigned)img->func_count);

    /* Constant tags and instruction boundaries. */
    if (img->const_count > (1u << 24) || img->code_count > (1u << 26))
        return ttype_err(err, "bytecode too large for TYP1 validation");
    uint8_t *ctags = (uint8_t *)xcalloc(img->const_count ? img->const_count : 1, 1);
    {
        size_t pos = img->const_off;
        for (uint32_t i = 0; i < img->const_count; i++) {
            if (pos >= img->len) { free(ctags); return ttype_err(err, "truncated constant pool"); }
            unsigned char tag = img->data[pos++];
            ctags[i] = tag;
            if (tag == CONST_I64 || tag == CONST_F64) {
                if (img->len - pos < 8) { free(ctags); return ttype_err(err, "truncated constant pool"); }
                pos += 8;
            } else if (tag == CONST_TEXT || tag == CONST_BIGINT) {
                if (img->len - pos < 4) { free(ctags); return ttype_err(err, "truncated constant pool"); }
                uint32_t n = trd32(img->data + pos);
                pos += 4;
                if (n > img->len - pos) { free(ctags); return ttype_err(err, "constant out of range"); }
                pos += n;
            } else {
                free(ctags);
                return ttype_err(err, "invalid constant tag");
            }
        }
    }
    uint8_t *boundary = (uint8_t *)xcalloc(img->code_count + 1, 1);
    {
        const unsigned char *code = img->data + img->code_off;
        size_t pos = 0;
        boundary[0] = 1;
        while (pos < img->code_count) {
            boundary[pos] = 1;
            unsigned char op = code[pos];
            if (op >= OP_COUNT) {
                free(ctags);
                free(boundary);
                return ttype_err(err, "invalid opcode in code section");
            }
            uint32_t ob = cbc_operand_bytes(op);
            if (ob > img->code_count - pos - 1) {
                free(ctags);
                free(boundary);
                return ttype_err(err, "truncated instruction in code section");
            }
            pos += 1 + ob;
        }
        boundary[img->code_count] = 1;
    }
    if ((size_t)img->func_off + (size_t)img->func_count * 24 > img->len) {
        free(ctags);
        free(boundary);
        return ttype_err(err, "function table out of range");
    }

    size_t pos = TYP1_HEADER_SIZE;
    TypeFuncInfo *funcs = NULL;
    if (out) funcs = (TypeFuncInfo *)xcalloc(nfuncs ? nfuncs : 1, sizeof(TypeFuncInfo));
    for (uint32_t i = 0; i < nfuncs; i++) {
        if (blob_len - pos < TYP1_FUNC_HEADER_SIZE) goto truncated;
        const unsigned char *p = blob + pos;
        uint32_t func_index = trd32(p);
        uint32_t entry_pc = trd32(p + 4);
        uint32_t nlocals = trd32(p + 8);
        uint32_t local_bytes = trd32(p + 12);
        uint32_t nsite = trd32(p + 16);
        uint32_t site_bytes = trd32(p + 20);
        uint32_t func_flags = trd32(p + 24);
        uint32_t fres = trd32(p + 28);
        pos += TYP1_FUNC_HEADER_SIZE;
        if (func_index != i) {
            free(ctags); free(boundary); if (out) { for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); } free(funcs); }
            return ttype_err(err, "function record %u out of order (func_index=%u)", (unsigned)i, (unsigned)func_index);
        }
        if (fres != 0) {
            free(ctags); free(boundary); if (out) { for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); } free(funcs); }
            return ttype_err(err, "function %u reserved field non-zero", (unsigned)i);
        }
        const unsigned char *fp = img->data + img->func_off + (size_t)i * 24;
        uint32_t f_entry = trd32(fp + 4);
        uint32_t f_locals = trd32(fp + 12);
        if (entry_pc != f_entry) {
            free(ctags); free(boundary); if (out) { for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); } free(funcs); }
            return ttype_err(err, "function %u entry_pc %u does not match bytecode (%u)", (unsigned)i,
                             (unsigned)entry_pc, (unsigned)f_entry);
        }
        if (nlocals != f_locals) {
            free(ctags); free(boundary); if (out) { for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); } free(funcs); }
            return ttype_err(err, "function %u nlocals %u does not match bytecode (%u)", (unsigned)i,
                             (unsigned)nlocals, (unsigned)f_locals);
        }
        if (func_flags & ~(uint32_t)TF_FUNC_MASK) {
            free(ctags); free(boundary); if (out) { for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); } free(funcs); }
            return ttype_err(err, "function %u has unknown flags 0x%x", (unsigned)i, (unsigned)func_flags);
        }
        if (local_bytes != (uint64_t)nlocals * TYP1_LOCAL_SIZE ||
            site_bytes != (uint64_t)nsite * TYP1_SITE_SIZE) {
            free(ctags); free(boundary); if (out) { for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); } free(funcs); }
            return ttype_err(err, "function %u byte counts do not match record counts", (unsigned)i);
        }
        if ((uint64_t)nlocals * TYP1_LOCAL_SIZE > blob_len - pos ||
            (uint64_t)nsite * TYP1_SITE_SIZE > blob_len - pos - (uint64_t)nlocals * TYP1_LOCAL_SIZE)
            goto truncated;
        TypeLocal *locals = out ? (TypeLocal *)xcalloc(nlocals ? nlocals : 1, sizeof(TypeLocal)) : NULL;
        for (uint32_t l = 0; l < nlocals; l++) {
            uint8_t t = blob[pos];
            uint8_t fl = blob[pos + 1];
            uint16_t r = (uint16_t)(blob[pos + 2] | ((uint16_t)blob[pos + 3] << 8));
            pos += TYP1_LOCAL_SIZE;
            if (t >= BT_COUNT || (fl & ~(uint8_t)TF_LOCAL_MASK) || r != 0) {
                free(ctags); free(boundary); if (out) { free(locals); for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); } free(funcs); }
                return ttype_err(err, "function %u local %u invalid (type=%u flags=0x%x)", (unsigned)i,
                                 (unsigned)l, (unsigned)t, (unsigned)fl);
            }
            if (locals) { locals[l].type = t; locals[l].flags = fl; }
        }
        TypeSite *sites = out ? (TypeSite *)xcalloc(nsite ? nsite : 1, sizeof(TypeSite)) : NULL;
        uint32_t prev_pc = 0;
        int have_prev = 0;
        for (uint32_t s = 0; s < nsite; s++) {
            uint32_t pc = trd32(blob + pos);
            uint8_t kind = blob[pos + 4];
            uint8_t in_t = blob[pos + 5];
            uint8_t out_t = blob[pos + 6];
            uint8_t fl = blob[pos + 7];
            uint32_t aux = trd32(blob + pos + 8);
            pos += TYP1_SITE_SIZE;
            int bad = 0;
            if (pc >= img->code_count || !boundary[pc]) bad = 1;
            if (have_prev && pc <= prev_pc) bad = 1;
            if (kind >= TSITE_KIND_COUNT || in_t >= BT_COUNT || out_t >= BT_COUNT) bad = 1;
            if (fl & ~(uint8_t)TF_SITE_MASK) bad = 1;
            if (kind == TSITE_LOAD_LOCAL || kind == TSITE_STORE_LOCAL) {
                if (aux >= nlocals) bad = 1;
            } else if (kind == TSITE_CALL) {
                if (aux != 0xFFFFFFFFu && aux >= img->func_count) bad = 1;
            } else if (kind == TSITE_GLOBAL_LOAD || kind == TSITE_GLOBAL_STORE) {
                if (aux >= img->const_count || ctags[aux] != CONST_TEXT) bad = 1;
            }
            if (bad) {
                free(ctags); free(boundary);
                if (out) {
                    free(locals); free(sites);
                    for (uint32_t k = 0; k < i; k++) { free(funcs[k].locals); free(funcs[k].sites); }
                    free(funcs);
                }
                return ttype_err(err, "function %u site %u invalid (pc=%u kind=%u)", (unsigned)i,
                                 (unsigned)s, (unsigned)pc, (unsigned)kind);
            }
            prev_pc = pc;
            have_prev = 1;
            if (sites) {
                sites[s].pc = pc;
                sites[s].kind = kind;
                sites[s].in_type = in_t;
                sites[s].out_type = out_t;
                sites[s].flags = fl;
                sites[s].aux = aux;
            }
        }
        if (out) {
            funcs[i].func_index = func_index;
            funcs[i].entry_pc = entry_pc;
            funcs[i].nlocals = nlocals;
            funcs[i].func_flags = func_flags;
            funcs[i].return_type = BT_UNKNOWN;
            funcs[i].nsite = nsite;
            funcs[i].locals = locals;
            funcs[i].sites = sites;
        }
    }
    TypeGlobalInfo *globals = out ? (TypeGlobalInfo *)xcalloc(nglobals ? nglobals : 1, sizeof(TypeGlobalInfo)) : NULL;
    for (uint32_t g = 0; g < nglobals; g++) {
        if (blob_len - pos < TYP1_GLOBAL_SIZE) {
            if (out) {
                free(globals);
                for (uint32_t k = 0; k < nfuncs; k++) { free(funcs[k].locals); free(funcs[k].sites); }
                free(funcs);
            }
            free(ctags); free(boundary);
            return ttype_err(err, "truncated global table");
        }
        uint32_t name_const = trd32(blob + pos);
        uint32_t gflags = trd32(blob + pos + 4);
        uint32_t gres = trd32(blob + pos + 8);
        pos += TYP1_GLOBAL_SIZE;
        if (name_const >= img->const_count || ctags[name_const] != CONST_TEXT ||
            (gflags & ~(uint32_t)TF_GLOBAL_MASK) || gres != 0) {
            if (out) {
                free(globals);
                for (uint32_t k = 0; k < nfuncs; k++) { free(funcs[k].locals); free(funcs[k].sites); }
                free(funcs);
            }
            free(ctags); free(boundary);
            return ttype_err(err, "global %u invalid (name_const=%u flags=0x%x)", (unsigned)g,
                             (unsigned)name_const, (unsigned)gflags);
        }
        if (globals) { globals[g].name_const = name_const; globals[g].flags = gflags; }
    }
    if (pos != blob_len) {
        if (out) {
            free(globals);
            for (uint32_t k = 0; k < nfuncs; k++) { free(funcs[k].locals); free(funcs[k].sites); }
            free(funcs);
        }
        free(ctags); free(boundary);
        return ttype_err(err, "blob length mismatch (parsed %u of %u bytes)", (unsigned)pos, (unsigned)blob_len);
    }
    free(ctags);
    free(boundary);
    if (out) {
        out->nfuncs = nfuncs;
        out->nglobals = nglobals;
        out->funcs = funcs;
        out->globals = globals;
    }
    return 1;

truncated:
    free(ctags);
    free(boundary);
    if (out) {
        for (uint32_t k = 0; k < nfuncs; k++) { free(funcs[k].locals); free(funcs[k].sites); }
        free(funcs);
    }
    return ttype_err(err, "truncated record table");
}

int typeinfo_parse_blob(const unsigned char *blob, size_t blob_len, const CbcImage *img,
                        TypeInfo *out, char **err) {
    if (err) *err = NULL;
    return validate_blob_impl(blob, blob_len, img, out, err);
}

int typeinfo_validate_blob(const unsigned char *blob, size_t blob_len, const CbcImage *img, char **err) {
    if (err) *err = NULL;
    return validate_blob_impl(blob, blob_len, img, NULL, err);
}
