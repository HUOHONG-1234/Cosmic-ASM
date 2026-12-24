/* v17 numeric loop analyzer (shared by the loop JIT and the x64 AOT backend).
 *
 * Recognises natural numeric loops produced by the Cosmic ASM front end:
 *   header:  predicate (LOAD_LOCALs / compare / JMP_IF_FALSE exit)
 *   body:    pure arithmetic on local slots, ending with JMP header
 *
 * Rules:
 *   - region [start, end) is a straight-line instruction list ending in a
 *     backward jump to `start` (unconditional JMP or conditional JMP_IF_*);
 *     every other branch must exit to >= end, and stack depth is 0 at every
 *     branch boundary
 *   - only pure numeric instructions (locals, immediates, arithmetic,
 *     comparisons, logic, unconditional/conditional jumps) are allowed
 *   - locals written inside the loop get a concrete type (INT / F64 / F32);
 *     locals never written are read-only parameters.  Parameter uses decide
 *     their representation:
 *        compared/added with ints  -> NL_T_INT (guard requires V_INT, integer
 *                                    arithmetic is exact, overflow deopts)
 *        division / float math     -> NL_T_ANY (guard accepts V_INT or V_FLOAT
 *                                    and holds the value as double, like the VM)
 *        truthiness only           -> NL_T_ANY (accepts any number)
 *     conflicting uses of one parameter make the loop unrepresentable
 *   - at most NUMLOOP_MAX_LOCALS locals are tracked, stack depth <= 7
 *
 * Anything unsupported makes numloop_analyze return 0; callers fall back to
 * the generic tagged-value path. */
#include "numloop.h"
#include "cbc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int numloop_decode(const unsigned char *code, uint32_t code_len, uint32_t pc,
                   uint32_t *next, uint8_t *op, uint32_t *a, uint32_t *b, int64_t *imm) {
    if (pc >= code_len) return 0;
    uint8_t o = code[pc];
    if ((int)o >= OP_COUNT) return 0;
    uint32_t bytes = cbc_operand_bytes(o);
    if (pc + 1 + bytes > code_len) return 0;
    *next = pc + 1 + bytes;
    *op = o;
    *a = *b = 0;
    *imm = 0;
    const unsigned char *body = code + pc + 1;
    switch (o) {
        case OP_PUSH_I64: {
            uint64_t raw = 0;
            for (int i = 0; i < 8; i++) raw |= ((uint64_t)body[i]) << (8 * i);
            *imm = (int64_t)raw;
            break;
        }
        case OP_MATH_MODE:
            if (bytes >= 1) *a = body[0];
            break;
        case OP_PUSH_F64: case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_GLOBAL:
        case OP_STORE_GLOBAL: case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
        case OP_MATCH_STATUS:
            if (bytes >= 4) *a = cbc_get_u32(body);
            break;
        case OP_CALL:
            if (bytes >= 8) { *a = cbc_get_u32(body); *b = cbc_get_u32(body + 4); }
            break;
        default: break;
    }
    return 1;
}

static int float_kind_of(int math_mode) { return math_mode == MATH_FLOAT32 ? NL_T_F32 : NL_T_F64; }
static int is_float_kind(int t) { return t == NL_T_F64 || t == NL_T_F32; }

/* Stack item: type + local slot the value was loaded from (-1 if none). */
typedef struct { int8_t type; int16_t slot; int16_t arr; } SItem;

typedef struct {
    int ok;
    int max_depth;
    int bad;
    int changed;
} SimResult;

/* pass = 0: inference.  slot_type is written when a store first fixes a type;
 * read-only (never stored) slots stay NL_T_UNKNOWN and their loads push
 * NL_T_ANY carrying the slot number for resolve_params().
 * pass = 2: verification.  All slot types are final; read-only parameters are
 * either NL_T_INT or NL_T_ANY.  Every op must be representable with the
 * operand types it sees (NL_T_ANY in arithmetic/compare requires a float
 * partner or division; NL_T_INT partners stay exact). */
static SimResult simulate(const NumLoopInsn *insns, int n, int math_mode, int *slot_type,
                          int8_t *st, int16_t *st_arr, int pass) {
    SimResult res = { 1, 0, -1, 0 };
    SItem vst[NUMLOOP_MAX_DEPTH + 2];
    int sp = 0;
    for (int i = 0; i < n; i++) {
        const NumLoopInsn *in = &insns[i];
        for (int k = 0; k < NUMLOOP_MAX_DEPTH; k++) {
            st[(size_t)i * NUMLOOP_MAX_DEPTH + k] = (int8_t)(k < sp ? vst[k].type : NL_T_UNKNOWN);
            if (st_arr) st_arr[(size_t)i * NUMLOOP_MAX_DEPTH + k] = (int16_t)(k < sp && vst[k].type == NL_T_ARRAY ? vst[k].arr : -1);
        }
        switch (in->op) {
            case OP_PUSH_I64: vst[sp++] = (SItem){ NL_T_INT, -1 }; break;
            case OP_PUSH_F64: vst[sp++] = (SItem){ (int8_t)(math_mode == MATH_FLOAT32 ? NL_T_F32 : NL_T_F64), -1 }; break;
            case OP_LOAD_LOCAL: {
                int t = slot_type[in->a];
                if (pass == 2 && t == NL_T_UNKNOWN) { res.ok = 0; res.bad = i; return res; }
                if (t == NL_T_ARRAY) vst[sp++] = (SItem){ NL_T_ARRAY, -1, (int16_t)in->a };
                else vst[sp++] = (SItem){ (int8_t)(t == NL_T_UNKNOWN ? NL_T_ANY : t),
                                          (int16_t)(t == NL_T_UNKNOWN ? in->a : -1), -1 };
                break;
            }
            case OP_STORE_LOCAL: {
                SItem it = vst[--sp];
                if (it.type != NL_T_INT && it.type != NL_T_F64 && it.type != NL_T_F32) { res.ok = 0; res.bad = i; return res; }
                if (pass == 0) {
                    if (slot_type[in->a] == NL_T_UNKNOWN) { slot_type[in->a] = it.type; res.changed = 1; }
                    else if (slot_type[in->a] != it.type) { res.ok = 0; res.bad = i; return res; }
                } else if (slot_type[in->a] != it.type) { res.ok = 0; res.bad = i; return res; }
                break;
            }
            case OP_POP: sp--; break;
            case OP_DUP: vst[sp] = vst[sp - 1]; sp++; break;
            case OP_SWAP: { SItem t = vst[sp - 1]; vst[sp - 1] = vst[sp - 2]; vst[sp - 2] = t; break; }
            case OP_NEG: {
                SItem a = vst[sp - 1];
                if (a.type == NL_T_INT) { vst[sp - 1].slot = -1; break; }
                if (is_float_kind(a.type)) { vst[sp - 1] = (SItem){ (int8_t)float_kind_of(math_mode), -1 }; break; }
                if (pass == 2 && a.type == NL_T_ANY) {
                    vst[sp - 1] = (SItem){ (int8_t)float_kind_of(math_mode), -1 };
                    break;
                }
                res.ok = 0; res.bad = i; return res;
            }
            case OP_NOT: vst[sp - 1] = (SItem){ NL_T_INT, -1 }; break;
            case OP_AND: case OP_OR:
                sp -= 2;
                vst[sp] = (SItem){ NL_T_INT, -1 }; sp++;
                break;
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                int b = vst[sp - 1].type, a = vst[sp - 2].type;
                if (pass == 2) {
                    /* Exact int compare only when both sides are ints; a double
                     * param compared with an int would need the int converted
                     * and would no longer be exact for huge ints. resolve_params
                     * gives int-compared params the INT representation. */
                    if ((a == NL_T_ANY && b == NL_T_INT) || (b == NL_T_ANY && a == NL_T_INT)) {
                        res.ok = 0; res.bad = i; return res;
                    }
                }
                sp -= 2;
                vst[sp] = (SItem){ NL_T_INT, -1 }; sp++;
                break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: {
                int b_t = vst[sp - 1].type, a_t = vst[sp - 2].type;
                if (a_t == NL_T_NUM || b_t == NL_T_NUM) { res.ok = 0; res.bad = i; return res; }
                if (in->op == OP_DIV) {
                    /* division always yields the float kind; operands are
                     * coerced by the VM exactly like the generated code does */
                    sp -= 2;
                    vst[sp] = (SItem){ (int8_t)float_kind_of(math_mode), -1 }; sp++;
                    break;
                }
                int a_int = a_t == NL_T_INT, b_int = b_t == NL_T_INT;
                int a_flt = is_float_kind(a_t), b_flt = is_float_kind(b_t);
                int r;
                if (a_int && b_int) r = NL_T_INT;
                else if (a_flt || b_flt) r = float_kind_of(math_mode);
                else if (pass == 0 && (a_t == NL_T_ANY || b_t == NL_T_ANY)) {
                    res.changed = 1;
                    r = NL_T_INT; /* provisional; resolve_params decides */
                } else {
                    res.ok = 0; res.bad = i; return res; /* int op double-param: ambiguous */
                }
                sp -= 2;
                vst[sp] = (SItem){ (int8_t)r, -1 }; sp++;
                break;
            }
            case OP_BITAND: case OP_BITOR: case OP_BITXOR: {
                int b_t = vst[sp - 1].type, a_t = vst[sp - 2].type;
                if (a_t == NL_T_NUM || b_t == NL_T_NUM) { res.ok = 0; res.bad = i; return res; }
                int a_any = a_t == NL_T_ANY, b_any = b_t == NL_T_ANY;
                if (!(a_t == NL_T_INT || a_any) || !(b_t == NL_T_INT || b_any)) {
                    res.ok = 0; res.bad = i; return res;
                }
                if (pass == 0 && (a_any || b_any)) res.changed = 1;
                sp -= 2;
                vst[sp++] = (SItem){ NL_T_INT, -1 };
                break;
            }
            case OP_LOAD_INDEX: {
                SItem idx = vst[--sp];
                SItem arr = vst[--sp];
                if (idx.type == NL_T_ANY && pass == 0) { res.changed = 1; idx.type = NL_T_INT; }
                if (idx.type != NL_T_INT) { res.ok = 0; res.bad = i; return res; }
                if (arr.type == NL_T_ARRAY) {
                    /* array local resolved by an earlier pass */
                } else if (pass == 0 && arr.type == NL_T_ANY && arr.slot >= 0) {
                    int s = arr.slot;
                    if (slot_type[s] == NL_T_UNKNOWN) { slot_type[s] = NL_T_ARRAY; res.changed = 1; }
                    else if (slot_type[s] != NL_T_ARRAY) { res.ok = 0; res.bad = i; return res; }
                } else { res.ok = 0; res.bad = i; return res; }
                vst[sp++] = (SItem){ NL_T_F64, -1, -1 };
                break;
            }
            case OP_STORE_INDEX: {
                SItem val = vst[--sp];
                SItem idx = vst[--sp];
                SItem arr = vst[--sp];
                if (idx.type == NL_T_ANY && pass == 0) { res.changed = 1; idx.type = NL_T_INT; }
                if (idx.type != NL_T_INT) { res.ok = 0; res.bad = i; return res; }
                if (val.type != NL_T_INT && val.type != NL_T_F64 && val.type != NL_T_F32 && val.type != NL_T_ANY) { res.ok = 0; res.bad = i; return res; }
                if (arr.type == NL_T_ARRAY) {
                } else if (pass == 0 && arr.type == NL_T_ANY && arr.slot >= 0) {
                    int s = arr.slot;
                    if (slot_type[s] == NL_T_UNKNOWN) { slot_type[s] = NL_T_ARRAY; res.changed = 1; }
                    else if (slot_type[s] != NL_T_ARRAY) { res.ok = 0; res.bad = i; return res; }
                } else { res.ok = 0; res.bad = i; return res; }
                break;
            }
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
                if (vst[sp - 1].type == NL_T_ARRAY) { res.ok = 0; res.bad = i; return res; }
                sp--; break;
            case OP_NOP: case OP_MATH_MODE: case OP_JMP: break;
            default: res.ok = 0; res.bad = i; return res;
        }
        if (sp > res.max_depth) res.max_depth = sp;
        if (sp > NUMLOOP_MAX_DEPTH) { res.ok = 0; res.bad = i; return res; }
    }
    if (sp != 0) { res.ok = 0; return res; }
    return res;
}

/* Decide the representation of read-only parameter slots from all their uses.
 * Returns 0 when a parameter is used in conflicting ways. */
static int resolve_params(const NumLoopInsn *insns, int n, int math_mode, int *slot_type) {
    int req[256]; /* 0 undecided, 1 = int (V_INT only), 2 = double (any number) */
    for (int i = 0; i < 256; i++) req[i] = 0;
    SItem vst[NUMLOOP_MAX_DEPTH + 2];
    int sp = 0;
    for (int i = 0; i < n; i++) {
        const NumLoopInsn *in = &insns[i];
        switch (in->op) {
            case OP_PUSH_I64: vst[sp++] = (SItem){ NL_T_INT, -1 }; break;
            case OP_PUSH_F64: vst[sp++] = (SItem){ NL_T_F64, -1 }; break;
            case OP_LOAD_LOCAL: {
                int t = slot_type[in->a];
                if (t == NL_T_ARRAY) vst[sp++] = (SItem){ NL_T_ARRAY, -1, (int16_t)in->a };
                else vst[sp++] = (SItem){ (int8_t)(t == NL_T_UNKNOWN ? NL_T_ANY : t),
                                          (int16_t)(t == NL_T_UNKNOWN ? in->a : -1), -1 };
                break;
            }
            case OP_BITAND: case OP_BITOR: case OP_BITXOR: {
                SItem b = vst[--sp], a = vst[--sp];
                if (a.type == NL_T_ANY && a.slot >= 0) {
                    if (req[a.slot] && req[a.slot] != 1) return 0;
                    req[a.slot] = 1;
                }
                if (b.type == NL_T_ANY && b.slot >= 0) {
                    if (req[b.slot] && req[b.slot] != 1) return 0;
                    req[b.slot] = 1;
                }
                vst[sp++] = (SItem){ NL_T_INT, -1 };
                break;
            }
            case OP_LOAD_INDEX: {
                SItem idx = vst[--sp];
                SItem arr = vst[--sp];
                if (idx.type == NL_T_ANY && idx.slot >= 0) {
                    if (req[idx.slot] && req[idx.slot] != 1) return 0;
                    req[idx.slot] = 1;
                }
                if (arr.type == NL_T_ANY && arr.slot >= 0) {
                    if (req[arr.slot] && req[arr.slot] != 3) return 0;
                    req[arr.slot] = 3;
                    slot_type[arr.slot] = NL_T_ARRAY;
                }
                vst[sp++] = (SItem){ NL_T_F64, -1, -1 };
                break;
            }
            case OP_STORE_INDEX: {
                SItem val = vst[--sp];
                SItem idx = vst[--sp];
                SItem arr = vst[--sp];
                if (val.type == NL_T_ANY && val.slot >= 0) {
                    if (req[val.slot] && req[val.slot] != 2) return 0;
                    req[val.slot] = 2;
                }
                if (idx.type == NL_T_ANY && idx.slot >= 0) {
                    if (req[idx.slot] && req[idx.slot] != 1) return 0;
                    req[idx.slot] = 1;
                }
                if (arr.type == NL_T_ANY && arr.slot >= 0) {
                    if (req[arr.slot] && req[arr.slot] != 3) return 0;
                    req[arr.slot] = 3;
                    slot_type[arr.slot] = NL_T_ARRAY;
                }
                break;
            }
            case OP_STORE_LOCAL: sp--; break;
            case OP_POP: sp--; break;
            case OP_DUP: vst[sp] = vst[sp - 1]; sp++; break;
            case OP_SWAP: { SItem t = vst[sp - 1]; vst[sp - 1] = vst[sp - 2]; vst[sp - 2] = t; break; }
            case OP_NEG: {
                SItem a = vst[sp - 1];
                if (a.type == NL_T_ANY && a.slot >= 0) {
                    if (req[a.slot] && req[a.slot] != 2) return 0;
                    req[a.slot] = 2;
                }
                if (a.type == NL_T_ANY) vst[sp - 1].type = (int8_t)float_kind_of(math_mode);
                vst[sp - 1].slot = -1;
                break;
            }
            case OP_NOT:
                if (vst[sp - 1].type == NL_T_ANY && vst[sp - 1].slot >= 0 && !req[vst[sp - 1].slot])
                    req[vst[sp - 1].slot] = 2;
                vst[sp - 1] = (SItem){ NL_T_INT, -1 };
                break;
            case OP_AND: case OP_OR:
                for (int k = sp - 2; k < sp; k++) {
                    if (vst[k].type == NL_T_ANY && vst[k].slot >= 0) {
                        if (req[vst[k].slot] && req[vst[k].slot] != 2) return 0;
                        req[vst[k].slot] = 2;
                    }
                }
                sp -= 2;
                vst[sp] = (SItem){ NL_T_INT, -1 }; sp++;
                break;
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                SItem b = vst[--sp], a = vst[--sp];
                int a_any = a.type == NL_T_ANY, b_any = b.type == NL_T_ANY;
                int a_int = a.type == NL_T_INT, b_int = b.type == NL_T_INT;
                /* int/int compare (either side a parameter) requires ints;
                 * float/float or param/param compare uses double */
                int want = (is_float_kind(a.type) || is_float_kind(b.type)) ? 2 :
                           (a_int || b_int) ? 1 : 2;
                if (a_any && a.slot >= 0) {
                    if (req[a.slot] && req[a.slot] != want) return 0;
                    req[a.slot] = want;
                }
                if (b_any && b.slot >= 0) {
                    if (req[b.slot] && req[b.slot] != want) return 0;
                    req[b.slot] = want;
                }
                vst[sp++] = (SItem){ NL_T_INT, -1 };
                break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: {
                SItem b = vst[--sp], a = vst[--sp];
                int a_any = a.type == NL_T_ANY, b_any = b.type == NL_T_ANY;
                int want = 2;
                if (in->op != OP_DIV && (a.type == NL_T_INT || a_any) && (b.type == NL_T_INT || b_any))
                    want = 1;
                if (a_any && a.slot >= 0) {
                    if (req[a.slot] && req[a.slot] != want) return 0;
                    req[a.slot] = want;
                }
                if (b_any && b.slot >= 0) {
                    if (req[b.slot] && req[b.slot] != want) return 0;
                    req[b.slot] = want;
                }
                int r;
                if (in->op == OP_DIV) r = float_kind_of(math_mode);
                else if (want == 1) r = NL_T_INT;
                else r = float_kind_of(math_mode);
                vst[sp++] = (SItem){ (int8_t)r, -1 };
                break;
            }
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
                SItem a = vst[--sp];
                if (a.type == NL_T_ANY && a.slot >= 0 && !req[a.slot]) req[a.slot] = 2;
                break;
            }
            default: break;
        }
    }
    for (int s = 0; s < 256; s++) {
        if (slot_type[s] != NL_T_UNKNOWN) continue;
        if (req[s] == 1) slot_type[s] = NL_T_INT;
        else if (req[s] == 3) slot_type[s] = NL_T_ARRAY;
        else slot_type[s] = NL_T_ANY; /* only truthiness / unused */
    }
    return 1;
}

void numloop_free(NumLoopInfo *info) {
    if (!info) return;
    free(info->insns);
    free(info->stack_types);
    free(info->stack_arr);
    info->insns = NULL;
    info->stack_types = NULL;
    info->stack_arr = NULL;
    info->ninsns = 0;
}

int numloop_analyze(const unsigned char *code, uint32_t code_len, uint32_t start, uint32_t end,
                    int math_mode, int strict, int max_slot, const uint64_t *f64bits,
                    uint32_t f64bits_count, NumLoopInfo *out) {
    memset(out, 0, sizeof(*out));
    if (strict) return 0;
    if (math_mode != MATH_FLOAT64 && math_mode != MATH_FLOAT32 && math_mode != MATH_INT64) return 0;
    if (end <= start || end > code_len) return 0;
    if (max_slot > 256) max_slot = 256;

    NumLoopInsn *insns = (NumLoopInsn *)calloc(NUMLOOP_MAX_INSNS, sizeof(NumLoopInsn));
    if (!insns) return 0;
    int n = 0;
    uint32_t pc = start;
    int has_back = 0, back_cond = 0;
    uint32_t back_pc = 0;
    int bad = 0;
    while (pc < end) {
        if (n >= NUMLOOP_MAX_INSNS) { bad = 1; break; }
        uint32_t next, a, b; uint8_t op; int64_t imm;
        int64_t decoded_imm;
        if (!numloop_decode(code, code_len, pc, &next, &op, &a, &b, &decoded_imm)) { bad = 1; break; }
        imm = decoded_imm;
        if (next > end) { bad = 1; break; }
        NumLoopInsn *in = &insns[n++];
        memset(in, 0, sizeof(*in));
        in->pc = pc; in->op = op; in->a = a; in->b = b; in->imm = imm; in->next = next;
        in->depth = -1;
        switch (op) {
            case OP_NOP: case OP_MATH_MODE: case OP_PUSH_I64: case OP_PUSH_F64:
            case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_DUP: case OP_POP: case OP_SWAP:
            case OP_LOAD_INDEX: case OP_STORE_INDEX:
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_NEG:
            case OP_BITAND: case OP_BITOR: case OP_BITXOR:
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
            case OP_AND: case OP_OR: case OP_NOT:
            case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
                break;
            default:
                bad = 1; break;
        }
        if (bad) break;
        if (op == OP_MATH_MODE && (int)a != math_mode) { bad = 1; break; }
        if (op == OP_PUSH_F64) {
            if (!f64bits || a >= f64bits_count) { bad = 1; break; }
            in->f64bits = f64bits[a];
        }
        if (op == OP_JMP || op == OP_JMP_IF_FALSE || op == OP_JMP_IF_TRUE) {
            if (a == start) {
                if (has_back) { bad = 1; break; }
                has_back = 1;
                back_cond = (op != OP_JMP);
                back_pc = pc;
            } else if (op == OP_JMP) {
                bad = 1; break;
            } else if (a < start || a < end) {
                bad = 1; break;
            }
        }
        if (op == OP_LOAD_LOCAL || op == OP_STORE_LOCAL) {
            if ((int)a >= max_slot) { bad = 1; break; }
        }
        pc = next;
    }
    if (bad || !has_back || n < 2 || pc != end) {
        if (getenv("COSMIC_NL_DEBUG")) fprintf(stderr, "[nl] decode fail start=%u end=%u bad=%d has_back=%d n=%d pc=%u\n", start, end, bad, has_back, n, pc);
        free(insns); return 0;
    }
    if (insns[n - 1].pc != back_pc) { free(insns); return 0; }

    int depth = 0, max_depth_seen = 0;
    for (int i = 0; i < n; i++) {
        NumLoopInsn *in = &insns[i];
        in->depth = (int8_t)depth;
        int delta = 0;
        switch (in->op) {
            case OP_NOP: case OP_MATH_MODE: case OP_SWAP: case OP_NEG: case OP_NOT: delta = 0; break;
            case OP_PUSH_I64: case OP_PUSH_F64: case OP_LOAD_LOCAL: case OP_DUP: delta = 1; break;
            case OP_POP: case OP_STORE_LOCAL: delta = -1; break;
            case OP_LOAD_INDEX: delta = -1; break;
            case OP_STORE_INDEX: delta = -3; break;
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV:
            case OP_BITAND: case OP_BITOR: case OP_BITXOR:
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
            case OP_AND: case OP_OR: delta = -1; break;
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: delta = -1; break;
            default: delta = 0; break;
        }
        if (depth + delta < 0) { free(insns); return 0; }
        if (in->op == OP_JMP || in->op == OP_JMP_IF_FALSE || in->op == OP_JMP_IF_TRUE) {
            if (depth + delta != 0) { free(insns); return 0; }
        }
        depth += delta;
        if (depth > max_depth_seen) max_depth_seen = depth;
        if (depth > NUMLOOP_MAX_DEPTH) { free(insns); return 0; }
    }
    if (depth != 0) { free(insns); return 0; }

    /* An unconditional back edge needs a conditional exit inside the region. */
    if (!back_cond) {
        int has_exit = 0;
        for (int i = 0; i < n; i++)
            if ((insns[i].op == OP_JMP_IF_FALSE || insns[i].op == OP_JMP_IF_TRUE) && insns[i].a >= end) has_exit = 1;
        if (!has_exit) { free(insns); return 0; }
    }

    int8_t *st = (int8_t *)malloc((size_t)n * NUMLOOP_MAX_DEPTH);
    int16_t *st_arr = (int16_t *)malloc((size_t)n * NUMLOOP_MAX_DEPTH * sizeof(int16_t));
    if (!st || !st_arr) { free(st); free(st_arr); free(insns); return 0; }

    int slot_type[256];
    for (int i = 0; i < 256; i++) slot_type[i] = NL_T_UNKNOWN;
    int converged = 0;
    for (int iter = 0; iter < 64; iter++) {
        SimResult r = simulate(insns, n, math_mode, slot_type, st, st_arr, 0);
        if (!r.ok) {
            if (getenv("COSMIC_NL_DEBUG")) fprintf(stderr, "[nl] sim0 fail insn=%d op=%d\n", r.bad, r.bad >= 0 ? insns[r.bad].op : -1);
            free(st); free(st_arr); free(insns); return 0;
        }
        if (!r.changed) { converged = 1; break; }
    }
    if (!converged) { free(st); free(st_arr); free(insns); return 0; }
    if (!resolve_params(insns, n, math_mode, slot_type)) {
        if (getenv("COSMIC_NL_DEBUG")) fprintf(stderr, "[nl] resolve_params fail\n");
        free(st); free(st_arr); free(insns); return 0;
    }
    SimResult fr = simulate(insns, n, math_mode, slot_type, st, st_arr, 2);
    if (!fr.ok) {
        if (getenv("COSMIC_NL_DEBUG")) fprintf(stderr, "[nl] sim2 fail insn=%d op=%d\n", fr.bad, fr.bad >= 0 ? insns[fr.bad].op : -1);
        free(st); free(st_arr); free(insns); return 0;
    }

    int used[256]; for (int i = 0; i < 256; i++) used[i] = 0;
    for (int i = 0; i < n; i++) {
        NumLoopInsn *in = &insns[i];
        if (in->op == OP_LOAD_LOCAL || in->op == OP_STORE_LOCAL) used[in->a] = 1;
    }
    int nlocals = 0, max_slot_used = -1, has_f32 = 0, has_int = 0, has_fp = 0;
    int n_numeric = 0, n_array = 0;
    for (int s = 0; s < 256; s++) {
        if (!used[s]) continue;
        int t = slot_type[s];
        if (t == NL_T_NUM || t == NL_T_UNKNOWN) { free(st); free(st_arr); free(insns); return 0; }
        if (nlocals >= NUMLOOP_MAX_LOCALS) { free(st); free(st_arr); free(insns); return 0; }
        if (t == NL_T_ARRAY) {
            if (n_array >= NUMLOOP_MAX_ARRAYS) { free(st); free(st_arr); free(insns); return 0; }
            n_array++;
        } else {
            if (n_numeric >= NUMLOOP_MAX_NUMERIC) { free(st); free(st_arr); free(insns); return 0; }
            if (t == NL_T_F32) has_f32 = 1;
            if (t == NL_T_INT) has_int = 1;
            if (t == NL_T_F64 || t == NL_T_F32 || t == NL_T_ANY) has_fp = 1;
            n_numeric++;
        }
        if (s > max_slot_used) max_slot_used = s;
        nlocals++;
    }
    if (nlocals == 0) { free(st); free(st_arr); free(insns); return 0; }

    out->start_pc = start;
    out->end_pc = end;
    out->insns = insns;
    out->ninsns = n;
    out->stack_types = st;
    out->nlocals = nlocals;
    out->max_slot = max_slot_used;
    out->max_depth = max_depth_seen;
    out->uses_f32 = has_f32 || math_mode == MATH_FLOAT32;
    out->has_fp = has_fp;
    out->has_int = has_int;
    out->backedge_pc = back_pc;
    out->backedge_is_cond = back_cond;
    out->math_mode = math_mode;
    for (int i = 0; i < 256; i++) out->slot_to_local[i] = -1;
    int li = 0, numi = 0, arri = 0;
    for (int s = 0; s < 256; s++) {
        if (!used[s]) continue;
        out->slot_to_local[s] = li;
        out->local_slot[li] = s;
        out->local_type[li] = (uint8_t)slot_type[s];
        out->local_is_array[li] = (int8_t)(slot_type[s] == NL_T_ARRAY ? 1 : 0);
        if (slot_type[s] == NL_T_ARRAY) {
            out->local_reg[li] = (int8_t)arri++;
            out->local_readonly[li] = 1;
        } else {
            out->local_reg[li] = (int8_t)numi++;
            out->local_readonly[li] = (uint8_t)(slot_type[s] == NL_T_ANY ? 1 : 0);
        }
        li++;
    }
    out->n_numeric = numi;
    out->n_array = arri;
    out->stack_arr = st_arr;
    return 1;
}
