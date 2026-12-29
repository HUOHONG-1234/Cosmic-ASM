/* v22.1 fast numeric loop compiler (see v22loop.h).
 *
 * Design:
 *   - region [start,end) analysed as a CFG (forward branches/diamonds allowed);
 *   - locals are truly typed: INT locals in callee-saved GPRs, FP locals in
 *     XMM8..15, array locals in R8..R10; operand stack temps in RAX/RCX/RDX
 *     (INT) and XMM0..XMM5 (FP); R11/XMM6/XMM7 are scratch;
 *   - FP constants are hoisted into a small native stack pool;
 *   - optional entry-guarded bounds-check elimination (loop versioning);
 *   - all guards deopt to the exact bytecode pc with locals + operand stack
 *     re-materialised, mirroring the VM semantics. */

#include "v22loop.h"
#include "vm.h"
#include "cpu.h"
#include "disasm.h"
#include "cbc.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define V22_MAX_INSNS 4096
#define V22_MAX_DEPTH 6
#define V22_MAX_SLOTS 256
#define V22_MAX_EXITS 16

/* abstract value kinds */
enum {
    VT_BOT = 0,
    VT_INT,
    VT_F64,
    VT_F32,
    VT_ANY, /* read-only FP parameter held as double */
    VT_ARR
};

enum {
    WANT_INT = 1,
    WANT_FP  = 2,
    WANT_ARR = 4
};

typedef struct V22Item {
    uint8_t type;
    uint8_t is_param;
    int16_t src; /* source local slot provenance, -1 if none */
} V22Item;

typedef struct V22State {
    uint8_t local[V22_MAX_SLOTS];
    uint8_t sp;
    V22Item st[V22_MAX_DEPTH];
    uint8_t valid;
} V22State;

typedef struct V22Exit {
    uint32_t target;
    int label;
} V22Exit;

typedef struct V22Local {
    uint8_t type;
    int8_t reg;    /* GPR ordinal (INT), XMM ordinal (FP), array ordinal (ARR) */
    uint8_t written;  /* stored inside region */
    uint8_t modified; /* stored at least once on emitted path */
    uint8_t used;
} V22Local;

typedef struct V22Insn {
    uint32_t pc;
    uint8_t op;
    uint32_t a, b;
    int64_t imm;
    uint64_t f64bits;
    uint32_t next;
    int8_t depth;
    int8_t st_type[V22_MAX_DEPTH];
    int16_t st_src[V22_MAX_DEPTH];
    int8_t res_type;
    int16_t res_src;
    int16_t idx_local; /* STORE_INDEX fast path: index taken from this local */
    int target_idx; /* internal target insn index, or -1 */
    uint32_t target_pc;
    int exit_idx;   /* exit table index, or -1 */
    uint8_t is_target;
} V22Insn;

typedef struct V22Info {
    uint32_t start_pc, end_pc;
    int ninsns;
    V22Insn *insns;
    int nslots;
    V22Local slots[V22_MAX_SLOTS];
    int slot_type[V22_MAX_SLOTS];
    int max_slot_used;
    int max_depth;
    int math_mode;
    int f32_mode;
    int nexits;
    V22Exit exits[V22_MAX_EXITS];
    int nconsts;
    uint64_t const_bits[32];
    int const_slot[32]; /* insn const index -> pool slot */
    /* bounds-check elimination */
    int bce_ok;
    int bce_ind_slot;
    int bce_bound_slot;
    int bce_narrays;
    int bce_arrays[3];
    /* rotated loop counter proven not to overflow at its tail increment */
    int ctr_safe;
    int ctr_slot;
    /* call -> numeric leaf inline (MVP: attached expression program) */
} V22Info;

/* per-instruction template for inlined pure leaf calls (v22.1 M4) */
#define V22_INLINE_MAX 48
typedef struct V22InlineOp {
    uint8_t kind; /* 0=arg,1=const_i,2=const_f,3=bin,4=unary,5=ret */
    uint8_t op;
    int8_t depth;
    int8_t a_type, b_type, r_type;
    int16_t a_depth, b_depth;
    int16_t slot; /* arg index or local slot */
    int64_t imm;
    uint64_t bits;
} V22InlineOp;

typedef struct V22Inline {
    int nops;
    V22InlineOp ops[V22_INLINE_MAX];
    int arg_base;
    int result_depth;
    int result_type;
} V22Inline;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int v22_is_fp(int t) { return t == VT_F64 || t == VT_F32 || t == VT_ANY; }
static int v22_fp_res(const V22Info *A) { return A->f32_mode ? VT_F32 : VT_F64; }
static int v22_is_cmp_op(int op) {
    return op == OP_EQ || op == OP_NE || op == OP_LT || op == OP_LE || op == OP_GT || op == OP_GE;
}
static int v22_is_jump(int op) {
    return op == OP_JMP || op == OP_JMP_IF_FALSE || op == OP_JMP_IF_TRUE;
}

static int v22_find_insn(const V22Info *A, uint32_t pc) {
    int lo = 0, hi = A->ninsns - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (A->insns[mid].pc == pc) return mid;
        if (A->insns[mid].pc < pc) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

static int v22_const_f64_bits(const V22LoopEnv *env, uint32_t idx, uint64_t *out) {
    if (!env || !env->data || idx >= env->const_count || !env->const_off) return 0;
    uint32_t off = env->const_off[idx];
    if ((size_t)off + 9 > env->data_len) return 0;
    if (env->data[off] != CONST_F64) return 0;
    uint64_t bits = 0;
    for (int i = 0; i < 8; i++) bits |= ((uint64_t)env->data[off + 1 + i]) << (8 * i);
    *out = bits;
    return 1;
}

static const char *v22_const_text(const V22LoopEnv *env, uint32_t idx) {
    if (!env || !env->data || idx >= env->const_count || !env->const_off) return NULL;
    uint32_t off = env->const_off[idx];
    if ((size_t)off + 5 > env->data_len) return NULL;
    unsigned char tag = env->data[off];
    if (tag != CONST_TEXT && tag != CONST_BIGINT) return NULL;
    uint32_t n = rd32(env->data + off + 1);
    if ((size_t)off + 5 + n > env->data_len) return NULL;
    return (const char *)(env->data + off + 5); /* not NUL-terminated in file; compare via len */
}

static int v22_text_eq(const V22LoopEnv *env, uint32_t idx, const char *name) {
    if (!name) return 0;
    if (!env || !env->data || idx >= env->const_count || !env->const_off) return 0;
    uint32_t off = env->const_off[idx];
    if ((size_t)off + 5 > env->data_len) return 0;
    unsigned char tag = env->data[off];
    if (tag != CONST_TEXT) return 0;
    uint32_t n = rd32(env->data + off + 1);
    if ((size_t)off + 5 + n > env->data_len) return 0;
    size_t nl = strlen(name);
    return n == nl && memcmp(env->data + off + 5, name, n) == 0;
}

/* ------------------------------------------------------------------ */
/* decode + CFG classification                                         */
/* ------------------------------------------------------------------ */

static int v22_decode(const V22LoopEnv *env, uint32_t start, uint32_t end, V22Info *A, char **err) {
    (void)err;
    const unsigned char *code = env->code;
    if (!code || end <= start || end > env->code_len) return 0;
    if (end - start > 65536) return 0;
    A->start_pc = start;
    A->end_pc = end;
    A->math_mode = env->math_mode;
    A->f32_mode = (env->math_mode == MATH_FLOAT32);
    int cap = 256;
    V22Insn *ins = (V22Insn *)xcalloc((size_t)cap, sizeof(V22Insn));
    uint32_t pc = start;
    int n = 0;
    while (pc < end) {
        if (n >= V22_MAX_INSNS) { free(ins); return 0; }
        if (n >= cap) {
            cap *= 2;
            ins = (V22Insn *)xrealloc(ins, (size_t)cap * sizeof(V22Insn));
            memset(ins + n, 0, (size_t)(cap - n) * sizeof(V22Insn));
        }
        if (pc >= env->code_len) { free(ins); return 0; }
        uint8_t op = code[pc];
        if (op >= OP_COUNT) { free(ins); return 0; }
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > end) { free(ins); return 0; }
        V22Insn *in = &ins[n];
        memset(in, 0, sizeof(*in));
        in->pc = pc;
        in->op = op;
        in->next = pc + 1 + ob;
        in->target_idx = -1;
        in->exit_idx = -1;
        in->idx_local = -1;
        const unsigned char *ip = code + pc + 1;
        switch (op) {
            case OP_PUSH_I64: {
                uint64_t raw = 0;
                for (int k = 0; k < 8; k++) raw |= ((uint64_t)ip[k]) << (8 * k);
                in->imm = (int64_t)raw;
                break;
            }
            case OP_PUSH_F64:
                in->a = rd32(ip);
                if (!v22_const_f64_bits(env, in->a, &in->f64bits)) { free(ins); return 0; }
                break;
            case OP_LOAD_LOCAL: case OP_STORE_LOCAL:
                in->a = rd32(ip);
                if (in->a >= env->max_slot) { free(ins); return 0; }
                break;
            case OP_MATH_MODE:
                in->a = ip[0];
                if ((int)in->a != env->math_mode) { free(ins); return 0; }
                break;
            case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
                in->target_pc = rd32(ip);
                break;
            case OP_CALL:
                in->a = rd32(ip);
                in->b = rd32(ip + 4);
                break;
            case OP_NOP: case OP_POP: case OP_DUP: case OP_SWAP:
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_NEG:
            case OP_BITAND: case OP_BITOR: case OP_BITXOR:
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
            case OP_AND: case OP_OR: case OP_NOT:
            case OP_LOAD_INDEX: case OP_STORE_INDEX:
                break;
            default:
                free(ins);
                return 0;
        }
        n++;
        pc = in->next;
    }
    if (pc != end || n < 2) { free(ins); return 0; }
    /* last instruction must be an unconditional backedge to start */
    if (ins[n - 1].op != OP_JMP || ins[n - 1].target_pc != start) { free(ins); return 0; }
    A->insns = ins;
    A->ninsns = n;
    /* resolve jump targets + exits */
    for (int i = 0; i < n; i++) {
        V22Insn *in = &ins[i];
        if (!v22_is_jump(in->op)) continue;
        uint32_t t = in->target_pc;
        if (t < start) { return 0; }
        if (t >= end) {
            if (t > env->code_len) return 0;
            int ei = -1;
            for (int e = 0; e < A->nexits; e++)
                if (A->exits[e].target == t) { ei = e; break; }
            if (ei < 0) {
                if (A->nexits >= V22_MAX_EXITS) return 0;
                ei = A->nexits++;
                A->exits[ei].target = t;
                A->exits[ei].label = -1;
            }
            in->exit_idx = ei;
        } else {
            int ti = v22_find_insn(A, t);
            if (ti < 0) return 0;
            in->target_idx = ti;
            ins[ti].is_target = 1;
        }
    }
    return 1;
}

/* Resolve a pure numeric leaf function called from a compiled loop. */
static int v22_find_func_by_name(const V22LoopEnv *env, uint32_t name_idx) {
    if (!env || !env->funcs) return -1;
    for (int i = 0; i < env->nfuncs; i++) {
        if (env->funcs[i].name && env->funcs[i].name[0] &&
            v22_text_eq(env, name_idx, env->funcs[i].name))
            return i;
    }
    return -1;
}

/* Canonical leaf(x, y) = x * k (+|-) y: extract k's raw f64 bits. */
static int v22_leaf_xk_bits(const V22LoopEnv *env, int fi, uint64_t *out_k) {
    if (fi < 0 || !env || !env->code) return 0;
    uint32_t p[6];
    uint32_t pc = env->funcs[fi].entry;
    for (int k = 0; k < 6; k++) {
        if (pc >= env->code_len) return 0;
        p[k] = pc;
        uint8_t op = env->code[pc];
        if (op >= OP_COUNT) return 0;
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > env->code_len) return 0;
        pc += 1 + ob;
    }
    if (env->code[p[0]] != OP_LOAD_LOCAL || rd32(env->code + p[0] + 1) != 0) return 0;
    if (env->code[p[1]] != OP_PUSH_F64 || env->code[p[2]] != OP_MUL) return 0;
    if (env->code[p[3]] != OP_LOAD_LOCAL || rd32(env->code + p[3] + 1) != 1) return 0;
    uint8_t o4 = env->code[p[4]];
    if ((o4 != OP_ADD && o4 != OP_SUB) || env->code[p[5]] != OP_RET) return 0;
    return v22_const_f64_bits(env, rd32(env->code + p[1] + 1), out_k);
}

/* v22.4: float unary builtins usable inside numeric loops.  Returns
 * 1 = sqrt, 2 = abs, 3 = floor, 4 = ceil (0 when not a builtin, or when a
 * user function with the same name shadows it). */
static int v22_builtin_unary_kind(const V22LoopEnv *env, uint32_t name_idx) {
    if (v22_find_func_by_name(env, name_idx) >= 0) return 0;
    if (v22_text_eq(env, name_idx, "sqrt")) return 1;
    if (v22_text_eq(env, name_idx, "abs")) return 2;
    if (v22_text_eq(env, name_idx, "floor")) return 3;
    if (v22_text_eq(env, name_idx, "ceil")) return 4;
    return 0;
}

/* Validate a straight-line numeric leaf body and infer its result type.
 * Supports float ops over parameters, FP constants (max operand depth 2) and,
 * since v23.7, nested pure-numeric leaf calls (depth <= 3). */
static int v22_leaf_body_type(const V22LoopEnv *env, int fi, int argc,
                              const uint8_t *arg_types, uint8_t *out_ret, int depth) {
    if (depth > 3) return 0;
    if (argc <= 0 || argc > 8) return 0;
    if (!env->code || env->funcs[fi].entry >= env->code_len) return 0;
    int target = (env->math_mode == MATH_FLOAT32) ? VT_F32 : VT_F64;
    uint8_t st[2];
    int sp = 0;
    uint32_t pc = env->funcs[fi].entry;
    for (int steps = 0; steps < 48; steps++) {
        if (pc >= env->code_len) return 0;
        uint8_t op = env->code[pc];
        if (op >= OP_COUNT) return 0;
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > env->code_len) return 0;
        const unsigned char *ip = env->code + pc + 1;
        if (pc == env->funcs[fi].entry + 0 && op == OP_NOP) { pc += 1 + ob; continue; }
        if (op == OP_RET) {
            if (sp != 1 || (st[0] != VT_F64 && st[0] != VT_F32)) return 0;
            *out_ret = (uint8_t)target;
            return 1;
        }
        if (op == OP_LOAD_LOCAL) {
            uint32_t slot = rd32(ip);
            if (slot >= (uint32_t)argc || sp >= 2) return 0;
            uint8_t at = arg_types[slot];
            if (!v22_is_fp(at)) return 0;
            st[sp++] = at;
        } else if (op == OP_PUSH_F64) {
            uint64_t bits;
            if (!v22_const_f64_bits(env, rd32(ip), &bits) || sp >= 2) return 0;
            st[sp++] = (uint8_t)target;
        } else if (op == OP_MUL || op == OP_ADD || op == OP_SUB) {
            if (sp < 2) return 0;
            uint8_t b = st[--sp];
            uint8_t a = st[sp - 1];
            if (!v22_is_fp(a) || !v22_is_fp(b)) return 0;
            st[sp - 1] = (uint8_t)target;
        } else if (op == OP_NEG) {
            if (sp < 1 || !v22_is_fp(st[sp - 1])) return 0;
            st[sp - 1] = (uint8_t)target;
        } else if (op == OP_CALL) {
            uint32_t nidx = rd32(ip);
            uint32_t argc2 = (ob >= 8) ? rd32(ip + 4) : 0;
            if (depth >= 3 || argc2 == 0 || argc2 > 8 || sp < (int)argc2) return 0;
            int fi2 = v22_find_func_by_name(env, nidx);
            if (fi2 < 0) return 0;
            uint8_t sub[8];
            for (uint32_t k = 0; k < argc2; k++) sub[k] = st[sp - (int)argc2 + (int)k];
            uint8_t rt2 = 0;
            if (!v22_leaf_body_type(env, fi2, (int)argc2, sub, &rt2, depth + 1)) return 0;
            sp -= (int)argc2;
            if (sp >= 2) return 0;
            st[sp++] = rt2;
        } else {
            return 0;
        }
        pc += 1 + ob;
    }
    return 0;
}

static int v22_leaf_ret_type(const V22LoopEnv *env, uint32_t name_idx, int argc,
                             const uint8_t *arg_types, uint8_t *out_ret) {
    int fi = v22_find_func_by_name(env, name_idx);
    if (fi < 0) {
        /* v22.4: unary float builtins inside numeric loops */
        if (argc == 1 && v22_is_fp(arg_types[0]) && v22_builtin_unary_kind(env, name_idx) > 0) {
            *out_ret = (uint8_t)((env->math_mode == MATH_FLOAT32) ? VT_F32 : VT_F64);
            return 1;
        }
        return 0;
    }
    return v22_leaf_body_type(env, fi, argc, arg_types, out_ret, 0);
}

/* ------------------------------------------------------------------ */
/* abstract interpretation                                             */
/* ------------------------------------------------------------------ */

typedef struct V22AbsCtx {
    V22Info *A;
    const V22LoopEnv *env;
    uint8_t written_slot[V22_MAX_SLOTS];
    int want[V22_MAX_SLOTS];
} V22AbsCtx;

static int v22_push(V22State *s, uint8_t type, uint8_t is_param, int16_t src) {
    if (s->sp >= V22_MAX_DEPTH) return 0;
    s->st[s->sp].type = type;
    s->st[s->sp].is_param = is_param;
    s->st[s->sp].src = src;
    s->sp++;
    return 1;
}

static V22Item v22_pop(V22State *s) {
    V22Item it = { VT_BOT, 0, -1 };
    if (s->sp > 0) it = s->st[--s->sp];
    return it;
}

static void v22_set_want(V22AbsCtx *c, V22Item it, int bits) {
    if (it.is_param && it.src >= 0 && it.src < V22_MAX_SLOTS) c->want[it.src] |= bits;
}

/* Try to resolve a stack item in the concrete verification pass. */
static int v22_concrete_op(const V22AbsCtx *c, V22Item a, V22Item b, int op, V22Item *out) {
    (void)c;
    int ta = a.type, tb = b.type;
    if (ta == VT_BOT || tb == VT_BOT) return 0;
    if (op == OP_ADD || op == OP_SUB || op == OP_MUL) {
        if (ta == VT_INT && tb == VT_INT) { out->type = VT_INT; return 1; }
        if (v22_is_fp(ta) && v22_is_fp(tb)) { out->type = c->A->f32_mode ? VT_F32 : VT_F64; return 1; }
        if (ta == VT_INT && v22_is_fp(tb)) { out->type = c->A->f32_mode ? VT_F32 : VT_F64; return 1; }
        if (v22_is_fp(ta) && tb == VT_INT) { out->type = c->A->f32_mode ? VT_F32 : VT_F64; return 1; }
        return 0;
    }
    if (op == OP_DIV) {
        if (ta == VT_ARR || tb == VT_ARR) return 0;
        out->type = c->A->f32_mode ? VT_F32 : VT_F64;
        return 1;
    }
    if (op == OP_BITAND || op == OP_BITOR || op == OP_BITXOR) {
        if (ta == VT_INT && tb == VT_INT) { out->type = VT_INT; return 1; }
        return 0;
    }
    if (v22_is_cmp_op(op)) {
        if (ta == VT_INT && tb == VT_INT) { out->type = VT_INT; return 1; }
        if (v22_is_fp(ta) && v22_is_fp(tb)) { out->type = VT_INT; return 1; }
        return 0;
    }
    if (op == OP_AND || op == OP_OR) {
        if (ta == VT_ARR || tb == VT_ARR) return 0;
        if ((ta == VT_INT || v22_is_fp(ta)) && (tb == VT_INT || v22_is_fp(tb))) {
            out->type = VT_INT;
            return 1;
        }
        return 0;
    }
    return 0;
}

/* Transfer one instruction. phase 0 = symbolic inference, phase 1 = concrete.
 * Returns 0 on unsupported/ill-typed. For phase 1, records per-insn data. */
static int v22_transfer(V22AbsCtx *c, V22Insn *in, const V22State *state, V22State *out, int phase) {
    V22Info *A = c->A;
    memcpy(out, state, sizeof(*out));
    int D = state->sp;
    if (phase == 1) {
        in->depth = (int8_t)D;
        for (int k = 0; k < V22_MAX_DEPTH; k++) {
            in->st_type[k] = (int8_t)(k < D ? state->st[k].type : VT_BOT);
            in->st_src[k] = (int16_t)(k < D ? state->st[k].src : -1);
        }
        in->res_type = -1;
        in->res_src = -1;
    }
    switch (in->op) {
        case OP_NOP: case OP_MATH_MODE:
            break;
        case OP_PUSH_I64:
            if (!v22_push(out, VT_INT, 0, -1)) return 0;
            break;
        case OP_PUSH_F64:
            if (!v22_push(out, A->f32_mode ? VT_F32 : VT_F64, 0, -1)) return 0;
            break;
        case OP_LOAD_LOCAL: {
            uint32_t s = in->a;
            uint8_t t = state->local[s];
            uint8_t isp = 0;
            if (phase == 1) {
                if (t == VT_BOT) return 0;
            } else if (t == VT_BOT) {
                if (!c->written_slot[s]) isp = 1;
            }
            if (!v22_push(out, t, isp, (int16_t)s)) return 0;
            break;
        }
        case OP_STORE_LOCAL: {
            if (D < 1) return 0;
            V22Item v = v22_pop(out);
            uint32_t s = in->a;
            if (v.type == VT_ARR) return 0;
            if (v.type == VT_BOT && v.is_param) return 0;
            if (phase == 1) {
                if (v.type == VT_BOT) return 0;
                if (out->local[s] == VT_BOT) return 0;
                if (out->local[s] != (uint8_t)v.type) {
                    if (!(v22_is_fp(out->local[s]) && v22_is_fp(v.type))) return 0;
                }
                break;
            }
            if (v.type != VT_BOT) {
                uint8_t cur = out->local[s];
                if (cur == VT_BOT) out->local[s] = v.type;
                else if (cur != v.type) {
                    if (v22_is_fp(cur) && v22_is_fp(v.type)) out->local[s] = A->f32_mode ? VT_F32 : VT_F64;
                    else return 0;
                }
            }
            break;
        }
        case OP_POP:
            if (D < 1) return 0;
            out->sp--;
            break;
        case OP_DUP:
            if (D < 1) return 0;
            out->st[out->sp] = out->st[out->sp - 1];
            out->sp++;
            break;
        case OP_SWAP: {
            if (D < 2) return 0;
            V22Item t = out->st[out->sp - 1];
            out->st[out->sp - 1] = out->st[out->sp - 2];
            out->st[out->sp - 2] = t;
            break;
        }
        case OP_ADD: case OP_SUB: case OP_MUL: {
            if (D < 2) return 0;
            V22Item b = v22_pop(out), a = v22_pop(out);
            int ra = a.type, rb = b.type;
            int fp_res = A->f32_mode ? VT_F32 : VT_F64;
            int res = VT_BOT;
            if (ra == VT_ARR || rb == VT_ARR) return 0;
            if (phase == 1) {
                V22Item r;
                if (!v22_concrete_op(c, a, b, in->op, &r)) return 0;
                res = r.type;
            } else if (a.is_param && ra == VT_BOT) {
                if (rb == VT_INT) { v22_set_want(c, a, WANT_INT); res = VT_INT; }
                else if (v22_is_fp(rb)) { v22_set_want(c, a, WANT_FP); res = fp_res; }
                else if (rb == VT_BOT && !b.is_param) res = VT_BOT;
                else if (rb == VT_BOT && b.is_param) res = VT_BOT;
                else return 0;
            } else if (b.is_param && rb == VT_BOT) {
                if (ra == VT_INT) { v22_set_want(c, b, WANT_INT); res = VT_INT; }
                else if (v22_is_fp(ra)) { v22_set_want(c, b, WANT_FP); res = fp_res; }
                else if (ra == VT_BOT && !a.is_param) res = VT_BOT;
                else return 0;
            } else if (ra == VT_INT && rb == VT_INT) {
                res = VT_INT;
            } else if ((v22_is_fp(ra) || ra == VT_INT || (ra == VT_BOT && !a.is_param)) &&
                       (v22_is_fp(rb) || rb == VT_INT || (rb == VT_BOT && !b.is_param))) {
                if ((ra == VT_INT && rb == VT_INT)) res = VT_INT;
                else if (ra == VT_BOT && !a.is_param && rb == VT_BOT && !b.is_param) res = VT_BOT;
                else if (ra == VT_BOT && !a.is_param) res = (rb == VT_INT) ? VT_INT : fp_res;
                else if (rb == VT_BOT && !b.is_param) res = (ra == VT_INT) ? VT_INT : fp_res;
                else res = fp_res;
            } else {
                return 0;
            }
            if (res == VT_BOT && phase == 1) return 0;
            if (!v22_push(out, (uint8_t)res, 0, -1)) return 0;
            break;
        }
        case OP_DIV: {
            if (D < 2) return 0;
            V22Item b = v22_pop(out), a = v22_pop(out);
            if (a.type == VT_ARR || b.type == VT_ARR) return 0;
            if (phase == 1) {
                if (a.type == VT_BOT || b.type == VT_BOT) return 0;
            } else {
                v22_set_want(c, a, WANT_FP);
                v22_set_want(c, b, WANT_FP);
            }
            if (!v22_push(out, (uint8_t)(A->f32_mode ? VT_F32 : VT_F64), 0, -1)) return 0;
            break;
        }
        case OP_NEG: {
            if (D < 1) return 0;
            V22Item a = v22_pop(out);
            if (a.type == VT_ARR) return 0;
            int res;
            if (phase == 1) {
                if (a.type == VT_BOT) return 0;
                res = (a.type == VT_INT) ? VT_INT : (A->f32_mode ? VT_F32 : VT_F64);
            } else if (a.is_param && a.type == VT_BOT) {
                v22_set_want(c, a, WANT_FP);
                res = A->f32_mode ? VT_F32 : VT_F64;
            } else if (a.type == VT_INT) {
                res = VT_INT;
            } else {
                res = A->f32_mode ? VT_F32 : VT_F64;
            }
            if (!v22_push(out, (uint8_t)res, 0, -1)) return 0;
            break;
        }
        case OP_BITAND: case OP_BITOR: case OP_BITXOR: {
            if (D < 2) return 0;
            V22Item b = v22_pop(out), a = v22_pop(out);
            if (phase == 1) {
                if (a.type != VT_INT || b.type != VT_INT) return 0;
            } else {
                if (a.type == VT_ARR || b.type == VT_ARR) return 0;
                if (a.is_param) v22_set_want(c, a, WANT_INT);
                if (b.is_param) v22_set_want(c, b, WANT_INT);
                if (a.type != VT_INT && a.type != VT_BOT) return 0;
                if (b.type != VT_INT && b.type != VT_BOT) return 0;
            }
            if (!v22_push(out, VT_INT, 0, -1)) return 0;
            break;
        }
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
            if (D < 2) return 0;
            V22Item b = v22_pop(out), a = v22_pop(out);
            if (phase == 1) {
                V22Item r;
                if (!v22_concrete_op(c, a, b, in->op, &r)) return 0;
            } else {
                if (a.type == VT_ARR || b.type == VT_ARR) return 0;
                if (a.is_param && a.type == VT_BOT) {
                    if (b.type == VT_INT) v22_set_want(c, a, WANT_INT);
                    else if (v22_is_fp(b.type)) v22_set_want(c, a, WANT_FP);
                }
                if (b.is_param && b.type == VT_BOT) {
                    if (a.type == VT_INT) v22_set_want(c, b, WANT_INT);
                    else if (v22_is_fp(a.type)) v22_set_want(c, b, WANT_FP);
                }
                int ca = a.type, cb = b.type;
                if (ca != VT_BOT && cb != VT_BOT) {
                    if (!((ca == VT_INT && cb == VT_INT) || (v22_is_fp(ca) && v22_is_fp(cb))))
                        return 0;
                }
            }
            if (!v22_push(out, VT_INT, 0, -1)) return 0;
            break;
        }
        case OP_AND: case OP_OR: {
            if (D < 2) return 0;
            V22Item b = v22_pop(out), a = v22_pop(out);
            if (phase == 1) {
                if (a.type == VT_BOT || b.type == VT_BOT) return 0;
                if (a.type == VT_ARR || b.type == VT_ARR) return 0;
            } else {
                if (a.type == VT_ARR || b.type == VT_ARR) return 0;
                if (a.is_param && a.type == VT_BOT) {
                    if (b.type == VT_INT) v22_set_want(c, a, WANT_INT);
                    else if (v22_is_fp(b.type) || b.is_param) v22_set_want(c, a, WANT_FP);
                    else if (b.type == VT_BOT && !b.is_param) v22_set_want(c, a, WANT_FP);
                }
                if (b.is_param && b.type == VT_BOT) {
                    if (a.type == VT_INT) v22_set_want(c, b, WANT_INT);
                    else if (v22_is_fp(a.type) || a.is_param) v22_set_want(c, b, WANT_FP);
                    else if (a.type == VT_BOT && !a.is_param) v22_set_want(c, b, WANT_FP);
                }
            }
            if (!v22_push(out, VT_INT, 0, -1)) return 0;
            break;
        }
        case OP_NOT: {
            if (D < 1) return 0;
            V22Item a = v22_pop(out);
            if (phase == 1) {
                if (a.type == VT_BOT || a.type == VT_ARR) return 0;
            } else {
                if (a.type == VT_ARR) return 0;
                if (a.is_param && a.type == VT_BOT) v22_set_want(c, a, WANT_FP);
            }
            if (!v22_push(out, VT_INT, 0, -1)) return 0;
            break;
        }
        case OP_LOAD_INDEX: {
            if (D < 2) return 0;
            V22Item idx = v22_pop(out), arr = v22_pop(out);
            if (phase == 1) {
                if (arr.type != VT_ARR || idx.type != VT_INT) return 0;
            } else {
                if (arr.is_param && arr.type == VT_BOT) v22_set_want(c, arr, WANT_ARR);
                else if (arr.type != VT_ARR && arr.type != VT_BOT) return 0;
                if (idx.is_param && idx.type == VT_BOT) v22_set_want(c, idx, WANT_INT);
                else if (idx.type != VT_INT && idx.type != VT_BOT) return 0;
            }
            if (!v22_push(out, VT_F64, 0, -1)) return 0;
            break;
        }
        case OP_STORE_INDEX: {
            if (D < 3) return 0;
            V22Item val = v22_pop(out), idx = v22_pop(out), arr = v22_pop(out);
            if (phase == 1) {
                if (arr.type != VT_ARR || idx.type != VT_INT) return 0;
                if (!(val.type == VT_INT || v22_is_fp(val.type))) return 0;
            } else {
                if (arr.is_param && arr.type == VT_BOT) v22_set_want(c, arr, WANT_ARR);
                else if (arr.type != VT_ARR && arr.type != VT_BOT) return 0;
                if (idx.is_param && idx.type == VT_BOT) v22_set_want(c, idx, WANT_INT);
                else if (idx.type != VT_INT && idx.type != VT_BOT) return 0;
                if (val.is_param && val.type == VT_BOT) v22_set_want(c, val, WANT_FP);
                else if (val.type == VT_ARR) return 0;
            }
            break;
        }
        case OP_JMP:
            break;
        case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
            if (D < 1) return 0;
            V22Item cond = v22_pop(out);
            if (phase == 1) {
                if (cond.type == VT_BOT || cond.type == VT_ARR) return 0;
            } else {
                if (cond.type == VT_ARR) return 0;
                if (cond.is_param && cond.type == VT_BOT) v22_set_want(c, cond, WANT_FP);
            }
            break;
        }
        case OP_CALL: {
            int argc = (int)in->b;
            if (argc <= 0 || argc > 8 || D < argc) return 0;
            uint8_t at[8];
            int base = D - argc;
            uint8_t target = A->f32_mode ? VT_F32 : VT_F64;
            for (int k = 0; k < argc; k++) {
                V22Item it = out->st[base + k];
                if (it.type == VT_BOT) {
                    if (it.is_param) v22_set_want(c, it, WANT_FP);
                    at[k] = target;
                } else if (v22_is_fp(it.type)) {
                    at[k] = it.type;
                } else {
                    return 0;
                }
            }
            uint8_t rt = 0;
            if (!v22_leaf_ret_type(c->env, in->a, argc, at, &rt)) return 0;
            out->sp = (uint8_t)base;
            if (!v22_push(out, rt, 0, -1)) return 0;
            break;
        }
        default:
            return 0;
    }
    if (out->sp > V22_MAX_DEPTH) return 0;
    if (phase == 1) {
        if (in->op != OP_NOP && in->op != OP_MATH_MODE && out->sp > 0 &&
            (in->op == OP_PUSH_I64 || in->op == OP_PUSH_F64 || in->op == OP_LOAD_LOCAL ||
             in->op == OP_ADD || in->op == OP_SUB || in->op == OP_MUL || in->op == OP_DIV ||
             in->op == OP_NEG || in->op == OP_BITAND || in->op == OP_BITOR || in->op == OP_BITXOR ||
             v22_is_cmp_op(in->op) || in->op == OP_AND || in->op == OP_OR || in->op == OP_NOT ||
             in->op == OP_LOAD_INDEX || in->op == OP_DUP || in->op == OP_CALL)) {
            in->res_type = (int8_t)out->st[out->sp - 1].type;
            in->res_src = out->st[out->sp - 1].src;
        }
    }
    return 1;
}

static int v22_join_item(V22Item *dst, const V22Item *src, int *changed) {
    if (src->type == VT_BOT) {
        if (dst->type == VT_BOT) {
            if (src->is_param && dst->is_param) {
                if (src->src != dst->src) return 0;
            } else if (src->is_param != dst->is_param) {
                return 0;
            }
        }
        return 1;
    }
    if (dst->type == VT_BOT) {
        if (dst->is_param) return 0;
        *dst = *src;
        *changed = 1;
        return 1;
    }
    if (dst->type == src->type) {
        if (dst->src != src->src) { dst->src = -1; *changed = 1; }
        return 1;
    }
    if (v22_is_fp(dst->type) && v22_is_fp(src->type)) {
        /* ANY(double) + F64 -> F64; F32 mixed with double only in same mode */
        uint8_t nt = (dst->type == VT_ANY) ? src->type : dst->type;
        if (nt != dst->type) { dst->type = nt; *changed = 1; }
        dst->src = -1;
        return 1;
    }
    return 0;
}

static int v22_merge(V22State *dst, const V22State *src, int *changed) {
    if (!dst->valid) {
        *dst = *src;
        dst->valid = 1;
        *changed = 1;
        return 1;
    }
    if (dst->sp != src->sp) return 0;
    for (int s = 0; s < V22_MAX_SLOTS; s++) {
        uint8_t a = dst->local[s], b = src->local[s];
        if (b == VT_BOT) continue;
        if (a == VT_BOT) { dst->local[s] = b; *changed = 1; continue; }
        if (a == b) continue;
        if (v22_is_fp(a) && v22_is_fp(b)) continue;
        return 0;
    }
    for (int k = 0; k < src->sp; k++) {
        if (!v22_join_item(&dst->st[k], &src->st[k], changed)) return 0;
    }
    return 1;
}

/* Successor list for CFG propagation (internal only). */
static int v22_succ(const V22Info *A, int i, int out[2], int *exit_count) {
    const V22Insn *in = &A->insns[i];
    int n = 0;
    *exit_count = 0;
    if (in->op == OP_JMP) {
        if (in->target_idx >= 0) out[n++] = in->target_idx;
        else (*exit_count)++;
        return n;
    }
    if (in->op == OP_JMP_IF_FALSE || in->op == OP_JMP_IF_TRUE) {
        if (in->target_idx >= 0) out[n++] = in->target_idx;
        else (*exit_count)++;
        if (i + 1 < A->ninsns) out[n++] = i + 1;
        else (*exit_count)++;
        return n;
    }
    if (i + 1 < A->ninsns) out[n++] = i + 1;
    else *exit_count = 1;
    return n;
}

/* Run the abstract worklist. phase 0 fills want/local types; phase 1 fills
 * per-insn stack metadata. Returns 0 on failure. */
static int v22_solve(V22AbsCtx *c, int phase) {
    V22Info *A = c->A;
    int n = A->ninsns;
    V22State *states = (V22State *)xcalloc((size_t)n, sizeof(V22State));
    int *queue = (int *)xmalloc((size_t)n * 8 * sizeof(int));
    int qhead = 0, qtail = 0;
    V22State init;
    memset(&init, 0, sizeof(init));
    init.valid = 1;
    for (int s = 0; s < V22_MAX_SLOTS; s++) {
        if (phase == 1) {
            if (c->written_slot[s]) init.local[s] = (uint8_t)A->slot_type[s];
            else if (A->slot_type[s] != VT_BOT) init.local[s] = (uint8_t)A->slot_type[s];
            else init.local[s] = VT_BOT;
        } else {
            init.local[s] = VT_BOT;
        }
    }
    states[0] = init;
    queue[qtail++] = 0;
    int steps = 0;
    while (qhead < qtail) {
        if (++steps > 20000) { free(states); free(queue); return 0; }
        int i = queue[qhead++];
        V22State in_state = states[i];
        V22State out;
        memset(&out, 0, sizeof(out));
        if (!v22_transfer(c, &A->insns[i], &in_state, &out, phase)) {
            free(states); free(queue); return 0;
        }
        if (phase == 1) {
            if (out.sp > A->max_depth) A->max_depth = out.sp;
        }
        int succ[2], exits = 0;
        int ns = v22_succ(A, i, succ, &exits);
        if (exits > 0 && out.sp != 0) { free(states); free(queue); return 0; }
        for (int k = 0; k < ns; k++) {
            int ch = 0;
            if (!v22_merge(&states[succ[k]], &out, &ch)) { free(states); free(queue); return 0; }
            if (ch) {
                if (qtail >= n * 8) { free(states); free(queue); return 0; }
                queue[qtail++] = succ[k];
            }
        }
    }
    /* verify every reachable insn got a valid state */
    for (int i = 0; i < n; i++) {
        if (!states[i].valid) { free(states); free(queue); return 0; }
    }
    if (phase == 0) {
        /* Header state after convergence carries the fixed type of every
         * loop-written local (join of entry BOT and backedges). */
        for (int s = 0; s < V22_MAX_SLOTS; s++) {
            if (!c->written_slot[s]) continue;
            uint8_t t = states[0].local[s];
            if (t == VT_BOT || t == VT_ANY || t == VT_ARR) {
                free(states); free(queue); return 0;
            }
            A->slot_type[s] = t;
        }
    }
    free(states);
    free(queue);
    return 1;
}

static int v22_analyze(const V22LoopEnv *env, uint32_t start, uint32_t end, V22Info *A, char **err) {
    memset(A, 0, sizeof(*A));
    if (!v22_decode(env, start, end, A, err)) return 0;
    V22AbsCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.A = A;
    ctx.env = env;
    for (int i = 0; i < A->ninsns; i++) {
        const V22Insn *in = &A->insns[i];
        if (in->op == OP_STORE_LOCAL && in->a < V22_MAX_SLOTS) ctx.written_slot[in->a] = 1;
    }
    /* symbolic inference */
    if (!v22_solve(&ctx, 0)) return 0;
    /* resolve local types */
    int used_slot[V22_MAX_SLOTS]; memset(used_slot, 0, sizeof(used_slot));
    for (int i = 0; i < A->ninsns; i++) {
        const V22Insn *in = &A->insns[i];
        if ((in->op == OP_LOAD_LOCAL || in->op == OP_STORE_LOCAL) && in->a < V22_MAX_SLOTS)
            used_slot[in->a] = 1;
    }
    int n_int = 0, n_fp = 0, n_arr = 0;
    int max_slot = -1;
    for (int s = 0; s < V22_MAX_SLOTS; s++) {
        if (!used_slot[s]) { A->slot_type[s] = VT_BOT; continue; }
        int type = A->slot_type[s];
        if (!ctx.written_slot[s]) {
            int w = ctx.want[s];
            if (w == WANT_INT) type = VT_INT;
            else if (w == WANT_FP) type = VT_ANY;
            else if (w == WANT_ARR) type = VT_ARR;
            else return 0;
            A->slot_type[s] = type;
        }
        if (type == VT_BOT) return 0;
        if (type == VT_ARR) n_arr++;
        else if (type == VT_INT) n_int++;
        else n_fp++;
        if (s > max_slot) max_slot = s;
    }
    if (n_int > 4 || n_fp > 8 || n_arr > 3) return 0;
    A->max_slot_used = max_slot;
    A->nslots = 0;
    int i_ord = 0, fp_ord = 0, arr_ord = 0;
    for (int s = 0; s < V22_MAX_SLOTS; s++) {
        if (!used_slot[s]) continue;
        V22Local *L = &A->slots[s];
        memset(L, 0, sizeof(*L));
        L->type = (uint8_t)A->slot_type[s];
        L->used = 1;
        L->written = ctx.written_slot[s];
        if (L->type == VT_INT) L->reg = (int8_t)i_ord++;
        else if (L->type == VT_ARR) L->reg = (int8_t)arr_ord++;
        else L->reg = (int8_t)fp_ord++;
        A->nslots++;
    }
    /* concrete verification pass */
    A->max_depth = 0;
    {
        V22AbsCtx c2 = ctx;
        for (int s = 0; s < V22_MAX_SLOTS; s++) c2.want[s] = 0;
        if (!v22_solve(&c2, 1)) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* BCE prepass                                                         */
/* ------------------------------------------------------------------ */

static void v22_bce_prepass(V22Info *A) {
    A->bce_ok = 0;
    /* only straight-line loop bodies (no internal control flow besides backedge) */
    for (int i = 0; i < A->ninsns; i++) {
        const V22Insn *in = &A->insns[i];
        if (!v22_is_jump(in->op)) continue;
        if (i == A->ninsns - 1) continue; /* backedge */
        if (in->target_idx >= 0) return;
    }
    /* find `i = i + 1` (unique store to i) */
    int ind = -1;
    for (int i = 0; i + 3 < A->ninsns; i++) {
        const V22Insn *a = &A->insns[i], *b = &A->insns[i + 1], *c = &A->insns[i + 2], *d = &A->insns[i + 3];
        int s = -1;
        if (a->op == OP_LOAD_LOCAL && b->op == OP_PUSH_I64 && b->imm == 1 && c->op == OP_ADD && d->op == OP_STORE_LOCAL)
            s = (int)d->a;
        else if (a->op == OP_PUSH_I64 && a->imm == 1 && b->op == OP_LOAD_LOCAL && c->op == OP_ADD && d->op == OP_STORE_LOCAL)
            s = (int)d->a;
        if (s < 0) continue;
        if (a->op == OP_LOAD_LOCAL && (int)a->a != s) continue;
        if (b->op == OP_LOAD_LOCAL && (int)b->a != s) continue;
        if (A->slot_type[s] != VT_INT) continue;
        int stores = 0;
        for (int k = 0; k < A->ninsns; k++)
            if (A->insns[k].op == OP_STORE_LOCAL && (int)A->insns[k].a == s) stores++;
        if (stores != 1) continue;
        if (ind >= 0 && ind != s) return;
        ind = s;
    }
    if (ind < 0) return;
    /* find bound local from exit condition `i < n` (or `n > i`) at a jmp_if exit */
    int bound = -1;
    for (int j = 1; j < A->ninsns; j++) {
        const V22Insn *jm = &A->insns[j];
        if (jm->op != OP_JMP_IF_FALSE && jm->op != OP_JMP_IF_TRUE) continue;
        if (jm->exit_idx < 0) continue;
        const V22Insn *cmp = &A->insns[j - 1];
        if (!v22_is_cmp_op(cmp->op)) continue;
        int D = cmp->depth;
        if (D < 2) continue;
        int src_a = cmp->st_src[D - 2], src_b = cmp->st_src[D - 1];
        int ok = 0, bslot = -1;
        if (jm->op == OP_JMP_IF_FALSE) {
            if (cmp->op == OP_LT && src_a == ind) { ok = 1; bslot = src_b; }
            if (cmp->op == OP_GE && src_b == ind) { ok = 1; bslot = src_a; }
        } else {
            if (cmp->op == OP_GE && src_a == ind) { ok = 1; bslot = src_b; }
            if (cmp->op == OP_LT && src_b == ind) { ok = 1; bslot = src_a; }
        }
        if (!ok || bslot < 0) continue;
        if (A->slot_type[bslot] != VT_INT) continue;
        if (A->slots[bslot].written) continue;
        bound = bslot;
        break;
    }
    if (bound < 0) return;
    int arrays[3]; int na = 0;
    int saw_access = 0;
    for (int i = 0; i < A->ninsns; i++) {
        const V22Insn *in = &A->insns[i];
        if (in->op != OP_LOAD_INDEX && in->op != OP_STORE_INDEX) continue;
        int D = in->depth;
        int arr_src = -1, idx_src = -1;
        if (in->op == OP_LOAD_INDEX) { arr_src = in->st_src[D - 2]; idx_src = in->st_src[D - 1]; }
        else { arr_src = in->st_src[D - 3]; idx_src = in->st_src[D - 2]; }
        if (arr_src < 0 || A->slot_type[arr_src] != VT_ARR) return;
        if (idx_src != ind) return;
        saw_access = 1;
        int seen = 0;
        for (int k = 0; k < na; k++) if (arrays[k] == arr_src) seen = 1;
        if (!seen) {
            if (na >= 3) return;
            arrays[na++] = arr_src;
        }
    }
    if (!saw_access) return;
    A->bce_ok = 1;
    A->bce_ind_slot = ind;
    A->bce_bound_slot = bound;
    A->bce_narrays = na;
    for (int k = 0; k < na; k++) A->bce_arrays[k] = arrays[k];
}

/* ------------------------------------------------------------------ */
/* codegen helpers                                                     */
/* ------------------------------------------------------------------ */

#define OFF_VM_FRAMES   ((int32_t)offsetof(Vm, frames))
#define OFF_VM_NFRAMES  ((int32_t)offsetof(Vm, nframes))
#define OFF_VM_STACK    ((int32_t)offsetof(Vm, stack))
#define OFF_VM_SP       ((int32_t)offsetof(Vm, sp))
#define OFF_VM_STACKCAP ((int32_t)offsetof(Vm, stack_cap))
#define OFF_VM_PC       ((int32_t)offsetof(Vm, pc))
#define OFF_FRAME_LOC   ((int32_t)offsetof(Frame, locals))
#define OFF_FRAME_NLOC  ((int32_t)offsetof(Frame, nlocals))
#define FRAME_SIZE      ((int64_t)sizeof(Frame))
#define VSIZE           ((int32_t)sizeof(Value))
#define VTAG_OFF        ((int32_t)offsetof(Value, tag))
#define VDATA_OFF       ((int32_t)offsetof(Value, u))
#define ARR_DATA_OFF    ((int32_t)offsetof(ArrayVal, data))
#define ARR_LEN_OFF     ((int32_t)offsetof(ArrayVal, len))

typedef struct V22ColdFix {
    int lbl;
    int kind;
    int slot;
    int other;
    int deopt_idx;
} V22ColdFix;
#define V22_MAX_COLD 64

typedef struct V22Cg {
    X64Buf *b;
    V22Info *A;
    const V22LoopEnv *env;
    V22ColdFix cold[V22_MAX_COLD];
    int ncold;
    int reg_vm, reg_loc, reg_st;
    int tier, vex, fma_ok;
    int frame_bytes;
    int pool_off[32];
    int const_pool[32];
    int nconsts;
    int loop_start;
    int fail_lbl;
    int *deopt_lbl;
    int *ins_lbl;
    int exit_lbl[V22_MAX_EXITS];
    int *skip;
    int *pool_slot;
    int stk3;
    int arr_cached;
    int tmp32_off; /* spare 32-byte stack temp for 256-bit spills */
} V22Cg;

static int v22_stk_gpr(V22Cg *cg, int d) {
    if (d == 0) return X64_RAX;
    if (d == 1) return X64_RCX;
    if (d == 2) return X64_RDX;
    return cg->stk3;
}
static int v22_stk_xmm(int d) { return X64_XMM0 + d; }

static int v22_local_gpr(const V22Info *A, int slot) {
    static const int regs[4] = { X64_RBP, X64_RSI, X64_RDI, X64_R15 };
    int ord = A->slots[slot].reg;
    return (ord >= 0 && ord < 4) ? regs[ord] : X64_RAX;
}
static int v22_local_xmm(const V22Info *A, int slot) { return X64_XMM8 + A->slots[slot].reg; }
static int v22_local_arr(const V22Info *A, int slot) { return X64_R8 + A->slots[slot].reg; }

static void v22_leave(V22Cg *cg, int target) {
    X64Buf *b = cg->b;
    for (int r = 6; r <= 15; r++) x64_movdqu_load(b, r, X64_RSP, (r - 6) * 16);
    x64_add_ri(b, X64_RSP, cg->frame_bytes);
    x64_pop(b, cg->stk3);
    x64_pop(b, X64_R15);
    x64_pop(b, X64_R12);
    x64_pop(b, X64_RDI);
    x64_pop(b, X64_RSI);
    x64_pop(b, X64_RBP);
    x64_jmp(b, target);
}

static void v22_sync_sp(V22Cg *cg) {
    X64Buf *b = cg->b;
    x64_mov_rr(b, X64_RDX, cg->reg_st);
    x64_mov_rm(b, X64_RCX, cg->reg_vm, OFF_VM_STACK);
    x64_sub_rr(b, X64_RDX, X64_RCX);
    x64_shr_ri(b, X64_RDX, 3);
    x64_mov_ri32(b, X64_RCX, (int32_t)0xAAAAAAABu);
    x64_imul_rr(b, X64_RDX, X64_RCX);
    x64_shr_ri(b, X64_RDX, 33);
    x64_mov_mr32(b, cg->reg_vm, OFF_VM_SP, X64_RDX);
}

static void v22_copy_xmm(V22Cg *cg, int dst, int src) {
    if (dst == src) return;
    if (cg->vex) x64_vmovsd_xx(cg->b, dst, src);
    else x64_movsd_xx(cg->b, dst, src);
}

static void v22_fp_to(V22Cg *cg, int dst, int depth, int type, int want_f32) {
    X64Buf *b = cg->b;
    if (type == VT_INT) {
        int g = v22_stk_gpr(cg, depth);
        if (cg->vex) {
            x64_vcvtsi2sd(b, dst, dst, g);
            if (want_f32) x64_vcvtsd2ss(b, dst, dst, dst);
        } else {
            x64_cvtsi2sd(b, dst, g);
            if (want_f32) x64_cvtsd2ss(b, dst, dst);
        }
        return;
    }
    int s = v22_stk_xmm(depth);
    if (type == VT_F32) {
        if (want_f32) {
            if (cg->vex) x64_vmovss_xx(b, dst, s);
            else x64_movss_xx(b, dst, s);
        } else {
            if (cg->vex) x64_vcvtss2sd(b, dst, dst, s);
            else x64_cvtss2sd(b, dst, s);
        }
    } else {
        if (want_f32) {
            if (cg->vex) x64_vcvtsd2ss(b, dst, dst, s);
            else {
                if (dst != s) x64_movsd_xx(b, dst, s);
                x64_cvtsd2ss(b, dst, dst);
            }
        } else {
            v22_copy_xmm(cg, dst, s);
        }
    }
}

static void v22_truthy(V22Cg *cg, int depth, int type, int dst_gpr) {
    X64Buf *b = cg->b;
    if (type == VT_INT) {
        if (dst_gpr != v22_stk_gpr(cg, depth)) x64_mov_rr(b, dst_gpr, v22_stk_gpr(cg, depth));
        x64_test_rr(b, dst_gpr, dst_gpr);
        x64_setcc_r8(b, X64_CC_NE, dst_gpr);
        x64_movzx_r64_r8(b, dst_gpr, dst_gpr);
    } else {
        int sx = v22_stk_xmm(depth);
        if (cg->vex) {
            x64_vxorps(b, X64_XMM6, X64_XMM6, X64_XMM6);
            if (type == VT_F32) x64_vucomiss(b, sx, X64_XMM6);
            else x64_vucomisd(b, sx, X64_XMM6);
        } else {
            x64_xorps(b, X64_XMM6, X64_XMM6);
            if (type == VT_F32) x64_ucomiss(b, sx, X64_XMM6);
            else x64_ucomisd(b, sx, X64_XMM6);
        }
        x64_setcc_r8(b, X64_CC_NE, dst_gpr);
        x64_setcc_r8(b, X64_CC_P, X64_R11);
        x64_movzx_r64_r8(b, dst_gpr, dst_gpr);
        x64_movzx_r64_r8(b, X64_R11, X64_R11);
        x64_or_rr(b, dst_gpr, X64_R11);
    }
}

static int v22_cc_for_cmp(int op) {
    switch (op) {
        case OP_EQ: return X64_CC_E;
        case OP_NE: return X64_CC_NE;
        case OP_LT: return X64_CC_L;
        case OP_LE: return X64_CC_LE;
        case OP_GT: return X64_CC_G;
        default: return X64_CC_GE;
    }
}
static int v22_invert_cc(int cc) {
    switch (cc) {
        case X64_CC_E: return X64_CC_NE;
        case X64_CC_NE: return X64_CC_E;
        case X64_CC_L: return X64_CC_GE;
        case X64_CC_GE: return X64_CC_L;
        case X64_CC_LE: return X64_CC_G;
        case X64_CC_G: return X64_CC_LE;
        case X64_CC_B: return X64_CC_AE;
        case X64_CC_AE: return X64_CC_B;
        case X64_CC_BE: return X64_CC_A;
        case X64_CC_A: return X64_CC_BE;
        default: return cc;
    }
}

static void v22_cmp_branch(V22Cg *cg, const V22Insn *in, int when_true, int target) {
    X64Buf *b = cg->b;
    int D = in->depth;
    int ta = in->st_type[D - 2], tb = in->st_type[D - 1];
    if (ta == VT_INT && tb == VT_INT) {
        int cc = v22_cc_for_cmp(in->op);
        if (!when_true) cc = v22_invert_cc(cc);
        x64_cmp_rr(b, v22_stk_gpr(cg, D - 2), v22_stk_gpr(cg, D - 1));
        x64_jcc(b, cc, target);
        return;
    }
    v22_fp_to(cg, X64_XMM6, D - 2, ta, 0);
    v22_fp_to(cg, X64_XMM7, D - 1, tb, 0);
    if (cg->vex) x64_vucomisd(b, X64_XMM6, X64_XMM7);
    else x64_ucomisd(b, X64_XMM6, X64_XMM7);
    int skip = -1;
    switch (in->op) {
        case OP_EQ:
            if (when_true) { skip = x64_new_label(b); x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_E, target); }
            else { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_NE, target); }
            break;
        case OP_NE:
            if (when_true) { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_NE, target); }
            else { skip = x64_new_label(b); x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_E, target); }
            break;
        case OP_LT:
            if (when_true) { skip = x64_new_label(b); x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_B, target); }
            else { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_AE, target); }
            break;
        case OP_LE:
            if (when_true) { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_BE, target); }
            else { skip = x64_new_label(b); x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_A, target); }
            break;
        case OP_GT:
            if (when_true) { skip = x64_new_label(b); x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_A, target); }
            else { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_BE, target); }
            break;
        default: /* GE */
            if (when_true) { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_AE, target); }
            else { skip = x64_new_label(b); x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_B, target); }
            break;
    }
    if (skip >= 0) x64_bind(b, skip);
}

static void v22_cmp_value(V22Cg *cg, const V22Insn *in) {
    X64Buf *b = cg->b;
    int D = in->depth;
    int ta = in->st_type[D - 2], tb = in->st_type[D - 1];
    int dst = v22_stk_gpr(cg, D - 2);
    if (ta == VT_INT && tb == VT_INT) {
        int cc = v22_cc_for_cmp(in->op);
        x64_cmp_rr(b, v22_stk_gpr(cg, D - 2), v22_stk_gpr(cg, D - 1));
        x64_setcc_r8(b, cc, dst);
        x64_movzx_r64_r8(b, dst, dst);
        return;
    }
    v22_fp_to(cg, X64_XMM6, D - 2, ta, 0);
    v22_fp_to(cg, X64_XMM7, D - 1, tb, 0);
    if (cg->vex) x64_vucomisd(b, X64_XMM6, X64_XMM7);
    else x64_ucomisd(b, X64_XMM6, X64_XMM7);
    int mask_cc = -1; /* second condition combined with AND/OR */
    int combine_or = 0;
    int c1 = X64_CC_E;
    switch (in->op) {
        case OP_EQ: c1 = X64_CC_E; mask_cc = X64_CC_NP; combine_or = 0; break;
        case OP_NE: c1 = X64_CC_NE; mask_cc = X64_CC_P; combine_or = 1; break;
        case OP_LT: c1 = X64_CC_B; mask_cc = X64_CC_NP; combine_or = 0; break;
        case OP_LE: c1 = X64_CC_BE; break;
        case OP_GT: c1 = X64_CC_A; break;
        default: c1 = X64_CC_AE; mask_cc = X64_CC_P; combine_or = 1; break;
    }
    x64_setcc_r8(b, c1, dst);
    x64_movzx_r64_r8(b, dst, dst);
    if (mask_cc >= 0) {
        x64_setcc_r8(b, mask_cc, X64_R11);
        x64_movzx_r64_r8(b, X64_R11, X64_R11);
        if (combine_or) x64_or_rr(b, dst, X64_R11);
        else x64_and_rr(b, dst, X64_R11);
    }
}

static void v22_store_locals(V22Cg *cg) {
    X64Buf *b = cg->b;
    V22Info *A = cg->A;
    for (int s = 0; s < V22_MAX_SLOTS; s++) {
        V22Local *L = &A->slots[s];
        if (!L->used || !L->written) continue;
        int32_t d = s * VSIZE;
        if (L->type == VT_INT) {
            x64_mov_mi32(b, cg->reg_loc, d + VTAG_OFF, V_INT);
            x64_mov_mr(b, cg->reg_loc, d + VDATA_OFF, v22_local_gpr(A, s));
            x64_mov_mi64(b, cg->reg_loc, d + VDATA_OFF + 8, 0);
        } else {
            int lx = v22_local_xmm(A, s);
            x64_mov_mi32(b, cg->reg_loc, d + VTAG_OFF, V_FLOAT);
            if (L->type == VT_F32) {
                if (cg->vex) x64_vcvtss2sd(b, X64_XMM6, X64_XMM6, lx);
                else x64_cvtss2sd(b, X64_XMM6, lx);
                if (cg->vex) x64_vmovsd_mx(b, cg->reg_loc, d + VDATA_OFF, X64_XMM6);
                else x64_movsd_mx(b, cg->reg_loc, d + VDATA_OFF, X64_XMM6);
            } else {
                if (cg->vex) x64_vmovsd_mx(b, cg->reg_loc, d + VDATA_OFF, lx);
                else x64_movsd_mx(b, cg->reg_loc, d + VDATA_OFF, lx);
            }
            x64_mov_mi64(b, cg->reg_loc, d + VDATA_OFF + 8, 0);
        }
    }
}

static void v22_materialize_stack(V22Cg *cg, const V22Insn *in) {
    X64Buf *b = cg->b;
    int D = in->depth;
    for (int k = 0; k < D; k++) {
        int32_t off = k * VSIZE;
        int t = in->st_type[k];
        if (t == VT_INT) {
            x64_mov_mi32(b, cg->reg_st, off + VTAG_OFF, V_INT);
            x64_mov_mr(b, cg->reg_st, off + VDATA_OFF, v22_stk_gpr(cg, k));
            x64_mov_mi64(b, cg->reg_st, off + VDATA_OFF + 8, 0);
        } else if (t == VT_ARR) {
            int slot = in->st_src[k];
            x64_mov_mi32(b, cg->reg_st, off + VTAG_OFF, V_ARRAY);
            x64_mov_mr(b, cg->reg_st, off + VDATA_OFF, v22_local_arr(cg->A, slot));
            x64_mov_mi64(b, cg->reg_st, off + VDATA_OFF + 8, 0);
        } else if (t == VT_F32) {
            x64_mov_mi32(b, cg->reg_st, off + VTAG_OFF, V_FLOAT);
            if (cg->vex) x64_vcvtss2sd(b, X64_XMM6, X64_XMM6, v22_stk_xmm(k));
            else x64_cvtss2sd(b, X64_XMM6, v22_stk_xmm(k));
            if (cg->vex) x64_vmovsd_mx(b, cg->reg_st, off + VDATA_OFF, X64_XMM6);
            else x64_movsd_mx(b, cg->reg_st, off + VDATA_OFF, X64_XMM6);
            x64_mov_mi64(b, cg->reg_st, off + VDATA_OFF + 8, 0);
        } else {
            x64_mov_mi32(b, cg->reg_st, off + VTAG_OFF, V_FLOAT);
            if (cg->vex) x64_vmovsd_mx(b, cg->reg_st, off + VDATA_OFF, v22_stk_xmm(k));
            else x64_movsd_mx(b, cg->reg_st, off + VDATA_OFF, v22_stk_xmm(k));
            x64_mov_mi64(b, cg->reg_st, off + VDATA_OFF + 8, 0);
        }
    }
    if (D > 0) x64_add_ri(b, cg->reg_st, D * VSIZE);
}

static int v22_deopt_lbl(V22Cg *cg, int i) {
    if (cg->deopt_lbl[i] < 0) cg->deopt_lbl[i] = x64_new_label(cg->b);
    return cg->deopt_lbl[i];
}

/* emit one arithmetic op (ADD/SUB/MUL/DIV) */
static void v22_emit_arith(V22Cg *cg, int idx, const V22Insn *in) {
    X64Buf *b = cg->b;
    int D = in->depth;
    int op = in->op;
    int ta = in->st_type[D - 2], tb = in->st_type[D - 1];
    int rt = in->res_type;
    if (op == OP_DIV) {
        int f32 = (rt == VT_F32);
        v22_fp_to(cg, X64_XMM6, D - 1, tb, f32);
        int skip = x64_new_label(b);
        if (cg->vex) {
            x64_vxorps(b, X64_XMM7, X64_XMM7, X64_XMM7);
            if (f32) x64_vucomiss(b, X64_XMM6, X64_XMM7);
            else x64_vucomisd(b, X64_XMM6, X64_XMM7);
        } else {
            x64_xorps(b, X64_XMM7, X64_XMM7);
            if (f32) x64_ucomiss(b, X64_XMM6, X64_XMM7);
            else x64_ucomisd(b, X64_XMM6, X64_XMM7);
        }
        x64_jcc(b, X64_CC_P, skip);
        x64_jcc(b, X64_CC_E, v22_deopt_lbl(cg, idx));
        x64_bind(b, skip);
        int dest = v22_stk_xmm(D - 2);
        v22_fp_to(cg, dest, D - 2, ta, f32);
        if (cg->vex) {
            if (f32) x64_vdivss(b, dest, dest, X64_XMM6);
            else x64_vdivsd(b, dest, dest, X64_XMM6);
        } else {
            if (f32) x64_divss(b, dest, X64_XMM6);
            else x64_divsd(b, dest, X64_XMM6);
        }
        return;
    }
    if (rt == VT_INT) {
        int ra = v22_stk_gpr(cg, D - 2), rb = v22_stk_gpr(cg, D - 1);
        x64_mov_rr(b, X64_R11, ra);
        if (op == OP_ADD) x64_add_rr(b, X64_R11, rb);
        else if (op == OP_SUB) x64_sub_rr(b, X64_R11, rb);
        else x64_imul_rr(b, X64_R11, rb);
        x64_jcc(b, X64_CC_O, v22_deopt_lbl(cg, idx));
        x64_mov_rr(b, ra, X64_R11);
        return;
    }
    int f32 = (rt == VT_F32);
    int dest = v22_stk_xmm(D - 2);
    v22_fp_to(cg, dest, D - 2, ta, f32);
    int breg;
    if ((f32 && tb == VT_F32) || (!f32 && (tb == VT_F64 || tb == VT_ANY))) {
        breg = v22_stk_xmm(D - 1);
    } else {
        v22_fp_to(cg, X64_XMM6, D - 1, tb, f32);
        breg = X64_XMM6;
    }
    if (cg->vex) {
        if (f32) {
            if (op == OP_ADD) x64_vaddss(b, dest, dest, breg);
            else if (op == OP_SUB) x64_vsubss(b, dest, dest, breg);
            else x64_vmulss(b, dest, dest, breg);
        } else {
            if (op == OP_ADD) x64_vaddsd(b, dest, dest, breg);
            else if (op == OP_SUB) x64_vsubsd(b, dest, dest, breg);
            else x64_vmulsd(b, dest, dest, breg);
        }
    } else {
        if (f32) {
            if (op == OP_ADD) x64_addss(b, dest, breg);
            else if (op == OP_SUB) x64_subss(b, dest, breg);
            else x64_mulss(b, dest, breg);
        } else {
            if (op == OP_ADD) x64_addsd(b, dest, breg);
            else if (op == OP_SUB) x64_subsd(b, dest, breg);
            else x64_mulsd(b, dest, breg);
        }
    }
}

static int v22_target_label(V22Cg *cg, const V22Insn *in) {
    if (in->target_idx >= 0) {
        if (cg->ins_lbl[in->target_idx] < 0) cg->ins_lbl[in->target_idx] = x64_new_label(cg->b);
        return cg->ins_lbl[in->target_idx];
    }
    if (in->exit_idx >= 0) {
        if (cg->exit_lbl[in->exit_idx] < 0) cg->exit_lbl[in->exit_idx] = x64_new_label(cg->b);
        return cg->exit_lbl[in->exit_idx];
    }
    return -1;
}

static int v22_operand_fp_supported(const V22Info *A, int idx) {
    const V22Insn *in = &A->insns[idx];
    if (in->op == OP_PUSH_F64 || in->op == OP_PUSH_I64) return 1;
    if (in->op == OP_LOAD_LOCAL) {
        int s = (int)in->a;
        return s >= 0 && s < V22_MAX_SLOTS && v22_is_fp(A->slots[s].type);
    }
    return 0;
}

static void v22_load_operand_fp(V22Cg *cg, int idx, int dst, int want_f32) {
    const V22Info *A = cg->A;
    const V22Insn *in = &A->insns[idx];
    X64Buf *b = cg->b;
    if (in->op == OP_PUSH_F64) {
        int slot = cg->pool_slot[idx];
        if (want_f32) {
            if (cg->vex) x64_vmovss_xm(b, dst, X64_RSP, cg->pool_off[slot]);
            else x64_movss_xm(b, dst, X64_RSP, cg->pool_off[slot]);
        } else if (A->f32_mode) {
            if (cg->vex) {
                x64_vmovss_xm(b, dst, X64_RSP, cg->pool_off[slot]);
                x64_vcvtss2sd(b, dst, dst, dst);
            } else {
                x64_movss_xm(b, dst, X64_RSP, cg->pool_off[slot]);
                x64_cvtss2sd(b, dst, dst);
            }
        } else {
            if (cg->vex) x64_vmovsd_xm(b, dst, X64_RSP, cg->pool_off[slot]);
            else x64_movsd_xm(b, dst, X64_RSP, cg->pool_off[slot]);
        }
        return;
    }
    if (in->op == OP_PUSH_I64) {
        x64_mov_ri64(b, X64_R11, in->imm);
        if (cg->vex) {
            x64_vcvtsi2sd(b, dst, dst, X64_R11);
            if (want_f32) x64_vcvtsd2ss(b, dst, dst, dst);
        } else {
            x64_cvtsi2sd(b, dst, X64_R11);
            if (want_f32) x64_cvtsd2ss(b, dst, dst);
        }
        return;
    }
    int s = (int)in->a;
    int src = v22_local_xmm(A, s);
    int lt = A->slots[s].type;
    if (want_f32) {
        if (lt == VT_F32) {
            if (cg->vex) x64_vmovss_xx(b, dst, src);
            else x64_movss_xx(b, dst, src);
        } else if (cg->vex) {
            x64_vcvtsd2ss(b, dst, src, src);
        } else {
            if (dst != src) x64_movsd_xx(b, dst, src);
            x64_cvtsd2ss(b, dst, dst);
        }
    } else {
        if (lt == VT_F32) {
            if (cg->vex) x64_vcvtss2sd(b, dst, dst, src);
            else x64_cvtss2sd(b, dst, src);
        } else {
            v22_copy_xmm(cg, dst, src);
        }
    }
}

static void v22_inline_const(X64Buf *b, int vex, int dst, uint64_t bits, int f32) {
    x64_mov_abs(b, X64_R11, bits);
    if (vex) x64_vmovq_xr(b, dst, X64_R11);
    else x64_movq_xr(b, dst, X64_R11);
    if (f32) {
        if (vex) x64_vcvtsd2ss(b, dst, dst, dst);
        else x64_cvtsd2ss(b, dst, dst);
    }
}

/* v23.7: `map[k]` is the root caller stack slot (relative to `base`) holding
 * the current callee's local k, `at[k]` its type (identity at depth 0). */
static int v22_emit_inline_operand(V22Cg *cg, uint32_t pc, int dst, int base,
                                   int argc, const int8_t *map, const uint8_t *at, int f32) {
    const V22LoopEnv *env = cg->env;
    if (pc >= env->code_len) return 0;
    uint8_t op = env->code[pc];
    uint32_t ob = cbc_operand_bytes(op);
    if ((uint64_t)pc + 1 + ob > env->code_len) return 0;
    const unsigned char *ip = env->code + pc + 1;
    if (op == OP_LOAD_LOCAL) {
        uint32_t slot = rd32(ip);
        if (slot >= (uint32_t)argc) return 0;
        v22_fp_to(cg, dst, base + (int)map[slot], at[slot], f32);
        return 1;
    }
    if (op == OP_PUSH_F64) {
        uint64_t bits;
        if (!v22_const_f64_bits(env, rd32(ip), &bits)) return 0;
        v22_inline_const(cg->b, cg->vex, dst, bits, f32);
        return 1;
    }
    return 0;
}

/* Emit a straight-line pure-numeric callee body as an FP expression over
 * XMM6/XMM7; the result is left in XMM6.  v23.7: nested pure-numeric calls
 * (mid -> leaf) are inlined too when every argument is a pass-through of the
 * enclosing callee's own parameter (depth <= 3). */
static int v22_emit_inline_body(V22Cg *cg, int fi, int argc, const int8_t *map,
                                const uint8_t *at, int base, int depth) {
    const V22LoopEnv *env = cg->env;
    int f32 = cg->A->f32_mode;
    int sp = 0;
    int8_t src_local[2] = { -1, -1 }; /* current-callee local behind st[0]/st[1] */
    uint32_t pc = env->funcs[fi].entry;
    for (int steps = 0; steps < 48; steps++) {
        if (pc >= env->code_len) return 0;
        uint8_t op = env->code[pc];
        if (op >= OP_COUNT) return 0;
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > env->code_len) return 0;
        const unsigned char *ip = env->code + pc + 1;
        if (op == OP_RET) {
            return sp == 1;
        }
        if (op == OP_LOAD_LOCAL || op == OP_PUSH_F64) {
            if (sp >= 2) return 0;
            int reg = sp == 0 ? X64_XMM6 : X64_XMM7;
            if (!v22_emit_inline_operand(cg, pc, reg, base, argc, map, at, f32)) return 0;
            src_local[sp] = (op == OP_LOAD_LOCAL) ? (int8_t)rd32(ip) : -1;
            sp++;
        } else if (op == OP_MUL || op == OP_ADD || op == OP_SUB) {
            if (sp < 2) return 0;
            int areg = sp == 2 ? X64_XMM6 : X64_XMM7;
            int breg = sp == 2 ? X64_XMM7 : X64_XMM6;
            X64Buf *b = cg->b;
            if (cg->vex) {
                if (f32) {
                    if (op == OP_MUL) x64_vmulss(b, areg, areg, breg);
                    else if (op == OP_ADD) x64_vaddss(b, areg, areg, breg);
                    else x64_vsubss(b, areg, areg, breg);
                } else {
                    if (op == OP_MUL) x64_vmulsd(b, areg, areg, breg);
                    else if (op == OP_ADD) x64_vaddsd(b, areg, areg, breg);
                    else x64_vsubsd(b, areg, areg, breg);
                }
            } else if (f32) {
                if (op == OP_MUL) x64_mulss(b, areg, breg);
                else if (op == OP_ADD) x64_addss(b, areg, breg);
                else x64_subss(b, areg, breg);
            } else {
                if (op == OP_MUL) x64_mulsd(b, areg, breg);
                else if (op == OP_ADD) x64_addsd(b, areg, breg);
                else x64_subsd(b, areg, breg);
            }
            sp--;
            src_local[sp - 1] = -1;
        } else if (op == OP_NEG) {
            if (sp < 1) return 0;
            int reg = sp == 1 ? X64_XMM6 : X64_XMM7;
            X64Buf *b = cg->b;
            if (f32) {
                x64_mov_abs(b, X64_R11, 0x80000000ULL);
                if (cg->vex) x64_vmovq_xr(b, X64_XMM5, X64_R11); else x64_movq_xr(b, X64_XMM5, X64_R11);
                if (cg->vex) x64_vxorps(b, reg, reg, X64_XMM5); else x64_xorps(b, reg, X64_XMM5);
            } else {
                x64_mov_abs(b, X64_R11, 0x8000000000000000ULL);
                if (cg->vex) x64_vmovq_xr(b, X64_XMM5, X64_R11); else x64_movq_xr(b, X64_XMM5, X64_R11);
                if (cg->vex) x64_vxorpd(b, reg, reg, X64_XMM5); else x64_xorpd(b, reg, X64_XMM5);
            }
            src_local[sp - 1] = -1;
        } else if (op == OP_CALL) {
            uint32_t nidx = rd32(ip);
            uint32_t argc2 = (ob >= 8) ? rd32(ip + 4) : 0;
            if (depth >= 3 || argc2 == 0 || argc2 > 8 || sp != (int)argc2) return 0;
            int fi2 = v22_find_func_by_name(env, nidx);
            if (fi2 < 0) return 0;
            int8_t map2[8];
            uint8_t at2[8];
            for (uint32_t k = 0; k < argc2; k++) {
                int sl = src_local[k];
                if (sl < 0 || sl >= argc) return 0;
                map2[k] = map[sl];
                at2[k] = at[sl];
            }
            uint8_t rt2 = 0;
            if (!v22_leaf_body_type(env, fi2, (int)argc2, at2, &rt2, depth + 1)) return 0;
            if (!v22_emit_inline_body(cg, fi2, (int)argc2, map2, at2, base, depth + 1)) return 0;
            sp = 1;
            src_local[0] = -1;
            src_local[1] = -1;
        } else {
            return 0;
        }
        pc += 1 + ob;
    }
    return 0;
}

/* OP_CALL to a pure numeric leaf: inline as an FP expression over XMM6/XMM7.
 * Emits the result into the caller stack slot at depth D-argc. */
static int v22_emit_inline_call(V22Cg *cg, const V22Insn *call, int D) {
    const V22LoopEnv *env = cg->env;
    if (!env || !env->code) return 0;
    int argc = (int)call->b;
    if (argc <= 0 || argc > 8 || D < argc) return 0;
    int base = D - argc;
    {
        int bkind = v22_builtin_unary_kind(env, call->a);
        if (bkind > 0) {
            if (argc != 1 || !cg->vex || cg->A->f32_mode) return 0;
            int dst = v22_stk_xmm(base);
            X64Buf *b = cg->b;
            if (bkind == 1) {
                x64_vsqrtsd(b, dst, dst);
            } else if (bkind == 2) {
                if (base == 7) return 0;
                x64_mov_abs(b, X64_R11, 0x7FFFFFFFFFFFFFFFULL);
                x64_vmovq_xr(b, X64_XMM7, X64_R11);
                x64_vandpd_128(b, dst, dst, X64_XMM7);
            } else if (bkind == 3) {
                x64_vroundsd(b, dst, 0, dst, 1);
            } else {
                x64_vroundsd(b, dst, 0, dst, 2);
            }
            return 1;
        }
    }
    uint8_t at[8];
    int8_t idmap[8];
    for (int k = 0; k < argc; k++) { at[k] = call->st_type[base + k]; idmap[k] = (int8_t)k; }
    uint8_t rt = 0;
    if (!v22_leaf_ret_type(env, call->a, argc, at, &rt)) return 0;
    int fi = v22_find_func_by_name(env, call->a);
    if (fi < 0) return 0;
    int f32 = cg->A->f32_mode;

    /* FMA fast path for the canonical leaf: (a op b) +/- c */
    if (cg->fma_ok && D <= 5) {
        uint32_t p[6];
        uint32_t pc = env->funcs[fi].entry;
        int ok = 1;
        for (int k = 0; k < 6 && ok; k++) {
            if (pc >= env->code_len) { ok = 0; break; }
            p[k] = pc;
            uint8_t op = env->code[pc];
            if (op >= OP_COUNT) { ok = 0; break; }
            uint32_t ob = cbc_operand_bytes(op);
            if ((uint64_t)pc + 1 + ob > env->code_len) { ok = 0; break; }
            pc += 1 + ob;
        }
        if (ok) {
            uint8_t o0 = env->code[p[0]], o1 = env->code[p[1]], o2 = env->code[p[2]];
            uint8_t o3 = env->code[p[3]], o4 = env->code[p[4]];
            if ((o0 == OP_LOAD_LOCAL || o0 == OP_PUSH_F64) &&
                (o1 == OP_LOAD_LOCAL || o1 == OP_PUSH_F64) && o2 == OP_MUL &&
                (o3 == OP_LOAD_LOCAL || o3 == OP_PUSH_F64) &&
                (o4 == OP_ADD || o4 == OP_SUB) && env->code[p[5]] == OP_RET) {
                if (v22_emit_inline_operand(cg, p[0], X64_XMM6, base, argc, idmap, at, f32) &&
                    v22_emit_inline_operand(cg, p[1], X64_XMM7, base, argc, idmap, at, f32) &&
                    v22_emit_inline_operand(cg, p[3], X64_XMM5, base, argc, idmap, at, f32)) {
                    X64Buf *b = cg->b;
                    if (f32) {
                        if (o4 == OP_ADD) x64_vfmaddss(b, X64_XMM6, X64_XMM7, X64_XMM5);
                        else x64_vfmsub_ss(b, X64_XMM6, X64_XMM7, X64_XMM5);
                    } else {
                        if (o4 == OP_ADD) x64_vfmaddsd(b, X64_XMM6, X64_XMM7, X64_XMM5);
                        else x64_vfmsub_sd(b, X64_XMM6, X64_XMM7, X64_XMM5);
                    }
                    int dst = v22_stk_xmm(base);
                    if (dst != X64_XMM6) v22_copy_xmm(cg, dst, X64_XMM6);
                    return 1;
                }
            }
        }
    }

    if (!v22_emit_inline_body(cg, fi, argc, idmap, at, base, 0)) return 0;
    int dst = v22_stk_xmm(base);
    if (dst != X64_XMM6) v22_copy_xmm(cg, dst, X64_XMM6);
    return 1;
}

/* v23.8: a leaf whose result is one of its own parameters (identity, or a
 * pass-through chain like mid -> leaf).  Returns the parameter index or -1.
 * Such a call is a no-op and can be removed completely. */
static int v22_leaf_identity_param(const V22LoopEnv *env, int fi, int argc, int depth) {
    if (depth > 3 || argc <= 0 || argc > 8) return -1;
    if (!env->code || env->funcs[fi].entry >= env->code_len) return -1;
    int pushed[8];
    int sp = 0;
    uint32_t pc = env->funcs[fi].entry;
    for (int steps = 0; steps < 48; steps++) {
        if (pc >= env->code_len) return -1;
        uint8_t op = env->code[pc];
        if (op >= OP_COUNT) return -1;
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > env->code_len) return -1;
        const unsigned char *ip = env->code + pc + 1;
        if (op == OP_NOP) {
            pc += 1 + ob;
            continue;
        }
        if (op == OP_LOAD_LOCAL) {
            uint32_t slot = rd32(ip);
            if (slot >= (uint32_t)argc || sp >= 8) return -1;
            pushed[sp++] = (int)slot;
        } else if (op == OP_CALL) {
            uint32_t nidx = rd32(ip);
            uint32_t argc2 = (ob >= 8) ? rd32(ip + 4) : 0;
            if (depth >= 3 || argc2 == 0 || argc2 > 8 || sp != (int)argc2) return -1;
            for (uint32_t k = 0; k < argc2; k++)
                if (pushed[k] != (int)k) return -1; /* pass-through only */
            int fi2 = v22_find_func_by_name(env, nidx);
            if (fi2 < 0) return -1;
            int p2 = v22_leaf_identity_param(env, fi2, (int)argc2, depth + 1);
            if (p2 < 0) return -1;
            sp = 0;
            pushed[sp++] = p2;
        } else if (op == OP_RET) {
            return sp == 1 ? pushed[0] : -1;
        } else {
            return -1;
        }
        pc += 1 + ob;
    }
    return -1;
}

/* `s = leaf(s)` where leaf is the identity function: pure no-op. */
static int v22_try_identity_call_assign(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    const V22LoopEnv *env = cg->env;
    if (!env || !env->code || i + 2 >= A->ninsns) return 0;
    const V22Insn *c0 = &A->insns[i], *call = &A->insns[i + 1], *st = &A->insns[i + 2];
    if (c0->op != OP_LOAD_LOCAL || call->op != OP_CALL || call->b != 1 ||
        st->op != OP_STORE_LOCAL || st->a != c0->a)
        return 0;
    if (call->is_target || st->is_target) return 0;
    int s = (int)c0->a;
    if (s < 0 || s >= V22_MAX_SLOTS) return 0;
    int lt = A->slots[s].type;
    if (!v22_is_fp(lt)) return 0;
    if (A->f32_mode ? lt != VT_F32 : lt == VT_F32) return 0;
    int D = c0->depth;
    if (call->depth != D + 1 || st->depth != D + 1) return 0;
    int fi = v22_find_func_by_name(env, call->a);
    if (fi < 0) return 0;
    if (v22_leaf_identity_param(env, fi, 1, 0) != 0) return 0;
    *skip_n = 2;
    return 1;
}

/* v23.8: a pure numeric leaf call whose result is discarded right away
 * (call ...; POP) has no observable effect, so it is not emitted at all. */
static int v22_try_discard_pure_call(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    const V22LoopEnv *env = cg->env;
    if (!env || !env->code || i + 2 >= A->ninsns) return 0;
    int D0 = A->insns[i].depth;
    uint8_t at[8];
    int argc = 0;
    for (int k = 0; k < 8 && i + k < A->ninsns; k++) {
        const V22Insn *in = &A->insns[i + k];
        if (k > 0 && in->is_target) return 0;
        if (in->depth != D0 + k) return 0;
        if (in->op == OP_LOAD_LOCAL) {
            int s = (int)in->a;
            if (s < 0 || s >= V22_MAX_SLOTS) return 0;
            at[argc++] = (uint8_t)A->slots[s].type;
        } else if (in->op == OP_PUSH_F64) {
            at[argc++] = (uint8_t)(A->f32_mode ? VT_F32 : VT_F64);
        } else if (in->op == OP_CALL && argc > 0 && (int)in->b == argc) {
            const V22Insn *pop = &A->insns[i + k + 1];
            if (pop->op != OP_POP || pop->is_target || pop->depth != D0 + argc) return 0;
            uint8_t rt = 0;
            if (!v22_leaf_ret_type(env, in->a, argc, at, &rt)) return 0;
            *skip_n = argc + 1;
            return 1;
        } else {
            return 0;
        }
    }
    return 0;
}

/* s = leaf(s, c) where leaf(x,y) = x * k +/- y: keep the whole update in s's
 * local XMM register without stack round-trips. */
static int v22_try_inline_call_assign(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    const V22LoopEnv *env = cg->env;
    if (!env || !env->code || i + 3 >= A->ninsns) return 0;
    const V22Insn *c0 = &A->insns[i], *c1 = &A->insns[i + 1];
    const V22Insn *call = &A->insns[i + 2], *st = &A->insns[i + 3];
    if (c0->op != OP_LOAD_LOCAL || call->op != OP_CALL || call->b != 2) return 0;
    if (st->op != OP_STORE_LOCAL || st->a != c0->a) return 0;
    if (c1->is_target || call->is_target || st->is_target) return 0;
    int s = (int)c0->a;
    if (s < 0 || s >= V22_MAX_SLOTS) return 0;
    int lt = A->slots[s].type;
    if (lt != VT_F64 && lt != VT_F32 && lt != VT_ANY) return 0;
    int f32 = A->f32_mode;
    if (f32 ? lt != VT_F32 : lt == VT_F32) return 0;
    int D = c0->depth;
    if (c1->depth != D + 1 || call->depth != D + 2 || st->depth != D + 1) return 0;
    /* caller arg1 must be an FP constant or FP local */
    uint64_t arg1_bits = 0;
    int arg1_yslot = -1;
    if (c1->op == OP_PUSH_F64) {
        arg1_bits = c1->f64bits;
    } else if (c1->op == OP_LOAD_LOCAL) {
        arg1_yslot = (int)c1->a;
        if (arg1_yslot < 0 || arg1_yslot >= V22_MAX_SLOTS) return 0;
        int yt = A->slots[arg1_yslot].type;
        if (yt != VT_F64 && yt != VT_F32 && yt != VT_ANY) return 0;
    } else {
        return 0;
    }
    uint8_t at[2] = { (uint8_t)lt, (uint8_t)lt };
    uint8_t rt = 0;
    if (!v22_leaf_ret_type(env, call->a, 2, at, &rt)) return 0;
    int fi = v22_find_func_by_name(env, call->a);
    if (fi < 0) return 0;
    /* leaf(x,y) = x * k +/- y */
    uint32_t p[6];
    uint32_t pc = env->funcs[fi].entry;
    for (int k = 0; k < 6; k++) {
        if (pc >= env->code_len) return 0;
        p[k] = pc;
        uint8_t op = env->code[pc];
        if (op >= OP_COUNT) return 0;
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > env->code_len) return 0;
        pc += 1 + ob;
    }
    if (env->code[p[0]] != OP_LOAD_LOCAL || rd32(env->code + p[0] + 1) != 0) return 0;
    if (env->code[p[1]] != OP_PUSH_F64 || env->code[p[2]] != OP_MUL) return 0;
    if (env->code[p[3]] != OP_LOAD_LOCAL || rd32(env->code + p[3] + 1) != 1) return 0;
    uint8_t o4 = env->code[p[4]];
    if ((o4 != OP_ADD && o4 != OP_SUB) || env->code[p[5]] != OP_RET) return 0;
    uint64_t kbits = 0;
    if (!v22_const_f64_bits(env, rd32(env->code + p[1] + 1), &kbits)) return 0;
    X64Buf *b = cg->b;
    int dest = v22_local_xmm(A, s);
    if (!f32 && arg1_yslot < 0 && cg->pool_slot[i + 2] >= 0 && cg->pool_slot[i + 1] >= 0) {
        int koff = cg->pool_off[cg->pool_slot[i + 2]];
        int coff = cg->pool_off[cg->pool_slot[i + 1]];
        if (cg->vex) {
            if (cg->fma_ok) {
                x64_vmovsd_xm(b, X64_XMM7, X64_RSP, coff);
                if (o4 == OP_ADD) x64_vfmadd132sd_m(b, dest, X64_XMM7, X64_RSP, koff);
                else x64_vfmsub132sd_m(b, dest, X64_XMM7, X64_RSP, koff);
            } else {
                x64_vmulsd_m(b, dest, dest, X64_RSP, koff);
                if (o4 == OP_ADD) x64_vaddsd_m(b, dest, dest, X64_RSP, coff);
                else x64_vsubsd_m(b, dest, dest, X64_RSP, coff);
            }
        } else {
            x64_mulsd_m(b, dest, X64_RSP, koff);
            x64_movsd_xm(b, X64_XMM7, X64_RSP, coff);
            if (o4 == OP_ADD) x64_addsd(b, dest, X64_XMM7);
            else x64_subsd(b, dest, X64_XMM7);
        }
        A->slots[s].modified = 1;
        *skip_n = 3;
        return 1;
    }
    if (arg1_yslot < 0 && cg->fma_ok && cg->vex && !f32 && cg->pool_slot[i + 1] >= 0) {
        v22_inline_const(b, cg->vex, X64_XMM6, kbits, f32);
        int yoff = cg->pool_off[cg->pool_slot[i + 1]];
        if (o4 == OP_ADD) x64_vfmadd213sd_m(b, dest, X64_XMM6, X64_RSP, yoff);
        else x64_vfmsub213sd_m(b, dest, X64_XMM6, X64_RSP, yoff);
        A->slots[s].modified = 1;
        *skip_n = 3;
        return 1;
    }
    v22_inline_const(b, cg->vex, X64_XMM6, kbits, f32);
    if (arg1_yslot >= 0) {
        int yt = A->slots[arg1_yslot].type;
        int src = v22_local_xmm(A, arg1_yslot);
        if (f32) {
            if (yt == VT_F32) { if (cg->vex) x64_vmovss_xx(b, X64_XMM7, src); else x64_movss_xx(b, X64_XMM7, src); }
            else if (cg->vex) x64_vcvtsd2ss(b, X64_XMM7, src, src);
            else { if (X64_XMM7 != src) x64_movsd_xx(b, X64_XMM7, src); x64_cvtsd2ss(b, X64_XMM7, X64_XMM7); }
        } else {
            if (yt == VT_F32) { if (cg->vex) x64_vcvtss2sd(b, X64_XMM7, X64_XMM7, src); else x64_cvtss2sd(b, X64_XMM7, src); }
            else if (X64_XMM7 != src) v22_copy_xmm(cg, X64_XMM7, src);
        }
    } else {
        v22_inline_const(b, cg->vex, X64_XMM7, arg1_bits, f32);
    }
    if (cg->fma_ok) {
        if (f32) {
            if (o4 == OP_ADD) x64_vfmaddss(b, dest, X64_XMM6, X64_XMM7);
            else x64_vfmsub_ss(b, dest, X64_XMM6, X64_XMM7);
        } else {
            if (o4 == OP_ADD) x64_vfmaddsd(b, dest, X64_XMM6, X64_XMM7);
            else x64_vfmsub_sd(b, dest, X64_XMM6, X64_XMM7);
        }
    } else if (cg->vex) {
        if (f32) {
            x64_vmulss(b, dest, dest, X64_XMM6);
            if (o4 == OP_ADD) x64_vaddss(b, dest, dest, X64_XMM7);
            else x64_vsubss(b, dest, dest, X64_XMM7);
        } else {
            x64_vmulsd(b, dest, dest, X64_XMM6);
            if (o4 == OP_ADD) x64_vaddsd(b, dest, dest, X64_XMM7);
            else x64_vsubsd(b, dest, dest, X64_XMM7);
        }
    } else {
        if (f32) {
            x64_mulss(b, dest, X64_XMM6);
            if (o4 == OP_ADD) x64_addss(b, dest, X64_XMM7);
            else x64_subss(b, dest, X64_XMM7);
        } else {
            x64_mulsd(b, dest, X64_XMM6);
            if (o4 == OP_ADD) x64_addsd(b, dest, X64_XMM7);
            else x64_subsd(b, dest, X64_XMM7);
        }
    }
    A->slots[s].modified = 1;
    *skip_n = 3;
    return 1;
}

static int v22_try_fuse_fma(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (!cg->fma_ok) return 0;
    if (i + 2 >= A->ninsns) return 0;
    const V22Insn *mul = &A->insns[i];
    if (mul->op != OP_MUL || !v22_is_fp(mul->res_type)) return 0;
    const V22Insn *c = &A->insns[i + 1];
    const V22Insn *addv = &A->insns[i + 2];
    if (addv->op != OP_ADD && addv->op != OP_SUB) return 0;
    if (addv->res_type != mul->res_type) return 0;
    if (c->is_target || addv->is_target) return 0;
    int D = mul->depth;
    if (D < 2 || addv->depth != D || c->depth != D - 1) return 0;
    int ta = mul->st_type[D - 2], tb = mul->st_type[D - 1];
    if (ta == VT_ARR || tb == VT_ARR) return 0;
    if (!v22_operand_fp_supported(A, i + 1)) return 0;
    int f32 = (mul->res_type == VT_F32);
    X64Buf *b = cg->b;
    int dest = v22_stk_xmm(D - 2);
    v22_fp_to(cg, dest, D - 2, ta, f32);
    int breg;
    if ((f32 && tb == VT_F32) || (!f32 && (tb == VT_F64 || tb == VT_ANY))) breg = v22_stk_xmm(D - 1);
    else { v22_fp_to(cg, X64_XMM6, D - 1, tb, f32); breg = X64_XMM6; }
    int add_reg = X64_XMM7;
    v22_load_operand_fp(cg, i + 1, add_reg, f32);
    if (f32) {
        if (addv->op == OP_ADD) x64_vfmaddss(b, dest, breg, add_reg);
        else x64_vfmsub_ss(b, dest, breg, add_reg);
    } else {
        if (addv->op == OP_ADD) x64_vfmaddsd(b, dest, breg, add_reg);
        else x64_vfmsub_sd(b, dest, breg, add_reg);
    }
    *skip_n = 2;
    return 1;
}

/* x = x * m + a  (or x - ...) on a private FP local: single FMA / mul+add chain */
static int v22_try_scalar_chain(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 5 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *o1 = &A->insns[i + 1], *mul = &A->insns[i + 2];
    const V22Insn *o2 = &A->insns[i + 3], *add = &A->insns[i + 4], *st = &A->insns[i + 5];
    if (l0->op != OP_LOAD_LOCAL || st->op != OP_STORE_LOCAL || st->a != l0->a) return 0;
    if (mul->op != OP_MUL || (add->op != OP_ADD && add->op != OP_SUB)) return 0;
    if (!v22_is_fp(mul->res_type) || mul->res_type != add->res_type) return 0;
    int s = (int)l0->a;
    if (s < 0 || s >= V22_MAX_SLOTS) return 0;
    int lt = A->slots[s].type;
    int f32 = (mul->res_type == VT_F32);
    if (lt != VT_F32 && lt != VT_F64 && lt != VT_ANY) return 0;
    if (f32 ? lt != VT_F32 : lt == VT_F32) return 0;
    if (!v22_operand_fp_supported(A, i + 1) || !v22_operand_fp_supported(A, i + 3)) return 0;
    int D = l0->depth;
    if (o1->depth != D + 1 || mul->depth != D + 2 || o2->depth != D + 1 ||
        add->depth != D + 2 || st->depth != D + 1) return 0;
    for (int k = 1; k <= 5; k++) if (A->insns[i + k].is_target) return 0;
    int dest = v22_local_xmm(A, s);
    X64Buf *b = cg->b;
    int k1 = (!f32 && cg->vex && o1->op == OP_PUSH_F64 && cg->pool_slot[i + 1] >= 0);
    int k2 = (!f32 && cg->vex && o2->op == OP_PUSH_F64 && cg->pool_slot[i + 3] >= 0);
    if (cg->fma_ok) {
        v22_load_operand_fp(cg, i + 1, X64_XMM6, f32);
        if (!f32 && cg->vex && o2->op == OP_PUSH_F64 && cg->pool_slot[i + 3] >= 0) {
            int off2 = cg->pool_off[cg->pool_slot[i + 3]];
            if (add->op == OP_ADD) x64_vfmadd213sd_m(b, dest, X64_XMM6, X64_RSP, off2);
            else x64_vfmsub213sd_m(b, dest, X64_XMM6, X64_RSP, off2);
        } else {
            v22_load_operand_fp(cg, i + 3, X64_XMM7, f32);
            if (f32) {
                if (add->op == OP_ADD) x64_vfmaddss(b, dest, X64_XMM6, X64_XMM7);
                else x64_vfmsub_ss(b, dest, X64_XMM6, X64_XMM7);
            } else {
                if (add->op == OP_ADD) x64_vfmaddsd(b, dest, X64_XMM6, X64_XMM7);
                else x64_vfmsub_sd(b, dest, X64_XMM6, X64_XMM7);
            }
        }
    } else if (k1 || k2) {
        /* fold pool constants directly into the arithmetic memory operand */
        if (k1) x64_vmulsd_m(b, dest, dest, X64_RSP, cg->pool_off[cg->pool_slot[i + 1]]);
        else {
            v22_load_operand_fp(cg, i + 1, X64_XMM6, f32);
            x64_vmulsd(b, dest, dest, X64_XMM6);
        }
        if (k2) {
            int off2 = cg->pool_off[cg->pool_slot[i + 3]];
            if (add->op == OP_ADD) x64_vaddsd_m(b, dest, dest, X64_RSP, off2);
            else x64_vsubsd_m(b, dest, dest, X64_RSP, off2);
        } else {
            v22_load_operand_fp(cg, i + 3, X64_XMM7, f32);
            if (add->op == OP_ADD) x64_vaddsd(b, dest, dest, X64_XMM7);
            else x64_vsubsd(b, dest, dest, X64_XMM7);
        }
    } else if (cg->vex) {
        v22_load_operand_fp(cg, i + 1, X64_XMM6, f32);
        v22_load_operand_fp(cg, i + 3, X64_XMM7, f32);
        if (f32) {
            x64_vmulss(b, dest, dest, X64_XMM6);
            if (add->op == OP_ADD) x64_vaddss(b, dest, dest, X64_XMM7);
            else x64_vsubss(b, dest, dest, X64_XMM7);
        } else {
            x64_vmulsd(b, dest, dest, X64_XMM6);
            if (add->op == OP_ADD) x64_vaddsd(b, dest, dest, X64_XMM7);
            else x64_vsubsd(b, dest, dest, X64_XMM7);
        }
    } else {
        v22_load_operand_fp(cg, i + 1, X64_XMM6, f32);
        v22_load_operand_fp(cg, i + 3, X64_XMM7, f32);
        if (f32) {
            x64_mulss(b, dest, X64_XMM6);
            if (add->op == OP_ADD) x64_addss(b, dest, X64_XMM7);
            else x64_subss(b, dest, X64_XMM7);
        } else {
            x64_mulsd(b, dest, X64_XMM6);
            if (add->op == OP_ADD) x64_addsd(b, dest, X64_XMM7);
            else x64_subsd(b, dest, X64_XMM7);
        }
    }
    A->slots[s].modified = 1;
    *skip_n = 5;
    return 1;
}

/* s = s + rhs  ->  local_s += rhs, skipping the trailing STORE_LOCAL */
static int v22_try_reduce_inplace(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 1 >= A->ninsns) return 0;
    const V22Insn *in = &A->insns[i], *nx = &A->insns[i + 1];
    if ((in->op != OP_ADD && in->op != OP_SUB) || !v22_is_fp(in->res_type)) return 0;
    if (nx->op != OP_STORE_LOCAL || nx->is_target) return 0;
    int D = in->depth;
    if (D < 2 || nx->depth != D - 1) return 0;
    int s = (int)nx->a;
    if (in->st_src[D - 2] != s || s < 0 || s >= V22_MAX_SLOTS) return 0;
    int lt = A->slots[s].type;
    int f32 = (in->res_type == VT_F32);
    if (lt != VT_F64 && lt != VT_F32 && lt != VT_ANY) return 0;
    if (f32 ? lt != VT_F32 : lt == VT_F32) return 0;
    int tb = in->st_type[D - 1];
    if (tb == VT_ARR) return 0;
    int dest = v22_local_xmm(A, s);
    int breg;
    if ((f32 && tb == VT_F32) || (!f32 && (tb == VT_F64 || tb == VT_ANY))) {
        breg = v22_stk_xmm(D - 1);
    } else {
        v22_fp_to(cg, X64_XMM6, D - 1, tb, f32);
        breg = X64_XMM6;
    }
    X64Buf *b = cg->b;
    if (cg->vex) {
        if (f32) {
            if (in->op == OP_ADD) x64_vaddss(b, dest, dest, breg);
            else x64_vsubss(b, dest, dest, breg);
        } else {
            if (in->op == OP_ADD) x64_vaddsd(b, dest, dest, breg);
            else x64_vsubsd(b, dest, dest, breg);
        }
    } else {
        if (f32) {
            if (in->op == OP_ADD) x64_addss(b, dest, breg);
            else x64_subss(b, dest, breg);
        } else {
            if (in->op == OP_ADD) x64_addsd(b, dest, breg);
            else x64_subsd(b, dest, breg);
        }
    }
    A->slots[s].modified = 1;
    *skip_n = 1;
    return 1;
}

/* LOAD_LOCAL a; LOAD_LOCAL b; CMP; JMP_IF -> cmp a,b; jcc */
static int v22_try_cmp_loads(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 3 >= A->ninsns) return 0;
    const V22Insn *la = &A->insns[i], *lb = &A->insns[i + 1];
    const V22Insn *cmp = &A->insns[i + 2], *jmp = &A->insns[i + 3];
    if (la->op != OP_LOAD_LOCAL || lb->op != OP_LOAD_LOCAL) return 0;
    if (!v22_is_cmp_op(cmp->op)) return 0;
    if (jmp->op != OP_JMP_IF_FALSE && jmp->op != OP_JMP_IF_TRUE) return 0;
    if (lb->is_target || cmp->is_target || jmp->is_target) return 0;
    int D = la->depth;
    if (lb->depth != D + 1 || cmp->depth != D + 2 || jmp->depth != D + 1) return 0;
    int sa = (int)la->a, sb = (int)lb->a;
    if (sa < 0 || sa >= V22_MAX_SLOTS || sb < 0 || sb >= V22_MAX_SLOTS) return 0;
    if (A->slots[sa].type != VT_INT || A->slots[sb].type != VT_INT) return 0;
    if (cmp->st_type[D] != VT_INT || cmp->st_type[D + 1] != VT_INT) return 0;
    int target = v22_target_label(cg, jmp);
    if (target < 0) return 0;
    int cc = v22_cc_for_cmp(cmp->op);
    if (jmp->op == OP_JMP_IF_FALSE) cc = v22_invert_cc(cc);
    x64_cmp_rr(cg->b, v22_local_gpr(A, sa), v22_local_gpr(A, sb));
    x64_jcc(cg->b, cc, target);
    *skip_n = 3;
    return 1;
}

/* i = i + 1 on an INT local: add/jo deopt instead of 4-insn stack roundtrip */
/* LOAD_LOCAL s at the start of a BFCE-verified FP reduction is dead when the
 * accumulation is folded directly into s's local register. */
static int v22_reduction_load_dead(V22Cg *cg, int i) {
    V22Info *A = cg->A;
    if (!A->bce_ok || i + 2 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i];
    if (ld->op != OP_LOAD_LOCAL) return 0;
    int s = (int)ld->a;
    if (s < 0 || s >= V22_MAX_SLOTS) return 0;
    int lt = A->slots[s].type, D = ld->depth;
    if (lt != VT_F64 && lt != VT_F32 && lt != VT_ANY) return 0;
    for (int k = i + 1; k < i + 12 && k + 1 < A->ninsns; k++) {
        const V22Insn *op = &A->insns[k];
        if (op->is_target) return 0;
        if ((op->op == OP_ADD || op->op == OP_SUB) && op->depth == D + 2 &&
            op->st_src[D] == s) {
            const V22Insn *st = &A->insns[k + 1];
            if (st->op != OP_STORE_LOCAL || (int)st->a != s || st->depth != D + 1 || st->is_target)
                return 0;
            if (!v22_is_fp(op->res_type)) return 0;
            int f32 = (op->res_type == VT_F32);
            if (f32 ? lt != VT_F32 : lt == VT_F32) return 0;
            if (op->st_type[D + 1] == VT_ARR) return 0;
            return 1;
        }
        switch (op->op) {
            case OP_LOAD_LOCAL: case OP_PUSH_F64: case OP_LOAD_INDEX:
            case OP_MUL: case OP_ADD: case OP_SUB: case OP_NEG:
                break;
            default:
                return 0;
        }
    }
    return 0;
}

/* LOAD_LOCAL idx; LOAD_INDEX with a cached array base -> direct SIB load using
 * the local index register (skips the stack copy of idx). */
static int v22_try_index_load_fused(V22Cg *cg, int i) {
    V22Info *A = cg->A;
    if (!cg->arr_cached || i + 1 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i], *lx = &A->insns[i + 1];
    if (ld->op != OP_LOAD_LOCAL || lx->op != OP_LOAD_INDEX || lx->is_target) return 0;
    int s = (int)ld->a;
    if (s < 0 || s >= V22_MAX_SLOTS || A->slots[s].type != VT_INT) return 0;
    int D = ld->depth;
    if (lx->depth != D + 1) return 0;
    if (lx->st_src[D] != s) return 0;
    int arr_slot = lx->st_src[D - 1];
    if (arr_slot < 0 || arr_slot >= V22_MAX_SLOTS ||
        A->slots[arr_slot].type != VT_ARR) return 0;
    int abase = v22_local_arr(A, arr_slot);
    int idxg = v22_local_gpr(A, s);
    int dst = v22_stk_xmm(lx->depth - 2);
    X64Buf *b = cg->b;
    if (cg->vex) x64_vmovsd_xmi(b, dst, abase, idxg, 3, 0);
    else x64_movsd_xmi(b, dst, abase, idxg, 3, 0);
    cg->skip[i + 1] = 1;
    return 1;
}

/* LHS array index load whose value is only consumed by the later STORE_INDEX
 * at the same stack slot: skip the copy and let the store read the local. */
static int v22_try_store_index_load_skip(V22Cg *cg, int i) {
    V22Info *A = cg->A;
    if (!A->bce_ok || !cg->arr_cached || i + 2 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i];
    if (ld->op != OP_LOAD_LOCAL) return 0;
    int s = (int)ld->a;
    if (s < 0 || s >= V22_MAX_SLOTS || A->slots[s].type != VT_INT) return 0;
    int D = ld->depth;
    for (int k = i + 1; k < i + 18 && k < A->ninsns; k++) {
        const V22Insn *op = &A->insns[k];
        if (op->is_target) return 0;
        if (op->op == OP_STORE_LOCAL) return 0;
        if (op->op == OP_STORE_INDEX) {
            if (op->depth != D + 2) return 0;
            if (op->st_src[D] != s) return 0;
            int arr_slot = op->st_src[D - 1];
            if (arr_slot < 0 || arr_slot >= V22_MAX_SLOTS ||
                A->slots[arr_slot].type != VT_ARR) return 0;
            A->insns[k].idx_local = (int16_t)s;
            return 1;
        }
        switch (op->op) {
            case OP_LOAD_LOCAL: case OP_PUSH_F64:
                break;
            case OP_LOAD_INDEX:
                if (op->depth < D + 3) return 0;
                break;
            case OP_NEG:
                if (op->depth < D + 2) return 0;
                break;
            case OP_MUL: case OP_ADD: case OP_SUB:
                if (op->depth < D + 3) return 0;
                break;
            default:
                return 0;
        }
    }
    return 0;
}

/* s = s + x (INT local self-op): add directly in register, deopt on overflow */
enum { COLD_INC = 1, COLD_SUB_SELF = 2, COLD_ADD_SELF = 3, COLD_SUB_R11 = 4 };

static int v22_cold_label(V22Cg *cg, int kind, int slot, int other, int deopt_idx) {
    if (cg->ncold >= V22_MAX_COLD) return -1;
    int lbl = x64_new_label(cg->b);
    V22ColdFix *c = &cg->cold[cg->ncold++];
    c->lbl = lbl;
    c->kind = kind;
    c->slot = slot;
    c->other = other;
    c->deopt_idx = deopt_idx;
    return lbl;
}

static void v22_emit_cold_stubs(V22Cg *cg) {
    X64Buf *b = cg->b;
    V22Info *A = cg->A;
    for (int k = 0; k < cg->ncold; k++) {
        V22ColdFix *c = &cg->cold[k];
        x64_bind(b, c->lbl);
        int ls = v22_local_gpr(A, c->slot);
        switch (c->kind) {
            case COLD_INC: x64_sub_ri(b, ls, 1); break;
            case COLD_SUB_SELF: x64_sub_rr(b, ls, v22_local_gpr(A, c->other)); break;
            case COLD_ADD_SELF: x64_add_rr(b, ls, v22_local_gpr(A, c->other)); break;
            case COLD_SUB_R11: x64_sub_rr(b, ls, X64_R11); break;
            case 5: break; /* COLD_DEOPT: locals already hold the pre-block values */
            default: break;
        }
        x64_jmp(b, v22_deopt_lbl(cg, c->deopt_idx));
    }
}

static int v22_try_int_selfop(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 3 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i], *rhs = &A->insns[i + 1];
    const V22Insn *op = &A->insns[i + 2], *st = &A->insns[i + 3];
    if (ld->op != OP_LOAD_LOCAL || (op->op != OP_ADD && op->op != OP_SUB)) return 0;
    if (op->res_type != VT_INT || st->op != OP_STORE_LOCAL || st->a != ld->a) return 0;
    if (rhs->op != OP_LOAD_LOCAL) return 0;
    if (rhs->is_target || op->is_target || st->is_target) return 0;
    int s = (int)ld->a, x = (int)rhs->a;
    if (s < 0 || s >= V22_MAX_SLOTS || x < 0 || x >= V22_MAX_SLOTS) return 0;
    if (A->slots[s].type != VT_INT || A->slots[x].type != VT_INT) return 0;
    int D = ld->depth;
    if (rhs->depth != D + 1 || op->depth != D + 2 || st->depth != D + 1) return 0;
    X64Buf *b = cg->b;
    if (s != x) {
        int ls = v22_local_gpr(A, s), lx = v22_local_gpr(A, x);
        int kind = (op->op == OP_ADD) ? COLD_SUB_SELF : COLD_ADD_SELF;
        int cold = v22_cold_label(cg, kind, s, x, i);
        if (op->op == OP_ADD) x64_add_rr(b, ls, lx);
        else x64_sub_rr(b, ls, lx);
        if (cold >= 0) x64_jcc(b, X64_CC_O, cold);
        else {
            int ok = x64_new_label(b);
            x64_jcc(b, X64_CC_NO, ok);
            if (op->op == OP_ADD) x64_sub_rr(b, ls, lx);
            else x64_add_rr(b, ls, lx);
            x64_jmp(b, v22_deopt_lbl(cg, i));
            x64_bind(b, ok);
        }
    } else {
        x64_mov_rr(b, X64_R11, v22_local_gpr(A, s));
        if (op->op == OP_ADD) x64_add_rr(b, X64_R11, v22_local_gpr(A, x));
        else x64_sub_rr(b, X64_R11, v22_local_gpr(A, x));
        x64_jcc(b, X64_CC_O, v22_deopt_lbl(cg, i));
        x64_mov_rr(b, v22_local_gpr(A, s), X64_R11);
    }
    A->slots[s].modified = 1;
    *skip_n = 3;
    return 1;
}

/* Whole-body map kernel: a[i] = a[i] * k + c */
static int v22_try_map_body(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (!cg->arr_cached || A->f32_mode || i + 9 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *l1 = &A->insns[i + 1], *l2 = &A->insns[i + 2];
    const V22Insn *l3 = &A->insns[i + 3], *lx = &A->insns[i + 4], *pk = &A->insns[i + 5];
    const V22Insn *mul = &A->insns[i + 6], *pc = &A->insns[i + 7];
    const V22Insn *add = &A->insns[i + 8], *stx = &A->insns[i + 9];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        l3->op != OP_LOAD_LOCAL || lx->op != OP_LOAD_INDEX || pk->op != OP_PUSH_F64 ||
        mul->op != OP_MUL || pc->op != OP_PUSH_F64 || add->op != OP_ADD ||
        stx->op != OP_STORE_INDEX) return 0;
    if (l0->a != l2->a || l1->a != l3->a) return 0;
    int arr = (int)l0->a, idx = (int)l1->a;
    if (arr < 0 || arr >= V22_MAX_SLOTS || idx < 0 || idx >= V22_MAX_SLOTS) return 0;
    if (A->slots[arr].type != VT_ARR || A->slots[idx].type != VT_INT) return 0;
    for (int k = 1; k <= 9; k++) if (A->insns[i + k].is_target) return 0;
    int D = l0->depth;
    if (l1->depth != D + 1 || l2->depth != D + 2 || l3->depth != D + 3 ||
        lx->depth != D + 4 || pk->depth != D + 3 || mul->depth != D + 4 ||
        pc->depth != D + 3 || add->depth != D + 4 || stx->depth != D + 3) return 0;
    if (lx->st_src[D + 2] != arr || lx->st_src[D + 3] != idx) return 0;
    if (stx->st_src[D] != arr || stx->st_src[D + 1] != idx) return 0;
    if (mul->res_type != VT_F64 || add->res_type != VT_F64) return 0;
    int sk = cg->pool_slot[i + 5], sc = cg->pool_slot[i + 7];
    if (sk < 0 || sc < 0) return 0;
    int abase = v22_local_arr(A, arr);
    int idxg = v22_local_gpr(A, idx);
    int dst = v22_stk_xmm(D + 2);
    X64Buf *b = cg->b;
    if (cg->vex) x64_vmovsd_xmi(b, dst, abase, idxg, 3, 0);
    else x64_movsd_xmi(b, dst, abase, idxg, 3, 0);
    if (cg->fma_ok) {
        if (cg->vex) {
            x64_vmovsd_xm(b, X64_XMM6, X64_RSP, cg->pool_off[sk]);
            x64_vfmadd213sd_m(b, dst, X64_XMM6, X64_RSP, cg->pool_off[sc]);
        } else {
            x64_movsd_xm(b, X64_XMM6, X64_RSP, cg->pool_off[sk]);
            x64_movsd_xm(b, X64_XMM7, X64_RSP, cg->pool_off[sc]);
            x64_vfmaddsd(b, dst, X64_XMM6, X64_XMM7);
        }
    } else if (cg->vex) {
        x64_vmulsd_m(b, dst, dst, X64_RSP, cg->pool_off[sk]);
        x64_vaddsd_m(b, dst, dst, X64_RSP, cg->pool_off[sc]);
    } else {
        x64_mulsd_m(b, dst, X64_RSP, cg->pool_off[sk]);
        x64_addsd_m(b, dst, X64_RSP, cg->pool_off[sc]);
    }
    if (cg->vex) x64_vmovsd_mxi(b, abase, idxg, 3, 0, dst);
    else x64_movsd_mxi(b, abase, idxg, 3, 0, dst);
    *skip_n = 9;
    return 1;
}

/* Whole-body FP reduction: s = s + a[i]  or  s = s + a[i] * k */
static int v22_try_reduce_body(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (!cg->arr_cached || i + 5 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *l1 = &A->insns[i + 1], *l2 = &A->insns[i + 2];
    const V22Insn *lx = &A->insns[i + 3];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        lx->op != OP_LOAD_INDEX) return 0;
    int s = (int)l0->a, arr = (int)l1->a, idx = (int)l2->a;
    if (s < 0 || s >= V22_MAX_SLOTS || arr < 0 || arr >= V22_MAX_SLOTS ||
        idx < 0 || idx >= V22_MAX_SLOTS) return 0;
    int lt = A->slots[s].type;
    if (lt != VT_F64 && lt != VT_F32 && lt != VT_ANY) return 0;
    if (A->slots[arr].type != VT_ARR || A->slots[idx].type != VT_INT) return 0;
    int f32 = A->f32_mode;
    if (f32 ? lt != VT_F32 : lt == VT_F32) return 0;
    int D = l0->depth;
    if (l1->depth != D + 1 || l2->depth != D + 2 || lx->depth != D + 3) return 0;
    if (lx->st_src[D + 1] != arr || lx->st_src[D + 2] != idx) return 0;
    int nn = 6;
    const V22Insn *add, *st;
    const V22Insn *pk = NULL, *mul = NULL;
    if (A->insns[i + 4].op == OP_PUSH_F64 && A->insns[i + 5].op == OP_MUL &&
        i + 7 < A->ninsns && A->insns[i + 6].op == OP_ADD &&
        A->insns[i + 7].op == OP_STORE_LOCAL) {
        pk = &A->insns[i + 4]; mul = &A->insns[i + 5]; add = &A->insns[i + 6]; st = &A->insns[i + 7];
        if (pk->depth != D + 2 || mul->depth != D + 3 || add->depth != D + 2) return 0;
        if (mul->res_type != add->res_type || !v22_is_fp(mul->res_type)) return 0;
        if (A->insns[i + 4].is_target || mul->is_target || add->is_target || st->is_target) return 0;
        nn = 8;
    } else if (A->insns[i + 4].op == OP_ADD && A->insns[i + 5].op == OP_STORE_LOCAL) {
        add = &A->insns[i + 4]; st = &A->insns[i + 5];
        if (add->depth != D + 2) return 0;
        if (!v22_is_fp(add->res_type)) return 0;
        if (add->is_target || st->is_target) return 0;
        nn = 6;
    } else {
        return 0;
    }
    if ((int)st->a != s || st->depth != D + 1) return 0;
    if (add->st_src[D] != s) return 0;
    if (pk) {
        int add_rt = add->res_type;
        if (add_rt == VT_F32) { if (!f32) return 0; }
        else if (f32) return 0;
    } else {
        if (add->res_type == VT_F32) { if (!f32) return 0; }
        else if (f32) return 0;
    }
    for (int k = 1; k < nn; k++) if (A->insns[i + k].is_target) return 0;
    int abase = v22_local_arr(A, arr);
    int idxg = v22_local_gpr(A, idx);
    int ls = v22_local_xmm(A, s);
    X64Buf *b = cg->b;
    if (pk) {
        int koff = cg->pool_off[cg->pool_slot[i + 4]];
        if (f32) {
            if (cg->vex) {
                x64_vcvtsd2ss_xmi(b, X64_XMM6, X64_XMM6, abase, idxg, 3, 0);
                x64_vmovss_xm(b, X64_XMM7, X64_RSP, koff);
                if (cg->fma_ok) x64_vfmadd231ss(b, ls, X64_XMM6, X64_XMM7);
                else { x64_vmulss(b, X64_XMM6, X64_XMM6, X64_XMM7); x64_vaddss(b, ls, ls, X64_XMM6); }
            } else {
                x64_movsd_xmi(b, X64_XMM6, abase, idxg, 3, 0);
                x64_cvtsd2ss(b, X64_XMM6, X64_XMM6);
                x64_movss_xm(b, X64_XMM7, X64_RSP, koff);
                x64_mulss(b, X64_XMM6, X64_XMM7);
                x64_addss(b, ls, X64_XMM6);
            }
        } else if (cg->vex) {
            x64_vmovsd_xmi(b, X64_XMM6, abase, idxg, 3, 0);
            if (cg->fma_ok) {
                x64_vmovsd_xm(b, X64_XMM7, X64_RSP, koff);
                x64_vfmadd231sd(b, ls, X64_XMM6, X64_XMM7);
            } else {
                x64_vmulsd_m(b, X64_XMM6, X64_XMM6, X64_RSP, koff);
                x64_vaddsd(b, ls, ls, X64_XMM6);
            }
        } else {
            x64_movsd_xmi(b, X64_XMM6, abase, idxg, 3, 0);
            x64_mulsd_m(b, X64_XMM6, X64_RSP, koff);
            x64_addsd(b, ls, X64_XMM6);
        }
    } else {
        if (f32) {
            if (cg->vex) {
                x64_vcvtsd2ss_xmi(b, X64_XMM6, X64_XMM6, abase, idxg, 3, 0);
                x64_vaddss(b, ls, ls, X64_XMM6);
            } else {
                x64_movsd_xmi(b, X64_XMM6, abase, idxg, 3, 0);
                x64_cvtsd2ss(b, X64_XMM6, X64_XMM6);
                x64_addss(b, ls, X64_XMM6);
            }
        } else if (cg->vex) {
            x64_vaddsd_xmi(b, ls, ls, abase, idxg, 3, 0);
        } else {
            x64_movsd_xmi(b, X64_XMM6, abase, idxg, 3, 0);
            x64_addsd(b, ls, X64_XMM6);
        }
    }
    A->slots[s].modified = 1;
    *skip_n = nn - 1;
    return 1;
}

/* Match the same whole-body reduction shape for opt-in reassociation.
 * kind 1: s = s + a[i]; kind 2: s = s + a[i] * K;
 * kind 3 (v22.4): s = s + a[i] * b[i]  (dot2; *out_arr2 carries b). */
static int v22_match_fast_reduce(V22Info *A, int i, int *out_kind, int *out_f32,
                                 int *out_s, int *out_arr, int *out_idx, int *out_kidx,
                                 int *out_arr2, int *out_len) {
    if (!A->bce_ok || i + 5 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *l1 = &A->insns[i + 1], *l2 = &A->insns[i + 2];
    const V22Insn *lx = &A->insns[i + 3];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        lx->op != OP_LOAD_INDEX) return 0;
    int s = (int)l0->a, arr = (int)l1->a, idx = (int)l2->a;
    if (s < 0 || s >= V22_MAX_SLOTS || arr < 0 || arr >= V22_MAX_SLOTS ||
        idx < 0 || idx >= V22_MAX_SLOTS) return 0;
    int lt = A->slots[s].type;
    if (lt != VT_F64 && lt != VT_F32 && lt != VT_ANY) return 0;
    if (A->slots[arr].type != VT_ARR || A->slots[idx].type != VT_INT) return 0;
    if (A->slots[s].reg != 0) return 0;
    int f32 = A->f32_mode;
    if (f32 ? lt != VT_F32 : lt == VT_F32) return 0;
    int D = l0->depth;
    if (D != 0) return 0;
    if (l1->depth != D + 1 || l2->depth != D + 2 || lx->depth != D + 3) return 0;
    if (lx->st_src[D + 1] != arr || lx->st_src[D + 2] != idx) return 0;
    int kind = 1, kidx = -1, arr2 = -1;
    int nn;
    if (A->insns[i + 4].op == OP_PUSH_F64 && i + 7 < A->ninsns &&
        A->insns[i + 5].op == OP_MUL && A->insns[i + 6].op == OP_ADD &&
        A->insns[i + 7].op == OP_STORE_LOCAL) {
        int want = f32 ? VT_F32 : VT_F64;
        const V22Insn *pk = &A->insns[i + 4], *mul = &A->insns[i + 5], *add = &A->insns[i + 6];
        const V22Insn *st = &A->insns[i + 7];
        if (pk->depth != D + 2 || mul->depth != D + 3 || add->depth != D + 2 || st->depth != D + 1)
            return 0;
        if (add->st_src[D] != s || add->res_type != want || mul->res_type != want) return 0;
        kind = 2; kidx = i + 4; nn = 8;
    } else if (!f32 && i + 9 < A->ninsns && A->insns[i + 4].op == OP_LOAD_LOCAL &&
               A->insns[i + 5].op == OP_LOAD_LOCAL && A->insns[i + 6].op == OP_LOAD_INDEX &&
               A->insns[i + 7].op == OP_MUL && A->insns[i + 8].op == OP_ADD &&
               A->insns[i + 9].op == OP_STORE_LOCAL) {
        /* dot2: s = s + a[i] * b[i] */
        int b = (int)A->insns[i + 4].a, idx2 = (int)A->insns[i + 5].a;
        const V22Insn *lb = &A->insns[i + 4], *l2i = &A->insns[i + 5], *lx2 = &A->insns[i + 6];
        const V22Insn *mul = &A->insns[i + 7], *add = &A->insns[i + 8], *st = &A->insns[i + 9];
        if (b < 0 || b >= V22_MAX_SLOTS || A->slots[b].type != VT_ARR) return 0;
        if (idx2 != idx) return 0;
        if (lb->depth != D + 2 || l2i->depth != D + 3 || lx2->depth != D + 4 ||
            mul->depth != D + 3 || add->depth != D + 2 || st->depth != D + 1) return 0;
        if (lx2->st_src[D + 2] != b || lx2->st_src[D + 3] != idx) return 0;
        if (mul->res_type != VT_F64 || add->res_type != VT_F64) return 0;
        if (add->st_src[D] != s || (int)st->a != s) return 0;
        kind = 3; arr2 = b; nn = 10;
    } else if (A->insns[i + 4].op == OP_ADD && A->insns[i + 5].op == OP_STORE_LOCAL) {
        const V22Insn *add = &A->insns[i + 4], *st = &A->insns[i + 5];
        if (add->depth != D + 2 || st->depth != D + 1 || add->st_src[D] != s) return 0;
        if (f32 ? add->res_type != VT_F32 : add->res_type == VT_F32) return 0;
        nn = 6;
    } else {
        return 0;
    }
    *out_kind = kind; *out_f32 = f32; *out_s = s; *out_arr = arr; *out_idx = idx; *out_kidx = kidx;
    *out_arr2 = arr2;
    *out_len = nn;
    return 1;
}

/* Match a whole rotated loop body that is exactly `a[i] = a[i] * K + C`
 * (the 10-instruction OP_LOAD_LOCAL x4 / LOAD_INDEX / PUSH_F64 / MUL /
 * PUSH_F64 / ADD / STORE_INDEX shape). Only used with AVX2 (v2+) targets. */
static int v22_match_map_loop(V22Info *A, int i, int *out_arr, int *out_idx,
                              int *out_kidx, int *out_kcidx, int *out_len) {
    if (!A->bce_ok || i + 9 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *l1 = &A->insns[i + 1], *l2 = &A->insns[i + 2];
    const V22Insn *l3 = &A->insns[i + 3], *lx = &A->insns[i + 4], *pk = &A->insns[i + 5];
    const V22Insn *mul = &A->insns[i + 6], *pc = &A->insns[i + 7];
    const V22Insn *add = &A->insns[i + 8], *stx = &A->insns[i + 9];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        l3->op != OP_LOAD_LOCAL || lx->op != OP_LOAD_INDEX || pk->op != OP_PUSH_F64 ||
        mul->op != OP_MUL || pc->op != OP_PUSH_F64 || add->op != OP_ADD ||
        stx->op != OP_STORE_INDEX) return 0;
    if (l0->a != l2->a || l1->a != l3->a) return 0;
    int arr = (int)l0->a, idx = (int)l1->a;
    if (arr < 0 || arr >= V22_MAX_SLOTS || idx < 0 || idx >= V22_MAX_SLOTS) return 0;
    if (A->slots[arr].type != VT_ARR || A->slots[idx].type != VT_INT) return 0;
    if (idx != A->bce_ind_slot) return 0;
    for (int k = 1; k <= 9; k++) if (A->insns[i + k].is_target) return 0;
    int D = l0->depth;
    if (D != 0) return 0;
    if (l1->depth != D + 1 || l2->depth != D + 2 || l3->depth != D + 3 ||
        lx->depth != D + 4 || pk->depth != D + 3 || mul->depth != D + 4 ||
        pc->depth != D + 3 || add->depth != D + 4 || stx->depth != D + 3) return 0;
    if (lx->st_src[D + 2] != arr || lx->st_src[D + 3] != idx) return 0;
    if (stx->st_src[D] != arr || stx->st_src[D + 1] != idx) return 0;
    int want = A->f32_mode ? VT_F32 : VT_F64;
    if (mul->res_type != want || add->res_type != want) return 0;
    *out_arr = arr; *out_idx = idx; *out_kidx = i + 5; *out_kcidx = i + 7; *out_len = 10;
    return 1;
}

/* AVX2 map loop: 4 doubles per iteration (a[i] = a[i]*K + C), scalar tail.
 * Element-wise and order-preserving, so it is bit-identical to the scalar
 * body in the default (strict IEEE) mode. */
static void v22_emit_vec_map(V22Cg *cg, int idx_slot, int bound_slot, int arr_slot,
                             int kidx, int kcidx, int scalar_lbl, int exit_lbl) {
    V22Info *A = cg->A;
    X64Buf *b = cg->b;
    int idxg = v22_local_gpr(A, idx_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int abase = v22_local_arr(A, arr_slot);
    int koff = cg->pool_off[cg->pool_slot[kidx]];
    int coff = cg->pool_off[cg->pool_slot[kcidx]];
    x64_mov_rr(b, X64_RAX, idxg);
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, X64_RAX);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_L, scalar_lbl);
    if (A->f32_mode) {
        /* v22.4: 4 x f64 -> 4 x f32, compute in f32, widen back and store. */
        x64_vbroadcastss_ym(b, X64_XMM1, X64_RSP, koff);
        x64_vbroadcastss_ym(b, X64_XMM2, X64_RSP, coff);
        while ((b->len & 31) != 0) x64_nop(b);
        int vlbl = x64_new_label(b);
        x64_bind(b, vlbl);
        x64_vmovupd_ymr(b, X64_XMM0, abase, idxg, 3, 0);
        x64_vcvtpd2ps(b, X64_XMM0, X64_XMM0);
        if (cg->fma_ok) x64_vfmadd213ps(b, X64_XMM0, X64_XMM1, X64_XMM2);
        else {
            x64_vmulps(b, X64_XMM0, X64_XMM0, X64_XMM1);
            x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM2);
        }
        x64_vcvtps2pd(b, X64_XMM0, X64_XMM0);
        x64_vmovupd_mry(b, abase, idxg, 3, 0, X64_XMM0);
        x64_add_ri(b, idxg, 4);
        x64_sub_ri(b, X64_RCX, 4);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_GE, vlbl);
        x64_vzeroupper(b);
        x64_test_rr(b, X64_RCX, X64_RCX);
        x64_jcc(b, X64_CC_E, exit_lbl);
        return;
    }
    x64_vbroadcastsd_ym(b, X64_XMM1, X64_RSP, koff);
    x64_vbroadcastsd_ym(b, X64_XMM2, X64_RSP, coff);
    int small_lbl = x64_new_label(b), done_lbl = x64_new_label(b);
    x64_cmp_ri(b, X64_RCX, 8);
    x64_jcc(b, X64_CC_L, small_lbl);
    while ((b->len & 31) != 0) x64_nop(b);
    int vlbl = x64_new_label(b);
    x64_bind(b, vlbl);
    x64_vmovupd_ymr(b, X64_XMM0, abase, idxg, 3, 0);
    x64_vmovupd_ymr(b, X64_XMM3, abase, idxg, 3, 32);
    if (cg->fma_ok) {
        x64_vfmadd213pd(b, X64_XMM0, X64_XMM1, X64_XMM2);
        x64_vfmadd213pd(b, X64_XMM3, X64_XMM1, X64_XMM2);
    } else {
        x64_vmulpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
        x64_vmulpd(b, X64_XMM3, X64_XMM3, X64_XMM1);
        x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM2);
        x64_vaddpd(b, X64_XMM3, X64_XMM3, X64_XMM2);
    }
    x64_vmovupd_mry(b, abase, idxg, 3, 0, X64_XMM0);
    x64_vmovupd_mry(b, abase, idxg, 3, 32, X64_XMM3);
    x64_add_ri(b, idxg, 8);
    x64_sub_ri(b, X64_RCX, 8);
    x64_cmp_ri(b, X64_RCX, 8);
    x64_jcc(b, X64_CC_GE, vlbl);
    x64_bind(b, small_lbl);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_L, done_lbl);
    x64_vmovupd_ymr(b, X64_XMM0, abase, idxg, 3, 0);
    if (cg->fma_ok) {
        x64_vfmadd213pd(b, X64_XMM0, X64_XMM1, X64_XMM2);
    } else {
        x64_vmulpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
        x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM2);
    }
    x64_vmovupd_mry(b, abase, idxg, 3, 0, X64_XMM0);
    x64_add_ri(b, idxg, 4);
    x64_sub_ri(b, X64_RCX, 4);
    x64_bind(b, done_lbl);
    x64_vzeroupper(b);
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, exit_lbl);
}

/* v22.4 two-array element-wise kernels:
 *   kind 1: dst[i] = a[i] + b[i]
 *   kind 2: dst[i] = a[i] * b[i]
 *   kind 3: dst[i] = a[i] * K + b[i]
 *   kind 4: dst[i] = a[i] + K * b[i]   (axpy when dst == a)
 * Element-wise and order-preserving: bit-identical to the scalar body. */
static int v22_match_map2_loop(V22Info *A, int i, int *out_kind, int *out_dst, int *out_a,
                               int *out_b, int *out_idx, int *out_kidx, int *out_len) {
    if (!A->bce_ok || i + 9 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *l1 = &A->insns[i + 1], *l2 = &A->insns[i + 2];
    const V22Insn *l3 = &A->insns[i + 3], *lx = &A->insns[i + 4];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        l3->op != OP_LOAD_LOCAL || lx->op != OP_LOAD_INDEX) return 0;
    int dst = (int)l0->a, idx = (int)l1->a, a = (int)l2->a;
    if (dst < 0 || dst >= V22_MAX_SLOTS || a < 0 || a >= V22_MAX_SLOTS ||
        idx < 0 || idx >= V22_MAX_SLOTS) return 0;
    if (A->slots[dst].type != VT_ARR || A->slots[a].type != VT_ARR ||
        A->slots[idx].type != VT_INT) return 0;
    if (idx != A->bce_ind_slot) return 0;
    if (l2->a != l3->a) return 0;
    int D = l0->depth;
    if (D != 0) return 0;
    if (l1->depth != D + 1 || l2->depth != D + 2 || l3->depth != D + 3 ||
        lx->depth != D + 4) return 0;
    if (lx->st_src[D + 2] != a || lx->st_src[D + 3] != idx) return 0;
    if (A->insns[i + 5].op == OP_LOAD_LOCAL) {
        const V22Insn *lb = &A->insns[i + 5], *li = &A->insns[i + 6];
        const V22Insn *lx2 = &A->insns[i + 7], *op = &A->insns[i + 8], *stx = &A->insns[i + 9];
        if (li->op != OP_LOAD_LOCAL || lx2->op != OP_LOAD_INDEX || stx->op != OP_STORE_INDEX)
            return 0;
        if (op->op != OP_ADD && op->op != OP_MUL) return 0;
        int bslot = (int)lb->a;
        if (bslot < 0 || bslot >= V22_MAX_SLOTS || A->slots[bslot].type != VT_ARR) return 0;
        if (li->a != idx) return 0;
        if (lb->depth != D + 3 || li->depth != D + 4 || lx2->depth != D + 5 ||
            op->depth != D + 4 || stx->depth != D + 3) return 0;
        if (lx2->st_src[D + 3] != bslot || lx2->st_src[D + 4] != idx) return 0;
        if (stx->st_src[D] != dst || stx->st_src[D + 1] != idx) return 0;
        if (op->res_type != (A->f32_mode ? VT_F32 : VT_F64)) return 0;
        for (int k = 1; k <= 9; k++) if (A->insns[i + k].is_target) return 0;
        *out_kind = (op->op == OP_ADD) ? 1 : 2;
        *out_dst = dst; *out_a = a; *out_b = bslot; *out_idx = idx; *out_kidx = -1; *out_len = 10;
        return 1;
    }
    if (i + 11 >= A->ninsns) return 0;
    if (A->insns[i + 5].op != OP_PUSH_F64 || A->insns[i + 6].op != OP_MUL ||
        A->insns[i + 7].op != OP_LOAD_LOCAL || A->insns[i + 8].op != OP_LOAD_LOCAL ||
        A->insns[i + 9].op != OP_LOAD_INDEX || A->insns[i + 10].op != OP_ADD ||
        A->insns[i + 11].op != OP_STORE_INDEX) return 0;
    /* dst[i] = a[i] * K + b[i] */
    const V22Insn *pk = &A->insns[i + 5], *mul = &A->insns[i + 6], *lb = &A->insns[i + 7];
    const V22Insn *li = &A->insns[i + 8], *lx2 = &A->insns[i + 9], *add = &A->insns[i + 10];
    const V22Insn *stx = &A->insns[i + 11];
    int bslot = (int)lb->a;
    if (bslot < 0 || bslot >= V22_MAX_SLOTS || A->slots[bslot].type != VT_ARR) return 0;
    if (li->a != idx) return 0;
    if (pk->depth != D + 3 || mul->depth != D + 4 || lb->depth != D + 3 ||
        li->depth != D + 4 || lx2->depth != D + 5 || add->depth != D + 4 ||
        stx->depth != D + 3) return 0;
    int mwant = A->f32_mode ? VT_F32 : VT_F64;
    if (mul->res_type != mwant || add->res_type != mwant) return 0;
    if (lx2->st_src[D + 3] != bslot || lx2->st_src[D + 4] != idx) return 0;
    if (stx->st_src[D] != dst || stx->st_src[D + 1] != idx) return 0;
    for (int k = 1; k <= 11; k++) if (A->insns[i + k].is_target) return 0;
    *out_kind = 3;
    *out_dst = dst; *out_a = a; *out_b = bslot; *out_idx = idx; *out_kidx = i + 5; *out_len = 12;
    return 1;
}

/* dst[i] = a[i] + K * b[i] (12 insns; shape: LX, PUSH, LOAD, LOAD, LX, MUL, ADD, STX) */
static int v22_match_axpy_loop(V22Info *A, int i, int *out_dst, int *out_a, int *out_b,
                               int *out_idx, int *out_kidx, int *out_len) {
    if (!A->bce_ok || i + 11 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *l1 = &A->insns[i + 1], *l2 = &A->insns[i + 2];
    const V22Insn *l3 = &A->insns[i + 3], *lx = &A->insns[i + 4], *pk = &A->insns[i + 5];
    const V22Insn *lb = &A->insns[i + 6], *li = &A->insns[i + 7];
    const V22Insn *lx2 = &A->insns[i + 8], *mul = &A->insns[i + 9], *add = &A->insns[i + 10];
    const V22Insn *stx = &A->insns[i + 11];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        l3->op != OP_LOAD_LOCAL || lx->op != OP_LOAD_INDEX || pk->op != OP_PUSH_F64 ||
        lb->op != OP_LOAD_LOCAL || li->op != OP_LOAD_LOCAL || lx2->op != OP_LOAD_INDEX ||
        mul->op != OP_MUL || add->op != OP_ADD || stx->op != OP_STORE_INDEX) return 0;
    int dst = (int)l0->a, idx = (int)l1->a, a = (int)l2->a, bslot = (int)lb->a;
    if (dst < 0 || dst >= V22_MAX_SLOTS || a < 0 || a >= V22_MAX_SLOTS ||
        bslot < 0 || bslot >= V22_MAX_SLOTS || idx < 0 || idx >= V22_MAX_SLOTS) return 0;
    if (A->slots[dst].type != VT_ARR || A->slots[a].type != VT_ARR ||
        A->slots[bslot].type != VT_ARR || A->slots[idx].type != VT_INT) return 0;
    if (idx != A->bce_ind_slot || l2->a != l3->a || li->a != idx) return 0;
    int D = l0->depth;
    if (D != 0) return 0;
    if (l1->depth != D + 1 || l2->depth != D + 2 || l3->depth != D + 3 ||
        lx->depth != D + 4 || pk->depth != D + 3 || lb->depth != D + 4 ||
        li->depth != D + 5 || lx2->depth != D + 6 || mul->depth != D + 5 ||
        add->depth != D + 4 || stx->depth != D + 3) return 0;
    if (lx->st_src[D + 2] != a || lx->st_src[D + 3] != idx) return 0;
    if (lx2->st_src[D + 4] != bslot || lx2->st_src[D + 5] != idx) return 0;
    int awant = A->f32_mode ? VT_F32 : VT_F64;
    if (mul->res_type != awant || add->res_type != awant) return 0;
    /* ADD must combine the y[i] slot (D+2) with the K*x[i] product (D+3) */
    if (add->st_src[D + 2] != -1) return 0;
    if (add->st_src[D + 3] != -1) return 0;
    if (stx->st_src[D] != dst || stx->st_src[D + 1] != idx) return 0;
    for (int k = 1; k <= 11; k++) if (A->insns[i + k].is_target) return 0;
    *out_dst = dst; *out_a = a; *out_b = bslot; *out_idx = idx; *out_kidx = i + 5; *out_len = 12;
    return 1;
}

/* AVX2 map2 loop: 4 doubles per iteration, scalar tail via rot_body_lbl. */
static void v22_emit_vec_map2(V22Cg *cg, int idx_slot, int bound_slot, int kind,
                              int dst_slot, int a_slot, int b_slot, int kidx,
                              int scalar_lbl, int exit_lbl) {
    V22Info *A = cg->A;
    X64Buf *b = cg->b;
    int idxg = v22_local_gpr(A, idx_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int adst = v22_local_arr(A, dst_slot);
    int aa = v22_local_arr(A, a_slot);
    int ab = v22_local_arr(A, b_slot);
    int koff = (kind == 3 || kind == 4) ? cg->pool_off[cg->pool_slot[kidx]] : -1;
    x64_mov_rr(b, X64_RAX, idxg);
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, X64_RAX);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_L, scalar_lbl);
    if (A->f32_mode) {
        if (kind == 3 || kind == 4) x64_vbroadcastss_ym(b, X64_XMM5, X64_RSP, koff);
        while ((b->len & 31) != 0) x64_nop(b);
        int vlbl = x64_new_label(b);
        x64_bind(b, vlbl);
        x64_vmovupd_ymr(b, X64_XMM0, aa, idxg, 3, 0);
        x64_vmovupd_ymr(b, X64_XMM1, ab, idxg, 3, 0);
        x64_vcvtpd2ps(b, X64_XMM0, X64_XMM0);
        x64_vcvtpd2ps(b, X64_XMM1, X64_XMM1);
        int res = X64_XMM0;
        if (kind == 1) {
            x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM1);
        } else if (kind == 2) {
            x64_vmulps(b, X64_XMM0, X64_XMM0, X64_XMM1);
        } else if (kind == 3) {
            if (cg->fma_ok) { x64_vfmadd231ps(b, X64_XMM1, X64_XMM0, X64_XMM5); res = X64_XMM1; }
            else {
                x64_vmulps(b, X64_XMM0, X64_XMM0, X64_XMM5);
                x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM1);
            }
        } else {
            if (cg->fma_ok) x64_vfmadd231ps(b, X64_XMM0, X64_XMM1, X64_XMM5);
            else {
                x64_vmulps(b, X64_XMM1, X64_XMM1, X64_XMM5);
                x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM1);
            }
        }
        x64_vcvtps2pd(b, X64_XMM0, res);
        x64_vmovupd_mry(b, adst, idxg, 3, 0, X64_XMM0);
        x64_add_ri(b, idxg, 4);
        x64_sub_ri(b, X64_RCX, 4);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_GE, vlbl);
        x64_vzeroupper(b);
        x64_test_rr(b, X64_RCX, X64_RCX);
        x64_jcc(b, X64_CC_E, exit_lbl);
        return;
    }
    if (kind == 3 || kind == 4) x64_vbroadcastsd_ym(b, X64_XMM5, X64_RSP, koff);
    while ((b->len & 31) != 0) x64_nop(b);
    int vlbl = x64_new_label(b);
    x64_bind(b, vlbl);
    x64_vmovupd_ymr(b, X64_XMM0, aa, idxg, 3, 0);
    x64_vmovupd_ymr(b, X64_XMM1, ab, idxg, 3, 0);
    if (kind == 1) {
        x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
    } else if (kind == 2) {
        x64_vmulpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
    } else if (kind == 3) {
        if (cg->fma_ok) x64_vfmadd213pd(b, X64_XMM0, X64_XMM5, X64_XMM1);
        else {
            x64_vmulpd(b, X64_XMM0, X64_XMM0, X64_XMM5);
            x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
        }
    } else {
        if (cg->fma_ok) x64_vfmadd231pd(b, X64_XMM0, X64_XMM1, X64_XMM5);
        else {
            x64_vmulpd(b, X64_XMM1, X64_XMM1, X64_XMM5);
            x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
        }
    }
    x64_vmovupd_mry(b, adst, idxg, 3, 0, X64_XMM0);
    x64_add_ri(b, idxg, 4);
    x64_sub_ri(b, X64_RCX, 4);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_GE, vlbl);
    x64_vzeroupper(b);
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, exit_lbl);
}

/* v22.4 in-place unary map: a[i] = sqrt|abs|floor|ceil(a[i]) (7 insns). */
static int v22_match_unary_map_loop(const V22LoopEnv *env, V22Info *A, int i, int *out_kind,
                                    int *out_arr, int *out_idx, int *out_len) {
    if (!A->bce_ok || A->f32_mode || i + 6 >= A->ninsns) return 0;
    const V22Insn *l0 = &A->insns[i], *l1 = &A->insns[i + 1], *l2 = &A->insns[i + 2];
    const V22Insn *l3 = &A->insns[i + 3], *lx = &A->insns[i + 4], *call = &A->insns[i + 5];
    const V22Insn *stx = &A->insns[i + 6];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        l3->op != OP_LOAD_LOCAL || lx->op != OP_LOAD_INDEX || call->op != OP_CALL ||
        stx->op != OP_STORE_INDEX) return 0;
    if (l0->a != l2->a || l1->a != l3->a) return 0;
    int arr = (int)l0->a, idx = (int)l1->a;
    if (arr < 0 || arr >= V22_MAX_SLOTS || idx < 0 || idx >= V22_MAX_SLOTS) return 0;
    if (A->slots[arr].type != VT_ARR || A->slots[idx].type != VT_INT) return 0;
    if (idx != A->bce_ind_slot) return 0;
    int D = l0->depth;
    if (D != 0) return 0;
    if (l1->depth != D + 1 || l2->depth != D + 2 || l3->depth != D + 3 ||
        lx->depth != D + 4 || call->depth != D + 3 || stx->depth != D + 3) return 0;
    if (call->b != 1) return 0;
    int kind = v22_builtin_unary_kind(env, call->a);
    if (kind <= 0) return 0;
    if (lx->st_src[D + 2] != arr || lx->st_src[D + 3] != idx) return 0;
    if (stx->st_src[D] != arr || stx->st_src[D + 1] != idx) return 0;
    if (call->res_type != VT_F64) return 0;
    for (int k = 1; k <= 6; k++) if (A->insns[i + k].is_target) return 0;
    *out_kind = kind; *out_arr = arr; *out_idx = idx; *out_len = 7;
    return 1;
}

/* AVX2 unary map: 4 doubles per iteration, scalar tail via rot_body_lbl. */
static void v22_emit_vec_unary_map(V22Cg *cg, int idx_slot, int bound_slot, int kind,
                                   int arr_slot, int scalar_lbl, int exit_lbl) {
    V22Info *A = cg->A;
    X64Buf *b = cg->b;
    int idxg = v22_local_gpr(A, idx_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int abase = v22_local_arr(A, arr_slot);
    x64_mov_rr(b, X64_RAX, idxg);
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, X64_RAX);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_L, scalar_lbl);
    if (kind == 2) {
        x64_mov_abs(b, X64_R11, 0x7FFFFFFFFFFFFFFFULL);
        x64_vmovq_xr(b, X64_XMM7, X64_R11);
        x64_vpbroadcastq_xx(b, X64_XMM7, X64_XMM7);
    }
    while ((b->len & 31) != 0) x64_nop(b);
    int vlbl = x64_new_label(b);
    x64_bind(b, vlbl);
    x64_vmovupd_ymr(b, X64_XMM0, abase, idxg, 3, 0);
    if (kind == 1) x64_vsqrtpd(b, X64_XMM0, X64_XMM0);
    else if (kind == 2) x64_vandpd(b, X64_XMM0, X64_XMM0, X64_XMM7);
    else if (kind == 3) x64_vroundpd(b, X64_XMM0, X64_XMM0, 1);
    else x64_vroundpd(b, X64_XMM0, X64_XMM0, 2);
    x64_vmovupd_mry(b, abase, idxg, 3, 0, X64_XMM0);
    x64_add_ri(b, idxg, 4);
    x64_sub_ri(b, X64_RCX, 4);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_GE, vlbl);
    x64_vzeroupper(b);
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, exit_lbl);
}

/* Default (no reassociation): unroll the reduction 8x with a single accumulator
 * in the exact interpreter order, removing 7/8 of the loop-control overhead. */
static void v22_emit_serial_reduce_unroll(V22Cg *cg, int idx_slot, int bound_slot,
                                          int kind, int f32, int arr_slot, int arr2_slot, int kidx,
                                          int scalar_lbl, int exit_lbl) {
    V22Info *A = cg->A;
    X64Buf *b = cg->b;
    int idxg = v22_local_gpr(A, idx_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int abase = v22_local_arr(A, arr_slot);
    int abase2 = (kind == 3) ? v22_local_arr(A, arr2_slot) : 0;
    int acc = X64_XMM8;
    int val = X64_XMM0;
    int koff = (kind == 2) ? cg->pool_off[cg->pool_slot[kidx]] : -1;
    x64_mov_rr(b, X64_RAX, idxg);
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, X64_RAX);
    x64_cmp_ri(b, X64_RCX, 8);
    x64_jcc(b, X64_CC_L, scalar_lbl);
    if (kind == 2) {
        if (f32) {
            if (cg->vex) x64_vmovss_xm(b, X64_XMM4, X64_RSP, koff);
            else x64_movss_xm(b, X64_XMM4, X64_RSP, koff);
        } else if (!cg->vex) x64_movsd_xm(b, X64_XMM4, X64_RSP, koff);
    }
    while ((b->len & 31) != 0) x64_nop(b);
    int vlbl = x64_new_label(b);
    x64_bind(b, vlbl);
    for (int k = 0; k < 8; k++) {
        int off = k * 8;
        if (f32) {
            if (cg->vex) x64_vmovsd_xmi(b, val, abase, idxg, 3, off);
            else x64_movsd_xmi(b, val, abase, idxg, 3, off);
            if (cg->vex) x64_vcvtsd2ss(b, val, val, val);
            else x64_cvtsd2ss(b, val, val);
            if (kind == 2) {
                if (cg->vex) x64_vmulss(b, val, val, X64_XMM4);
                else x64_mulss(b, val, X64_XMM4);
            }
            if (cg->vex) x64_vaddss(b, acc, acc, val);
            else x64_addss(b, acc, val);
        } else if (kind == 2) {
            if (cg->vex) {
                x64_vmovsd_xmi(b, val, abase, idxg, 3, off);
                x64_vmulsd_m(b, val, val, X64_RSP, koff);
                x64_vaddsd(b, acc, acc, val);
            } else {
                x64_movsd_xmi(b, val, abase, idxg, 3, off);
                x64_mulsd(b, val, X64_XMM4);
                x64_addsd(b, acc, val);
            }
        } else if (kind == 3) {
            if (cg->vex) {
                x64_vmovsd_xmi(b, val, abase, idxg, 3, off);
                x64_vmulsd_xmi(b, val, val, abase2, idxg, 3, off);
                x64_vaddsd(b, acc, acc, val);
            } else {
                x64_movsd_xmi(b, val, abase, idxg, 3, off);
                x64_movsd_xmi(b, X64_XMM1, abase2, idxg, 3, off);
                x64_mulsd(b, val, X64_XMM1);
                x64_addsd(b, acc, val);
            }
        } else {
            if (cg->vex) x64_vaddsd_xmi(b, acc, acc, abase, idxg, 3, off);
            else {
                x64_movsd_xmi(b, val, abase, idxg, 3, off);
                x64_addsd(b, acc, val);
            }
        }
    }
    x64_add_ri(b, idxg, 8);
    x64_sub_ri(b, X64_RCX, 8);
    x64_cmp_ri(b, X64_RCX, 8);
    x64_jcc(b, X64_CC_GE, vlbl);
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, exit_lbl);
}

/* Reassociation-only opt-in: unroll the reduction 4x with four independent
 * accumulators (xmm8 + xmm6/xmm7/xmm5), then fall through to the scalar tail. */
static void v22_emit_fast_reduce_vec(V22Cg *cg, int idx_slot, int bound_slot,
                                     int kind, int f32, int arr_slot, int arr2_slot, int kidx,
                                     int scalar_lbl, int exit_lbl) {
    V22Info *A = cg->A;
    X64Buf *b = cg->b;
    int idxg = v22_local_gpr(A, idx_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int abase = v22_local_arr(A, arr_slot);
    int abase2 = (kind == 3) ? v22_local_arr(A, arr2_slot) : 0;
    if (cg->vex && f32) {
        /* v22.3: array data is always f64, so load 4 doubles, convert to f32
         * (like the interpreter's cvtss2sd per element) and accumulate in two
         * 4-lane f32 accumulators -> 8 elements/iteration.  Reassociation is
         * only allowed with #%reassoc (caller checked it). */
        int koff = (kind == 2) ? cg->pool_off[cg->pool_slot[kidx]] : -1;
        int t = cg->tmp32_off;
        x64_mov_rr(b, X64_RAX, idxg);
        x64_mov_rr(b, X64_RCX, bndg);
        x64_sub_rr(b, X64_RCX, X64_RAX);
        x64_cmp_ri(b, X64_RCX, 8);
        x64_jcc(b, X64_CC_L, scalar_lbl);
        x64_vxorps(b, X64_XMM0, X64_XMM0, X64_XMM0);
        x64_vxorps(b, X64_XMM1, X64_XMM1, X64_XMM1);
        if (kind == 2) x64_vbroadcastss_ym(b, X64_XMM4, X64_RSP, koff);
        while ((b->len & 31) != 0) x64_nop(b);
        int vlbl = x64_new_label(b);
        x64_bind(b, vlbl);
        x64_vmovupd_ymr(b, X64_XMM2, abase, idxg, 3, 0);
        x64_vcvtpd2ps(b, X64_XMM2, X64_XMM2);
        if (kind == 2) {
            if (cg->fma_ok) x64_vfmadd231ps(b, X64_XMM0, X64_XMM2, X64_XMM4);
            else {
                x64_vmulps(b, X64_XMM2, X64_XMM2, X64_XMM4);
                x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM2);
            }
        } else {
            x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM2);
        }
        x64_vmovupd_ymr(b, X64_XMM3, abase, idxg, 3, 32);
        x64_vcvtpd2ps(b, X64_XMM3, X64_XMM3);
        if (kind == 2) {
            if (cg->fma_ok) x64_vfmadd231ps(b, X64_XMM1, X64_XMM3, X64_XMM4);
            else {
                x64_vmulps(b, X64_XMM3, X64_XMM3, X64_XMM4);
                x64_vaddps(b, X64_XMM1, X64_XMM1, X64_XMM3);
            }
        } else {
            x64_vaddps(b, X64_XMM1, X64_XMM1, X64_XMM3);
        }
        x64_add_ri(b, idxg, 8);
        x64_sub_ri(b, X64_RCX, 8);
        x64_cmp_ri(b, X64_RCX, 8);
        x64_jcc(b, X64_CC_GE, vlbl);
        x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM1);
        x64_vmovupd_my(b, X64_RSP, t, X64_XMM0); /* low 128 bits: 4 x f32 */
        x64_vzeroupper(b);
        for (int k = 0; k < 4; k++) {
            x64_vmovss_xm(b, X64_XMM6, X64_RSP, t + 4 * k);
            x64_vaddss(b, X64_XMM8, X64_XMM8, X64_XMM6);
        }
        x64_test_rr(b, X64_RCX, X64_RCX);
        x64_jcc(b, X64_CC_E, exit_lbl);
        return;
    }
    if (cg->vex && !f32) {
        /* AVX2 4x double lanes: four YMM accumulators, 16 elements/iteration.
         * Reassociation is only allowed with #%reassoc (caller checked it). */
        int koff = (kind == 2) ? cg->pool_off[cg->pool_slot[kidx]] : -1;
        int t = cg->tmp32_off;
        x64_mov_rr(b, X64_RAX, idxg);
        x64_mov_rr(b, X64_RCX, bndg);
        x64_sub_rr(b, X64_RCX, X64_RAX);
        x64_cmp_ri(b, X64_RCX, 16);
        x64_jcc(b, X64_CC_L, scalar_lbl);
        for (int k = 0; k < 4; k++) x64_vxorpd(b, X64_XMM0 + k, X64_XMM0 + k, X64_XMM0 + k);
        if (kind == 2) x64_vbroadcastsd_ym(b, X64_XMM4, X64_RSP, koff);
        while ((b->len & 31) != 0) x64_nop(b);
        int vlbl = x64_new_label(b);
        x64_bind(b, vlbl);
        for (int k = 0; k < 4; k++) {
            x64_vmovupd_ymr(b, X64_XMM5, abase, idxg, 3, k * 32);
            if (kind == 2) {
                if (cg->fma_ok) x64_vfmadd231pd(b, X64_XMM0 + k, X64_XMM5, X64_XMM4);
                else {
                    x64_vmulpd(b, X64_XMM5, X64_XMM5, X64_XMM4);
                    x64_vaddpd(b, X64_XMM0 + k, X64_XMM0 + k, X64_XMM5);
                }
            } else if (kind == 3) {
                x64_vmovupd_ymr(b, X64_XMM6, abase2, idxg, 3, k * 32);
                if (cg->fma_ok) x64_vfmadd231pd(b, X64_XMM0 + k, X64_XMM5, X64_XMM6);
                else {
                    x64_vmulpd(b, X64_XMM5, X64_XMM5, X64_XMM6);
                    x64_vaddpd(b, X64_XMM0 + k, X64_XMM0 + k, X64_XMM5);
                }
            } else {
                x64_vaddpd(b, X64_XMM0 + k, X64_XMM0 + k, X64_XMM5);
            }
        }
        x64_add_ri(b, idxg, 16);
        x64_sub_ri(b, X64_RCX, 16);
        x64_cmp_ri(b, X64_RCX, 16);
        x64_jcc(b, X64_CC_GE, vlbl);
        x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
        x64_vaddpd(b, X64_XMM2, X64_XMM2, X64_XMM3);
        x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM2);
        x64_vmovupd_my(b, X64_RSP, t, X64_XMM0);
        x64_vzeroupper(b);
        x64_vmovsd_xm(b, X64_XMM6, X64_RSP, t);
        x64_vmovsd_xm(b, X64_XMM7, X64_RSP, t + 8);
        x64_vaddsd(b, X64_XMM6, X64_XMM6, X64_XMM7);
        x64_vmovsd_xm(b, X64_XMM7, X64_RSP, t + 16);
        x64_vaddsd(b, X64_XMM6, X64_XMM6, X64_XMM7);
        x64_vmovsd_xm(b, X64_XMM7, X64_RSP, t + 24);
        x64_vaddsd(b, X64_XMM6, X64_XMM6, X64_XMM7);
        x64_vaddsd(b, X64_XMM8, X64_XMM8, X64_XMM6);
        x64_test_rr(b, X64_RCX, X64_RCX);
        x64_jcc(b, X64_CC_E, exit_lbl);
        return;
    }
    static const int acc[4] = { X64_XMM8, X64_XMM6, X64_XMM7, X64_XMM5 };
    static const int val[4] = { X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3 };
    int koff = (kind == 2) ? cg->pool_off[cg->pool_slot[kidx]] : -1;
    x64_mov_rr(b, X64_RAX, idxg);
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, X64_RAX);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_L, scalar_lbl);
    for (int k = 1; k < 4; k++) {
        if (f32) {
            if (cg->vex) x64_vxorps(b, acc[k], acc[k], acc[k]);
            else x64_xorps(b, acc[k], acc[k]);
        } else {
            if (cg->vex) x64_vxorpd(b, acc[k], acc[k], acc[k]);
            else x64_xorpd(b, acc[k], acc[k]);
        }
    }
    if (kind == 2) {
        if (cg->vex) x64_vmovsd_xm(b, X64_XMM4, X64_RSP, koff);
        else x64_movsd_xm(b, X64_XMM4, X64_RSP, koff);
    }
    while ((b->len & 31) != 0) x64_nop(b);
    int vlbl = x64_new_label(b);
    x64_bind(b, vlbl);
    for (int k = 0; k < 4; k++) {
        int off = k * 8;
        if (cg->vex) x64_vmovsd_xmi(b, val[k], abase, idxg, 3, off);
        else x64_movsd_xmi(b, val[k], abase, idxg, 3, off);
        if (f32) {
            if (cg->vex) x64_vcvtsd2ss(b, val[k], val[k], val[k]);
            else x64_cvtsd2ss(b, val[k], val[k]);
            if (cg->vex) x64_vaddss(b, acc[k], acc[k], val[k]);
            else x64_addss(b, acc[k], val[k]);
        } else if (kind == 2) {
            if (cg->vex && cg->fma_ok) {
                x64_vfmadd231sd(b, acc[k], val[k], X64_XMM4);
            } else {
                if (cg->vex) x64_vmulsd(b, val[k], val[k], X64_XMM4);
                else x64_mulsd(b, val[k], X64_XMM4);
                if (cg->vex) x64_vaddsd(b, acc[k], acc[k], val[k]);
                else x64_addsd(b, acc[k], val[k]);
            }
        } else if (kind == 3) {
            if (cg->vex) {
                x64_vmulsd_xmi(b, val[k], val[k], abase2, idxg, 3, off);
                x64_vaddsd(b, acc[k], acc[k], val[k]);
            } else {
                x64_movsd_xmi(b, X64_XMM4, abase2, idxg, 3, off);
                x64_mulsd(b, val[k], X64_XMM4);
                x64_addsd(b, acc[k], val[k]);
            }
        } else {
            if (cg->vex) x64_vaddsd(b, acc[k], acc[k], val[k]);
            else x64_addsd(b, acc[k], val[k]);
        }
    }
    x64_add_ri(b, idxg, 4);
    x64_sub_ri(b, X64_RCX, 4);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_GE, vlbl);
    for (int k = 1; k < 4; k++) {
        if (f32) {
            if (cg->vex) x64_vaddss(b, acc[0], acc[0], acc[k]);
            else x64_addss(b, acc[0], acc[k]);
        } else {
            if (cg->vex) x64_vaddsd(b, acc[0], acc[0], acc[k]);
            else x64_addsd(b, acc[0], acc[k]);
        }
    }
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, exit_lbl);
}

/* Match the whole rotated loop body of
 *   while (i < n) { if ((i & 3) == 0) s = s + i; else s = s + c; i = i + 1; }
 * The 4-iteration block then has compile-time-known arms per lane. */
static int v22_match_bitzero_diamond_loop(V22Info *A, int i, int rot_idx_slot,
                                          int *out_s, int *out_c, int *out_len) {
    if (i + 15 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i], *pm = &A->insns[i + 1], *band = &A->insns[i + 2];
    const V22Insn *pz = &A->insns[i + 3], *cmp = &A->insns[i + 4], *jmp = &A->insns[i + 5];
    if (ld->op != OP_LOAD_LOCAL || pm->op != OP_PUSH_I64 || band->op != OP_BITAND) return 0;
    if (pm->imm != 3) return 0;
    if (pz->op != OP_PUSH_I64 || pz->imm != 0) return 0;
    if (cmp->op != OP_EQ || jmp->op != OP_JMP_IF_FALSE) return 0;
    const V22Insn *t0 = &A->insns[i + 6], *t1 = &A->insns[i + 7];
    const V22Insn *t2 = &A->insns[i + 8], *t3 = &A->insns[i + 9], *tj = &A->insns[i + 10];
    if (t0->op != OP_LOAD_LOCAL || t1->op != OP_LOAD_LOCAL || t2->op != OP_ADD ||
        t3->op != OP_STORE_LOCAL || t3->a != t0->a || tj->op != OP_JMP) return 0;
    int else_i = jmp->target_idx, join_i = tj->target_idx;
    if (else_i != i + 11 || join_i != i + 15 || join_i >= A->ninsns) return 0;
    for (int k = i + 6; k < join_i; k++) {
        if (k == else_i) continue;
        if (A->insns[k].is_target) return 0;
    }
    for (int k = 0; k < A->ninsns; k++) {
        if (k == i + 5) continue;
        if ((A->insns[k].op == OP_JMP || A->insns[k].op == OP_JMP_IF_FALSE ||
             A->insns[k].op == OP_JMP_IF_TRUE) && A->insns[k].target_idx == else_i) return 0;
    }
    const V22Insn *e0 = &A->insns[i + 11], *e1 = &A->insns[i + 12];
    const V22Insn *e2 = &A->insns[i + 13], *e3 = &A->insns[i + 14];
    if (e0->op != OP_LOAD_LOCAL || e0->a != t0->a || e1->op != OP_PUSH_I64 ||
        e2->op != OP_ADD || e3->op != OP_STORE_LOCAL || e3->a != e0->a) return 0;
    if (e1->imm < INT32_MIN || e1->imm > INT32_MAX) return 0;
    int cs = (int)ld->a, s = (int)t0->a, x = (int)t1->a;
    if (cs < 0 || cs >= V22_MAX_SLOTS || s < 0 || s >= V22_MAX_SLOTS || x < 0 || x >= V22_MAX_SLOTS)
        return 0;
    if (cs != rot_idx_slot || cs != A->ctr_slot || !A->ctr_safe) return 0;
    if (A->slots[cs].type != VT_INT || A->slots[s].type != VT_INT || A->slots[x].type != VT_INT)
        return 0;
    if (x != cs || s == cs) return 0;
    if (e2->res_type != VT_INT || t2->res_type != VT_INT) return 0;
    if (band->res_type != VT_INT || cmp->res_type != VT_INT) return 0;
    int D = ld->depth;
    if (D != 0) return 0;
    if (pm->depth != D + 1 || band->depth != D + 2 || pz->depth != D + 1 ||
        cmp->depth != D + 2 || jmp->depth != D + 1) return 0;
    if (t0->depth != D || t1->depth != D + 1 || t2->depth != D + 2 || t3->depth != D + 1) return 0;
    if (tj->depth != D) return 0;
    if (e0->depth != D || e1->depth != D + 1 || e2->depth != D + 2 || e3->depth != D + 1) return 0;
    *out_s = s; *out_c = (int)e1->imm; *out_len = 15;
    return 1;
}

enum { COLD_DEOPT = 5 };

/* Phase-unrolled bitzero diamond: peel until i % 4 == 0, then unroll 4 lanes with
 * the arm of every lane known at compile time, accumulating in R11 and committing
 * s/i at the end so any signed overflow deopts to the block start with the
 * pre-block locals intact (exact interpreter semantics). */
static void v22_emit_bitzero_diamond_unroll(V22Cg *cg, int s_slot, int idx_slot,
                                            int deopt_idx, int c_imm, int bound_slot,
                                            int scalar_lbl, int exit_lbl) {
    V22Info *A = cg->A;
    X64Buf *b = cg->b;
    int idxg = v22_local_gpr(A, idx_slot);
    int ls = v22_local_gpr(A, s_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int cold = v22_cold_label(cg, COLD_DEOPT, s_slot, -1, deopt_idx);
    int aligned_lbl = x64_new_label(b);
    int pre_lbl = x64_new_label(b);
    x64_bind(b, pre_lbl);
    x64_cmp_rr(b, idxg, bndg);
    x64_jcc(b, X64_CC_GE, exit_lbl);
    x64_test_ri(b, idxg, 3);
    x64_jcc(b, X64_CC_E, aligned_lbl);
    x64_mov_rr(b, X64_R11, ls);
    x64_add_ri(b, X64_R11, c_imm);
    if (cold >= 0) {
        x64_jcc(b, X64_CC_O, cold);
    } else {
        int ok = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok);
        x64_jmp(b, v22_deopt_lbl(cg, deopt_idx));
        x64_bind(b, ok);
    }
    x64_mov_rr(b, ls, X64_R11);
    x64_add_ri(b, idxg, 1);
    x64_jmp(b, pre_lbl);
    x64_bind(b, aligned_lbl);
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, idxg);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_L, scalar_lbl);
    while ((b->len & 31) != 0) x64_nop(b);
    int vlbl = x64_new_label(b);
    x64_bind(b, vlbl);
    x64_mov_rr(b, X64_R11, ls);
    x64_add_rr(b, X64_R11, idxg);
    if (cold >= 0) {
        x64_jcc(b, X64_CC_O, cold);
    } else {
        int ok = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok);
        x64_jmp(b, v22_deopt_lbl(cg, deopt_idx));
        x64_bind(b, ok);
    }
    for (int k = 0; k < 3; k++) {
        x64_add_ri(b, X64_R11, c_imm);
        if (cold >= 0) {
            x64_jcc(b, X64_CC_O, cold);
        } else {
            int ok = x64_new_label(b);
            x64_jcc(b, X64_CC_NO, ok);
            x64_jmp(b, v22_deopt_lbl(cg, deopt_idx));
            x64_bind(b, ok);
        }
    }
    x64_mov_rr(b, ls, X64_R11);
    x64_add_ri(b, idxg, 4);
    x64_sub_ri(b, X64_RCX, 4);
    x64_cmp_ri(b, X64_RCX, 4);
    x64_jcc(b, X64_CC_GE, vlbl);
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, exit_lbl);
}


/* v22.3: AVX2 vector form of the rotated bitzero diamond.  Integer addition is
 * associative, so the result is bit-identical to the scalar path; `s` and `i`
 * are only committed after the vector part, so a signed overflow still deopts
 * with the pre-loop locals intact.  One 4-lane accumulator covers 16 scalar
 * iterations: for an aligned base i the 16 contributions are
 *   i + 3*c, i+4 + 3*c, i+8 + 3*c, i+12 + 3*c
 * (lane k owns the 4 iterations starting at i + 4k), so the lane vector just
 * steps by [16,16,16,16]. */
static void v22_emit_bitzero_diamond_vec(V22Cg *cg, int s_slot, int idx_slot,
                                         int deopt_idx, int c_imm, int bound_slot,
                                         int scalar_lbl, int exit_lbl) {
    V22Info *A = cg->A;
    X64Buf *b = cg->b;
    int idxg = v22_local_gpr(A, idx_slot);
    int ls = v22_local_gpr(A, s_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int deopt_lbl = v22_deopt_lbl(cg, deopt_idx);
    /* stack temps: [0,4,8,12] at t (32B), 16 at t+32, 3c at t+40, qword at t+48 */
    int32_t t = cg->tmp32_off;
    int aligned_lbl = x64_new_label(b), pre_lbl = x64_new_label(b);
    /* peel until i % 4 == 0 */
    x64_bind(b, pre_lbl);
    x64_cmp_rr(b, idxg, bndg);
    x64_jcc(b, X64_CC_GE, exit_lbl);
    x64_test_ri(b, idxg, 3);
    x64_jcc(b, X64_CC_E, aligned_lbl);
    x64_mov_rr(b, X64_R11, ls);
    x64_add_ri(b, X64_R11, c_imm);
    {
        int ok = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok);
        x64_jmp(b, deopt_lbl);
        x64_bind(b, ok);
    }
    x64_mov_rr(b, ls, X64_R11);
    x64_add_ri(b, idxg, 1);
    x64_jmp(b, pre_lbl);
    x64_bind(b, aligned_lbl);
    /* remaining = bound - idx; need at least 16 iterations for one pass */
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, idxg);
    x64_cmp_ri(b, X64_RCX, 16);
    x64_jcc(b, X64_CC_L, scalar_lbl);
    x64_mov_mi64(b, X64_RSP, t + 0, 0);
    x64_mov_mi64(b, X64_RSP, t + 8, 4);
    x64_mov_mi64(b, X64_RSP, t + 16, 8);
    x64_mov_mi64(b, X64_RSP, t + 24, 12);
    x64_mov_mi64(b, X64_RSP, t + 32, 16);
    x64_mov_mi64(b, X64_RSP, t + 40, (int64_t)c_imm * 3);
    /* ymm0 = [idx + 3c, +4, +8, +12] */
    x64_mov_rr(b, X64_RAX, idxg);
    x64_mov_ri64(b, X64_R11, (int64_t)c_imm * 3);
    x64_add_rr(b, X64_RAX, X64_R11);
    x64_mov_mr(b, X64_RSP, t + 48, X64_RAX);
    x64_vpbroadcastq(b, X64_XMM0, X64_RSP, t + 48);
    x64_vmovupd_ym(b, X64_XMM1, X64_RSP, t);
    x64_vpaddq(b, X64_XMM0, X64_XMM0, X64_XMM1);
    x64_vpbroadcastq(b, X64_XMM2, X64_RSP, t + 32);
    x64_vpxor(b, X64_XMM3, X64_XMM3, X64_XMM3); /* accumulator */
    x64_vpxor(b, X64_XMM4, X64_XMM4, X64_XMM4); /* zero */
    while ((b->len & 31) != 0) x64_nop(b);
    int vlbl = x64_new_label(b);
    x64_bind(b, vlbl);
    x64_vpaddq(b, X64_XMM5, X64_XMM3, X64_XMM0);   /* r = acc + lane */
    x64_vpxor(b, X64_XMM6, X64_XMM3, X64_XMM5);    /* a ^ r */
    x64_vpxor(b, X64_XMM7, X64_XMM0, X64_XMM5);    /* b ^ r */
    x64_vpand(b, X64_XMM6, X64_XMM6, X64_XMM7);
    x64_vpcmpgtq(b, X64_XMM7, X64_XMM4, X64_XMM6); /* signed overflow per lane */
    x64_vmovmskpd(b, X64_RAX, X64_XMM7);
    x64_test_rr(b, X64_RAX, X64_RAX);
    {
        int ok = x64_new_label(b);
        x64_jcc(b, X64_CC_E, ok);
        x64_vzeroupper(b);
        x64_jmp(b, deopt_lbl);
        x64_bind(b, ok);
    }
    x64_vmovupd_rr(b, X64_XMM3, X64_XMM5);
    x64_vpaddq(b, X64_XMM0, X64_XMM0, X64_XMM2);
    x64_sub_ri(b, X64_RCX, 16);
    x64_cmp_ri(b, X64_RCX, 16);
    x64_jcc(b, X64_CC_GE, vlbl);
    /* horizontal sum of the 4 lanes into RAX (deopt if it overflows) */
    x64_vmovupd_my(b, X64_RSP, t, X64_XMM3);
    x64_vzeroupper(b);
    x64_xor_rr(b, X64_RAX, X64_RAX);
    for (int k = 0; k < 4; k++) {
        x64_mov_rm(b, X64_R11, X64_RSP, t + 8 * k);
        x64_add_rr(b, X64_RAX, X64_R11);
        int ok = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok);
        x64_jmp(b, deopt_lbl);
        x64_bind(b, ok);
    }
    /* s += total, then idx = bound - remaining */
    x64_mov_rr(b, X64_R11, ls);
    x64_add_rr(b, X64_R11, X64_RAX);
    {
        int ok = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok);
        x64_jmp(b, deopt_lbl);
        x64_bind(b, ok);
    }
    x64_mov_rr(b, ls, X64_R11);
    x64_mov_rr(b, X64_RAX, bndg);
    x64_sub_rr(b, X64_RAX, X64_RCX);
    x64_mov_rr(b, idxg, X64_RAX);
    x64_test_rr(b, X64_RCX, X64_RCX);
    {
        int tail = x64_new_label(b);
        x64_jcc(b, X64_CC_NE, tail);
        x64_jmp(b, exit_lbl);
        x64_bind(b, tail);
        x64_jmp(b, scalar_lbl);
    }
}

/* Branchless transform for the tiny diamond:
 *   if ((cond & mask) == 0) s = s + x; else s = s + c;
 * Keeps the loop branch predictor out of the hot path entirely. */
static int v22_try_bitzero_diamond(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 15 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i], *pm = &A->insns[i + 1], *band = &A->insns[i + 2];
    const V22Insn *pz = &A->insns[i + 3], *cmp = &A->insns[i + 4], *jmp = &A->insns[i + 5];
    if (ld->op != OP_LOAD_LOCAL || pm->op != OP_PUSH_I64 || band->op != OP_BITAND) return 0;
    if (pz->op != OP_PUSH_I64 || pz->imm != 0) return 0;
    if (cmp->op != OP_EQ && cmp->op != OP_NE) return 0;
    if (jmp->op != OP_JMP_IF_FALSE && jmp->op != OP_JMP_IF_TRUE) return 0;
    if (pm->imm < INT32_MIN || pm->imm > INT32_MAX) return 0;
    /* then block: LOAD s; LOAD x; ADD; STORE s; JMP join */
    const V22Insn *t0 = &A->insns[i + 6], *t1 = &A->insns[i + 7];
    const V22Insn *t2 = &A->insns[i + 8], *t3 = &A->insns[i + 9], *tj = &A->insns[i + 10];
    if (t0->op != OP_LOAD_LOCAL || t1->op != OP_LOAD_LOCAL || t2->op != OP_ADD ||
        t3->op != OP_STORE_LOCAL || t3->a != t0->a || tj->op != OP_JMP) return 0;
    int else_i = jmp->target_idx, join_i = tj->target_idx;
    if (else_i != i + 11 || join_i != i + 15 || join_i != else_i + 4) return 0;
    if (join_i >= A->ninsns) return 0;
    for (int k = i + 6; k < join_i; k++) {
        if (k == else_i) continue;
        if (A->insns[k].is_target) return 0;
    }
    /* no other branch may target the else block */
    for (int k = 0; k < A->ninsns; k++) {
        if (k == i + 5) continue;
        if ((A->insns[k].op == OP_JMP || A->insns[k].op == OP_JMP_IF_FALSE ||
             A->insns[k].op == OP_JMP_IF_TRUE) && A->insns[k].target_idx == else_i)
            return 0;
    }
    const V22Insn *e0 = &A->insns[else_i], *e1 = &A->insns[else_i + 1];
    const V22Insn *e2 = &A->insns[else_i + 2], *e3 = &A->insns[else_i + 3];
    if (e0->op != OP_LOAD_LOCAL || e0->a != t0->a || e1->op != OP_PUSH_I64 ||
        e2->op != OP_ADD || e3->op != OP_STORE_LOCAL || e3->a != e0->a) return 0;
    if (e2->res_type != VT_INT || t2->res_type != VT_INT) return 0;
    if (e1->imm < INT32_MIN || e1->imm > INT32_MAX) return 0;
    int cs = (int)ld->a, s = (int)t0->a, x = (int)t1->a;
    if (cs < 0 || cs >= V22_MAX_SLOTS || s < 0 || s >= V22_MAX_SLOTS ||
        x < 0 || x >= V22_MAX_SLOTS) return 0;
    if (A->slots[cs].type != VT_INT || A->slots[s].type != VT_INT || A->slots[x].type != VT_INT)
        return 0;
    int D = ld->depth;
    if (pm->depth != D + 1 || band->depth != D + 2 || pz->depth != D + 1 ||
        cmp->depth != D + 2 || jmp->depth != D + 1) return 0;
    if (t0->depth != D || t1->depth != D + 1 || t2->depth != D + 2 || t3->depth != D + 1) return 0;
    if (tj->depth != D) return 0;
    if (e0->depth != D || e1->depth != D + 1 || e2->depth != D + 2 || e3->depth != D + 1) return 0;
    if (band->res_type != VT_INT || cmp->res_type != VT_INT) return 0;

    int cmp_true_when_zf = (cmp->op == OP_EQ);
    int jump_taken_when_zf = (jmp->op == OP_JMP_IF_TRUE) ? cmp_true_when_zf : !cmp_true_when_zf;
    int then_when_zf = !jump_taken_when_zf;

    X64Buf *b = cg->b;
    int lg_cond = v22_local_gpr(A, cs);
    int lg_x = v22_local_gpr(A, x);
    int lg_s = v22_local_gpr(A, s);
    if (e1->imm >= 0 && e1->imm <= INT32_MAX) x64_mov_ri32(b, X64_R11, (int32_t)e1->imm);
    else x64_mov_ri64(b, X64_R11, e1->imm);
    x64_test_ri(b, lg_cond, (int32_t)pm->imm);
    if (then_when_zf) x64_cmovz_rr(b, X64_R11, lg_x);
    else x64_cmovnz_rr(b, X64_R11, lg_x);
    int cold = v22_cold_label(cg, COLD_SUB_R11, s, -1, i);
    x64_add_rr(b, lg_s, X64_R11);
    if (cold >= 0) x64_jcc(b, X64_CC_O, cold);
    else {
        int ok2 = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok2);
        x64_sub_rr(b, lg_s, X64_R11);
        x64_jmp(b, v22_deopt_lbl(cg, i));
        x64_bind(b, ok2);
    }
    A->slots[s].modified = 1;
    *skip_n = join_i - i - 1;
    return 1;
}


/* v22.3: branchless general scalar diamond
 *   if (a CMP b) { s = s + p; } else { s = s + q; }
 * where a is a local and b / p / q are locals or int immediates.  The two
 * candidate addends are picked with CMOVcc (no branch in the hot path);
 * signed overflow still deopts like the other integer peepholes. */
static int v22_try_ifelse_add(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 13 > A->ninsns) return 0;
    const V22Insn *oa = &A->insns[i], *ob = &A->insns[i + 1];
    const V22Insn *cp = &A->insns[i + 2], *jp = &A->insns[i + 3];
    if (oa->op != OP_LOAD_LOCAL) return 0;
    if (ob->op != OP_LOAD_LOCAL && ob->op != OP_PUSH_I64) return 0;
    if (!v22_is_cmp_op(cp->op)) return 0;
    if (jp->op != OP_JMP_IF_FALSE && jp->op != OP_JMP_IF_TRUE) return 0;
    if (cp->res_type != VT_INT) return 0;
    int else_i = jp->target_idx, join_i = -1;
    if (else_i != i + 9) return 0;
    const V22Insn *t0 = &A->insns[i + 4], *t1 = &A->insns[i + 5];
    const V22Insn *t2 = &A->insns[i + 6], *t3 = &A->insns[i + 7], *tj = &A->insns[i + 8];
    if (t0->op != OP_LOAD_LOCAL || (t1->op != OP_LOAD_LOCAL && t1->op != OP_PUSH_I64) ||
        t2->op != OP_ADD || t3->op != OP_STORE_LOCAL || t3->a != t0->a || tj->op != OP_JMP)
        return 0;
    join_i = tj->target_idx;
    if (join_i != else_i + 4 || join_i > A->ninsns) return 0;
    for (int k = i + 4; k < join_i; k++) {
        if (k == else_i) continue;
        if (A->insns[k].is_target) return 0;
    }
    for (int k = 0; k < A->ninsns; k++) {
        if (k == i + 3) continue;
        if ((A->insns[k].op == OP_JMP || A->insns[k].op == OP_JMP_IF_FALSE ||
             A->insns[k].op == OP_JMP_IF_TRUE) && A->insns[k].target_idx == else_i)
            return 0;
    }
    const V22Insn *e0 = &A->insns[else_i], *e1 = &A->insns[else_i + 1];
    const V22Insn *e2 = &A->insns[else_i + 2], *e3 = &A->insns[else_i + 3];
    if (e0->op != OP_LOAD_LOCAL || e0->a != t0->a || e2->op != OP_ADD ||
        e3->op != OP_STORE_LOCAL || e3->a != e0->a)
        return 0;
    if (e1->op != OP_LOAD_LOCAL && e1->op != OP_PUSH_I64) return 0;
    if (t2->res_type != VT_INT || e2->res_type != VT_INT) return 0;
    int sa = (int)oa->a, s = (int)t0->a;
    int gl = (int)ob->op == OP_LOAD_LOCAL ? 1 : 0;
    int sp = (int)t1->op == OP_LOAD_LOCAL ? 1 : 0;
    int sq = (int)e1->op == OP_LOAD_LOCAL ? 1 : 0;
    if (sa < 0 || sa >= V22_MAX_SLOTS || s < 0 || s >= V22_MAX_SLOTS) return 0;
    if (A->slots[sa].type != VT_INT || A->slots[s].type != VT_INT) return 0;
    if (gl) {
        int b = (int)ob->a;
        if (b < 0 || b >= V22_MAX_SLOTS || A->slots[b].type != VT_INT) return 0;
    } else if (ob->imm < INT32_MIN || ob->imm > INT32_MAX) {
        return 0;
    }
    if (sp) {
        int p = (int)t1->a;
        if (p < 0 || p >= V22_MAX_SLOTS || A->slots[p].type != VT_INT) return 0;
    }
    if (sq) {
        int q = (int)e1->a;
        if (q < 0 || q >= V22_MAX_SLOTS || A->slots[q].type != VT_INT) return 0;
    }
    if (!sp && (t1->imm < INT32_MIN || t1->imm > INT32_MAX)) return 0;
    if (!sq && (e1->imm < INT32_MIN || e1->imm > INT32_MAX)) return 0;
    if (!gl && !sp) return 0;              /* both immediates: no second scratch */
    if (!gl && !sq) return 0;              /* then is imm and else is imm */
    int D = oa->depth;
    if (ob->depth != D + 1 || cp->depth != D + 2 || jp->depth != D + 1) return 0;
    if (t0->depth != D || t1->depth != D + 1 || t2->depth != D + 2 || t3->depth != D + 1) return 0;
    if (tj->depth != D) return 0;
    if (e0->depth != D || e1->depth != D + 1 || e2->depth != D + 2 || e3->depth != D + 1) return 0;
    int gl2 = gl ? 1 : 0;
    (void)gl2;

    X64Buf *b = cg->b;
    int lg_a = v22_local_gpr(A, sa);
    int lg_s = v22_local_gpr(A, s);
    int cc = v22_cc_for_cmp(cp->op);
    int then_cc = (jp->op == OP_JMP_IF_FALSE) ? cc : v22_invert_cc(cc);
    /* flags first: cmp a, b */
    if (gl) x64_cmp_rr(b, lg_a, v22_local_gpr(A, (int)ob->a));
    else x64_cmp_ri(b, lg_a, (int32_t)ob->imm);
    /* R11 = selected addend */
    if (sp && sq) {
        x64_mov_rr(b, X64_R11, v22_local_gpr(A, (int)e1->a));
        x64_cmovcc_rr(b, then_cc, X64_R11, v22_local_gpr(A, (int)t1->a));
    } else if (sp && !sq) {
        x64_mov_ri64(b, X64_R11, e1->imm);
        x64_cmovcc_rr(b, then_cc, X64_R11, v22_local_gpr(A, (int)t1->a));
    } else {
        x64_mov_ri64(b, X64_R11, t1->imm);
        x64_cmovcc_rr(b, v22_invert_cc(then_cc), X64_R11, v22_local_gpr(A, (int)e1->a));
    }
    int cold = v22_cold_label(cg, COLD_SUB_R11, s, -1, i);
    x64_add_rr(b, lg_s, X64_R11);
    if (cold >= 0) x64_jcc(b, X64_CC_O, cold);
    else {
        int ok = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok);
        x64_sub_rr(b, lg_s, X64_R11);
        x64_jmp(b, v22_deopt_lbl(cg, i));
        x64_bind(b, ok);
    }
    A->slots[s].modified = 1;
    *skip_n = join_i - i - 1;
    return 1;
}

/* (x & mask) == 0 / != 0 feeding JMP_IF -> mov/and/jcc on flags */
static int v22_try_bitzero_branch(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 5 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i], *pm = &A->insns[i + 1], *band = &A->insns[i + 2];
    const V22Insn *pz = &A->insns[i + 3], *cmp = &A->insns[i + 4], *jmp = &A->insns[i + 5];
    if (ld->op != OP_LOAD_LOCAL || pm->op != OP_PUSH_I64 || band->op != OP_BITAND) return 0;
    if (pz->op != OP_PUSH_I64 || pz->imm != 0) return 0;
    if (cmp->op != OP_EQ && cmp->op != OP_NE) return 0;
    if (jmp->op != OP_JMP_IF_FALSE && jmp->op != OP_JMP_IF_TRUE) return 0;
    if (pm->imm < INT32_MIN || pm->imm > INT32_MAX) return 0;
    for (int k = 1; k <= 5; k++) if (A->insns[i + k].is_target) return 0;
    int s = (int)ld->a;
    if (s < 0 || s >= V22_MAX_SLOTS || A->slots[s].type != VT_INT) return 0;
    int D = ld->depth;
    if (pm->depth != D + 1 || band->depth != D + 2 || pz->depth != D + 1 ||
        cmp->depth != D + 2 || jmp->depth != D + 1) return 0;
    if (band->res_type != VT_INT || cmp->res_type != VT_INT) return 0;
    int target = v22_target_label(cg, jmp);
    if (target < 0) return 0;
    /* condition value: EQ => ZF=1 means true; NE => ZF=0 means true.
     * JMP_IF_FALSE jumps when value is false; JMP_IF_TRUE when true. */
    int true_is_zf = (cmp->op == OP_EQ) ? 1 : 0;
    int jump_on_true = (jmp->op == OP_JMP_IF_TRUE);
    int jump_zf = jump_on_true ? true_is_zf : !true_is_zf;
    X64Buf *b = cg->b;
    x64_test_ri(b, v22_local_gpr(A, s), (int32_t)pm->imm);
    x64_jcc(b, jump_zf ? X64_CC_E : X64_CC_NE, target);
    *skip_n = 5;
    return 1;
}

static int v22_try_inc_local(V22Cg *cg, int i, int *skip_n) {
    V22Info *A = cg->A;
    if (i + 3 >= A->ninsns) return 0;
    const V22Insn *ld = &A->insns[i], *c = &A->insns[i + 1];
    const V22Insn *add = &A->insns[i + 2], *st = &A->insns[i + 3];
    if (ld->op != OP_LOAD_LOCAL || c->op != OP_PUSH_I64 || c->imm != 1) return 0;
    if (add->op != OP_ADD || add->res_type != VT_INT) return 0;
    if (st->op != OP_STORE_LOCAL || st->a != ld->a) return 0;
    if (c->is_target || add->is_target || st->is_target) return 0;
    int s = (int)ld->a;
    if (s < 0 || s >= V22_MAX_SLOTS || A->slots[s].type != VT_INT) return 0;
    int D = ld->depth;
    if (c->depth != D + 1 || add->depth != D + 2 || st->depth != D + 1) return 0;
    int lg = v22_local_gpr(A, s);
    X64Buf *b = cg->b;
    if (A->ctr_safe && s == A->ctr_slot) {
        x64_add_ri(b, lg, 1);
        A->slots[s].modified = 1;
        *skip_n = 3;
        return 1;
    }
    int cold = v22_cold_label(cg, COLD_INC, s, -1, i);
    x64_add_ri(b, lg, 1);
    if (cold >= 0) x64_jcc(b, X64_CC_O, cold);
    else {
        int ok_lbl = x64_new_label(b);
        x64_jcc(b, X64_CC_NO, ok_lbl);
        x64_sub_ri(b, lg, 1);
        x64_jmp(b, v22_deopt_lbl(cg, i));
        x64_bind(b, ok_lbl);
    }
    A->slots[s].modified = 1;
    *skip_n = 3;
    return 1;
}

static void v22_emit_prologue(V22Cg *cg, const uint64_t *bits_list) {
    X64Buf *b = cg->b;
    V22Info *A = cg->A;
    /* ---- prologue ---- */
    x64_push(b, X64_RBP);
    x64_push(b, X64_RSI);
    x64_push(b, X64_RDI);
    x64_push(b, X64_R12);
    x64_push(b, X64_R15);
    x64_push(b, cg->stk3);
    x64_sub_ri(b, X64_RSP, cg->frame_bytes);
    for (int r = 6; r <= 15; r++) x64_movdqu_store(b, X64_RSP, (r - 6) * 16, r);
    /* constant pool */
    for (int k = 0; k < cg->nconsts; k++) {
        x64_mov_abs(b, X64_RAX, bits_list[k]);
        x64_mov_mr(b, X64_RSP, cg->pool_off[k], X64_RAX);
    }
    /* frame + locals + stack guards */
    x64_mov_rm32(b, X64_RAX, cg->reg_vm, OFF_VM_NFRAMES);
    x64_cmp_ri(b, X64_RAX, 1);
    x64_jcc(b, X64_CC_L, cg->fail_lbl);
    x64_sub_ri(b, X64_RAX, 1);
    x64_mov_ri32(b, X64_RCX, (int32_t)FRAME_SIZE);
    x64_imul_rr(b, X64_RAX, X64_RCX);
    x64_mov_rm(b, X64_RCX, cg->reg_vm, OFF_VM_FRAMES);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_mov_rm32(b, X64_RCX, X64_RAX, OFF_FRAME_NLOC);
    x64_cmp_ri(b, X64_RCX, A->max_slot_used);
    x64_jcc(b, X64_CC_LE, cg->fail_lbl);
    x64_mov_rm(b, cg->reg_loc, X64_RAX, OFF_FRAME_LOC);
    x64_mov_rm32(b, X64_RAX, cg->reg_vm, OFF_VM_SP);
    x64_add_ri(b, X64_RAX, A->max_depth + 2);
    x64_mov_rm32(b, X64_RCX, cg->reg_vm, OFF_VM_STACKCAP);
    x64_cmp_rr(b, X64_RAX, X64_RCX);
    x64_jcc(b, X64_CC_G, cg->fail_lbl);
    x64_mov_rm(b, X64_RDX, cg->reg_vm, OFF_VM_STACK);
    x64_mov_rm32(b, X64_RAX, cg->reg_vm, OFF_VM_SP);
    x64_mov_rr(b, X64_RCX, X64_RAX);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_shl_ri(b, X64_RAX, 3);
    x64_add_rr(b, X64_RDX, X64_RAX);
    x64_mov_rr(b, cg->reg_st, X64_RDX);
    /* load locals */
    for (int s = 0; s < V22_MAX_SLOTS; s++) {
        V22Local *L = &A->slots[s];
        if (!L->used) continue;
        int32_t d = s * VSIZE;
        if (L->type == VT_INT) {
            x64_mov_rm32(b, X64_RAX, cg->reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_INT);
            x64_jcc(b, X64_CC_NE, cg->fail_lbl);
            x64_mov_rm(b, v22_local_gpr(A, s), cg->reg_loc, d + VDATA_OFF);
        } else if (L->type == VT_F64) {
            x64_mov_rm32(b, X64_RAX, cg->reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_FLOAT);
            x64_jcc(b, X64_CC_NE, cg->fail_lbl);
            if (cg->vex) x64_vmovsd_xm(b, v22_local_xmm(A, s), cg->reg_loc, d + VDATA_OFF);
            else x64_movsd_xm(b, v22_local_xmm(A, s), cg->reg_loc, d + VDATA_OFF);
        } else if (L->type == VT_F32) {
            x64_mov_rm32(b, X64_RAX, cg->reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_FLOAT);
            x64_jcc(b, X64_CC_NE, cg->fail_lbl);
            if (cg->vex) {
                x64_vmovsd_xm(b, X64_XMM6, cg->reg_loc, d + VDATA_OFF);
                x64_vcvtsd2ss(b, v22_local_xmm(A, s), X64_XMM6, X64_XMM6);
            } else {
                x64_movsd_xm(b, X64_XMM6, cg->reg_loc, d + VDATA_OFF);
                x64_cvtsd2ss(b, v22_local_xmm(A, s), X64_XMM6);
            }
        } else if (L->type == VT_ANY) {
            int is_int_lbl = x64_new_label(b), done_lbl = x64_new_label(b);
            int lx = v22_local_xmm(A, s);
            x64_mov_rm32(b, X64_RAX, cg->reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_INT);
            x64_jcc(b, X64_CC_E, is_int_lbl);
            x64_cmp_ri(b, X64_RAX, V_FLOAT);
            x64_jcc(b, X64_CC_NE, cg->fail_lbl);
            if (cg->vex) x64_vmovsd_xm(b, lx, cg->reg_loc, d + VDATA_OFF);
            else x64_movsd_xm(b, lx, cg->reg_loc, d + VDATA_OFF);
            x64_jmp(b, done_lbl);
            x64_bind(b, is_int_lbl);
            x64_mov_rm(b, X64_R11, cg->reg_loc, d + VDATA_OFF);
            if (cg->vex) x64_vcvtsi2sd(b, lx, lx, X64_R11);
            else x64_cvtsi2sd(b, lx, X64_R11);
            x64_bind(b, done_lbl);
        } else { /* VT_ARR */
            x64_mov_rm32(b, X64_RAX, cg->reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_ARRAY);
            x64_jcc(b, X64_CC_NE, cg->fail_lbl);
            int ar = v22_local_arr(A, s);
            x64_mov_rm(b, ar, cg->reg_loc, d + VDATA_OFF);
            x64_mov_rm(b, X64_R11, ar, ARR_DATA_OFF);
            x64_test_rr(b, X64_R11, X64_R11);
            x64_jcc(b, X64_CC_E, cg->fail_lbl);
        }
    }
    /* bounds-check version entry guard */
    if (A->bce_ok) {
        int ig = v22_local_gpr(A, A->bce_ind_slot);
        int ng = v22_local_gpr(A, A->bce_bound_slot);
        x64_test_rr(b, ig, ig);
        x64_jcc(b, X64_CC_S, cg->fail_lbl);
        for (int k = 0; k < A->bce_narrays; k++) {
            int ar = v22_local_arr(A, A->bce_arrays[k]);
            x64_cmp_rm(b, ng, ar, ARR_LEN_OFF);
            x64_jcc(b, X64_CC_A, cg->fail_lbl);
        }
        /* all array slots keep only the data pointer inside the loop */
        for (int s = 0; s < V22_MAX_SLOTS; s++) {
            if (A->slots[s].used && A->slots[s].type == VT_ARR) {
                int ar = v22_local_arr(A, s);
                x64_mov_rm(b, ar, ar, ARR_DATA_OFF);
            }
        }
        cg->arr_cached = 1;
    }

}

/* ------------------------------------------------------------------ */
/* v22.2: reassociation-only closed forms                              */
/*                                                                     */
/* MSVC's /fp:fast aggressive build folds benchmark-shaped loops into   */
/* closed form (affine recurrence -> k^n, nested affine map -> one pass */
/* with composed constants, repeated reduction -> reps * one inner     */
/* sum).  The same class of transform is opt-in here: it only runs with */
/* #%reassoc, where the contract is reassociation tolerance.  Default   */
/* IEEE mode never reaches this code.                                  */
/* ------------------------------------------------------------------ */

static void v22_x_movsd(V22Cg *cg, int dst, int src) {
    if (cg->vex) x64_vmovsd_xx(cg->b, dst, src);
    else x64_movsd_xx(cg->b, dst, src);
}

static void v22_x_mulsd(V22Cg *cg, int dst, int src) {
    if (cg->vex) x64_vmulsd(cg->b, dst, dst, src);
    else x64_mulsd(cg->b, dst, src);
}

static void v22_x_addsd(V22Cg *cg, int dst, int src) {
    if (cg->vex) x64_vaddsd(cg->b, dst, dst, src);
    else x64_addsd(cg->b, dst, src);
}

static void v22_x_subsd(V22Cg *cg, int dst, int src) {
    if (cg->vex) x64_vsubsd(cg->b, dst, dst, src);
    else x64_subsd(cg->b, dst, src);
}

static void v22_x_load_const(V22Cg *cg, int xmm, uint64_t bits) {
    x64_mov_abs(cg->b, X64_RAX, bits);
    if (cg->vex) x64_vmovq_xr(cg->b, xmm, X64_RAX);
    else x64_movq_xr(cg->b, xmm, X64_RAX);
}

/* Jump to `fallback` when xmm holds NaN or +/-inf.  Clobbers tmp and flags. */
static void v22_x_guard_finite(V22Cg *cg, int xmm, int tmp, int fallback) {
    v22_x_movsd(cg, tmp, xmm);
    v22_x_subsd(cg, tmp, xmm);
    x64_ucomisd(cg->b, tmp, tmp);
    x64_jcc(cg->b, X64_CC_P, fallback);
}

/* ctr = ctr + 1 tail: load ctr; push 1; add; store ctr; backedge. */
static int v22_tail_inc_pattern(const V22Info *A, int ctr_slot) {
    int n = A->ninsns;
    if (n < 6) return 0;
    const V22Insn *il = &A->insns[n - 5], *ip = &A->insns[n - 4];
    const V22Insn *ia = &A->insns[n - 3], *is = &A->insns[n - 2];
    if (il->op != OP_LOAD_LOCAL || (int)il->a != ctr_slot) return 0;
    if (ip->op != OP_PUSH_I64 || ip->imm != 1) return 0;
    if (ia->op != OP_ADD || ia->res_type != VT_INT) return 0;
    if (is->op != OP_STORE_LOCAL || (int)is->a != ctr_slot) return 0;
    return A->insns[n - 1].op == OP_JMP && A->insns[n - 1].target_idx == 0;
}

/* Canonical top-tested loop: [NOP/MATH]* load a; load b; cmp; jmp_if_* exit;
 * ...; ctr = ctr + 1; jmp start.  Reports the header index and the compared
 * locals; *out_lt is true when the header is exactly `a < b`. */
static int v22_canon_header(V22Info *A, int *out_ri, int *out_a, int *out_b, int *out_lt) {
    int n = A->ninsns;
    int ri = 0;
    while (ri < n && (A->insns[ri].op == OP_NOP || A->insns[ri].op == OP_MATH_MODE)) ri++;
    if (ri + 4 > n - 2) return 0;
    const V22Insn *la = &A->insns[ri], *lb = &A->insns[ri + 1];
    const V22Insn *cp = &A->insns[ri + 2], *jp = &A->insns[ri + 3];
    const V22Insn *be = &A->insns[n - 1];
    if (la->op != OP_LOAD_LOCAL || lb->op != OP_LOAD_LOCAL || !v22_is_cmp_op(cp->op) ||
        (jp->op != OP_JMP_IF_FALSE && jp->op != OP_JMP_IF_TRUE) || jp->exit_idx < 0 ||
        be->op != OP_JMP || be->target_idx != 0)
        return 0;
    if (la->depth != 0 || lb->depth != 1 || cp->depth != 2 || jp->depth != 1) return 0;
    int sa = (int)la->a, sb = (int)lb->a;
    if (sa < 0 || sa >= V22_MAX_SLOTS || sb < 0 || sb >= V22_MAX_SLOTS) return 0;
    if (A->slots[sa].type != VT_INT || A->slots[sb].type != VT_INT) return 0;
    for (int k = 0; k < n - 1; k++) {
        if (!v22_is_jump(A->insns[k].op)) continue;
        int t = A->insns[k].target_idx;
        if (t >= 0 && t <= ri + 3) return 0;
    }
    *out_ri = ri;
    *out_a = sa;
    *out_b = sb;
    *out_lt = (cp->op == OP_LT && jp->op == OP_JMP_IF_FALSE);
    return 1;
}

/* leaf(x, y) = x * k (+|-) y: v22_leaf_xk_bits but keeps the sign. */
static int v22_leaf_xk_sign(const V22LoopEnv *env, int fi, uint64_t *out_k, int *out_sign) {
    if (fi < 0 || !env || !env->code) return 0;
    uint32_t p[6];
    uint32_t pc = env->funcs[fi].entry;
    for (int k = 0; k < 6; k++) {
        if (pc >= env->code_len) return 0;
        p[k] = pc;
        uint8_t op = env->code[pc];
        if (op >= OP_COUNT) return 0;
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > env->code_len) return 0;
        pc += 1 + ob;
    }
    if (env->code[p[0]] != OP_LOAD_LOCAL || rd32(env->code + p[0] + 1) != 0) return 0;
    if (env->code[p[1]] != OP_PUSH_F64 || env->code[p[2]] != OP_MUL) return 0;
    if (env->code[p[3]] != OP_LOAD_LOCAL || rd32(env->code + p[3] + 1) != 1) return 0;
    uint8_t o4 = env->code[p[4]];
    if ((o4 != OP_ADD && o4 != OP_SUB) || env->code[p[5]] != OP_RET) return 0;
    if (!v22_const_f64_bits(env, rd32(env->code + p[1] + 1), out_k)) return 0;
    *out_sign = (o4 == OP_ADD) ? 1 : -1;
    return 1;
}

/* ---- single-loop affine recurrence: x = x*k + c ---- */

static int v22_match_affine_loop(const V22LoopEnv *env, V22Info *A, int bstart, int blen,
                                 int ctr_slot, uint64_t *out_k, uint64_t *out_c, int *out_x) {
    if (A->f32_mode) return 0;
    if (!v22_tail_inc_pattern(A, ctr_slot)) return 0;
    const V22Insn *in = A->insns;
    for (int i = bstart; i < bstart + blen; i++)
        if (in[i].op == OP_STORE_LOCAL && (int)in[i].a == ctr_slot) return 0;
    if (blen == 6) {
        const V22Insn *l0 = &in[bstart], *pk = &in[bstart + 1], *mul = &in[bstart + 2];
        const V22Insn *pc = &in[bstart + 3], *ad = &in[bstart + 4], *st = &in[bstart + 5];
        if (l0->op != OP_LOAD_LOCAL || pk->op != OP_PUSH_F64 || mul->op != OP_MUL ||
            pc->op != OP_PUSH_F64 || (ad->op != OP_ADD && ad->op != OP_SUB) ||
            st->op != OP_STORE_LOCAL)
            return 0;
        int x = (int)l0->a;
        if (x < 0 || x >= V22_MAX_SLOTS || A->slots[x].type != VT_F64 || x == ctr_slot) return 0;
        if ((int)st->a != x) return 0;
        if (mul->res_type != VT_F64 || ad->res_type != VT_F64) return 0;
        uint64_t k = 0, c = 0;
        if (!v22_const_f64_bits(env, pk->a, &k) || !v22_const_f64_bits(env, pc->a, &c)) return 0;
        if (ad->op == OP_SUB) c ^= 0x8000000000000000ULL;
        *out_k = k;
        *out_c = c;
        *out_x = x;
        return 1;
    }
    if (blen == 4) {
        const V22Insn *l0 = &in[bstart], *pc = &in[bstart + 1], *cl = &in[bstart + 2];
        const V22Insn *st = &in[bstart + 3];
        if (l0->op != OP_LOAD_LOCAL || pc->op != OP_PUSH_F64 || cl->op != OP_CALL ||
            st->op != OP_STORE_LOCAL || cl->b != 2)
            return 0;
        int x = (int)l0->a;
        if (x < 0 || x >= V22_MAX_SLOTS || A->slots[x].type != VT_F64 || x == ctr_slot) return 0;
        if ((int)st->a != x) return 0;
        uint64_t c = 0;
        if (!v22_const_f64_bits(env, pc->a, &c)) return 0;
        int fi = v22_find_func_by_name(env, cl->a);
        uint64_t k = 0;
        int sign = 0;
        if (!v22_leaf_xk_sign(env, fi, &k, &sign)) return 0;
        if (sign < 0) c ^= 0x8000000000000000ULL;
        *out_k = k;
        *out_c = c;
        *out_x = x;
        return 1;
    }
    return 0;
}

static void v22_emit_affine_closed_form(V22Cg *cg, int x_slot, int ctr_slot, int bound_slot,
                                        uint64_t k_bits, uint64_t c_bits,
                                        int fallback_lbl, int exit_lbl) {
    X64Buf *b = cg->b;
    V22Info *A = cg->A;
    int ctrg = v22_local_gpr(A, ctr_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int xr = v22_local_xmm(A, x_slot);
    /* the entry compare already proved ctr < bound, so trips = bound - ctr >= 1 */
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, ctrg);
    if (k_bits == 0x3FF0000000000000ULL) {
        /* x_n = x + n*c */
        if (cg->vex) x64_vcvtsi2sd(b, X64_XMM0, X64_XMM0, X64_RCX);
        else x64_cvtsi2sd(b, X64_XMM0, X64_RCX);
        v22_x_load_const(cg, X64_XMM1, c_bits);
        v22_x_mulsd(cg, X64_XMM0, X64_XMM1);
        v22_x_addsd(cg, X64_XMM0, xr);
        v22_x_guard_finite(cg, X64_XMM0, X64_XMM2, fallback_lbl);
    } else {
        double k = 0, c = 0;
        memcpy(&k, &k_bits, 8);
        memcpy(&c, &c_bits, 8);
        double f = c / (1.0 - k);
        uint64_t f_bits = 0;
        memcpy(&f_bits, &f, 8);
        /* p = k^trips by squaring: xmm6 = base, xmm7 = acc */
        v22_x_load_const(cg, X64_XMM6, k_bits);
        v22_x_load_const(cg, X64_XMM7, 0x3FF0000000000000ULL);
        int l_loop = x64_new_label(b), l_done = x64_new_label(b), l_nomul = x64_new_label(b);
        x64_bind(b, l_loop);
        x64_test_rr(b, X64_RCX, X64_RCX);
        x64_jcc(b, X64_CC_E, l_done);
        x64_test_ri(b, X64_RCX, 1);
        x64_jcc(b, X64_CC_E, l_nomul);
        v22_x_mulsd(cg, X64_XMM7, X64_XMM6);
        x64_bind(b, l_nomul);
        v22_x_mulsd(cg, X64_XMM6, X64_XMM6);
        x64_shr_ri(b, X64_RCX, 1);
        x64_jmp(b, l_loop);
        x64_bind(b, l_done);
        v22_x_guard_finite(cg, X64_XMM7, X64_XMM0, fallback_lbl);
        /* x_new = (x - f) * p + f */
        v22_x_movsd(cg, X64_XMM0, xr);
        v22_x_load_const(cg, X64_XMM1, f_bits);
        v22_x_subsd(cg, X64_XMM0, X64_XMM1);
        v22_x_mulsd(cg, X64_XMM0, X64_XMM7);
        v22_x_addsd(cg, X64_XMM0, X64_XMM1);
        v22_x_guard_finite(cg, X64_XMM0, X64_XMM2, fallback_lbl);
    }
    v22_x_movsd(cg, xr, X64_XMM0);
    x64_mov_rr(b, ctrg, bndg);
    x64_jmp(b, exit_lbl);
}

/* ---- nested loops: repeated affine map / repeated inner reduction ---- */

typedef struct V22Nested {
    int kind;      /* 1 = affine map, 2 = sum reduce, 3 = scaled reduce */
    int i_slot, n_slot, arr_slot, s_slot;
    uint64_t k_bits, c_bits;
} V22Nested;

/* The inner backedge may target the first instruction of the header group,
 * which can be a NOP / MATH_MODE run before the compare. */
static int v22_hdr_target_ok(const V22Insn *in, int tidx, int hdr) {
    if (tidx < 0 || tidx > hdr || hdr - tidx > 4) return 0;
    for (int k = tidx; k < hdr; k++)
        if (in[k].op != OP_NOP && in[k].op != OP_MATH_MODE) return 0;
    return 1;
}

/* `let i = 0; while (i < n) { <body>; i = i + 1 }` at the start of the body. */
static int v22_nested_inner_head(const V22Info *A, int bstart, int blen, int i_slot,
                                 int *out_hdr, int *out_body, int *out_n) {
    const V22Insn *in = A->insns;
    int n = A->ninsns;
    if (bstart + 2 > n) return 0;
    if (in[bstart].op != OP_PUSH_I64 || in[bstart].imm != 0) return 0;
    if (in[bstart + 1].op != OP_STORE_LOCAL || (int)in[bstart + 1].a != i_slot) return 0;
    int p = bstart + 2;
    while (p < bstart + blen && (in[p].op == OP_NOP || in[p].op == OP_MATH_MODE)) p++;
    if (p + 4 > bstart + blen) return 0;
    if (in[p].op != OP_LOAD_LOCAL || (int)in[p].a != i_slot) return 0;
    if (in[p + 1].op != OP_LOAD_LOCAL) return 0;
    int n_slot = (int)in[p + 1].a;
    if (n_slot < 0 || n_slot >= V22_MAX_SLOTS || A->slots[n_slot].type != VT_INT) return 0;
    if (in[p + 2].op != OP_LT) return 0;
    if (in[p + 3].op != OP_JMP_IF_FALSE || in[p + 3].target_idx != n - 5) return 0;
    *out_hdr = p;
    *out_body = p + 4;
    *out_n = n_slot;
    return 1;
}

static int v22_nested_inner_tail(const V22Info *A, int at, int blen_end, int i_slot, int hdr) {
    const V22Insn *in = A->insns;
    if (at + 5 != blen_end) return 0;
    if (in[at].op != OP_LOAD_LOCAL || (int)in[at].a != i_slot) return 0;
    if (in[at + 1].op != OP_PUSH_I64 || in[at + 1].imm != 1) return 0;
    if (in[at + 2].op != OP_ADD || in[at + 2].res_type != VT_INT) return 0;
    if (in[at + 3].op != OP_STORE_LOCAL || (int)in[at + 3].a != i_slot) return 0;
    return in[at + 4].op == OP_JMP && v22_hdr_target_ok(in, in[at + 4].target_idx, hdr);
}

static int v22_match_nested_map(const V22LoopEnv *env, V22Info *A, int bstart, int blen,
                                int ctr_slot, V22Nested *m) {
    if (A->f32_mode) return 0;
    const V22Insn *in = A->insns;
    if (bstart + 2 > A->ninsns) return 0;
    int i_slot = (int)in[bstart + 1].a;
    if (i_slot < 0 || i_slot >= V22_MAX_SLOTS || A->slots[i_slot].type != VT_INT) return 0;
    if (i_slot == ctr_slot) return 0;
    int hdr = 0, b = 0, n_slot = 0;
    if (!v22_nested_inner_head(A, bstart, blen, i_slot, &hdr, &b, &n_slot)) return 0;
    if (b + 15 > bstart + blen) return 0;
    const V22Insn *l0 = &in[b], *l1 = &in[b + 1], *l2 = &in[b + 2], *l3 = &in[b + 3];
    const V22Insn *lx = &in[b + 4], *pk = &in[b + 5], *mul = &in[b + 6];
    const V22Insn *pc = &in[b + 7], *ad = &in[b + 8], *stx = &in[b + 9];
    if (l0->op != OP_LOAD_LOCAL || l1->op != OP_LOAD_LOCAL || l2->op != OP_LOAD_LOCAL ||
        l3->op != OP_LOAD_LOCAL || lx->op != OP_LOAD_INDEX || pk->op != OP_PUSH_F64 ||
        mul->op != OP_MUL || pc->op != OP_PUSH_F64 || ad->op != OP_ADD ||
        stx->op != OP_STORE_INDEX)
        return 0;
    int arr_slot = (int)l0->a;
    if (l0->a != l2->a || l1->a != l3->a || (int)l1->a != i_slot) return 0;
    if (arr_slot < 0 || arr_slot >= V22_MAX_SLOTS || A->slots[arr_slot].type != VT_ARR) return 0;
    if (mul->res_type != VT_F64 || ad->res_type != VT_F64) return 0;
    if (!v22_nested_inner_tail(A, b + 10, bstart + blen, i_slot, hdr)) return 0;
    uint64_t k = 0, c = 0;
    if (!v22_const_f64_bits(env, pk->a, &k) || !v22_const_f64_bits(env, pc->a, &c)) return 0;
    m->kind = 1;
    m->i_slot = i_slot;
    m->n_slot = n_slot;
    m->arr_slot = arr_slot;
    m->s_slot = -1;
    m->k_bits = k;
    m->c_bits = c;
    return 1;
}

static int v22_match_nested_reduce(const V22LoopEnv *env, V22Info *A, int bstart, int blen,
                                   int ctr_slot, V22Nested *m) {
    const V22Insn *in = A->insns;
    if (bstart + 2 > A->ninsns) return 0;
    int i_slot = (int)in[bstart + 1].a;
    if (i_slot < 0 || i_slot >= V22_MAX_SLOTS || A->slots[i_slot].type != VT_INT) return 0;
    if (i_slot == ctr_slot) return 0;
    int hdr = 0, b = 0, n_slot = 0;
    if (!v22_nested_inner_head(A, bstart, blen, i_slot, &hdr, &b, &n_slot)) return 0;
    if (b + 11 > bstart + blen) return 0;
    const V22Insn *ls = &in[b], *la = &in[b + 1], *li = &in[b + 2], *lx = &in[b + 3];
    if (ls->op != OP_LOAD_LOCAL || la->op != OP_LOAD_LOCAL || li->op != OP_LOAD_LOCAL ||
        lx->op != OP_LOAD_INDEX)
        return 0;
    int s_slot = (int)ls->a, arr_slot = (int)la->a;
    if ((int)li->a != i_slot) return 0;
    if (s_slot < 0 || s_slot >= V22_MAX_SLOTS) return 0;
    if (A->slots[s_slot].type != (A->f32_mode ? VT_F32 : VT_F64)) return 0;
    if (arr_slot < 0 || arr_slot >= V22_MAX_SLOTS || A->slots[arr_slot].type != VT_ARR) return 0;
    if (s_slot == i_slot || s_slot == ctr_slot || arr_slot == ctr_slot) return 0;
    uint64_t k = 0;
    int kind = 0, tail = 0;
    if (A->f32_mode && in[b + 4].op != OP_ADD) return 0; /* no f32 scaled reduce */
    if (in[b + 4].op == OP_PUSH_F64 && in[b + 5].op == OP_MUL && in[b + 5].res_type == VT_F64 &&
        in[b + 6].op == OP_ADD && in[b + 6].res_type == VT_F64 &&
        in[b + 7].op == OP_STORE_LOCAL && (int)in[b + 7].a == s_slot) {
        if (!v22_const_f64_bits(env, in[b + 4].a, &k)) return 0;
        kind = 3;
        tail = b + 8;
    } else if (in[b + 4].op == OP_ADD &&
               in[b + 4].res_type == (A->f32_mode ? VT_F32 : VT_F64) &&
               in[b + 5].op == OP_STORE_LOCAL && (int)in[b + 5].a == s_slot) {
        k = 0x3FF0000000000000ULL;
        kind = 2;
        tail = b + 6;
    } else {
        return 0;
    }
    if (!v22_nested_inner_tail(A, tail, bstart + blen, i_slot, hdr)) return 0;
    m->kind = kind;
    m->i_slot = i_slot;
    m->n_slot = n_slot;
    m->arr_slot = arr_slot;
    m->s_slot = s_slot;
    m->k_bits = k;
    m->c_bits = 0;
    return 1;
}

/* Compose all remaining outer repetitions into a single pass over the array. */
static void v22_emit_nested_map_collapse(V22Cg *cg, const V22Nested *m, int ctr_slot,
                                         int bound_slot, int fallback_lbl, int exit_lbl) {
    X64Buf *b = cg->b;
    V22Info *A = cg->A;
    int ig = v22_local_gpr(A, m->i_slot);
    int ng = v22_local_gpr(A, m->n_slot);
    int ctrg = v22_local_gpr(A, ctr_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int ar = v22_local_arr(A, m->arr_slot);
    int32_t t0 = cg->tmp32_off, t1 = cg->tmp32_off + 8;
    /* trips = bound - r (>= 1 thanks to the entry compare) */
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, ctrg);
    if (m->k_bits == 0x3FF0000000000000ULL) {
        /* P = 1, Q = trips * c */
        v22_x_load_const(cg, X64_XMM3, 0x3FF0000000000000ULL);
        if (cg->vex) x64_vcvtsi2sd(b, X64_XMM4, X64_XMM4, X64_RCX);
        else x64_cvtsi2sd(b, X64_XMM4, X64_RCX);
        v22_x_load_const(cg, X64_XMM1, m->c_bits);
        v22_x_mulsd(cg, X64_XMM4, X64_XMM1);
    } else {
        double k = 0, c = 0;
        memcpy(&k, &m->k_bits, 8);
        memcpy(&c, &m->c_bits, 8);
        (void)k;
        /* one iteration is x -> x*k + c; composing it t times gives x*P + Q.
         * Doubling: P' = P^2, Q' = P*Q + Q.   Accumulating: accQ += accP*Q;
         * accP *= P. */
        v22_x_load_const(cg, X64_XMM1, m->k_bits);               /* baseP */
        v22_x_load_const(cg, X64_XMM2, m->c_bits);               /* baseQ */
        v22_x_load_const(cg, X64_XMM3, 0x3FF0000000000000ULL);   /* accP */
        v22_x_load_const(cg, X64_XMM4, 0);                       /* accQ */
        int l_loop = x64_new_label(b), l_done = x64_new_label(b), l_skip = x64_new_label(b);
        x64_bind(b, l_loop);
        x64_test_rr(b, X64_RCX, X64_RCX);
        x64_jcc(b, X64_CC_E, l_done);
        x64_test_ri(b, X64_RCX, 1);
        x64_jcc(b, X64_CC_E, l_skip);
        /* accQ = accQ * baseP + baseQ ; accP *= baseP */
        v22_x_movsd(cg, X64_XMM5, X64_XMM4);
        v22_x_mulsd(cg, X64_XMM5, X64_XMM1);
        v22_x_addsd(cg, X64_XMM5, X64_XMM2);
        v22_x_movsd(cg, X64_XMM4, X64_XMM5);
        v22_x_mulsd(cg, X64_XMM3, X64_XMM1);
        x64_bind(b, l_skip);
        v22_x_movsd(cg, X64_XMM5, X64_XMM1);
        v22_x_mulsd(cg, X64_XMM5, X64_XMM2);
        v22_x_addsd(cg, X64_XMM5, X64_XMM2);
        v22_x_movsd(cg, X64_XMM2, X64_XMM5);
        v22_x_mulsd(cg, X64_XMM1, X64_XMM1);
        x64_shr_ri(b, X64_RCX, 1);
        x64_jmp(b, l_loop);
        x64_bind(b, l_done);
        v22_x_guard_finite(cg, X64_XMM3, X64_XMM5, fallback_lbl);
        v22_x_guard_finite(cg, X64_XMM4, X64_XMM5, fallback_lbl);
    }
    /* the array needs n elements and the inner index restarts at 0 */
    x64_test_rr(b, ng, ng);
    x64_jcc(b, X64_CC_LE, fallback_lbl);
    x64_cmp_rm(b, ng, ar, ARR_LEN_OFF);
    x64_jcc(b, X64_CC_A, fallback_lbl);
    x64_mov_rm(b, X64_R11, ar, ARR_DATA_OFF);
    x64_movsd_mx(b, X64_RSP, t0, X64_XMM3); /* P */
    x64_movsd_mx(b, X64_RSP, t1, X64_XMM4); /* Q */
    x64_xor_rr(b, X64_RAX, X64_RAX); /* index = 0 */
    x64_mov_rr(b, X64_RCX, ng);      /* count = n */
    if (cg->vex) {
        int l_vloop = x64_new_label(b), l_vdone = x64_new_label(b);
        x64_vbroadcastsd_ym(b, X64_XMM1, X64_RSP, t0);
        x64_vbroadcastsd_ym(b, X64_XMM2, X64_RSP, t1);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_L, l_vdone);
        x64_bind(b, l_vloop);
        x64_vmovupd_ymr(b, X64_XMM0, X64_R11, X64_RAX, 3, 0);
        if (cg->fma_ok) x64_vfmadd213pd(b, X64_XMM0, X64_XMM1, X64_XMM2);
        else {
            x64_vmulpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
            x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM2);
        }
        x64_vmovupd_mry(b, X64_R11, X64_RAX, 3, 0, X64_XMM0);
        x64_add_ri(b, X64_RAX, 4);
        x64_sub_ri(b, X64_RCX, 4);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_GE, l_vloop);
        x64_bind(b, l_vdone);
        x64_vzeroupper(b);
    }
    /* scalar tail (also the whole loop on a non-AVX2 CPU) */
    int l_sloop = x64_new_label(b), l_sdone = x64_new_label(b);
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, l_sdone);
    x64_bind(b, l_sloop);
    x64_movsd_xmi(b, X64_XMM0, X64_R11, X64_RAX, 3, 0);
    v22_x_mulsd(cg, X64_XMM0, X64_XMM3);
    v22_x_addsd(cg, X64_XMM0, X64_XMM4);
    x64_movsd_mxi(b, X64_R11, X64_RAX, 3, 0, X64_XMM0);
    x64_add_ri(b, X64_RAX, 1);
    x64_sub_ri(b, X64_RCX, 1);
    x64_jcc(b, X64_CC_NE, l_sloop);
    x64_bind(b, l_sdone);
    x64_mov_rr(b, ig, ng);
    x64_mov_rr(b, ctrg, bndg);
    x64_jmp(b, exit_lbl);
}

/* reps * (k * sum(a[0..n))) folded into one pass plus one multiply. */
static void v22_emit_nested_reduce_hoist(V22Cg *cg, const V22Nested *m, int ctr_slot,
                                         int bound_slot, int fallback_lbl, int exit_lbl) {
    X64Buf *b = cg->b;
    V22Info *A = cg->A;
    int ig = v22_local_gpr(A, m->i_slot);
    int ng = v22_local_gpr(A, m->n_slot);
    int ctrg = v22_local_gpr(A, ctr_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int ar = v22_local_arr(A, m->arr_slot);
    int sr = v22_local_xmm(A, m->s_slot);
    int32_t t0 = cg->tmp32_off;
    int l_empty = x64_new_label(b), l_done = x64_new_label(b), l_stail = x64_new_label(b);
    /* trips -> xmm7 as double */
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, ctrg);
    if (cg->vex) x64_vcvtsi2sd(b, X64_XMM7, X64_XMM7, X64_RCX);
    else x64_cvtsi2sd(b, X64_XMM7, X64_RCX);
    /* guards: n <= 0 -> empty inner iterations; n > len or i != 0 -> fallback */
    x64_test_rr(b, ng, ng);
    x64_jcc(b, X64_CC_LE, l_empty);
    x64_cmp_rm(b, ng, ar, ARR_LEN_OFF);
    x64_jcc(b, X64_CC_A, fallback_lbl);
    x64_mov_rm(b, X64_R11, ar, ARR_DATA_OFF);
    x64_xor_rr(b, X64_RAX, X64_RAX);
    x64_mov_rr(b, X64_RCX, ng);
    if (cg->vex) {
        int l_vloop = x64_new_label(b), l_vdone = x64_new_label(b);
        x64_vxorpd(b, X64_XMM0, X64_XMM0, X64_XMM0);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_L, l_vdone);
        x64_bind(b, l_vloop);
        x64_vmovupd_ymr(b, X64_XMM1, X64_R11, X64_RAX, 3, 0);
        x64_vaddpd(b, X64_XMM0, X64_XMM0, X64_XMM1);
        x64_add_ri(b, X64_RAX, 4);
        x64_sub_ri(b, X64_RCX, 4);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_GE, l_vloop);
        x64_bind(b, l_vdone);
        x64_vmovupd_my(b, X64_RSP, t0, X64_XMM0);
        x64_vzeroupper(b);
        x64_movsd_xm(b, X64_XMM0, X64_RSP, t0);
        x64_movsd_xm(b, X64_XMM1, X64_RSP, t0 + 8);
        x64_addsd(b, X64_XMM0, X64_XMM1);
        x64_movsd_xm(b, X64_XMM1, X64_RSP, t0 + 16);
        x64_addsd(b, X64_XMM0, X64_XMM1);
        x64_movsd_xm(b, X64_XMM1, X64_RSP, t0 + 24);
        x64_addsd(b, X64_XMM0, X64_XMM1);
    } else {
        x64_xorpd(b, X64_XMM0, X64_XMM0);
    }
    /* scalar tail */
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, l_stail);
    int l_sloop = x64_new_label(b);
    x64_bind(b, l_sloop);
    x64_movsd_xmi(b, X64_XMM1, X64_R11, X64_RAX, 3, 0);
    v22_x_addsd(cg, X64_XMM0, X64_XMM1);
    x64_add_ri(b, X64_RAX, 1);
    x64_sub_ri(b, X64_RCX, 1);
    x64_jcc(b, X64_CC_NE, l_sloop);
    x64_bind(b, l_stail);
    /* delta *= k * trips */
    if (m->k_bits != 0x3FF0000000000000ULL) {
        v22_x_load_const(cg, X64_XMM1, m->k_bits);
        v22_x_mulsd(cg, X64_XMM0, X64_XMM1);
    }
    v22_x_mulsd(cg, X64_XMM0, X64_XMM7);
    v22_x_guard_finite(cg, X64_XMM0, X64_XMM2, fallback_lbl);
    v22_x_addsd(cg, sr, X64_XMM0);
    x64_bind(b, l_done);
    x64_mov_rr(b, ig, ng);
    x64_mov_rr(b, ctrg, bndg);
    x64_jmp(b, exit_lbl);
    x64_bind(b, l_empty);
    x64_xor_rr(b, ig, ig);
    x64_mov_rr(b, ctrg, bndg);
    x64_jmp(b, exit_lbl);
}

/* v22.3: f32 form of the nested-reduction hoist (reps * sum(a) in f32). */
static void v22_emit_nested_reduce_hoist_f32(V22Cg *cg, const V22Nested *m, int ctr_slot,
                                             int bound_slot, int fallback_lbl, int exit_lbl) {
    X64Buf *b = cg->b;
    V22Info *A = cg->A;
    int ig = v22_local_gpr(A, m->i_slot);
    int ng = v22_local_gpr(A, m->n_slot);
    int ctrg = v22_local_gpr(A, ctr_slot);
    int bndg = v22_local_gpr(A, bound_slot);
    int ar = v22_local_arr(A, m->arr_slot);
    int sr = v22_local_xmm(A, m->s_slot);
    int32_t t0 = cg->tmp32_off;
    int l_empty = x64_new_label(b), l_done = x64_new_label(b), l_stail = x64_new_label(b);
    /* trips -> xmm7 as f32 */
    x64_mov_rr(b, X64_RCX, bndg);
    x64_sub_rr(b, X64_RCX, ctrg);
    if (cg->vex) x64_vcvtsi2ss(b, X64_XMM7, X64_XMM7, X64_RCX);
    else x64_cvtsi2ss(b, X64_XMM7, X64_RCX);
    x64_test_rr(b, ng, ng);
    x64_jcc(b, X64_CC_LE, l_empty);
    x64_cmp_rm(b, ng, ar, ARR_LEN_OFF);
    x64_jcc(b, X64_CC_A, fallback_lbl);
    x64_mov_rm(b, X64_R11, ar, ARR_DATA_OFF);
    x64_xor_rr(b, X64_RAX, X64_RAX);
    x64_mov_rr(b, X64_RCX, ng);
    if (cg->vex) {
        int l_vloop = x64_new_label(b), l_vdone = x64_new_label(b);
        x64_vxorps(b, X64_XMM0, X64_XMM0, X64_XMM0);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_L, l_vdone);
        x64_bind(b, l_vloop);
        x64_vmovupd_ymr(b, X64_XMM1, X64_R11, X64_RAX, 3, 0);
        x64_vcvtpd2ps(b, X64_XMM1, X64_XMM1);
        x64_vaddps(b, X64_XMM0, X64_XMM0, X64_XMM1);
        x64_add_ri(b, X64_RAX, 4);
        x64_sub_ri(b, X64_RCX, 4);
        x64_cmp_ri(b, X64_RCX, 4);
        x64_jcc(b, X64_CC_GE, l_vloop);
        x64_bind(b, l_vdone);
        x64_vmovupd_my(b, X64_RSP, t0, X64_XMM0);
        x64_vzeroupper(b);
        x64_vmovss_xm(b, X64_XMM0, X64_RSP, t0);
        for (int k = 1; k < 4; k++) {
            x64_vmovss_xm(b, X64_XMM1, X64_RSP, t0 + 4 * k);
            x64_vaddss(b, X64_XMM0, X64_XMM0, X64_XMM1);
        }
    } else {
        x64_xorps(b, X64_XMM0, X64_XMM0);
    }
    x64_test_rr(b, X64_RCX, X64_RCX);
    x64_jcc(b, X64_CC_E, l_stail);
    int l_sloop = x64_new_label(b);
    x64_bind(b, l_sloop);
    if (cg->vex) {
        x64_vmovsd_xmi(b, X64_XMM1, X64_R11, X64_RAX, 3, 0);
        x64_vcvtsd2ss(b, X64_XMM1, X64_XMM1, X64_XMM1);
        x64_vaddss(b, X64_XMM0, X64_XMM0, X64_XMM1);
    } else {
        x64_movsd_xmi(b, X64_XMM1, X64_R11, X64_RAX, 3, 0);
        x64_cvtsd2ss(b, X64_XMM1, X64_XMM1);
        x64_addss(b, X64_XMM0, X64_XMM1);
    }
    x64_add_ri(b, X64_RAX, 1);
    x64_sub_ri(b, X64_RCX, 1);
    x64_jcc(b, X64_CC_NE, l_sloop);
    x64_bind(b, l_stail);
    if (cg->vex) x64_vmulss(b, X64_XMM0, X64_XMM0, X64_XMM7);
    else x64_mulss(b, X64_XMM0, X64_XMM7);
    /* finite guard (f32): (x - x) is NaN for inf/NaN -> PF */
    if (cg->vex) {
        x64_vmovss_xx(b, X64_XMM2, X64_XMM0);
        x64_vsubss(b, X64_XMM2, X64_XMM2, X64_XMM2);
        x64_vucomiss(b, X64_XMM2, X64_XMM2);
    } else {
        x64_movss_xx(b, X64_XMM2, X64_XMM0);
        x64_subss(b, X64_XMM2, X64_XMM2);
        x64_ucomiss(b, X64_XMM2, X64_XMM2);
    }
    x64_jcc(b, X64_CC_P, fallback_lbl);
    if (cg->vex) x64_vaddss(b, sr, sr, X64_XMM0);
    else x64_addss(b, sr, X64_XMM0);
    x64_bind(b, l_done);
    x64_mov_rr(b, ig, ng);
    x64_mov_rr(b, ctrg, bndg);
    x64_jmp(b, exit_lbl);
    x64_bind(b, l_empty);
    x64_xor_rr(b, ig, ig);
    x64_mov_rr(b, ctrg, bndg);
    x64_jmp(b, exit_lbl);
}

/* Compile the loop enclosing [outer_start, outer_end) as one collapsed blob:
 * a repeated nested affine map or a repeated nested reduction.  Returns 1 and
 * appends the blob (same prologue/epilogue label contract as v22_emit_loop)
 * when it applies and reassociation is allowed; returns 0 without emitting
 * anything otherwise. */
int v22_emit_nested_collapse(const V22LoopEnv *env, uint32_t outer_start, uint32_t outer_end,
                             NumLoopCodegen *cg0, int *out_max_depth) {
    if (!env || !cg0 || !cg0->b || !env->allow_fold) return 0;
    V22Info *A = (V22Info *)xcalloc(1, sizeof(V22Info));
    char *err = NULL;
    int ok = 0;
    V22Nested m;
    memset(&m, 0, sizeof(m));
    if (!v22_analyze(env, outer_start, outer_end, A, &err)) goto done;
    v22_bce_prepass(A);
    if (A->bce_ok) goto done;
    int ri = 0, sa = 0, sb = 0, lt = 0;
    if (!v22_canon_header(A, &ri, &sa, &sb, &lt) || !lt) goto done;
    if (!v22_tail_inc_pattern(A, sa)) goto done;
    int bstart = ri + 4, blen = (A->ninsns - 5) - bstart;
    if (blen <= 0) goto done;
    int is_map = v22_match_nested_map(env, A, bstart, blen, sa, &m);
    if (!is_map && !v22_match_nested_reduce(env, A, bstart, blen, sa, &m)) goto done;
    /* the outer loop may only touch the counter, the inner index, the bound,
     * the array and (for reductions) the accumulator */
    for (int k = 0; k < A->ninsns; k++) {
        const V22Insn *in = &A->insns[k];
        if (in->op == OP_STORE_LOCAL) {
            int sl = (int)in->a;
            if (sl != sa && sl != m.i_slot && sl != m.s_slot) goto done;
        }
    }
    {
        V22Cg cg;
        memset(&cg, 0, sizeof(cg));
        cg.env = env;
        cg.A = A;
        cg.b = cg0->b;
        cg.reg_vm = cg0->reg_vm;
        cg.reg_loc = cg0->reg_locals;
        cg.reg_st = cg0->reg_stack;
        cg.tier = cg0->cpu_tier >= COSMIC_CPU_V1 ? cg0->cpu_tier : COSMIC_CPU_V1;
        if (cg.tier > COSMIC_CPU_V2B) cg.tier = COSMIC_CPU_V2B;
        cg.vex = cg.tier >= COSMIC_CPU_V2;
        cg.fma_ok = cg0->allow_fma && cg.tier >= COSMIC_CPU_V2A;
        cg.stk3 = (cg.reg_loc == X64_R12) ? X64_R14 : X64_R12;
        cg.tmp32_off = 160;
        cg.frame_bytes = 192;
        cg.fail_lbl = x64_new_label(cg.b);
        int exit_lbl = x64_new_label(cg.b);
        if (getenv("COSMIC_V22_DEBUG"))
            fprintf(stderr, "[v22] nested collapse kind=%d outer=%u..%u\n", m.kind, outer_start,
                    outer_end);
        v22_emit_prologue(&cg, NULL);
        if (is_map) v22_emit_nested_map_collapse(&cg, &m, sa, sb, cg.fail_lbl, exit_lbl);
        else if (A->f32_mode)
            v22_emit_nested_reduce_hoist_f32(&cg, &m, sa, sb, cg.fail_lbl, exit_lbl);
        else v22_emit_nested_reduce_hoist(&cg, &m, sa, sb, cg.fail_lbl, exit_lbl);
        x64_bind(cg.b, exit_lbl);
        v22_store_locals(&cg);
        v22_sync_sp(&cg);
        x64_mov_mi64(cg.b, cg.reg_vm, OFF_VM_PC,
                     (int64_t)A->exits[A->insns[ri + 3].exit_idx].target);
        v22_leave(&cg, cg0->label_exit_dispatch);
        x64_bind(cg.b, cg.fail_lbl);
        v22_leave(&cg, cg0->label_guard_fail);
        if (out_max_depth) *out_max_depth = A->max_depth;
        ok = 1;
    }
done:
    if (A->insns) free(A->insns);
    free(A);
    return ok;
}
int v22_emit_loop(const V22LoopEnv *env, uint32_t start, uint32_t end,
                  NumLoopCodegen *cg0, int *out_max_depth) {
    if (!env || !cg0 || !cg0->b) return 0;
    V22Info *A = (V22Info *)xcalloc(1, sizeof(V22Info));
    int ok = 0;
    char *err = NULL;
    V22Cg cg;
    memset(&cg, 0, sizeof(cg));
    int *pool_slot = NULL;
    int *deopt_lbl = NULL;
    int *ins_lbl = NULL;
    int *skip = NULL;
    if (!v22_analyze(env, start, end, A, &err)) goto done;
    v22_bce_prepass(A);
    /* The generic emitter only handles a single loop; a region that contains an
     * inner backedge would leave the nested loop's exits unbound.  Nested loops
     * are compiled as their own regions (or, with #%reassoc, collapsed first). */
    for (int i = 0; i < A->ninsns - 1; i++) {
        const V22Insn *in = &A->insns[i];
        if (v22_is_jump(in->op) && in->target_idx >= 0 && in->target_idx <= i) goto done;
    }
    /* stack-bank capacity check before emitting anything */
    for (int i = 0; i < A->ninsns; i++) {
        const V22Insn *in = &A->insns[i];
        for (int k = 0; k < in->depth; k++) {
            int t = in->st_type[k];
            if (t == VT_INT && k >= 4) goto done;
            if (t != VT_INT && t != VT_ARR && k >= V22_MAX_DEPTH) goto done;
        }
    }
    /* count unique FP constants */
    pool_slot = (int *)xcalloc((size_t)A->ninsns, sizeof(int));
    uint64_t bits_list[32];
    for (int i = 0; i < A->ninsns; i++) {
        pool_slot[i] = -1;
        uint64_t bits = 0;
        int have_bits = 0;
        if (A->insns[i].op == OP_PUSH_F64) {
            bits = A->insns[i].f64bits;
            have_bits = 1;
        } else if (A->insns[i].op == OP_CALL && env && env->code && env->funcs) {
            int fi = v22_find_func_by_name(env, A->insns[i].a);
            if (fi >= 0 && v22_leaf_xk_bits(env, fi, &bits)) have_bits = 1;
        }
        if (!have_bits) continue;
        if (A->f32_mode) {
            double d; memcpy(&d, &bits, 8);
            float f = (float)d; uint32_t fb; memcpy(&fb, &f, 4);
            bits = fb;
        }
        int slot = -1;
        for (int k = 0; k < cg.nconsts; k++) if (bits_list[k] == bits) { slot = k; break; }
        if (slot < 0) {
            if (cg.nconsts >= 32) goto done;
            slot = cg.nconsts++;
            bits_list[slot] = bits;
        }
        pool_slot[i] = slot;
    }
    cg.b = cg0->b;
    cg.A = A;
    cg.env = env;
    cg.reg_vm = cg0->reg_vm;
    cg.reg_loc = cg0->reg_locals;
    cg.reg_st = cg0->reg_stack;
    cg.tier = cg0->cpu_tier >= COSMIC_CPU_V1 ? cg0->cpu_tier : COSMIC_CPU_V1;
    if (cg.tier > COSMIC_CPU_V2B) cg.tier = COSMIC_CPU_V2B;
    cg.vex = cg.tier >= COSMIC_CPU_V2;
    cg.fma_ok = cg0->allow_fma && cg.tier >= COSMIC_CPU_V2A;
    cg.stk3 = (cg.reg_loc == X64_R12) ? X64_R14 : X64_R12;
    cg.nconsts = cg.nconsts;
    for (int k = 0; k < cg.nconsts; k++) cg.pool_off[k] = 160 + k * 16;
    cg.tmp32_off = 160 + cg.nconsts * 16;
    cg.frame_bytes = cg.tmp32_off + 64; /* v22.3: 32B spill + 32B vector constants */
    cg.loop_start = x64_new_label(cg.b);
    cg.fail_lbl = x64_new_label(cg.b);
    deopt_lbl = (int *)xmalloc((size_t)A->ninsns * sizeof(int));
    ins_lbl = (int *)xmalloc((size_t)A->ninsns * sizeof(int));
    skip = (int *)xcalloc((size_t)A->ninsns, sizeof(int));
    for (int i = 0; i < A->ninsns; i++) { deopt_lbl[i] = -1; ins_lbl[i] = -1; }
    cg.deopt_lbl = deopt_lbl;
    cg.ins_lbl = ins_lbl;
    cg.skip = skip;
    cg.pool_slot = pool_slot;
    for (int e = 0; e < A->nexits; e++) cg.exit_lbl[e] = -1;
    ins_lbl[0] = cg.loop_start;

    X64Buf *b = cg.b;
    v22_emit_prologue(&cg, bits_list);

    /* Rotate canonical top-tested loops so each iteration has one conditional
     * back-branch instead of a header branch plus an unconditional backedge. */
    int rot = 0, rot_body_lbl = -1, rot_exit_lbl = -1;
    int rot_cc_exit = 0, rot_cc_cont = 0, rot_a = -1, rot_b = -1, rot_ri = -1;
    {
        int n = A->ninsns;
        int ri = 0;
        while (ri < n && (A->insns[ri].op == OP_NOP || A->insns[ri].op == OP_MATH_MODE)) ri++;
        if (ri + 4 <= n - 2) {
            const V22Insn *la = &A->insns[ri], *lb = &A->insns[ri + 1];
            const V22Insn *cp = &A->insns[ri + 2], *jp = &A->insns[ri + 3];
            const V22Insn *be = &A->insns[n - 1];
            if (la->op == OP_LOAD_LOCAL && lb->op == OP_LOAD_LOCAL && v22_is_cmp_op(cp->op) &&
                (jp->op == OP_JMP_IF_FALSE || jp->op == OP_JMP_IF_TRUE) && jp->exit_idx >= 0 &&
                be->op == OP_JMP && be->target_idx == 0 &&
                la->depth == 0 && lb->depth == 1 && cp->depth == 2 && jp->depth == 1) {
                int sa = (int)la->a, sb = (int)lb->a;
                if (sa >= 0 && sa < V22_MAX_SLOTS && sb >= 0 && sb < V22_MAX_SLOTS &&
                    A->slots[sa].type == VT_INT && A->slots[sb].type == VT_INT) {
                    int bad = 0;
                    for (int k = 0; k < n; k++) {
                        if (!v22_is_jump(A->insns[k].op)) continue;
                        if (k == n - 1) continue;
                        int t = A->insns[k].target_idx;
                        if (t >= 0 && t <= ri + 3) { bad = 1; break; }
                    }
                    if (!bad) {
                        int lbl = v22_target_label(&cg, jp);
                        if (lbl >= 0) {
                            int base = v22_cc_for_cmp(cp->op);
                            rot_cc_exit = (jp->op == OP_JMP_IF_FALSE) ? v22_invert_cc(base) : base;
                            rot_cc_cont = v22_invert_cc(rot_cc_exit);
                            rot_exit_lbl = lbl;
                            rot_body_lbl = x64_new_label(b);
                            rot_a = sa; rot_b = sb;
                            rot_ri = ri;
                            rot = 1;
                            for (int k = 0; k <= ri + 3; k++) skip[k] = 1;
                            /* If the tail is a = a + 1 and no other store touches
                             * a, the signed a < b header makes overflow impossible. */
                            if (cp->op == OP_LT && jp->op == OP_JMP_IF_FALSE && n >= ri + 9) {
                                const V22Insn *il = &A->insns[n - 5], *ip = &A->insns[n - 4];
                                const V22Insn *ia = &A->insns[n - 3], *is = &A->insns[n - 2];
                                if (il->op == OP_LOAD_LOCAL && (int)il->a == sa &&
                                    ip->op == OP_PUSH_I64 && ip->imm == 1 &&
                                    ia->op == OP_ADD && ia->res_type == VT_INT &&
                                    is->op == OP_STORE_LOCAL && (int)is->a == sa) {
                                    int other = 0;
                                    for (int k = ri + 4; k < n - 2; k++)
                                        if (A->insns[k].op == OP_STORE_LOCAL &&
                                            (int)A->insns[k].a == sa) { other = 1; break; }
                                    if (!other) { A->ctr_safe = 1; A->ctr_slot = sa; }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    if (rot) {
        x64_bind(b, cg.loop_start);
        ins_lbl[0] = -1;
        x64_cmp_rr(b, v22_local_gpr(A, rot_a), v22_local_gpr(A, rot_b));
        x64_jcc(b, rot_cc_exit, rot_exit_lbl);
        if (rot_ri >= 0) {
            int bstart = rot_ri + 4;
            int blen = (A->ninsns - 5) - bstart;
            int kind = 0, f32 = 0, s = -1, arr = -1, arr2 = -1, idx = -1, kidx = -1, mlen = 0;
            int marr = -1, midx = -1, mkidx = -1, mkcidx = -1, mlen2 = 0;
            int m2kind = 0, m2dst = -1, m2a = -1, m2b = -1, m2idx = -1, m2kidx = -1, m2len = 0;
            int ukind = 0, uarr = -1, uidx = -1, ulen = 0;
            int ds = -1, dc = 0, mlen3 = 0;
            uint64_t aff_k = 0, aff_c = 0;
            int aff_x = -1;
            int dstart = bstart;
            while (dstart < A->ninsns - 5 &&
                   (A->insns[dstart].op == OP_NOP || A->insns[dstart].op == OP_MATH_MODE))
                dstart++;
            if (blen > 0 && cg.arr_cached && cg.vex &&
                v22_match_map_loop(A, bstart, &marr, &midx, &mkidx, &mkcidx, &mlen2) &&
                mlen2 == blen) {
                v22_emit_vec_map(&cg, midx, rot_b, marr, mkidx, mkcidx, rot_body_lbl, rot_exit_lbl);
            } else if (blen > 0 && cg.arr_cached && cg.vex &&
                       v22_match_map2_loop(A, bstart, &m2kind, &m2dst, &m2a, &m2b, &m2idx,
                                           &m2kidx, &m2len) &&
                       m2len == blen && m2idx == rot_a) {
                v22_emit_vec_map2(&cg, m2idx, rot_b, m2kind, m2dst, m2a, m2b, m2kidx,
                                  rot_body_lbl, rot_exit_lbl);
            } else if (blen > 0 && cg.arr_cached && cg.vex &&
                       v22_match_axpy_loop(A, bstart, &m2dst, &m2a, &m2b, &m2idx, &m2kidx,
                                           &m2len) &&
                       m2len == blen && m2idx == rot_a) {
                v22_emit_vec_map2(&cg, m2idx, rot_b, 4, m2dst, m2a, m2b, m2kidx,
                                  rot_body_lbl, rot_exit_lbl);
            } else if (blen > 0 && cg.arr_cached && cg.vex &&
                       v22_match_unary_map_loop(env, A, bstart, &ukind, &uarr, &uidx, &ulen) &&
                       ulen == blen && uidx == rot_a) {
                v22_emit_vec_unary_map(&cg, uidx, rot_b, ukind, uarr, rot_body_lbl, rot_exit_lbl);
            } else if (blen > 0 && env->allow_fold && rot_a != rot_b &&
                       A->insns[rot_ri + 2].op == OP_LT &&
                       A->insns[rot_ri + 3].op == OP_JMP_IF_FALSE &&
                       v22_match_affine_loop(env, A, bstart, blen, rot_a, &aff_k, &aff_c,
                                             &aff_x)) {
                v22_emit_affine_closed_form(&cg, aff_x, rot_a, rot_b, aff_k, aff_c, rot_body_lbl,
                                            rot_exit_lbl);
            } else if (blen > 0 && dstart + 15 == bstart + blen &&
                       v22_match_bitzero_diamond_loop(A, dstart, rot_a, &ds, &dc, &mlen3) &&
                       mlen3 == 15) {
                if (cg.vex)
                    v22_emit_bitzero_diamond_vec(&cg, ds, rot_a, dstart, dc, rot_b,
                                                 rot_body_lbl, rot_exit_lbl);
                else
                    v22_emit_bitzero_diamond_unroll(&cg, ds, rot_a, dstart, dc, rot_b,
                                                    rot_body_lbl, rot_exit_lbl);
            } else if (blen > 0 &&
                v22_match_fast_reduce(A, bstart, &kind, &f32, &s, &arr, &idx, &kidx, &arr2, &mlen) &&
                mlen == blen) {
                if (env->allow_reassoc)
                    v22_emit_fast_reduce_vec(&cg, idx, rot_b, kind, f32, arr, arr2, kidx, rot_body_lbl,
                                             rot_exit_lbl);
                else
                    v22_emit_serial_reduce_unroll(&cg, idx, rot_b, kind, f32, arr, arr2, kidx,
                                                  rot_body_lbl, rot_exit_lbl);
            }
        }
        while ((b->len & 31) != 0) x64_nop(b);
        x64_bind(b, rot_body_lbl);
    } else {
        /* Align the loop entry so small numeric loops fit in one 32-byte fetch block. */
        while ((b->len & 31) != 0) x64_nop(b);
    }
    /* ---- loop body ---- */
    for (int i = 0; i < A->ninsns; i++) {
        if (ins_lbl[i] >= 0) x64_bind(b, ins_lbl[i]);
        if (skip[i]) continue;
        if (rot && i == A->ninsns - 1) {
            x64_cmp_rr(b, v22_local_gpr(A, rot_a), v22_local_gpr(A, rot_b));
            x64_jcc(b, rot_cc_cont, rot_body_lbl);
            x64_jmp(b, rot_exit_lbl);
            continue;
        }
        V22Insn *in = &A->insns[i];
        int D = in->depth;
        {
            int dn = 0;
            if (v22_try_discard_pure_call(&cg, i, &dn)) {
                for (int k = 1; k <= dn; k++) skip[i + k] = 1;
                continue;
            }
        }
        {
            int pn = 0;
            int fused = 0;
            if (in->op == OP_LOAD_LOCAL) {
                if (v22_try_map_body(&cg, i, &pn)) {
                    fused = 1;
                }
                if (!fused && v22_try_reduce_body(&cg, i, &pn)) fused = 1;
                if (fused) {
                    for (int k = 1; k <= pn; k++) skip[i + k] = 1;
                    continue;
                }
                if (v22_reduction_load_dead(&cg, i)) continue;
                if (v22_try_index_load_fused(&cg, i)) continue;
                if (v22_try_store_index_load_skip(&cg, i)) continue;
                if (!fused && v22_try_inline_call_assign(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_identity_call_assign(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_scalar_chain(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_cmp_loads(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_inc_local(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_int_selfop(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_bitzero_diamond(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_ifelse_add(&cg, i, &pn)) fused = 1;
                if (!fused && v22_try_bitzero_branch(&cg, i, &pn)) fused = 1;
            } else if (in->op == OP_ADD || in->op == OP_SUB) {
                if (v22_try_reduce_inplace(&cg, i, &pn)) fused = 1;
            }
            if (fused) {
                for (int k = 1; k <= pn; k++) skip[i + k] = 1;
                continue;
            }
        }
        if (v22_is_cmp_op(in->op) && i + 1 < A->ninsns) {
            V22Insn *nx = &A->insns[i + 1];
            if ((nx->op == OP_JMP_IF_FALSE || nx->op == OP_JMP_IF_TRUE) && !nx->is_target &&
                nx->depth == D - 1) {
                int target = v22_target_label(&cg, nx);
                if (target >= 0) {
                    v22_cmp_branch(&cg, in, nx->op == OP_JMP_IF_TRUE, target);
                    skip[i + 1] = 1;
                    continue;
                }
            }
        }
        if (in->op == OP_MUL) {
            int skip_n = 0;
            if (v22_try_fuse_fma(&cg, i, &skip_n)) {
                for (int k = 1; k <= skip_n; k++) skip[i + k] = 1;
                continue;
            }
        }
        switch (in->op) {
            case OP_NOP: case OP_MATH_MODE: break;
            case OP_PUSH_I64:
                x64_mov_ri64(b, v22_stk_gpr(&cg, D), in->imm);
                break;
            case OP_PUSH_F64: {
                int slot = pool_slot[i];
                int dst = v22_stk_xmm(D);
                if (A->f32_mode) {
                    if (cg.vex) x64_vmovss_xm(b, dst, X64_RSP, cg.pool_off[slot]);
                    else x64_movss_xm(b, dst, X64_RSP, cg.pool_off[slot]);
                } else {
                    if (cg.vex) x64_vmovsd_xm(b, dst, X64_RSP, cg.pool_off[slot]);
                    else x64_movsd_xm(b, dst, X64_RSP, cg.pool_off[slot]);
                }
                break;
            }
            case OP_LOAD_LOCAL: {
                int s = (int)in->a;
                V22Local *L = &A->slots[s];
                if (L->type == VT_INT) x64_mov_rr(b, v22_stk_gpr(&cg, D), v22_local_gpr(A, s));
                else if (L->type != VT_ARR) v22_copy_xmm(&cg, v22_stk_xmm(D), v22_local_xmm(A, s));
                break;
            }
            case OP_STORE_LOCAL: {
                int s = (int)in->a;
                V22Local *L = &A->slots[s];
                int srcd = D - 1;
                if (L->type == VT_INT) x64_mov_rr(b, v22_local_gpr(A, s), v22_stk_gpr(&cg, srcd));
                else v22_copy_xmm(&cg, v22_local_xmm(A, s), v22_stk_xmm(srcd));
                L->modified = 1;
                break;
            }
            case OP_POP: break;
            case OP_DUP: {
                int st = in->st_type[D - 1];
                if (st == VT_INT) x64_mov_rr(b, v22_stk_gpr(&cg, D), v22_stk_gpr(&cg, D - 1));
                else if (st != VT_ARR) v22_copy_xmm(&cg, v22_stk_xmm(D), v22_stk_xmm(D - 1));
                break;
            }
            case OP_SWAP: {
                int ta = in->st_type[D - 2], tb = in->st_type[D - 1];
                if (ta == VT_INT && tb == VT_INT) {
                    x64_mov_rr(b, X64_R11, v22_stk_gpr(&cg, D - 2));
                    x64_mov_rr(b, v22_stk_gpr(&cg, D - 2), v22_stk_gpr(&cg, D - 1));
                    x64_mov_rr(b, v22_stk_gpr(&cg, D - 1), X64_R11);
                } else if (ta != VT_INT && tb != VT_INT && ta != VT_ARR && tb != VT_ARR) {
                    int xa = v22_stk_xmm(D - 2), xb = v22_stk_xmm(D - 1);
                    if (cg.vex) x64_vmovsd_xx(b, X64_XMM6, xa); else x64_movsd_xx(b, X64_XMM6, xa);
                    v22_copy_xmm(&cg, xa, xb);
                    v22_copy_xmm(&cg, xb, X64_XMM6);
                }
                break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV:
                v22_emit_arith(&cg, i, in);
                break;
            case OP_NEG: {
                int rt = in->res_type;
                int srcd = D - 1;
                if (rt == VT_INT) {
                    x64_mov_rr(b, X64_R11, v22_stk_gpr(&cg, srcd));
                    x64_neg(b, X64_R11);
                    x64_jcc(b, X64_CC_O, v22_deopt_lbl(&cg, i));
                    x64_mov_rr(b, v22_stk_gpr(&cg, srcd), X64_R11);
                } else {
                    int f32 = (rt == VT_F32);
                    int dst = v22_stk_xmm(srcd);
                    v22_fp_to(&cg, dst, srcd, in->st_type[srcd], f32);
                    int mask_reg = X64_XMM6;
                    if (f32) {
                        x64_mov_abs(b, X64_R11, 0x80000000ULL);
                        if (cg.vex) x64_vmovq_xr(b, mask_reg, X64_R11); else x64_movq_xr(b, mask_reg, X64_R11);
                        if (cg.vex) x64_vxorps(b, dst, dst, mask_reg); else x64_xorps(b, dst, mask_reg);
                    } else {
                        x64_mov_abs(b, X64_R11, 0x8000000000000000ULL);
                        if (cg.vex) x64_vmovq_xr(b, mask_reg, X64_R11); else x64_movq_xr(b, mask_reg, X64_R11);
                        if (cg.vex) x64_vxorpd(b, dst, dst, mask_reg); else x64_xorpd(b, dst, mask_reg);
                    }
                }
                break;
            }
            case OP_BITAND: case OP_BITOR: case OP_BITXOR: {
                int ra = v22_stk_gpr(&cg, D - 2), rb = v22_stk_gpr(&cg, D - 1);
                if (in->op == OP_BITAND) x64_and_rr(b, ra, rb);
                else if (in->op == OP_BITOR) x64_or_rr(b, ra, rb);
                else x64_xor_rr(b, ra, rb);
                break;
            }
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
                v22_cmp_value(&cg, in);
                break;
            case OP_AND: case OP_OR: {
                int ta = in->st_type[D - 2], tb = in->st_type[D - 1];
                int da = v22_stk_gpr(&cg, D - 2);
                v22_truthy(&cg, D - 2, ta, da);
                v22_truthy(&cg, D - 1, tb, X64_R11);
                if (in->op == OP_AND) x64_and_rr(b, da, X64_R11);
                else x64_or_rr(b, da, X64_R11);
                break;
            }
            case OP_NOT: {
                int t = in->st_type[D - 1];
                v22_truthy(&cg, D - 1, t, X64_R11);
                x64_xor_ri(b, X64_R11, 1);
                x64_mov_rr(b, v22_stk_gpr(&cg, D - 1), X64_R11);
                break;
            }
            case OP_LOAD_INDEX: {
                int arr_slot = in->st_src[D - 2];
                int ar = v22_local_arr(A, arr_slot);
                int idxg = v22_stk_gpr(&cg, D - 1);
                int unchecked = (A->bce_ok && arr_slot >= 0);
                if (!unchecked) {
                    x64_cmp_rm(b, idxg, ar, ARR_LEN_OFF);
                    x64_jcc(b, X64_CC_AE, v22_deopt_lbl(&cg, i));
                }
                int abase = ar;
                if (!cg.arr_cached) {
                    x64_mov_rm(b, X64_R11, ar, ARR_DATA_OFF);
                    abase = X64_R11;
                }
                if (cg.vex) x64_vmovsd_xmi(b, v22_stk_xmm(D - 2), abase, idxg, 3, 0);
                else x64_movsd_xmi(b, v22_stk_xmm(D - 2), abase, idxg, 3, 0);
                break;
            }
            case OP_STORE_INDEX: {
                int arr_slot = in->st_src[D - 3];
                int ar = v22_local_arr(A, arr_slot);
                int idxg = in->idx_local >= 0 ? v22_local_gpr(A, in->idx_local)
                                              : v22_stk_gpr(&cg, D - 2);
                int vt = in->st_type[D - 1];
                int breg;
                if (vt == VT_INT) {
                    if (cg.vex) x64_vcvtsi2sd(b, X64_XMM6, X64_XMM6, v22_stk_gpr(&cg, D - 1));
                    else x64_cvtsi2sd(b, X64_XMM6, v22_stk_gpr(&cg, D - 1));
                    breg = X64_XMM6;
                } else if (vt == VT_F32) {
                    if (cg.vex) x64_vcvtss2sd(b, X64_XMM6, X64_XMM6, v22_stk_xmm(D - 1));
                    else x64_cvtss2sd(b, X64_XMM6, v22_stk_xmm(D - 1));
                    breg = X64_XMM6;
                } else {
                    breg = v22_stk_xmm(D - 1);
                }
                int unchecked = (A->bce_ok && arr_slot >= 0);
                if (!unchecked) {
                    x64_cmp_rm(b, idxg, ar, ARR_LEN_OFF);
                    x64_jcc(b, X64_CC_AE, v22_deopt_lbl(&cg, i));
                }
                int abase = ar;
                if (!cg.arr_cached) {
                    x64_mov_rm(b, X64_R11, ar, ARR_DATA_OFF);
                    abase = X64_R11;
                }
                if (cg.vex) x64_vmovsd_mxi(b, abase, idxg, 3, 0, breg);
                else x64_movsd_mxi(b, abase, idxg, 3, 0, breg);
                break;
            }
            case OP_JMP: {
                int target = v22_target_label(&cg, in);
                if (target >= 0) x64_jmp(b, target);
                break;
            }
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
                int target = v22_target_label(&cg, in);
                if (target < 0) break;
                int t = in->st_type[D - 1];
                if (t == VT_INT) {
                    x64_test_rr(b, v22_stk_gpr(&cg, D - 1), v22_stk_gpr(&cg, D - 1));
                    x64_jcc(b, in->op == OP_JMP_IF_TRUE ? X64_CC_NE : X64_CC_E, target);
                } else {
                    int sx = v22_stk_xmm(D - 1);
                    if (cg.vex) {
                        x64_vxorps(b, X64_XMM6, X64_XMM6, X64_XMM6);
                        if (t == VT_F32) x64_vucomiss(b, sx, X64_XMM6);
                        else x64_vucomisd(b, sx, X64_XMM6);
                    } else {
                        x64_xorps(b, X64_XMM6, X64_XMM6);
                        if (t == VT_F32) x64_ucomiss(b, sx, X64_XMM6);
                        else x64_ucomisd(b, sx, X64_XMM6);
                    }
                    if (in->op == OP_JMP_IF_TRUE) {
                        x64_jcc(b, X64_CC_P, target);
                        x64_jcc(b, X64_CC_NE, target);
                    } else {
                        int sk = x64_new_label(b);
                        x64_jcc(b, X64_CC_P, sk);
                        x64_jcc(b, X64_CC_E, target);
                        x64_bind(b, sk);
                    }
                }
                break;
            }
            case OP_CALL:
                if (!v22_emit_inline_call(&cg, in, D)) goto done;
                break;
            default:
                goto done;
        }
    }
    v22_emit_cold_stubs(&cg);
    /* ---- exit stubs ---- */
    for (int e = 0; e < A->nexits; e++) {
        if (cg.exit_lbl[e] < 0) cg.exit_lbl[e] = x64_new_label(b);
        x64_bind(b, cg.exit_lbl[e]);
        v22_store_locals(&cg);
        v22_sync_sp(&cg);
        x64_mov_mi64(b, cg.reg_vm, OFF_VM_PC, (int64_t)A->exits[e].target);
        v22_leave(&cg, cg0->label_exit_dispatch);
    }
    /* ---- deopt stubs ---- */
    for (int i = 0; i < A->ninsns; i++) {
        if (deopt_lbl[i] < 0) continue;
        x64_bind(b, deopt_lbl[i]);
        v22_store_locals(&cg);
        v22_materialize_stack(&cg, &A->insns[i]);
        v22_sync_sp(&cg);
        x64_mov_mi64(b, cg.reg_vm, OFF_VM_PC, (int64_t)A->insns[i].pc);
        v22_leave(&cg, cg0->label_deopt_dispatch);
    }
    /* ---- guard fail ---- */
    x64_bind(b, cg.fail_lbl);
    v22_leave(&cg, cg0->label_guard_fail);
    if (out_max_depth) *out_max_depth = A->max_depth;
    ok = 1;

done:
    free(pool_slot);
    free(deopt_lbl);
    free(ins_lbl);
    free(skip);
    if (A->insns) free(A->insns);
    free(A);
    return ok;
}
