/* v23.8: native compiler for pure numeric Cosmic functions (see funcjit.h).
 *
 * Only a small, statically verified subset is compiled; anything else keeps
 * running in the interpreter.  The compiled code follows its own tiny calling
 * convention (ctx in the first integer argument register, raw 64-bit argument
 * words, result in RAX), uses real `call`/`ret` for user function calls and
 * saves the callee-saved registers it clobbers.
 *
 * Frame layout (identical for every compiled function, which makes the
 * recursion-depth check a single stack-pointer compare):
 *      [rsp + 0   .. 63]   local spill slots (float locals, extra int locals)
 *      [rsp + 64  .. 135]  operand-stack spill slots (live across calls)
 *      [rsp + 136]         end of frame (136 keeps RSP 16-byte aligned)
 * Prologue pushes rbx/rbp/r12/r13/r14/r15 (48 bytes) plus the return address.
 */

#include "funcjit.h"
#include "vm.h"
#include "cb.h"
#include "cbc.h"
#include "cpu.h"
#include "x64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define FJ_MAX_INSNS 512
#define FJ_MAX_SLOTS 8
#define FJ_MAX_DEPTH 3
#define FJ_MAX_ARGS 3
#define FJ_FRAME 200          /* 8 local slots + spill area, keeps RSP 16-byte aligned */
#define FJ_LEVEL (8 + 48 + FJ_FRAME) /* = 256, a power of two: budget = (rsp - limit) >> 8 */
#define FJ_SPILL_OFF 64
#define FJ_LOCALS_MAX_SLOTS 8

enum { FJT_INT = 1, FJT_F64 = 2 };

typedef struct FjCtx {
    Vm *vm;          /* +0 */
    uint64_t limit;  /* +8  stack limit for the recursion-depth check */
    int bail;        /* +16 set by a bailout stub (1) or a depth failure (2) */
    int pad;
    uint32_t fail_pc; /* +24 call-site pc for the recursion-depth error */
    uint32_t pad2;
} FjCtx;

typedef uint64_t (*FjNative)(FjCtx *ctx, uint64_t a0, uint64_t a1, uint64_t a2);

typedef struct FjInsn {
    uint32_t pc;
    uint8_t op;
    uint32_t a, b;
    int64_t imm;
    uint64_t bits;
    int32_t next, target;
    int32_t call_fi;
    int8_t depth; /* operand stack depth before the instruction */
    uint8_t st[FJ_MAX_DEPTH + 1];
} FjInsn;

typedef struct FjState {
    uint8_t lt[FJ_MAX_SLOTS];
    uint8_t st[FJ_MAX_DEPTH + 1];
    int8_t depth;
    uint8_t valid;
} FjState;

typedef struct FjFn {
    int fi;
    int argc, nlocals;
    int simple_leaf;   /* straight-line pure leaf (v22loop inlines these) */
    int has_real_call; /* calls a function that is not a simple leaf */
    int can_bail;      /* may set ctx->bail (int64 overflow in itself or a callee) */
    int disabled;
    int ninsns;
    FjInsn *insns;
    FjState *in; /* dataflow state before each instruction */
    void *code;
    uint8_t ret_type;
    int lbl; /* entry label in the shared code buffer */
} FjFn;


typedef struct FjVm {
    int nf;
    FjFn **fns;
    void *mem;
    size_t mem_size;
    int disabled;
} FjVm;

#ifdef _WIN32
static const int FJ_ARGREG[FJ_MAX_ARGS] = { X64_RDX, X64_R8, X64_R9 };
static const int FJ_CTXREG = X64_RCX;
#else
static const int FJ_ARGREG[FJ_MAX_ARGS] = { X64_RSI, X64_RDX, X64_RCX };
static const int FJ_CTXREG = X64_RDI;
#endif

static const int FJ_GPool[5] = { X64_RBP, X64_R12, X64_R13, X64_R14, X64_R15 };
static const int FJ_SlotGpr[FJ_MAX_DEPTH] = { X64_RAX, X64_R10, X64_R11 };
static const int FJ_SlotXmm[FJ_MAX_DEPTH] = { X64_XMM0, X64_XMM1, X64_XMM2 };
#define FJ_SCRATCH_X X64_XMM4
#define FJ_SCRATCH_X2 X64_XMM5

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static int fj_mode_type(const Vm *vm) {
    return vm->math_mode == MATH_INT64 ? FJT_INT : FJT_F64;
}

static uint32_t fj_rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int fj_const_f64(const Vm *vm, uint32_t idx, uint64_t *out) {
    if (idx >= vm->const_count || !vm->const_off) return 0;
    uint32_t off = vm->const_off[idx];
    if ((size_t)off + 9 > vm->data_len) return 0;
    if (vm->data[off] != CONST_F64) return 0;
    uint64_t bits = 0;
    for (int i = 0; i < 8; i++) bits |= ((uint64_t)vm->data[off + 1 + i]) << (8 * i);
    *out = bits;
    return 1;
}

static const char *fj_const_text(const Vm *vm, uint32_t idx, uint32_t *len_out) {
    if (idx >= vm->const_count || !vm->const_off) return NULL;
    uint32_t off = vm->const_off[idx];
    if ((size_t)off + 5 > vm->data_len) return NULL;
    if (vm->data[off] != CONST_TEXT) return NULL;
    uint32_t n = fj_rd32(vm->data + off + 1);
    if ((size_t)off + 5 + n > vm->data_len) return NULL;
    if (len_out) *len_out = n;
    return (const char *)(vm->data + off + 5);
}

static int fj_name_eq(const char *name, const char *txt, uint32_t len) {
    if (!name || strlen(name) != len) return 0;
    for (uint32_t i = 0; i < len; i++) {
        char a = name[i], b = txt[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

/* First non-block function whose name matches (mirrors vm.c find_func). */
static int fj_resolve_callee(Vm *vm, uint32_t name_idx, uint32_t argc) {
    uint32_t len = 0;
    const char *txt = fj_const_text(vm, name_idx, &len);
    if (!txt) return -1;
    for (int i = 0; i < vm->nfuncs; i++) {
        if (vm->funcs[i].flags & FUNC_FLAG_BLOCK) continue;
        if (fj_name_eq(vm->funcs[i].name, txt, len))
            return vm->funcs[i].argc == argc ? i : -1;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* decode + dataflow analysis                                          */
/* ------------------------------------------------------------------ */

static int fj_allowed_op(uint8_t op) {
    switch (op) {
        case OP_NOP: case OP_MATH_MODE:
        case OP_PUSH_I64: case OP_PUSH_F64:
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_POP:
        case OP_ADD: case OP_SUB: case OP_MUL:
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
        case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
        case OP_CALL: case OP_RET:
            return 1;
        default:
            return 0;
    }
}

static int fj_find_insn(const FjFn *F, uint32_t pc) {
    for (int i = 0; i < F->ninsns; i++)
        if (F->insns[i].pc == pc) return i;
    return -1;
}

static int fj_decode(const Vm *vm, FjFn *F) {
    F->insns = (FjInsn *)xcalloc(FJ_MAX_INSNS, sizeof(FjInsn));
    uint32_t work[FJ_MAX_INSNS];
    int nwork = 0;
    work[nwork++] = vm->funcs[F->fi].entry;
    int ok = 0;
    while (nwork > 0) {
        uint32_t pc = work[--nwork];
        if (fj_find_insn(F, pc) >= 0) continue;
        if (F->ninsns >= FJ_MAX_INSNS) goto done;
        if ((size_t)pc + 1 > vm->code_len) goto done;
        uint8_t op = vm->code[pc];
        if (op >= OP_COUNT || !fj_allowed_op(op)) goto done;
        uint32_t ob = cbc_operand_bytes(op);
        if ((uint64_t)pc + 1 + ob > vm->code_len) goto done;
        const unsigned char *ip = vm->code + pc + 1;
        FjInsn *in = &F->insns[F->ninsns];
        memset(in, 0, sizeof(*in));
        in->pc = pc;
        in->op = op;
        in->next = -1;
        in->target = -1;
        in->call_fi = -1;
        switch (op) {
            case OP_PUSH_I64: in->imm = (int64_t)((uint64_t)fj_rd32(ip) | ((uint64_t)fj_rd32(ip + 4) << 32)); break;
            case OP_PUSH_F64:
                in->a = fj_rd32(ip);
                if (!fj_const_f64(vm, in->a, &in->bits)) goto done;
                break;
            case OP_LOAD_LOCAL: case OP_STORE_LOCAL:
                in->a = fj_rd32(ip);
                if (in->a >= (uint32_t)F->nlocals) goto done;
                break;
            case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: in->a = fj_rd32(ip); break;
            case OP_CALL: in->a = fj_rd32(ip); in->b = fj_rd32(ip + 4); break;
            case OP_MATH_MODE:
                in->a = ip[0];
                if (in->a != (uint32_t)vm->math_mode) goto done;
                break;
            default: break;
        }
        F->ninsns++;
        uint32_t next = pc + 1 + ob;
        switch (op) {
            case OP_RET: break;
            case OP_JMP: work[nwork++] = in->a; break;
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
                work[nwork++] = in->a;
                work[nwork++] = next;
                break;
            default: work[nwork++] = next; break;
        }
    }
    /* resolve jump targets and calls */
    for (int i = 0; i < F->ninsns; i++) {
        FjInsn *in = &F->insns[i];
        if (in->op == OP_JMP || in->op == OP_JMP_IF_FALSE || in->op == OP_JMP_IF_TRUE) {
            in->target = fj_find_insn(F, in->a);
            if (in->target < 0) goto done;
        } else if (in->op == OP_CALL) {
            in->call_fi = fj_resolve_callee((Vm *)vm, in->a, in->b);
            if (in->call_fi < 0) goto done;
        }
        uint32_t ob = cbc_operand_bytes(in->op);
        if (in->op != OP_RET && in->op != OP_JMP) {
            in->next = fj_find_insn(F, in->pc + 1 + ob);
            if (in->next < 0) goto done;
        }
    }
    ok = 1;
done:
    if (!ok) {
        free(F->insns);
        F->insns = NULL;
        F->ninsns = 0;
    }
    return ok;
}

static int fj_state_eq(const FjState *a, const FjState *b) {
    if (a->depth != b->depth) return 0;
    for (int i = 0; i < FJ_MAX_SLOTS; i++)
        if (a->lt[i] != b->lt[i]) return 0;
    for (int i = 0; i < a->depth; i++)
        if (a->st[i] != b->st[i]) return 0;
    return 1;
}

/* Join `src` into `dst`; returns -1 on a type conflict, 1 when changed. */
static int fj_state_join(FjState *dst, const FjState *src) {
    if (!dst->valid) {
        *dst = *src;
        dst->valid = 1;
        return 1;
    }
    if (dst->depth != src->depth) return -1;
    int changed = 0;
    for (int i = 0; i < FJ_MAX_SLOTS; i++) {
        if (!src->lt[i]) continue;
        if (!dst->lt[i]) {
            dst->lt[i] = src->lt[i];
            changed = 1;
        } else if (dst->lt[i] != src->lt[i]) {
            return -1;
        }
    }
    for (int i = 0; i < src->depth; i++) {
        if (dst->st[i] != src->st[i]) return -1;
    }
    return changed;
}

static int fj_transfer(const Vm *vm, FjFn *F, const FjInsn *in, const FjState *s, FjState *o) {
    *o = *s;
    o->valid = 1;
    int d = s->depth;
    int want = fj_mode_type(vm);
    switch (in->op) {
        case OP_NOP: case OP_MATH_MODE: break;
        case OP_PUSH_I64:
            if (d >= FJ_MAX_DEPTH) return 0;
            o->st[d] = FJT_INT;
            o->depth = (int8_t)(d + 1);
            break;
        case OP_PUSH_F64:
            if (d >= FJ_MAX_DEPTH) return 0;
            o->st[d] = FJT_F64;
            o->depth = (int8_t)(d + 1);
            break;
        case OP_LOAD_LOCAL:
            if (d >= FJ_MAX_DEPTH || !s->lt[in->a]) return 0;
            o->st[d] = s->lt[in->a];
            o->depth = (int8_t)(d + 1);
            break;
        case OP_STORE_LOCAL: {
            if (d < 1) return 0;
            uint8_t t = s->st[d - 1];
            if (o->lt[in->a] && o->lt[in->a] != t) return 0;
            o->lt[in->a] = t;
            o->depth = (int8_t)(d - 1);
            break;
        }
        case OP_POP:
            if (d < 1) return 0;
            o->depth = (int8_t)(d - 1);
            break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_EQ: case OP_NE:
        case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
            if (d < 2) return 0;
            uint8_t ta = s->st[d - 2], tb = s->st[d - 1];
            if (!ta || ta != tb) return 0;
            int cmp = (in->op != OP_ADD && in->op != OP_SUB && in->op != OP_MUL);
            o->st[d - 2] = cmp ? (uint8_t)FJT_INT : ta;
            o->depth = (int8_t)(d - 1);
            break;
        }
        case OP_JMP: break;
        case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
            if (d < 1 || s->st[d - 1] != FJT_INT) return 0;
            o->depth = (int8_t)(d - 1);
            break;
        case OP_CALL: {
            int argc = (int)in->b;
            if (argc < 1 || argc > FJ_MAX_ARGS || d < argc) return 0;
            int base = d - argc;
            for (int k = 0; k < argc; k++)
                if (s->st[base + k] != want) return 0;
            o->st[base] = (uint8_t)want;
            o->depth = (int8_t)(base + 1);
            break;
        }
        case OP_RET:
            if (d != 1 || s->st[0] != want) return 0;
            break;
        default:
            return 0;
    }
    if (o->depth < 0 || o->depth > FJ_MAX_DEPTH) return 0;
    return 1;
}

static int fj_analyze_fn(Vm *vm, FjFn *F) {
    int want = fj_mode_type(vm);
    if (!fj_decode(vm, F)) return 0;
    F->in = (FjState *)xcalloc((size_t)F->ninsns, sizeof(FjState));
    FjState *out = (FjState *)xcalloc((size_t)F->ninsns, sizeof(FjState));
    FjState start;
    memset(&start, 0, sizeof(start));
    start.valid = 1;
    for (int j = 0; j < F->argc && j < F->nlocals; j++) start.lt[j] = (uint8_t)want;
    F->in[0] = start;
    int ok = 0;
    int njmp = 0;
    for (int i = 0; i < F->ninsns; i++) {
        if (F->insns[i].op == OP_JMP || F->insns[i].op == OP_JMP_IF_FALSE || F->insns[i].op == OP_JMP_IF_TRUE)
            njmp++;
    }
    for (int pass = 0; pass < 400; pass++) {
        int changed = 0;
        for (int i = 0; i < F->ninsns; i++) {
            if (!F->in[i].valid) continue;
            if (!fj_transfer(vm, F, &F->insns[i], &F->in[i], &out[i])) goto done;
            const FjInsn *in = &F->insns[i];
            int succ[2], nsucc = 0;
            if (in->op == OP_RET) nsucc = 0;
            else if (in->op == OP_JMP) succ[nsucc++] = in->target;
            else if (in->op == OP_JMP_IF_FALSE || in->op == OP_JMP_IF_TRUE) {
                succ[nsucc++] = in->target;
                succ[nsucc++] = in->next;
            } else succ[nsucc++] = in->next;
            for (int k = 0; k < nsucc; k++) {
                int t = succ[k];
                if (t < 0) continue;
                int r = fj_state_join(&F->in[t], &out[i]);
                if (r < 0) goto done;
                if (r > 0) changed = 1;
            }
        }
        if (!changed) {
            ok = 1;
            break;
        }
    }
done:
    free(out);
    if (ok) {
        F->ret_type = (uint8_t)want;
        F->simple_leaf = (njmp == 0 && F->ninsns <= 24);
        for (int i = 0; i < F->ninsns; i++)
            if (F->insns[i].op == OP_CALL) F->simple_leaf = 0;
    }
    if (!ok) {
        free(F->in);
        F->in = NULL;
        free(F->insns);
        F->insns = NULL;
        F->ninsns = 0;
    }
    return ok;
}

/* ------------------------------------------------------------------ */
/* code emission                                                       */
/* ------------------------------------------------------------------ */

typedef struct FjEmit {
    X64Buf *b;
    FjVm *fj;
    FjFn *F;
    int *lbl;
    int *home;     /* per local: GPR reg or -1 (frame slot) */
    int *slot_off; /* per local: frame offset when home == -1 */
    int ret_lbl, bail_lbl, depth_lbl, body_lbl;
    int cnt_reg, acc_reg;
    int limit; /* peepholes may not read past this instruction index */
    int skip_pending, skip_ret;
    char *is_target;
    int ok;
} FjEmit;

static int fj_slot_gpr(int d) { return FJ_SlotGpr[d]; }
static int fj_slot_xmm(int d) { return FJ_SlotXmm[d]; }

static void fj_load_local(FjEmit *e, int i, int depth) {
    X64Buf *b = e->b;
    const FjInsn *in = &e->F->insns[i];
    int s = (int)in->a;
    int t = e->F->in[i].lt[s];
    if (e->home[s] >= 0) {
        x64_mov_rr(b, fj_slot_gpr(depth), e->home[s]);
    } else if (t == FJT_INT) {
        x64_mov_rm(b, fj_slot_gpr(depth), X64_RSP, e->slot_off[s]);
    } else {
        x64_movsd_xm(b, fj_slot_xmm(depth), X64_RSP, e->slot_off[s]);
    }
}

static void fj_store_local(FjEmit *e, int i, int depth) {
    X64Buf *b = e->b;
    const FjInsn *in = &e->F->insns[i];
    int s = (int)in->a;
    int t = e->F->in[i].st[depth];
    if (e->home[s] >= 0) {
        x64_mov_rr(b, e->home[s], fj_slot_gpr(depth));
    } else if (t == FJT_INT) {
        x64_mov_mr(b, X64_RSP, e->slot_off[s], fj_slot_gpr(depth));
    } else {
        x64_movsd_mx(b, X64_RSP, e->slot_off[s], fj_slot_xmm(depth));
    }
}

static int fj_cc_for_cmp(int op) {
    switch (op) {
        case OP_EQ: return X64_CC_E;
        case OP_NE: return X64_CC_NE;
        case OP_LT: return X64_CC_L;
        case OP_LE: return X64_CC_LE;
        case OP_GT: return X64_CC_G;
        default: return X64_CC_GE;
    }
}

static int fj_invert_cc(int cc) {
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

/* comparison + conditional jump fused into a single compare/branch (NaN rules
 * mirror the interpreter's v_compare: an unordered compare counts as equal). */
static void fj_emit_cmp_branch(FjEmit *e, int i, int when_true, int target_idx) {
    const FjInsn *in = &e->F->insns[i];
    const FjState *st = &e->F->in[i];
    X64Buf *b = e->b;
    int d = st->depth;
    int lbl = e->lbl[target_idx];
    if (st->st[d - 2] == FJT_INT) {
        int cc = fj_cc_for_cmp(in->op);
        if (!when_true) cc = fj_invert_cc(cc);
        x64_cmp_rr(b, fj_slot_gpr(d - 2), fj_slot_gpr(d - 1));
        x64_jcc(b, cc, lbl);
        return;
    }
    x64_ucomisd(b, fj_slot_xmm(d - 2), fj_slot_xmm(d - 1));
    int skip = -1;
    switch (in->op) {
        case OP_EQ:
            if (when_true) {
                skip = x64_new_label(b);
                x64_jcc(b, X64_CC_P, skip);
                x64_jcc(b, X64_CC_E, lbl);
            } else {
                x64_jcc(b, X64_CC_P, lbl);
                x64_jcc(b, X64_CC_NE, lbl);
            }
            break;
        case OP_NE:
            if (when_true) {
                x64_jcc(b, X64_CC_P, lbl);
                x64_jcc(b, X64_CC_NE, lbl);
            } else {
                skip = x64_new_label(b);
                x64_jcc(b, X64_CC_P, skip);
                x64_jcc(b, X64_CC_E, lbl);
            }
            break;
        case OP_LT:
            if (when_true) {
                skip = x64_new_label(b);
                x64_jcc(b, X64_CC_P, skip);
                x64_jcc(b, X64_CC_B, lbl);
            } else {
                x64_jcc(b, X64_CC_P, lbl);
                x64_jcc(b, X64_CC_AE, lbl);
            }
            break;
        case OP_LE:
            if (when_true) {
                x64_jcc(b, X64_CC_P, lbl);
                x64_jcc(b, X64_CC_BE, lbl);
            } else {
                skip = x64_new_label(b);
                x64_jcc(b, X64_CC_P, skip);
                x64_jcc(b, X64_CC_A, lbl);
            }
            break;
        case OP_GT:
            if (when_true) {
                skip = x64_new_label(b);
                x64_jcc(b, X64_CC_P, skip);
                x64_jcc(b, X64_CC_A, lbl);
            } else {
                x64_jcc(b, X64_CC_P, lbl);
                x64_jcc(b, X64_CC_BE, lbl);
            }
            break;
        default: /* GE */
            if (when_true) {
                x64_jcc(b, X64_CC_P, lbl);
                x64_jcc(b, X64_CC_AE, lbl);
            } else {
                skip = x64_new_label(b);
                x64_jcc(b, X64_CC_P, skip);
                x64_jcc(b, X64_CC_B, lbl);
            }
            break;
    }
    if (skip >= 0) x64_bind(b, skip);
}

static void fj_emit_cmp_value(FjEmit *e, int i) {
    X64Buf *b = e->b;
    const FjInsn *in = &e->F->insns[i];
    const FjState *st = &e->F->in[i];
    int d = st->depth;
    int t = st->st[d - 2];
    int dst = fj_slot_gpr(d - 2);
    if (t == FJT_INT) {
        x64_cmp_rr(b, fj_slot_gpr(d - 2), fj_slot_gpr(d - 1));
        x64_setcc_r8(b, fj_cc_for_cmp(in->op), dst);
        x64_movzx_r64_r8(b, dst, dst);
        return;
    }
    x64_ucomisd(b, fj_slot_xmm(d - 2), fj_slot_xmm(d - 1));
    int mask_cc = -1, or_it = 0, c1 = X64_CC_E;
    switch (in->op) {
        case OP_EQ: c1 = X64_CC_E; mask_cc = X64_CC_NP; or_it = 0; break;
        case OP_NE: c1 = X64_CC_NE; mask_cc = X64_CC_P; or_it = 1; break;
        case OP_LT: c1 = X64_CC_B; mask_cc = X64_CC_NP; or_it = 0; break;
        case OP_LE: c1 = X64_CC_BE; break;
        case OP_GT: c1 = X64_CC_A; break;
        default: c1 = X64_CC_AE; mask_cc = X64_CC_P; or_it = 1; break;
    }
    x64_setcc_r8(b, c1, dst);
    x64_movzx_r64_r8(b, dst, dst);
    if (mask_cc >= 0) {
        x64_setcc_r8(b, mask_cc, X64_R9);
        x64_movzx_r64_r8(b, X64_R9, X64_R9);
        if (or_it) x64_or_rr(b, dst, X64_R9);
        else x64_and_rr(b, dst, X64_R9);
    }
}

static void fj_emit_call(FjEmit *e, int i) {
    X64Buf *b = e->b;
    const FjInsn *in = &e->F->insns[i];
    const FjState *st = &e->F->in[i];
    int d = st->depth;
    int argc = (int)in->b;
    int base = d - argc;
    FjFn *callee = e->fj->fns[in->call_fi];
    /* spill the live operand-stack slots */
    for (int k = 0; k < d; k++) {
        int off = FJ_SPILL_OFF + k * 8;
        if (st->st[k] == FJT_INT) x64_mov_mr(b, X64_RSP, off, fj_slot_gpr(k));
        else x64_movsd_mx(b, X64_RSP, off, fj_slot_xmm(k));
    }
    for (int j = 0; j < argc; j++)
        x64_mov_rm(b, FJ_ARGREG[j], X64_RSP, FJ_SPILL_OFF + (base + j) * 8);
    /* the callee's frame must fit in the remaining recursion budget */
    x64_lea(b, X64_RAX, X64_RSP, -FJ_LEVEL);
    x64_cmp_rm(b, X64_RAX, X64_RBX, 8);
    int ok_lbl = x64_new_label(b);
    x64_jcc(b, X64_CC_A, ok_lbl);
    x64_mov_mi32(b, X64_RBX, 24, (int32_t)in->pc);
    x64_jmp(b, e->depth_lbl);
    x64_bind(b, ok_lbl);
    x64_mov_rr(b, FJ_CTXREG, X64_RBX);
    x64_call_label(b, callee->lbl);
    if (callee->can_bail) {
        x64_cmp_mi32(b, X64_RBX, 16, 0);
        x64_jcc(b, X64_CC_NE, e->bail_lbl);
    }
    if (st->st[base] == FJT_INT) x64_mov_rr(b, fj_slot_gpr(base), X64_RAX);
    else x64_movq_xr(b, fj_slot_xmm(base), X64_RAX);
    for (int k = 0; k < base; k++) {
        int off = FJ_SPILL_OFF + k * 8;
        if (st->st[k] == FJT_INT) x64_mov_rm(b, fj_slot_gpr(k), X64_RSP, off);
        else x64_movsd_xm(b, fj_slot_xmm(k), X64_RSP, off);
    }
    (void)e->F;
}

/* ---- accumulator-loop recognition -------------------------------------
 * f(n, ...) = base                      when cond is true
 *           = C + f(<args>)             otherwise
 * becomes:  acc = base; while (!cond) { acc += C; args -> params } return acc.
 * Only int64 bodies with a constant C and a constant base are matched; the
 * addition order matches the recursion exactly, and the iteration count is
 * bounded by the same 1024-level recursion limit as the interpreter. */

static int fj_argblock_shape(const FjFn *F, int from, int to, int argc);

typedef struct FjAcc {
    int ok;
    int j;         /* conditional jump that ends the condition prefix */
    int base_i;    /* base constant push (j + 1) */
    int t;         /* recursive block start */
    int c;         /* OP_CALL index */
    int tail;      /* 1: base is a parameter (tail recursion), no accumulator */
    int base_slot; /* parameter returned by the base case when tail */
} FjAcc;

static FjAcc fj_match_acc(const FjFn *F) {
    FjAcc a;
    memset(&a, 0, sizeof(a));
    int n = F->ninsns;
    if (n < 8 || F->ret_type != FJT_INT) return a;
    int njmp = 0, j = -1;
    for (int i = 0; i < n; i++) {
        uint8_t op = F->insns[i].op;
        if (op == OP_JMP || op == OP_JMP_IF_TRUE) return a;
        if (op == OP_JMP_IF_FALSE) {
            njmp++;
            j = i;
        }
    }
    if (njmp != 1 || j < 1) return a;
    int t = F->insns[j].target;
    if (t != j + 3 || F->insns[j + 2].op != OP_RET) return a;
    int c = -1;
    for (int i = t; i < n; i++) {
        if (F->insns[i].op == OP_CALL) {
            if (c >= 0) return a;
            c = i;
        }
    }
    if (c < 0 || F->insns[c].call_fi != F->fi || F->insns[c].b != (uint32_t)F->argc) return a;
    if (c + 2 == n && F->insns[c + 1].op == OP_RET && F->in[c].depth == F->argc &&
        F->insns[j + 1].op == OP_LOAD_LOCAL && F->in[j + 1].depth == 0 &&
        F->in[t].depth == 0 && fj_argblock_shape(F, t, c, F->argc)) {
        /* tail recursion: f(n, ...) = base | f(args) */
        a.ok = 1;
        a.j = j;
        a.base_i = j + 1;
        a.t = t;
        a.c = c;
        a.tail = 1;
        a.base_slot = (int)F->insns[j + 1].a;
        return a;
    }
    if (c + 3 != n || F->insns[c + 1].op != OP_ADD || F->insns[c + 2].op != OP_RET) return a;
    if (F->in[c].depth != F->argc + 1) return a;
    if (F->insns[j + 1].op != OP_PUSH_I64 || F->insns[t].op != OP_PUSH_I64) return a;
    /* both constants must be int constants and every arg must be the mode type */
    if (F->in[j + 1].st[0] != FJT_INT || F->in[t].st[0] != FJT_INT) return a;
    a.ok = 1;
    a.j = j;
    a.base_i = j + 1;
    a.t = t;
    a.c = c;
    return a;
}
/* one decoded instruction (peepholes included); labels are handled by callers */
static void fj_emit_one(FjEmit *e, int i);

static void fj_emit_range(FjEmit *e, int from, int to) {
    X64Buf *b = e->b;
    int skip_n = 0;
    e->limit = to;
    for (int i = from; i < to; i++) {
        x64_bind(b, e->lbl[i]);
        if (skip_n > 0) {
            skip_n--;
            continue;
        }
        e->skip_pending = 0;
        fj_emit_one(e, i);
        skip_n = e->skip_pending;
    }
}

/* `f(a - 1, b + 1)` style argument blocks: every argument is exactly
 * `LOAD_LOCAL j; PUSH_I64 c; ADD|SUB`, so the parameters can be updated in
 * place without computing the values into operand-stack slots. */
static int fj_argblock_shape(const FjFn *F, int from, int to, int argc) {
    if (argc < 1 || to - from != argc * 3) return 0;
    for (int j = 0; j < argc; j++) {
        const FjInsn *a = &F->insns[from + j * 3];
        const FjInsn *b = &F->insns[from + j * 3 + 1];
        const FjInsn *c = &F->insns[from + j * 3 + 2];
        if (a->op != OP_LOAD_LOCAL || (int)a->a != j) return 0;
        if (b->op != OP_PUSH_I64 || b->imm < -2147483648LL || b->imm > 2147483647LL) return 0;
        if (c->op != OP_ADD && c->op != OP_SUB) return 0;
    }
    return 1;
}

static void fj_emit_argblock_inplace(FjEmit *e, int from, int argc) {
    X64Buf *b = e->b;
    const FjFn *F = e->F;
    for (int j = 0; j < argc; j++) {
        const FjInsn *c = &F->insns[from + j * 3 + 2];
        const FjInsn *p = &F->insns[from + j * 3 + 1];
        if (c->op == OP_ADD) x64_add_ri(b, e->home[j], (int32_t)p->imm);
        else x64_sub_ri(b, e->home[j], (int32_t)p->imm);
        x64_jcc(b, X64_CC_O, e->bail_lbl);
    }
}

/* same in-place updates without per-operation overflow checks (the caller has
 * proved the parameter stays inside the int64 range for the whole loop) */
static void fj_emit_argblock_inplace_nocheck(FjEmit *e, int from, int argc) {
    X64Buf *b = e->b;
    const FjFn *F = e->F;
    for (int j = 0; j < argc; j++) {
        const FjInsn *c = &F->insns[from + j * 3 + 2];
        const FjInsn *p = &F->insns[from + j * 3 + 1];
        if (c->op == OP_ADD) x64_add_ri(b, e->home[j], (int32_t)p->imm);
        else x64_sub_ri(b, e->home[j], (int32_t)p->imm);
    }
}

static void fj_emit_restore(X64Buf *b, const int *regs, int n, int frame) {
    x64_add_ri(b, X64_RSP, frame);
    for (int k = n - 1; k >= 0; k--) x64_pop(b, regs[k]);
}

static int fj_direct_branch_ok(const FjEmit *e, int i) {
    return i >= 0 && i < e->F->ninsns && !e->is_target[i];
}

/* returns 1 when the instruction at i was emitted as a peephole covering
 * nskip following instructions */
static int fj_emit_peephole(FjEmit *e, int i, int *nskip) {
    X64Buf *b = e->b;
    const FjFn *F = e->F;
    const FjInsn *in = &F->insns[i];
    const FjState *s = &F->in[i];
    int d = s->depth;
    if (in->op == OP_PUSH_I64 && i + 1 < e->limit && fj_direct_branch_ok(e, i + 1) &&
        in->imm >= -2147483648LL && in->imm <= 2147483647LL) {
        const FjInsn *nx = &F->insns[i + 1];
        const FjState *ns = &F->in[i + 1];
        if ((nx->op == OP_ADD || nx->op == OP_SUB) && ns->depth == d + 1 &&
            ns->st[ns->depth - 2] == FJT_INT) {
            int dst = fj_slot_gpr(ns->depth - 2);
            if (nx->op == OP_ADD) x64_add_ri(b, dst, (int32_t)in->imm);
            else x64_sub_ri(b, dst, (int32_t)in->imm);
            x64_jcc(b, X64_CC_O, e->bail_lbl);
            *nskip = 1;
            return 1;
        }
    }
    if (in->op == OP_LOAD_LOCAL && i + 3 < e->limit && fj_direct_branch_ok(e, i + 1) &&
        fj_direct_branch_ok(e, i + 2) && fj_direct_branch_ok(e, i + 3) &&
        s->lt[in->a] == FJT_INT) {
        const FjInsn *p = &F->insns[i + 1], *ao = &F->insns[i + 2], *st2 = &F->insns[i + 3];
        int sl = (int)in->a;
        if (p->op == OP_PUSH_I64 && p->imm >= -2147483648LL && p->imm <= 2147483647LL &&
            (ao->op == OP_ADD || ao->op == OP_SUB) && st2->op == OP_STORE_LOCAL && st2->a == in->a &&
            F->in[i + 1].depth == d + 1 && F->in[i + 2].depth == d + 2 && F->in[i + 3].depth == d + 1) {
            if (e->home[sl] >= 0) {
                if (ao->op == OP_ADD) x64_add_ri(b, e->home[sl], (int32_t)p->imm);
                else x64_sub_ri(b, e->home[sl], (int32_t)p->imm);
                x64_jcc(b, X64_CC_O, e->bail_lbl);
            } else {
                x64_mov_rm(b, X64_RAX, X64_RSP, e->slot_off[sl]);
                if (ao->op == OP_ADD) x64_add_ri(b, X64_RAX, (int32_t)p->imm);
                else x64_sub_ri(b, X64_RAX, (int32_t)p->imm);
                x64_jcc(b, X64_CC_O, e->bail_lbl);
                x64_mov_mr(b, X64_RSP, e->slot_off[sl], X64_RAX);
            }
            *nskip = 3;
            return 1;
        }
        if (p->op == OP_PUSH_I64 && p->imm >= -2147483648LL && p->imm <= 2147483647LL &&
            (ao->op == OP_EQ || ao->op == OP_NE || ao->op == OP_LT || ao->op == OP_LE ||
             ao->op == OP_GT || ao->op == OP_GE) &&
            (st2->op == OP_JMP_IF_FALSE || st2->op == OP_JMP_IF_TRUE) &&
            F->in[i + 1].depth == d + 1 && F->in[i + 2].depth == d + 2 && F->in[i + 3].depth == d + 1) {
            if (e->home[sl] >= 0) {
                x64_cmp_ri(b, e->home[sl], (int32_t)p->imm);
            } else {
                x64_mov_rm(b, X64_RAX, X64_RSP, e->slot_off[sl]);
                x64_cmp_ri(b, X64_RAX, (int32_t)p->imm);
            }
            int cc = fj_cc_for_cmp(ao->op);
            if (st2->op == OP_JMP_IF_FALSE) cc = fj_invert_cc(cc);
            x64_jcc(b, cc, e->lbl[st2->target]);
            *nskip = 3;
            return 1;
        }
    }
    if ((in->op == OP_EQ || in->op == OP_NE || in->op == OP_LT || in->op == OP_LE ||
         in->op == OP_GT || in->op == OP_GE) && i + 1 < e->limit && fj_direct_branch_ok(e, i + 1)) {
        const FjInsn *nx = &F->insns[i + 1];
        if ((nx->op == OP_JMP_IF_FALSE || nx->op == OP_JMP_IF_TRUE) && F->in[i + 1].depth == d - 1) {
            fj_emit_cmp_branch(e, i, nx->op == OP_JMP_IF_TRUE, nx->target);
            *nskip = 1;
            return 1;
        }
    }
    return 0;
}

static void fj_emit_one(FjEmit *e, int i) {
    X64Buf *b = e->b;
    const FjFn *F = e->F;
    const FjInsn *in = &F->insns[i];
    const FjState *s = &F->in[i];
    int d = s->depth;
    int nskip = 0;
    if (fj_emit_peephole(e, i, &nskip)) {
        /* the peephole consumed the next instructions; the range loop keeps
         * binding their labels but must not emit them again */
        e->skip_pending = nskip;
        return;
    }
    switch (in->op) {
        case OP_NOP: case OP_MATH_MODE: break;
        case OP_PUSH_I64:
            x64_mov_ri64(b, fj_slot_gpr(d), in->imm);
            break;
        case OP_PUSH_F64:
            x64_mov_abs(b, X64_RCX, in->bits);
            x64_movq_xr(b, fj_slot_xmm(d), X64_RCX);
            break;
        case OP_LOAD_LOCAL: fj_load_local(e, i, d); break;
        case OP_STORE_LOCAL: fj_store_local(e, i, d - 1); break;
        case OP_POP: break;
        case OP_ADD: case OP_SUB: case OP_MUL: {
            uint8_t t = s->st[d - 2];
            if (t == FJT_INT) {
                if (in->op == OP_ADD) x64_add_rr(b, fj_slot_gpr(d - 2), fj_slot_gpr(d - 1));
                else if (in->op == OP_SUB) x64_sub_rr(b, fj_slot_gpr(d - 2), fj_slot_gpr(d - 1));
                else x64_imul_rr(b, fj_slot_gpr(d - 2), fj_slot_gpr(d - 1));
                x64_jcc(b, X64_CC_O, e->bail_lbl);
            } else {
                if (in->op == OP_ADD) x64_addsd(b, fj_slot_xmm(d - 2), fj_slot_xmm(d - 1));
                else if (in->op == OP_SUB) x64_subsd(b, fj_slot_xmm(d - 2), fj_slot_xmm(d - 1));
                else x64_mulsd(b, fj_slot_xmm(d - 2), fj_slot_xmm(d - 1));
            }
            break;
        }
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
            fj_emit_cmp_value(e, i);
            break;
        case OP_JMP:
            x64_jmp(b, e->lbl[in->target]);
            break;
        case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
            x64_test_rr(b, fj_slot_gpr(d - 1), fj_slot_gpr(d - 1));
            x64_jcc(b, in->op == OP_JMP_IF_FALSE ? X64_CC_E : X64_CC_NE, e->lbl[in->target]);
            break;
        case OP_CALL: {
            int tail = (in->call_fi == F->fi && (int)in->b == F->argc && d == F->argc &&
                        i + 1 < F->ninsns && F->insns[i + 1].op == OP_RET &&
                        fj_direct_branch_ok(e, i) && fj_direct_branch_ok(e, i + 1));
            if (!tail) {
                fj_emit_call(e, i);
                break;
            }
            for (int j = 0; j < F->argc; j++) {
                if (e->home[j] >= 0) x64_mov_rr(b, e->home[j], fj_slot_gpr(j));
                else if (s->st[j] == FJT_INT) x64_mov_mr(b, X64_RSP, e->slot_off[j], fj_slot_gpr(j));
                else x64_movsd_mx(b, X64_RSP, e->slot_off[j], fj_slot_xmm(j));
            }
            x64_sub_ri(b, e->cnt_reg, 1);
            int okd = x64_new_label(b);
            x64_jcc(b, X64_CC_NS, okd);
            x64_mov_mi32(b, X64_RBX, 24, (int32_t)in->pc);
            x64_jmp(b, e->depth_lbl);
            x64_bind(b, okd);
            x64_jmp(b, e->body_lbl);
            e->skip_ret = 1;
            break;
        }
        case OP_RET:
            if (s->st[0] == FJT_INT) x64_mov_rr(b, X64_RAX, fj_slot_gpr(0));
            else x64_movq_rx(b, X64_RAX, fj_slot_xmm(0));
            x64_jmp(b, e->ret_lbl);
            break;
        default:
            e->ok = 0;
            break;
    }
}

/* returns the entry label of the emitted function, or -1 */
static int fj_emit_fn(X64Buf *b, FjVm *fj, FjFn *F, int *ins_lbl_out) {
    FjEmit e;
    memset(&e, 0, sizeof(e));
    e.b = b;
    e.fj = fj;
    e.F = F;
    e.ok = 1;
    e.lbl = ins_lbl_out;
    e.home = (int *)xmalloc((size_t)FJ_MAX_SLOTS * sizeof(int));
    e.slot_off = (int *)xmalloc((size_t)FJ_MAX_SLOTS * sizeof(int));
    e.is_target = (char *)xcalloc((size_t)F->ninsns, 1);
    for (int i = 0; i < F->ninsns; i++) {
        const FjInsn *in = &F->insns[i];
        if ((in->op == OP_JMP || in->op == OP_JMP_IF_FALSE || in->op == OP_JMP_IF_TRUE) && in->target >= 0)
            e.is_target[in->target] = 1;
    }
    FjAcc acc = fj_match_acc(F);
    int has_tail = 0;
    int tail_from = -1; /* first argument instruction of an in-place self tail call */
    int tail_c = -1;
    for (int i = 0; i < F->ninsns; i++) {
        const FjInsn *in = &F->insns[i];
        if (in->op != OP_CALL) continue;
        if (in->call_fi == F->fi && (int)in->b == F->argc && i + 1 < F->ninsns &&
            F->insns[i + 1].op == OP_RET && fj_direct_branch_ok(&e, i) &&
            fj_direct_branch_ok(&e, i + 1)) {
            has_tail = 1;
            int from = i - 3 * F->argc;
            if (tail_c < 0 && from >= 0 && F->in[i].depth == F->argc &&
                fj_argblock_shape(F, from, i, F->argc)) {
                tail_from = from;
                tail_c = i;
            }
        }
    }
    int needs_cnt = acc.ok || has_tail;
    int gp = needs_cnt ? 1 : 0;
    e.cnt_reg = needs_cnt ? FJ_GPool[0] : -1;
    e.acc_reg = -1;
    int next_off = 0;
    for (int s = 0; s < F->nlocals; s++) {
        e.home[s] = -1;
        e.slot_off[s] = 0;
    }
    for (int s = 0; s < F->nlocals; s++) {
        int t = F->in[0].lt[s];
        if (!t) {
            for (int i = 0; i < F->ninsns && !t; i++)
                if (F->insns[i].op == OP_STORE_LOCAL && (int)F->insns[i].a == s && F->in[i].valid)
                    t = F->in[i].st[F->in[i].depth - 1];
        }
        if (t == FJT_INT && gp < 5) {
            e.home[s] = FJ_GPool[gp++];
            continue;
        }
        if (next_off + 8 > FJ_SPILL_OFF) {
            e.ok = 0;
            break;
        }
        e.slot_off[s] = next_off;
        next_off += 8;
    }
    if (e.ok && acc.ok && !acc.tail) {
        if (gp < 5) e.acc_reg = FJ_GPool[gp++];
        else e.ok = 0; /* no spare register for the accumulator */
    }
    if (!e.ok) {
        free(e.home);
        free(e.slot_off);
        free(e.is_target);
        return -1;
    }
    int entry_lbl = F->lbl;
    e.ret_lbl = x64_new_label(b);
    e.bail_lbl = x64_new_label(b);
    e.depth_lbl = x64_new_label(b);
    e.body_lbl = x64_new_label(b);

    /* ---- prologue ---- */
    /* save only the callee-saved registers this function actually uses; the
     * frame is padded so that every level still occupies exactly FJ_LEVEL */
    int used_regs[6];
    int nused = 0;
    used_regs[nused++] = X64_RBX;
    for (int k = 0; k < 5; k++) {
        int used = (e.cnt_reg == FJ_GPool[k] || e.acc_reg == FJ_GPool[k]);
        for (int s = 0; s < F->nlocals; s++)
            if (e.home[s] == FJ_GPool[k]) used = 1;
        if (used) used_regs[nused++] = FJ_GPool[k];
    }
    int frame = FJ_FRAME + (6 - nused) * 8;
    x64_bind(b, entry_lbl);
    for (int k = 0; k < nused; k++) x64_push(b, used_regs[k]);
    x64_sub_ri(b, X64_RSP, frame);
    x64_mov_rr(b, X64_RBX, FJ_CTXREG);
    x64_cmp_rm(b, X64_RSP, X64_RBX, 8);
    x64_jcc(b, X64_CC_BE, e.depth_lbl);
    for (int j = 0; j < F->argc; j++) {
        if (e.home[j] >= 0) x64_mov_rr(b, e.home[j], FJ_ARGREG[j]);
        else x64_mov_mr(b, X64_RSP, e.slot_off[j], FJ_ARGREG[j]);
    }
    if (needs_cnt) {
        /* cnt = (rsp - limit) / FJ_LEVEL - 1: how many further frames this
         * call chain may push before hitting the interpreter's 1024 limit */
        x64_mov_rr(b, X64_RAX, X64_RSP);
        x64_mov_rm(b, X64_RCX, X64_RBX, 8);
        x64_sub_rr(b, X64_RAX, X64_RCX);
        x64_shr_ri(b, X64_RAX, 8);
        x64_sub_ri(b, X64_RAX, 1);
        x64_mov_rr(b, e.cnt_reg, X64_RAX);
    }
    x64_bind(b, e.body_lbl);
    if (getenv("COSMIC_FUNCJIT_DEBUG"))
        fprintf(stderr, "[funcjit] fn %d argc=%d locals=%d ninsns=%d acc=%d tail=%d cnt=%d\n",
                F->fi, F->argc, F->nlocals, F->ninsns, acc.ok, has_tail, needs_cnt);
    if (acc.ok) {
        /* condition facts: `if (local <op> const)` */
        int ci = 0;
        while (ci < acc.j && (F->insns[ci].op == OP_NOP || F->insns[ci].op == OP_MATH_MODE)) ci++;
        const FjInsn *cl = (ci < acc.j) ? &F->insns[ci] : NULL;
        const FjInsn *cconst = (ci + 1 < acc.j) ? &F->insns[ci + 1] : NULL;
        const FjInsn *ccmp = (ci + 2 < acc.j) ? &F->insns[ci + 2] : NULL;
        int cond_direct = cl && cconst && ccmp && ci + 3 == acc.j && cl->op == OP_LOAD_LOCAL &&
                          cconst->op == OP_PUSH_I64 && cconst->imm >= -2147483648LL &&
                          cconst->imm <= 2147483647LL && F->in[ci].lt[cl->a] == FJT_INT &&
                          (ccmp->op == OP_EQ || ccmp->op == OP_NE || ccmp->op == OP_LT ||
                           ccmp->op == OP_LE || ccmp->op == OP_GT || ccmp->op == OP_GE);
        int ab = acc.tail ? acc.t : acc.t + 1; /* argument update block */
        int argshape = fj_argblock_shape(F, ab, acc.c, F->argc);
        int cond_sl = cond_direct ? (int)cl->a : -1;
        int cond_cc = cond_direct ? fj_cc_for_cmp(ccmp->op) : 0;
        int32_t cond_imm = cond_direct ? (int32_t)cconst->imm : 0;
        int64_t cimm = acc.tail ? 0 : F->insns[acc.t].imm;
        int acc_safe = acc.tail;
        if (!acc.tail) {
            int64_t a = cimm < 0 ? -cimm : cimm;
            int64_t bs = F->insns[acc.base_i].imm;
            int64_t b = bs < 0 ? -bs : bs;
            /* |base| + 1024 * (|C| + 1) must stay far away from the int64 limits */
            acc_safe = (a <= (int64_t)1 << 40) && (b <= ((int64_t)1 << 40)) &&
                       (b + 1100 * (a + 1) < ((int64_t)1 << 61));
        }
        /* one-shot trip-count guard: `p -= 1` with `p <= c`, or `p += 1` with `p >= c` */
        int fast = cond_direct && argshape && cond_sl == 0 && e.home[0] >= 0 && acc_safe;
        int fast_dir = 0; /* -1: p decreases and base when p <= c; +1: p increases and base when p >= c */
        if (fast) {
            const FjInsn *a0 = &F->insns[ab + 1], *a1 = &F->insns[ab + 2];
            int64_t step = (a1->op == OP_ADD) ? a0->imm : -a0->imm;
            if (step == -1 && cond_cc == X64_CC_LE) fast_dir = -1;
            else if (step == 1 && cond_cc == X64_CC_GE) fast_dir = 1;
            else fast = 0;
        }
        int head = x64_new_label(b);
        int body = x64_new_label(b);
        int done = x64_new_label(b);
        if (!acc.tail) x64_mov_ri64(b, e.acc_reg, F->insns[acc.base_i].imm);
        if (fast) {
            /* iterations <= cnt: (c + cnt) for the decreasing case, (c - cnt) otherwise */
            x64_mov_ri64(b, X64_RDX, (int64_t)cond_imm);
            if (fast_dir < 0) x64_add_rr(b, X64_RDX, e.cnt_reg);
            else x64_sub_rr(b, X64_RDX, e.cnt_reg);
            x64_jcc(b, X64_CC_O, e.bail_lbl);
            x64_cmp_rr(b, e.home[0], X64_RDX);
            int okd = x64_new_label(b);
            x64_jcc(b, fast_dir < 0 ? X64_CC_LE : X64_CC_GE, okd);
            x64_mov_mi32(b, X64_RBX, 24, (int32_t)F->insns[acc.c].pc);
            x64_jmp(b, e.depth_lbl);
            x64_bind(b, okd);
            /* every updated parameter must stay far from the int64 limits for
             * the whole (at most 1024-iteration) loop, otherwise the updates
             * below would wrap instead of bailing out to the interpreter */
            for (int j = 0; j < F->argc; j++) {
                if (e.home[j] < 0) continue;
                x64_mov_rr(b, X64_RAX, e.home[j]);
                x64_sar_ri(b, X64_RAX, 62);
                x64_add_ri(b, X64_RAX, 1);
                x64_cmp_ri(b, X64_RAX, 1);
                x64_jcc(b, X64_CC_A, e.bail_lbl);
            }
        }
        for (int i = 0; i < acc.j; i++) x64_bind(b, e.lbl[i]);
        x64_bind(b, head);
        if (cond_direct) {
            if (e.home[cond_sl] >= 0) {
                x64_cmp_ri(b, e.home[cond_sl], cond_imm);
            } else {
                x64_mov_rm(b, X64_RAX, X64_RSP, e.slot_off[cond_sl]);
                x64_cmp_ri(b, X64_RAX, cond_imm);
            }
            x64_jcc(b, cond_cc, done); /* base case */
            x64_bind(b, body);
        } else {
            fj_emit_range(&e, 0, acc.j);
            x64_test_rr(b, fj_slot_gpr(0), fj_slot_gpr(0));
            x64_jcc(b, X64_CC_NE, done);
        }
        if (argshape) {
            if (acc.tail) {
                for (int k = acc.t; k < acc.c; k++) x64_bind(b, e.lbl[k]);
                if (fast) fj_emit_argblock_inplace_nocheck(&e, ab, F->argc);
                else fj_emit_argblock_inplace(&e, ab, F->argc);
            } else {
                x64_bind(b, e.lbl[acc.t]);
                e.limit = acc.t + 1;
                for (int k = acc.t + 1; k < acc.c; k++) x64_bind(b, e.lbl[k]);
                if (fast) fj_emit_argblock_inplace_nocheck(&e, ab, F->argc);
                else fj_emit_argblock_inplace(&e, ab, F->argc);
                x64_bind(b, e.lbl[acc.c]);
                if (cimm >= -2147483648LL && cimm <= 2147483647LL) {
                    x64_add_ri(b, e.acc_reg, (int32_t)cimm);
                } else {
                    x64_mov_abs(b, X64_R11, (uint64_t)cimm);
                    x64_add_rr(b, e.acc_reg, X64_R11);
                }
                if (!fast) x64_jcc(b, X64_CC_O, e.bail_lbl);
            }
        } else {
            x64_bind(b, e.lbl[acc.t]);
            e.limit = acc.t + 1;
            fj_emit_one(&e, acc.t); /* PUSH C */
            x64_mov_rr(b, X64_RDX, fj_slot_gpr(0));
            fj_emit_range(&e, acc.t + 1, acc.c);
            x64_bind(b, e.lbl[acc.c]);
            for (int j = 0; j < F->argc; j++) {
                int sslot = 1 + j;
                if (e.home[j] >= 0) x64_mov_rr(b, e.home[j], fj_slot_gpr(sslot));
                else x64_mov_mr(b, X64_RSP, e.slot_off[j], fj_slot_gpr(sslot));
            }
            x64_add_rr(b, e.acc_reg, X64_RDX);
            x64_jcc(b, X64_CC_O, e.bail_lbl);
        }
        if (!fast) {
            x64_sub_ri(b, e.cnt_reg, 1);
            int okd = x64_new_label(b);
            x64_jcc(b, X64_CC_NS, okd);
            x64_mov_mi32(b, X64_RBX, 24, (int32_t)F->insns[acc.c].pc);
            x64_jmp(b, e.depth_lbl);
            x64_bind(b, okd);
        }
        if (cond_direct) {
            if (e.home[cond_sl] >= 0) {
                x64_cmp_ri(b, e.home[cond_sl], cond_imm);
            } else {
                x64_mov_rm(b, X64_RAX, X64_RSP, e.slot_off[cond_sl]);
                x64_cmp_ri(b, X64_RAX, cond_imm);
            }
            x64_jcc(b, fj_invert_cc(cond_cc), body);
        } else {
            x64_jmp(b, head);
        }
        x64_bind(b, done);
        if (acc.tail) {
            if (e.home[acc.base_slot] >= 0) x64_mov_rr(b, X64_RAX, e.home[acc.base_slot]);
            else x64_mov_rm(b, X64_RAX, X64_RSP, e.slot_off[acc.base_slot]);
        } else {
            x64_mov_rr(b, X64_RAX, e.acc_reg);
        }
        x64_jmp(b, e.ret_lbl);
        /* bind the labels of the instructions the loop replaced */
        for (int i = 0; i < F->ninsns; i++) {
            int used = (i < acc.j) || (i > acc.t && i < acc.c);
            if (!used) x64_bind(b, e.lbl[i]);
        }
    } else {
        int skip_n = 0;
        e.limit = F->ninsns;
        for (int i = 0; i < F->ninsns; i++) {
            x64_bind(b, e.lbl[i]);
            if (skip_n > 0) {
                skip_n--;
                continue;
            }
            if (i == tail_from && tail_c > i) {
                for (int k = i + 1; k <= tail_c + 2 && k < F->ninsns; k++) x64_bind(b, e.lbl[k]);
                fj_emit_argblock_inplace(&e, tail_from, F->argc);
                x64_sub_ri(b, e.cnt_reg, 1);
                int okd = x64_new_label(b);
                x64_jcc(b, X64_CC_NS, okd);
                x64_mov_mi32(b, X64_RBX, 24, (int32_t)F->insns[tail_c].pc);
                x64_jmp(b, e.depth_lbl);
                x64_bind(b, okd);
                x64_jmp(b, e.body_lbl);
                skip_n = (tail_c + 2) - i;
                continue;
            }
            if (e.skip_ret) {
                e.skip_ret = 0;
                if (F->insns[i].op == OP_RET) continue;
            }
            e.skip_pending = 0;
            fj_emit_one(&e, i);
            skip_n = e.skip_pending;
        }
    }
    if (e.ok) {
        x64_bind(b, e.ret_lbl);
        fj_emit_restore(b, used_regs, nused, frame);
        x64_ret(b);

        x64_bind(b, e.bail_lbl);
        x64_mov_mi32(b, X64_RBX, 16, 1);
        x64_xor_rr(b, X64_RAX, X64_RAX);
        fj_emit_restore(b, used_regs, nused, frame);
        x64_ret(b);

        /* The recursion-depth failure must not longjmp through native frames
         * (Win64 longjmp unwinds via SEH): report it through ctx like a bailout
         * and let the C caller raise the interpreter's error. */
        x64_bind(b, e.depth_lbl);
        x64_mov_mi32(b, X64_RBX, 16, 2);
        x64_xor_rr(b, X64_RAX, X64_RAX);
        fj_emit_restore(b, used_regs, nused, frame);
        x64_ret(b);
    }
    free(e.home);
    free(e.slot_off);
    free(e.is_target);
    return e.ok ? entry_lbl : -1;
}

/* ------------------------------------------------------------------ */
/* program build                                                       */
/* ------------------------------------------------------------------ */

static void *fj_exec_alloc(size_t size) {
#ifdef _WIN32
    return VirtualAlloc(NULL, size ? size : 1, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    void *m = mmap(NULL, size ? size : 1, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return m == MAP_FAILED ? NULL : m;
#endif
}

static void fj_exec_protect(void *mem, size_t size) {
#ifdef _WIN32
    DWORD old = 0;
    VirtualProtect(mem, size ? size : 1, PAGE_EXECUTE_READ, &old);
#else
    if (mem && size) mprotect(mem, size, PROT_READ | PROT_EXEC);
#endif
}

static void fj_exec_free(void *mem, size_t size) {
#ifdef _WIN32
    (void)size;
    if (mem) VirtualFree(mem, 0, MEM_RELEASE);
#else
    if (mem) munmap(mem, size ? size : 1);
#endif
}

static void fj_free_fn(FjFn *F) {
    if (!F) return;
    free(F->insns);
    free(F->in);
    free(F);
}

static FjVm *fj_build(Vm *vm) {
    FjVm *fj = (FjVm *)xcalloc(1, sizeof(FjVm));
    fj->nf = vm->nfuncs;
    fj->fns = (FjFn **)xcalloc((size_t)(fj->nf > 0 ? fj->nf : 1), sizeof(FjFn *));
    if (!vm->code || vm->strict || vm->tolerant ||
        (vm->math_mode != MATH_INT64 && vm->math_mode != MATH_FLOAT64) || vm->nfuncs <= 0) {
        fj->disabled = 1;
        return fj;
    }
    int nfn = vm->nfuncs;
    FjFn **all = (FjFn **)xcalloc((size_t)nfn, sizeof(FjFn *));
    for (int fi = 0; fi < nfn; fi++) {
        if (vm->funcs[fi].flags & FUNC_FLAG_BLOCK) continue;
        if ((int)vm->funcs[fi].argc > FJ_MAX_ARGS || (int)vm->funcs[fi].locals > FJ_MAX_SLOTS) continue;
        if ((int)vm->funcs[fi].argc > (int)vm->funcs[fi].locals) continue;
        FjFn *F = (FjFn *)xcalloc(1, sizeof(FjFn));
        F->fi = fi;
        F->argc = (int)vm->funcs[fi].argc;
        F->nlocals = (int)vm->funcs[fi].locals;
        F->lbl = -1;
        if (!fj_analyze_fn(vm, F)) {
            free(F);
            continue;
        }
        all[fi] = F;
    }
    /* drop functions that call something that is not eligible */
    {
        int changed = 1;
        while (changed) {
            changed = 0;
            for (int fi = 0; fi < nfn; fi++) {
                FjFn *F = all[fi];
                if (!F) continue;
                for (int i = 0; i < F->ninsns; i++) {
                    if (F->insns[i].op != OP_CALL) continue;
                    int c = F->insns[i].call_fi;
                    if (c < 0 || c >= nfn || !all[c]) {
                        fj_free_fn(F);
                        all[fi] = NULL;
                        changed = 1;
                        break;
                    }
                }
            }
        }
    }
    for (int fi = 0; fi < nfn; fi++) {
        FjFn *F = all[fi];
        if (!F) continue;
        for (int i = 0; i < F->ninsns; i++) {
            const FjInsn *in = &F->insns[i];
            if (in->op == OP_CALL) {
                FjFn *c = all[in->call_fi];
                if (c && !c->simple_leaf) F->has_real_call = 1;
            }
        }
    }
    /* compile closure: functions with a real call plus everything they call */
    char *inset = (char *)xcalloc((size_t)nfn, 1);
    int *stack = (int *)xcalloc((size_t)nfn, sizeof(int));
    int nsp = 0;
    for (int fi = 0; fi < nfn; fi++)
        if (all[fi] && all[fi]->has_real_call) {
            inset[fi] = 1;
            stack[nsp++] = fi;
        }
    while (nsp > 0) {
        int fi = stack[--nsp];
        FjFn *F = all[fi];
        for (int i = 0; i < F->ninsns; i++) {
            if (F->insns[i].op != OP_CALL) continue;
            int c = F->insns[i].call_fi;
            if (c >= 0 && c < nfn && all[c] && !inset[c]) {
                inset[c] = 1;
                stack[nsp++] = c;
            }
        }
    }
    /* which compiled functions can bail out (int64 overflow)? */
    for (int fi = 0; fi < nfn; fi++) {
        FjFn *F = all[fi];
        if (!F || !inset[fi]) continue;
        for (int i = 0; i < F->ninsns; i++) {
            const FjInsn *in = &F->insns[i];
            if (in->op == OP_ADD || in->op == OP_SUB || in->op == OP_MUL) {
                if (F->in[i].st[F->in[i].depth - 2] == FJT_INT) F->can_bail = 1;
            }
        }
    }
    for (int spin = 0; spin < nfn + 2; spin++) {
        int changed = 0;
        for (int fi = 0; fi < nfn; fi++) {
            FjFn *F = all[fi];
            if (!F || !inset[fi] || F->can_bail) continue;
            for (int i = 0; i < F->ninsns; i++) {
                if (F->insns[i].op != OP_CALL) continue;
                FjFn *c = all[F->insns[i].call_fi];
                if (c && c->can_bail) {
                    F->can_bail = 1;
                    changed = 1;
                    break;
                }
            }
        }
        if (!changed) break;
    }
    /* emit everything into one buffer so internal calls are direct rel32 */
    X64Buf buf;
    x64_init(&buf);
    buf.cpu_tier = COSMIC_CPU_V1;
    int ncode = 0;
    for (int fi = 0; fi < nfn; fi++)
        if (all[fi] && inset[fi]) {
            all[fi]->lbl = x64_new_label(&buf);
            fj->fns[fi] = all[fi]; /* visible to fj_emit_call while emitting */
            ncode++;
        }
    int ok = ncode > 0;
    for (int fi = 0; fi < nfn && ok; fi++) {
        FjFn *F = all[fi];
        if (!F || !inset[fi]) continue;
        int *lbl = (int *)xmalloc((size_t)F->ninsns * sizeof(int));
        for (int i = 0; i < F->ninsns; i++) lbl[i] = x64_new_label(&buf);
        if (fj_emit_fn(&buf, fj, F, lbl) < 0) ok = 0;
        free(lbl);
    }
    if (ok && x64_resolve(&buf) != 0) ok = 0;
    if (ok) {
        const char *dump_path = getenv("COSMIC_FUNCJIT_DUMP");
        if (dump_path && *dump_path) {
            FILE *df = fopen(dump_path, "wb");
            if (df) {
                fwrite(buf.code, 1, buf.len, df);
                fclose(df);
            }
        }
        void *mem = fj_exec_alloc(buf.len);
        if (!mem) ok = 0;
        else {
            memcpy(mem, buf.code, buf.len);
            fj_exec_protect(mem, buf.len);
            fj->mem = mem;
            fj->mem_size = buf.len;
            for (int fi = 0; fi < nfn; fi++) {
                FjFn *F = all[fi];
                if (!F || !inset[fi]) continue;
                F->code = (unsigned char *)mem + buf.labels[F->lbl];
                all[fi] = NULL; /* ownership moved into fj->fns */
            }
        }
    }
    x64_free(&buf);
    if (!ok) {
        for (int fi = 0; fi < nfn; fi++)
            if (fj->fns[fi]) {
                fj_free_fn(fj->fns[fi]);
                fj->fns[fi] = NULL;
                all[fi] = NULL;
            }
    }
    for (int fi = 0; fi < nfn; fi++) fj_free_fn(all[fi]);
    free(all);
    free(inset);
    free(stack);
    if (!ok) fj->disabled = 1;
    return fj;
}

static int fj_env_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *e = getenv("COSMIC_FUNCJIT");
        cached = !(e && e[0] == '0');
    }
    return cached;
}

static FjVm *fj_get(Vm *vm) {
    if (vm->funcjit) return (FjVm *)vm->funcjit;
    if (!fj_env_enabled()) {
        FjVm *fj = (FjVm *)xcalloc(1, sizeof(FjVm));
        fj->disabled = 1;
        vm->funcjit = fj;
        return fj;
    }
    FjVm *fj = fj_build(vm);
    vm->funcjit = fj;
    return fj;
}

static inline uint64_t fj_sp(void) {
#ifdef _MSC_VER
    return 0;
#else
    uint64_t v;
    __asm__ __volatile__("mov %%rsp, %0" : "=r"(v));
    return v;
#endif
}

int funcjit_call_value(Vm *vm, uint32_t fi, const Value *args, int argc, Value *out) {
    if (!vm || !vm->code) return 0;
    FjVm *fj = fj_get(vm);
    if (!fj || fj->disabled || !fj->fns || fi >= (uint32_t)fj->nf) return 0;
    FjFn *F = fj->fns[fi];
    if (!F || !F->code || F->disabled) return 0;
    if (argc != F->argc) return 0;
    if (vm->stop_requested) return 0;
    if (vm->call_depth >= 1024) return 0;
    uint64_t raw[FJ_MAX_ARGS] = { 0, 0, 0 };
    for (int j = 0; j < argc; j++) {
        const Value *v = &args[j];
        if (F->ret_type == FJT_INT) {
            if (v->tag != V_INT) return 0;
            raw[j] = (uint64_t)v->u.i;
        } else {
            if (v->tag == V_FLOAT) {
                memcpy(&raw[j], &v->u.f, 8);
            } else if (v->tag == V_INT) {
                double d = (double)v->u.i;
                memcpy(&raw[j], &d, 8);
            } else {
                return 0;
            }
        }
    }
    FjCtx ctx;
    ctx.vm = vm;
    ctx.bail = 0;
    ctx.pad = 0;
    ctx.fail_pc = 0;
    ctx.pad2 = 0;
    ctx.limit = fj_sp() - (uint64_t)(1025 - vm->call_depth) * (uint64_t)FJ_LEVEL;
    uint64_t r = ((FjNative)F->code)(&ctx, raw[0], raw[1], raw[2]);
    if (ctx.bail) {
        if (ctx.bail == 2) {
            if (ctx.fail_pc) vm->pc = ctx.fail_pc;
            vm_fail(vm, "function recursion depth exceeded");
        }
        F->disabled = 1;
        return 0;
    }
    if (F->ret_type == FJT_INT) {
        *out = v_int((int64_t)r);
    } else {
        double d;
        memcpy(&d, &r, 8);
        *out = v_float(d);
    }
    return 1;
}

void funcjit_free(Vm *vm) {
    if (!vm || !vm->funcjit) return;
    FjVm *fj = (FjVm *)vm->funcjit;
    if (fj->fns) {
        for (int i = 0; i < fj->nf; i++) {
            FjFn *F = fj->fns[i];
            if (!F) continue;
            if (F->code) {
                /* code was handed out only after a successful build */
            }
            fj_free_fn(F);
        }
        free(fj->fns);
    }
    if (fj->mem) fj_exec_free(fj->mem, fj->mem_size);
    free(fj);
    vm->funcjit = NULL;
}

int funcjit_compiled_count(Vm *vm) {
    if (!vm || !vm->funcjit) return 0;
    FjVm *fj = (FjVm *)vm->funcjit;
    int n = 0;
    for (int i = 0; i < fj->nf; i++)
        if (fj->fns && fj->fns[i] && fj->fns[i]->code) n++;
    return n;
}
