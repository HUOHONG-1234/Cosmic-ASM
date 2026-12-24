/* v14 Nyx: C stage0 bytecode optimiser (mirrors native/front/asm/cosmicc.cos).
 *
 * The native compiler compiles each statement to CBC2 immediately; this file
 * decodes the emitted bytes back into an instruction list (using the operand
 * length table below), runs the same passes as the self-hosted optimiser in
 * the same order, and re-encodes once (jump/TRY_ENTER targets and function
 * entries are relocated; the line table is rebuilt from the per-instruction
 * source lines; OP_JUMP (63) carries a line number and is never relocated).
 *
 * -O0 never enters this file. Every rule is derived from native/vm/vm.c:
 * integer arithmetic wraps only in UINT32 mode, ADD/SUB/MUL overflow promotes
 * to bigint, IDIV/MOD use floor semantics and fault on division by zero,
 * shifts fault outside 0..63, and comparisons use exact integer compares for
 * two integer values. Rules that cannot be proven safe are skipped. */

#include "opt.h"
#include "cb.h"
#include "crypto.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- CBC1 instruction lengths (total bytes, including the opcode) ----
 * Source: native/isa/isa.h enum Opcode + native/back/disasm.c operand_len(). */
static const unsigned char OP_TOTAL_LEN[93] = {
    /*  0 NOP                */ 1,
    /*  1 PUSH_I64           */ 9,
    /*  2 PUSH_F64           */ 5,
    /*  3 PUSH_TEXT          */ 5,
    /*  4 PUSH_BIGINT        */ 5,
    /*  5 PUSH_NONE          */ 1,
    /*  6 POP                */ 1,
    /*  7 DUP                */ 1,
    /*  8 SWAP               */ 1,
    /*  9 LOAD_LOCAL         */ 5,
    /* 10 STORE_LOCAL        */ 5,
    /* 11 LOAD_GLOBAL        */ 5,
    /* 12 STORE_GLOBAL       */ 5,
    /* 13 DELETE_GLOBAL      */ 5,
    /* 14 LOAD_UPVAL         */ 5,
    /* 15 STORE_UPVAL        */ 5,
    /* 16 LOAD_LAST          */ 1,
    /* 17 LOAD_TAPE          */ 5,
    /* 18 ADD                */ 1,
    /* 19 SUB                */ 1,
    /* 20 MUL                */ 1,
    /* 21 DIV                */ 1,
    /* 22 IDIV               */ 1,
    /* 23 MOD                */ 1,
    /* 24 POW                */ 1,
    /* 25 NEG                */ 1,
    /* 26 BITAND             */ 1,
    /* 27 BITOR              */ 1,
    /* 28 BITXOR             */ 1,
    /* 29 SHL                */ 1,
    /* 30 SHR                */ 1,
    /* 31 BITNOT             */ 1,
    /* 32 EQ                 */ 1,
    /* 33 NE                 */ 1,
    /* 34 LT                 */ 1,
    /* 35 LE                 */ 1,
    /* 36 GT                 */ 1,
    /* 37 GE                 */ 1,
    /* 38 AND                */ 1,
    /* 39 OR                 */ 1,
    /* 40 NOT                */ 1,
    /* 41 CALL               */ 9,
    /* 42 JMP                */ 5,
    /* 43 JMP_IF_FALSE       */ 5,
    /* 44 JMP_IF_TRUE        */ 5,
    /* 45 RET                */ 1,
    /* 46 RET_NONE           */ 1,
    /* 47 SET_LAST           */ 1,
    /* 48 SET_LAST_STATUS    */ 2,
    /* 49 SET_LAST_NONE      */ 1,
    /* 50 PRINT              */ 9,
    /* 51 ARRAY              */ 5,
    /* 52 MATRIX             */ 5,
    /* 53 RECORD_NEW         */ 5,
    /* 54 FIELD_GET          */ 5,
    /* 55 SET_FIELD          */ 5,
    /* 56 START_BLOCK        */ 5,
    /* 57 DOG                */ 13,
    /* 58 KILL               */ 6,
    /* 59 SLEEP              */ 9,
    /* 60 EXIT               */ 5,
    /* 61 BASH               */ 9,
    /* 62 ASK                */ 10,
    /* 63 JUMP               */ 5,
    /* 64 REQUIRE_OK         */ 5,
    /* 65 TAPE_CREATE        */ 5,
    /* 66 TAPE_WRITE         */ 5,
    /* 67 TAPE_READ          */ 5,
    /* 68 TAPE_MOVE          */ 6,
    /* 69 GC_PIN             */ 5,
    /* 70 GC_UNPIN           */ 5,
    /* 71 THE_WORLD          */ 2,
    /* 72 LOCK_BEGIN         */ 9,
    /* 73 LOCK_END           */ 1,
    /* 74 PROTON             */ 9,
    /* 75 NUCLEAR_REACTOR    */ 9,
    /* 76 NEUTRON            */ 9,
    /* 77 NBOMB              */ 6,
    /* 78 CALLDLL            */ 5,
    /* 79 CDLL               */ 14,
    /* 80 EXTERN             */ 17,
    /* 81 BLOCK_END          */ 1,
    /* 82 LOAD_GLOBAL_SOFT   */ 5,
    /* 83 CONCAT             */ 5,
    /* 84 MATH_MODE          */ 2,
    /* 85 SET_ENCODING       */ 9,
    /* 86 MATCH_STATUS       */ 5,
    /* 87 MATCH_LAST_VALUE   */ 5,
    /* 88 MATCH_GLOBAL       */ 9,
    /* 89 TRY_ENTER          */ 9,
    /* 90 TRY_LEAVE          */ 1,
    /* 91 LOAD_INDEX         */ 1,
    /* 92 STORE_INDEX        */ 1,
};

typedef struct {
    const unsigned char *code;
    size_t code_len;
    int n;
    unsigned char *op;
    uint32_t *pc;
    uint32_t *len;    /* original instruction length (from old layout) */
    unsigned int *line; /* recorded source line */
    unsigned char *keep;
    unsigned char *target;
    unsigned char *frozen;
    uint32_t *newpc;
    uint32_t *olen;   /* 0 = use len[i], otherwise replacement instruction length */
    unsigned char **rep; /* optional replacement bytes for instruction i */
    int changed_final;
} Ir;

static uint32_t rd_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int64_t rd_i64(const unsigned char *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i);
    return (int64_t)v;
}
static void wr_u32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}
static void wr_i64(unsigned char *p, int64_t v) {
    uint64_t u = (uint64_t)v;
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)((u >> (8 * i)) & 0xFF);
}

/* ---------- instruction accessors (same semantics as cosmicc.cos) ---------- */
static int ir_n(const Ir *ir) { return ir->n; }

static int ir_next(const Ir *ir, int i) {
    int k = i + 1;
    while (k < ir->n && ir->keep[k] == 0) k++;
    return k >= ir->n ? -1 : k;
}

static const unsigned char *ir_cptr(const Ir *ir, int i) {
    return ir->rep[i] ? ir->rep[i] : ir->code + ir->pc[i];
}
static unsigned char *ir_ptr(Ir *ir, int i) {
    return ir->rep[i] ? ir->rep[i] : (unsigned char *)ir->code + ir->pc[i];
}
static uint32_t ir_u32(const Ir *ir, int i, uint32_t off) { return rd_u32(ir_cptr(ir, i) + off); }
static void ir_set_u32(Ir *ir, int i, uint32_t off, uint32_t v) { wr_u32(ir_ptr(ir, i) + off, v); }
static int64_t ir_i64(const Ir *ir, int i, uint32_t off) { return rd_i64(ir_cptr(ir, i) + off); }
static void ir_set_i64(Ir *ir, int i, uint32_t off, int64_t v) { wr_i64(ir_ptr(ir, i) + off, v); }
static void ir_put_u8(Ir *ir, int i, uint32_t off, unsigned char v) { ir_ptr(ir, i)[off] = v; }

/* Replace instruction i with arbitrary bytes (len is recorded in olen). */
static void ir_replace(Ir *ir, int i, const unsigned char *bytes, uint32_t len) {
    unsigned char *nb = (unsigned char *)malloc(len ? len : 1);
    if (len) memcpy(nb, bytes, len);
    free(ir->rep[i]);
    ir->rep[i] = nb;
    ir->olen[i] = len;
}

static uint32_t ir_emit_len(const Ir *ir, int i) {
    if (ir->rep[i]) return ir->olen[i];
    return ir->olen[i] ? ir->olen[i] : ir->len[i];
}

static int ir_find_ge(const Ir *ir, uint32_t pc) {
    int lo = 0, hi = ir->n;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (ir->pc[mid] < pc) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* instruction index a jump target lands on (first surviving instruction at/after pc) */
static int ir_target_of(const Ir *ir, uint32_t t) {
    int i = ir_find_ge(ir, t);
    while (i < ir->n && ir->keep[i] == 0) i++;
    return i;
}

static int ir_cur_op(const Ir *ir, int i) { return ir_cptr(ir, i)[0]; }

static void mark_pc(Ir *ir, uint32_t t) {
    if (t == 0xFFFFFFFFu) return;
    int idx = ir_target_of(ir, t);
    if (idx < ir->n) ir->target[idx] = 1;
}

static void mark_targets(Ir *ir) {
    for (int z = 0; z < ir->n; z++) ir->target[z] = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (op == 42 || op == 43 || op == 44) {
            mark_pc(ir, ir_u32(ir, i, 1));
        } else if (op == 89) {
            mark_pc(ir, ir_u32(ir, i, 1));
            mark_pc(ir, ir_u32(ir, i, 5));
        }
    }
    /* function entries are marked by the caller through target_entries */
}

/* ---------- O1 passes ---------- */

static int pass_jump_next(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] == 1 && ir->frozen[i] == 0 && ir_cur_op(ir, i) == 42) {
            int j = ir_target_of(ir, ir_u32(ir, i, 1));
            int k = ir_next(ir, i);
            if (k < 0) k = ir->n;
            if (j == k) {
                ir->keep[i] = 0;
                changed++;
            }
        }
    }
    return changed;
}

static int pass_thread(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] == 1 && ir->frozen[i] == 0) {
            int op = ir_cur_op(ir, i);
            if (op == 42 || op == 43 || op == 44) {
                uint32_t t = ir_u32(ir, i, 1);
                int j = ir_target_of(ir, t);
                if (j < ir->n && ir->keep[j] == 1 && ir->frozen[j] == 0 && ir_cur_op(ir, j) == 42) {
                    uint32_t t2 = ir_u32(ir, j, 1);
                    if (t2 != t) {
                        ir_set_u32(ir, i, 1, t2);
                        changed++;
                    }
                }
            }
        }
    }
    return changed;
}

/* JMP_IF_FALSE L1 / JMP L2 / L1:  ->  JMP_IF_TRUE L2 (and the JMP disappears) */
static int pass_branch_over_jump(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] == 1 && ir->frozen[i] == 0) {
            int op = ir_cur_op(ir, i);
            if (op == 43 || op == 44) {
                int k = ir_next(ir, i);
                if (k >= 0 && ir->keep[k] == 1 && ir->frozen[k] == 0 && ir_cur_op(ir, k) == 42 && ir->target[k] == 0) {
                    uint32_t t1 = ir_u32(ir, i, 1);
                    int after = ir_next(ir, k);
                    int j = ir_target_of(ir, t1);
                    if (after < 0) after = ir->n;
                    if (j == after) {
                        uint32_t t2 = ir_u32(ir, k, 1);
                        ir_put_u8(ir, i, 0, (unsigned char)(op == 43 ? 44 : 43));
                        ir_set_u32(ir, i, 1, t2);
                        ir->keep[k] = 0;
                        changed++;
                    }
                }
            }
        }
    }
    return changed;
}

/* Ops that neither read nor change the math mode and cannot raise on their own. */
static int mode_safe(int op) {
    return op >= 1 && op <= 10;
}

/* O3: wider redundant MATH_MODE elimination.  Instruction opcode ranges that
 * neither read the math mode nor fault, and cannot branch/observe state:
 *   0 NOP, 1..5 PUSH_*, 6..10 POP/DUP/SWAP/LOAD_LOCAL/STORE_LOCAL,
 *   14..15 LOAD/STORE_UPVAL, 46 RET_NONE? (RET consumes a value -> keep out),
 *   47..49 SET_LAST*
 * Any opcode not listed stops the scan (conservative). */
static int mode_safe_o3(int op) {
    return (op >= 0 && op <= 10) || op == 14 || op == 15 || (op >= 47 && op <= 49);
}

static int pass_math_mode_o3(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1 || ir->frozen[i] != 0 || ir_cur_op(ir, i) != 84 || ir->target[i] != 0) continue;
        int k = ir_next(ir, i);
        while (k >= 0) {
            if (ir->frozen[k] == 1) break;
            int kop = ir_cur_op(ir, k);
            if (kop == 84) {
                ir->keep[i] = 0;
                changed++;
                break;
            }
            if (ir->target[k] == 1) break;
            if (!mode_safe_o3(kop)) break;
            k = ir_next(ir, k);
        }
    }
    return changed;
}

static int pass_math_mode(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] == 1 && ir->frozen[i] == 0 && ir_cur_op(ir, i) == 84 && ir->target[i] == 0) {
            int k = ir_next(ir, i);
            while (k >= 0) {
                if (ir->frozen[k] == 1) break;
                int kop = ir_cur_op(ir, k);
                if (kop == 84) {
                    ir->keep[i] = 0;
                    changed++;
                    break;
                }
                if (ir->target[k] == 1) break;
                if (!mode_safe(kop)) break;
                k = ir_next(ir, k);
            }
        }
    }
    return changed;
}

/* PUSH_* followed by POP, NOP, DUP;POP and SWAP;SWAP do nothing. */
static int pass_push_pop(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] == 1 && ir->frozen[i] == 0) {
            int op = ir_cur_op(ir, i);
            if (op == 0 && ir->target[i] == 0) {
                ir->keep[i] = 0;
                changed++;
            } else if (op >= 1 && op <= 5 && ir->target[i] == 0) {
                int k = ir_next(ir, i);
                if (k >= 0 && ir->keep[k] == 1 && ir->frozen[k] == 0 && ir->target[k] == 0 && ir_cur_op(ir, k) == 6) {
                    ir->keep[i] = 0;
                    ir->keep[k] = 0;
                    changed++;
                }
            } else if ((op == 7 || op == 8) && ir->target[i] == 0) {
                int k = ir_next(ir, i);
                if (k >= 0 && ir->keep[k] == 1 && ir->frozen[k] == 0 && ir->target[k] == 0) {
                    /* DUP;POP (7,6) and SWAP;SWAP (8,8) are both stack neutral */
                    int ok = (op == 7 && ir_cur_op(ir, k) == 6) || (op == 8 && ir_cur_op(ir, k) == 8);
                    if (ok) {
                        ir->keep[i] = 0;
                        ir->keep[k] = 0;
                        changed++;
                    }
                }
            }
        }
    }
    return changed;
}

static int is_terminator(int op) {
    return op == 42 || op == 45 || op == 46 || op == 60 || op == 63;
}

static int pass_dead_code(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] == 1 && is_terminator(ir_cur_op(ir, i))) {
            int k = ir_next(ir, i);
            while (k >= 0 && ir->target[k] == 0 && ir->frozen[k] == 0) {
                ir->keep[k] = 0;
                changed++;
                k = ir_next(ir, k);
            }
        }
    }
    return changed;
}

static int ir_prev(const Ir *ir, int i) {
    int k = i - 1;
    while (k >= 0 && ir->keep[k] == 0) k--;
    return k;
}

/* STORE_LOCAL s ; LOAD_LOCAL s  ->  DUP ; STORE_LOCAL s (net stack + slot unchanged) */
static int pass_peephole(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1 || ir->frozen[i] != 0 || ir->target[i] != 0 || ir_cur_op(ir, i) != 10) continue;
        int j = ir_next(ir, i);
        if (j < 0 || ir->keep[j] != 1 || ir->frozen[j] != 0 || ir->target[j] != 0) continue;
        if (ir_cur_op(ir, j) != 9 || ir_u32(ir, i, 1) != ir_u32(ir, j, 1)) continue;
        ir_put_u8(ir, i, 0, 7); /* DUP (1 byte) */
        ir->olen[i] = 1;
        ir_put_u8(ir, j, 0, 10); /* STORE_LOCAL with the same slot operand */
        changed++;
    }
    return changed;
}

/* ---------- O1 CFG: delete unreachable basic blocks ---------- */
static int is_cf_boundary(int op) {
    return op == 42 || op == 43 || op == 44 || op == 45 || op == 46 || op == 60 ||
           op == 63 || op == 81 || op == 89 || op == 90;
}

static int pass_unreachable(Ir *ir, const OptInput *in) {
    int n = ir->n;
    unsigned char *live = (unsigned char *)calloc((size_t)n, 1);
    int *stack = (int *)malloc((size_t)n * sizeof(int));
    int top = 0;
    if (!live || !stack) { free(live); free(stack); return 0; }
    #define PUSH_LIVE(idx) do { \
        int _x = (idx); \
        if (_x >= 0 && _x < n && !live[_x]) { live[_x] = 1; stack[top++] = _x; } \
    } while (0)
    PUSH_LIVE(ir_target_of(ir, 0));
    for (int f = 0; f < in->nfuncs; f++) PUSH_LIVE(ir_target_of(ir, in->func_entries[f]));
    int abort_pass = 0;
    while (top > 0 && !abort_pass) {
        int i = stack[--top];
        int op = ir_cur_op(ir, i);
        if (op == 42) {
            PUSH_LIVE(ir_target_of(ir, ir_u32(ir, i, 1)));
        } else if (op == 43 || op == 44) {
            PUSH_LIVE(ir_target_of(ir, ir_u32(ir, i, 1)));
            PUSH_LIVE(ir_next(ir, i));
        } else if (op == 89) {
            uint32_t t1 = ir_u32(ir, i, 1), t2 = ir_u32(ir, i, 5);
            if (t1 != 0xFFFFFFFFu) PUSH_LIVE(ir_target_of(ir, t1));
            if (t2 != 0xFFFFFFFFu) PUSH_LIVE(ir_target_of(ir, t2));
            PUSH_LIVE(ir_next(ir, i));
        } else if (op == 63) {
            uint32_t line = ir_u32(ir, i, 1);
            uint32_t tpc = 0;
            int found = 0;
            for (int j = 0; j < in->nlt; j++) {
                if (in->line_num[j] == line && in->line_pc[j] < (uint32_t)ir->code_len) { tpc = in->line_pc[j]; found = 1; break; }
            }
            if (!found) { abort_pass = 1; break; }
            PUSH_LIVE(ir_target_of(ir, tpc));
        } else if (op == 45 || op == 46 || op == 60 || op == 81) {
            /* no successors */
        } else {
            PUSH_LIVE(ir_next(ir, i));
        }
    }
    #undef PUSH_LIVE
    int changed = 0;
    if (!abort_pass) {
        for (int i = 0; i < n; i++) {
            if (ir->keep[i] == 1 && !live[i]) { ir->keep[i] = 0; changed++; }
        }
    }
    free(live); free(stack);
    return changed;
}

/* ---------- O2 constant propagation / strength reduction ---------- */

typedef struct {
    int kind;      /* 0 unknown, 1 known V_INT, 2 known text constant */
    int ck;        /* 1 when val/cidx is known */
    int64_t val;
    uint32_t cidx;
    int simple;    /* instruction index of a single pure producer, or -1 */
} AbsVal;

static void ir_replace_push_i64(Ir *ir, int i, int64_t v) {
    unsigned char b[9];
    b[0] = 1;
    wr_i64(b + 1, v);
    ir_replace(ir, i, b, 9);
}
static void ir_replace_push_text(Ir *ir, int i, uint32_t idx) {
    unsigned char b[5];
    b[0] = 3;
    wr_u32(b + 1, idx);
    ir_replace(ir, i, b, 5);
}

static int pass_const_prop(Ir *ir, int initial_mode) {
    int n = ir->n;
    uint32_t maxslot = 0;
    int has_slot = 0;
    for (int i = 0; i < n; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (op == 9 || op == 10) {
            uint32_t s = ir_u32(ir, i, 1);
            if (s > maxslot) maxslot = s;
            has_slot = 1;
        }
    }
    if (has_slot && maxslot > 65535u) return 0;
    size_t nslots = (size_t)maxslot + 1;
    uint32_t *lgen = (uint32_t *)calloc(nslots, sizeof(uint32_t));
    unsigned char *lkind = (unsigned char *)calloc(nslots, 1);
    unsigned char *lck = (unsigned char *)calloc(nslots, 1);
    int64_t *lval = (int64_t *)calloc(nslots, sizeof(int64_t));
    uint32_t *lcidx = (uint32_t *)calloc(nslots, sizeof(uint32_t));
    if (!lgen || !lkind || !lck || !lval || !lcidx) {
        free(lgen); free(lkind); free(lck); free(lval); free(lcidx);
        return 0;
    }
    enum { SP_MAX = 64 };
    AbsVal st[SP_MAX];
    int sp = 0, synced = 1, changed = 0;
    uint32_t cgen = 1;
    int mode = (initial_mode >= 0 && initial_mode <= 5) ? initial_mode : 3;
    for (int i = 0; i < n; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (i == 0 || ir->target[i] == 1) { cgen++; sp = 0; synced = 1; }
        if (ir->frozen[i] == 1) {
            cgen++; sp = 0; synced = 0;
            if (is_cf_boundary(op)) { cgen++; sp = 0; synced = 1; }
            continue;
        }
        if (!synced) {
            if (is_cf_boundary(op)) { cgen++; sp = 0; synced = 1; }
            continue;
        }
        AbsVal a = {0, 0, 0, 0, -1}, b = {0, 0, 0, 0, -1};
        #define APOP(dst) do { \
            if (sp > 0) (dst) = st[--sp]; \
            else { (dst).kind = 0; (dst).ck = 0; (dst).val = 0; (dst).cidx = 0; (dst).simple = -1; } \
        } while (0)
        #define APUSH(v) do { \
            if (sp >= SP_MAX) { cgen++; sp = 0; synced = 0; } \
            else st[sp++] = (v); \
        } while (0)
        switch (op) {
            case 0: break;
            case 84: mode = ir_cptr(ir, i)[1]; break;
            case 1: {
                int64_t value = ir_i64(ir, i, 1);
                if (mode != 5 && sp > 0 && st[sp - 1].kind == 1) {
                    int m = ir_next(ir, i);
                    if (m >= 0 && ir->keep[m] == 1 && !ir->frozen[m] && !ir->target[m]) {
                        int mop = ir_cur_op(ir, m);
                        int arith_ok = (mode != 5);
                        int bit_ok = (mode == 0 || mode == 1 || mode == 2);
                        int ident = 0;
                        if ((mop == 18 || mop == 19) && arith_ok) ident = (value == 0);
                        else if (mop == 20 && arith_ok) ident = (value == 1);
                        else if ((mop == 27 || mop == 28 || mop == 29 || mop == 30) && bit_ok) ident = (value == 0);
                        else if (mop == 26 && bit_ok) ident = (value == -1);
                        if (ident) {
                            ir->keep[i] = 0;
                            ir->keep[m] = 0;
                            changed++;
                            break;
                        }
                        if (mop == 20 && value == 0 && st[sp - 1].simple >= 0) {
                            int pj = st[sp - 1].simple;
                            if (pj < i && ir->keep[pj] == 1 && !ir->frozen[pj] && !ir->target[pj] &&
                                ir_cur_op(ir, pj) == 9) {
                                ir_replace_push_i64(ir, pj, 0);
                                ir->keep[i] = 0;
                                ir->keep[m] = 0;
                                changed++;
                                st[sp - 1].kind = 1; st[sp - 1].ck = 1; st[sp - 1].val = 0;
                                st[sp - 1].cidx = 0; st[sp - 1].simple = pj;
                                break;
                            }
                        }
                    }
                }
                AbsVal v = {1, 1, value, 0, i};
                APUSH(v);
                break;
            }
            case 3: {
                AbsVal v = {2, 1, 0, ir_u32(ir, i, 1), i};
                APUSH(v);
                break;
            }
            case 2: case 4: case 5: {
                AbsVal v = {0, 0, 0, 0, -1};
                APUSH(v);
                break;
            }
            case 6: if (sp > 0) sp--; break;
            case 7: {
                if (sp > 0) { AbsVal v = st[sp - 1]; v.simple = -1; APUSH(v); }
                else { AbsVal v = {0, 0, 0, 0, -1}; APUSH(v); }
                break;
            }
            case 8: {
                if (sp >= 2) { AbsVal t = st[sp - 1]; st[sp - 1] = st[sp - 2]; st[sp - 2] = t; }
                else { sp = 0; }
                break;
            }
            case 9: {
                uint32_t slot = ir_u32(ir, i, 1);
                if (slot <= maxslot && lgen[slot] == cgen) {
                    if (lck[slot] && lkind[slot] == 1) {
                        int64_t val = lval[slot];
                        ir_replace_push_i64(ir, i, val);
                        AbsVal v = {1, 1, val, 0, i};
                        APUSH(v);
                        changed++;
                    } else if (lck[slot] && lkind[slot] == 2) {
                        uint32_t ci = lcidx[slot];
                        ir_replace_push_text(ir, i, ci);
                        AbsVal v = {2, 1, 0, ci, i};
                        APUSH(v);
                        changed++;
                    } else {
                        AbsVal v = {lkind[slot] & 1, 0, 0, 0, i};
                        APUSH(v);
                    }
                } else {
                    AbsVal v = {0, 0, 0, 0, -1};
                    APUSH(v);
                }
                break;
            }
            case 10: {
                uint32_t slot = ir_u32(ir, i, 1);
                APOP(a);
                if (slot <= maxslot) {
                    lgen[slot] = cgen;
                    lkind[slot] = (unsigned char)(a.kind & 3);
                    lck[slot] = (unsigned char)(a.ck & 1);
                    lval[slot] = a.val;
                    lcidx[slot] = a.cidx;
                }
                break;
            }
            case 11: case 14: case 16: case 17: case 82: case 86: case 87: case 88: {
                AbsVal v = {0, 0, 0, 0, -1};
                APUSH(v);
                break;
            }
            case 12: APOP(a); break;
            case 13: break;
            case 15: APOP(a); cgen++; sp = 0; synced = 0; break;
            case 47: APOP(a); break;
            case 48: case 49: break;
            case 50: {
                uint32_t np = ir_u32(ir, i, 5);
                if (np >= (uint32_t)sp) sp = 0; else sp -= (int)np;
                break;
            }
            case 51: case 52: case 53: {
                uint32_t cnt = ir_u32(ir, i, 1);
                if (cnt >= (uint32_t)sp) sp = 0; else sp -= (int)cnt;
                AbsVal v = {0, 0, 0, 0, -1};
                APUSH(v);
                break;
            }
            case 54: APOP(a); { AbsVal v = {0,0,0,0,-1}; APUSH(v); } break;
            case 55: APOP(b); APOP(a); { AbsVal v = {0,0,0,0,-1}; APUSH(v); } break;
            case 83: {
                uint32_t cnt = ir_u32(ir, i, 1);
                if (cnt >= (uint32_t)sp) sp = 0; else sp -= (int)cnt;
                AbsVal v = {0, 0, 0, 0, -1};
                APUSH(v);
                break;
            }
            case 41: {
                uint32_t argc = ir_u32(ir, i, 5);
                if (argc >= (uint32_t)sp) sp = 0; else sp -= (int)argc;
                cgen++;
                AbsVal v = {0, 0, 0, 0, -1};
                APUSH(v);
                break;
            }
            case 18: case 19: case 20: case 21: case 22: case 23: case 24:
            case 26: case 27: case 28: case 29: case 30:
            case 32: case 33: case 34: case 35: case 36: case 37:
            case 38: case 39: {
                APOP(b); APOP(a);
                int rk = 0;
                if (op >= 32 && op <= 39) rk = 1;
                else if (op >= 26 && op <= 30 && (mode == 0 || mode == 1 || mode == 2) && a.kind == 1 && b.kind == 1) rk = 1;
                AbsVal v = {rk, 0, 0, 0, -1};
                APUSH(v);
                break;
            }
            case 25: case 31: case 40: {
                APOP(a);
                int rk = 0;
                if (op == 40) rk = 1;
                else if (op == 31 && (mode == 0 || mode == 1 || mode == 2) && a.kind == 1) rk = 1;
                AbsVal v = {rk, 0, 0, 0, -1};
                APUSH(v);
                break;
            }
            case 42: case 43: case 44: case 45: case 46: case 60: case 63:
            case 81: case 89: case 90:
                break;
            default:
                cgen++; sp = 0; synced = 0;
                break;
        }
        #undef APOP
        #undef APUSH
        if (is_cf_boundary(op)) {
            cgen++; sp = 0; synced = 1;
        }
    }
    free(lgen); free(lkind); free(lck); free(lval); free(lcidx);
    return changed;
}

typedef struct {
    uint32_t (*add_text_const)(void *ud, const char *s);
    uint32_t (*add_f64_bits)(void *ud, uint64_t bits);
    const char *(*const_text_at)(void *ud, uint32_t idx);
    int (*const_f64_bits_at)(void *ud, uint32_t idx, uint64_t *bits);
    void *ud;
} ConstHooks;

/* ---------- O2 pure builtin precomputation ---------- */

static void hex_lower(const unsigned char *data, size_t n, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = hx[data[i] >> 4];
        out[i * 2 + 1] = hx[data[i] & 15];
    }
    out[n * 2] = 0;
}

/* Returns 1 when the call is a whitelisted pure builtin and all arguments are
 * literal constants of the right type; evaluates into `out_kind` (1 int, 2 text),
 * `out_i` or `out_text` (malloc'd, caller frees). Returns 0 to keep the call. */
static int eval_pure_builtin(const char *name, int argc, int *arg_op, int64_t *arg_i,
                             const char **arg_t, int *out_kind, int64_t *out_i, char **out_text) {
    *out_kind = 0;
    *out_text = NULL;
    #define IS(s) str_ieq(name, s)
    if (IS("strlen")) {
        if (argc != 1 || arg_op[0] != 3 || !arg_t[0]) return 0;
        *out_kind = 1; *out_i = (int64_t)utf8_length(arg_t[0]); return 1;
    }
    if (IS("chr")) {
        if (argc != 1 || arg_op[0] != 1) return 0;
        int64_t cp = arg_i[0];
        if (cp < 1 || cp > 0x10FFFF) return 0;
        char buf[8]; int n = 0;
        if (cp < 0x80) buf[n++] = (char)cp;
        else if (cp < 0x800) { buf[n++] = (char)(0xC0 | (cp >> 6)); buf[n++] = (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { buf[n++] = (char)(0xE0 | (cp >> 12)); buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); buf[n++] = (char)(0x80 | (cp & 0x3F)); }
        else { buf[n++] = (char)(0xF0 | (cp >> 18)); buf[n++] = (char)(0x80 | ((cp >> 12) & 0x3F)); buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); buf[n++] = (char)(0x80 | (cp & 0x3F)); }
        buf[n] = 0;
        *out_kind = 2; *out_text = xstrdup(buf); return 1;
    }
    if (IS("ord")) {
        if (argc != 1 || arg_op[0] != 3 || !arg_t[0] || !arg_t[0][0]) return 0;
        const unsigned char *s = (const unsigned char *)arg_t[0];
        size_t sl = strlen((const char *)s);
        size_t need = 1;
        if (s[0] < 0x80) need = 1;
        else if ((s[0] & 0xE0) == 0xC0) need = 2;
        else if ((s[0] & 0xF0) == 0xE0) need = 3;
        else need = 4;
        if (sl < need) return 0;
        uint32_t cp;
        if (s[0] < 0x80) cp = s[0];
        else if ((s[0] & 0xE0) == 0xC0) cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        else if ((s[0] & 0xF0) == 0xE0) cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        else cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        *out_kind = 1; *out_i = (int64_t)cp; return 1;
    }
    if (IS("abs")) {
        if (argc != 1 || arg_op[0] != 1) return 0;
        if (arg_i[0] == INT64_MIN) return 0;
        *out_kind = 1; *out_i = arg_i[0] < 0 ? -arg_i[0] : arg_i[0]; return 1;
    }
    if (IS("clamp")) {
        if (argc != 3 || arg_op[0] != 1 || arg_op[1] != 1 || arg_op[2] != 1) return 0;
        int64_t x = arg_i[0], lo = arg_i[1], hi = arg_i[2];
        if (lo > hi) return 0;
        if (x < lo) x = lo;
        if (x > hi) x = hi;
        *out_kind = 1; *out_i = x; return 1;
    }
    if (IS("gcd")) {
        if (argc != 2 || arg_op[0] != 1 || arg_op[1] != 1) return 0;
        uint64_t ua = arg_i[0] < 0 ? (uint64_t)0 - (uint64_t)arg_i[0] : (uint64_t)arg_i[0];
        uint64_t ub = arg_i[1] < 0 ? (uint64_t)0 - (uint64_t)arg_i[1] : (uint64_t)arg_i[1];
        while (ub != 0) { uint64_t t = ua % ub; ua = ub; ub = t; }
        *out_kind = 1; *out_i = (int64_t)ua; return 1;
    }
    if (IS("crc32")) {
        if (argc != 1 || arg_op[0] != 3 || !arg_t[0]) return 0;
        *out_kind = 1; *out_i = (int64_t)crc32_compute(arg_t[0], strlen(arg_t[0])); return 1;
    }
    if (IS("hex_encode")) {
        if (argc != 1 || arg_op[0] != 3 || !arg_t[0]) return 0;
        size_t n = strlen(arg_t[0]);
        char *o = (char *)xcalloc(2 * n + 1, 1);
        cosmic_hex_encode((const unsigned char *)arg_t[0], n, o);
        *out_kind = 2; *out_text = o; return 1;
    }
    if (IS("base64_encode") || IS("base64url_encode")) {
        if (argc != 1 || arg_op[0] != 3 || !arg_t[0]) return 0;
        size_t n = strlen(arg_t[0]);
        char *o = (char *)xcalloc(4 * ((n + 2) / 3) + 1, 1);
        int url = IS("base64url_encode");
        cosmic_base64_encode((const unsigned char *)arg_t[0], n, url, !url, o);
        *out_kind = 2; *out_text = o; return 1;
    }
    if (IS("base32_encode")) {
        if (argc != 1 || arg_op[0] != 3 || !arg_t[0]) return 0;
        size_t n = strlen(arg_t[0]);
        char *o = (char *)xcalloc(8 * ((n + 4) / 5) + 1, 1);
        cosmic_base32_encode((const unsigned char *)arg_t[0], n, o);
        *out_kind = 2; *out_text = o; return 1;
    }
    if (IS("sha256_hex") || IS("sha512_hex") || IS("sha3_256_hex")) {
        if (argc != 1 || arg_op[0] != 3 || !arg_t[0]) return 0;
        unsigned char d[64];
        size_t dn = 32;
        if (IS("sha256_hex")) cosmic_sha256(arg_t[0], strlen(arg_t[0]), d);
        else if (IS("sha512_hex")) { cosmic_sha512(arg_t[0], strlen(arg_t[0]), d); dn = 64; }
        else cosmic_sha3_256(arg_t[0], strlen(arg_t[0]), d);
        char *o = (char *)xcalloc(dn * 2 + 1, 1);
        hex_lower(d, dn, o);
        *out_kind = 2; *out_text = o; return 1;
    }
    if (IS("hmac_sha256_hex")) {
        if (argc != 2 || arg_op[0] != 3 || arg_op[1] != 3 || !arg_t[0] || !arg_t[1]) return 0;
        unsigned char d[32];
        cosmic_hmac_sha256((const unsigned char *)arg_t[0], strlen(arg_t[0]),
                           (const unsigned char *)arg_t[1], strlen(arg_t[1]), d);
        char *o = (char *)xcalloc(65, 1);
        hex_lower(d, 32, o);
        *out_kind = 2; *out_text = o; return 1;
    }
    #undef IS
    return 0;
}

static int pass_builtin_precompute(Ir *ir, const ConstHooks *ch, const OptInput *in) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1 || ir->frozen[i] != 0 || ir->target[i] != 0) continue;
        if (ir_cur_op(ir, i) != 41) continue;
        uint32_t argc = ir_u32(ir, i, 5);
        if (argc < 1 || argc > 3) continue;
        uint32_t name_idx = ir_u32(ir, i, 1);
        const char *name = ch->const_text_at(ch->ud, name_idx);
        if (!name) continue;
        if (in->has_func && in->has_func(in->ud, name)) continue;
        int args[3];
        int ok = 1;
        int p = i;
        for (int a = (int)argc - 1; a >= 0; a--) {
            p = ir_prev(ir, p);
            if (p < 0 || ir->keep[p] != 1 || ir->frozen[p] != 0 || ir->target[p] != 0) { ok = 0; break; }
            args[a] = p;
        }
        if (!ok) continue;
        int arg_op[3]; int64_t arg_i[3]; const char *arg_t[3];
        for (uint32_t a = 0; a < argc; a++) {
            arg_i[a] = 0; arg_t[a] = NULL;
            int ao = ir_cur_op(ir, args[a]);
            arg_op[a] = ao;
            if (ao == 1) arg_i[a] = ir_i64(ir, args[a], 1);
            else if (ao == 3) {
                arg_t[a] = ch->const_text_at(ch->ud, ir_u32(ir, args[a], 1));
                if (!arg_t[a]) { ok = 0; break; }
            } else { ok = 0; break; }
        }
        if (!ok) continue;
        int out_kind = 0; int64_t out_i = 0; char *out_text = NULL;
        if (!eval_pure_builtin(name, (int)argc, arg_op, arg_i, arg_t, &out_kind, &out_i, &out_text)) continue;
        if (out_kind == 1) {
            ir_replace_push_i64(ir, args[0], out_i);
        } else {
            uint32_t ci = ch->add_text_const(ch->ud, out_text ? out_text : "");
            ir_replace_push_text(ir, args[0], ci);
        }
        free(out_text);
        for (uint32_t a = 1; a < argc; a++) ir->keep[args[a]] = 0;
        ir->keep[i] = 0;
        changed++;
    }
    return changed;
}

/* ---------- O2 immutable-global constant propagation (basic-block conservative) ---------- */

typedef struct {
    uint32_t name;
    int kind;
    int64_t val;
    uint32_t cidx;
    int immutable;
} GlobalConst;

static int pass_global_const(Ir *ir, const OptInput *in, const ConstHooks *ch) {
    int nc = in->nconsts;
    if (nc <= 0) return 0;
    int *store_cnt = (int *)calloc((size_t)nc, sizeof(int));
    if (!store_cnt) return 0;
    int bail = 0;
    for (int i = 0; i < ir->n && !bail; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (op == 12) {
            uint32_t nm = ir_u32(ir, i, 1);
            if ((int)nm >= nc) { bail = 1; break; }
            store_cnt[nm]++;
        } else if (op == 13 || op == 58 || op == 85) {
            bail = 1;
        }
    }
    if (bail) { free(store_cnt); return 0; }
    GlobalConst tab[32];
    int ntab = 0, changed = 0;
    (void)ch;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (i == 0 || ir->target[i] == 1) ntab = 0;
        if (ir->frozen[i] == 1) { ntab = 0; continue; }
        if (op == 12) {
            uint32_t nm = ir_u32(ir, i, 1);
            int w = 0;
            for (int e = 0; e < ntab; e++) {
                if (tab[e].name == nm) continue;
                tab[w++] = tab[e];
            }
            ntab = w;
            int p = ir_prev(ir, i);
            if (p >= 0 && ir->keep[p] == 1 && ir->frozen[p] == 0) {
                int pop = ir_cur_op(ir, p);
                if ((pop == 1 || pop == 3) && ntab < 32 && (int)nm < nc) {
                    GlobalConst g;
                    g.name = nm;
                    g.kind = (pop == 1) ? 1 : 2;
                    g.val = (pop == 1) ? ir_i64(ir, p, 1) : 0;
                    g.cidx = (pop == 3) ? ir_u32(ir, p, 1) : 0;
                    g.immutable = (store_cnt[nm] == 1);
                    tab[ntab++] = g;
                }
            }
        } else if (op == 11) {
            uint32_t nm = ir_u32(ir, i, 1);
            for (int e = 0; e < ntab; e++) {
                if (tab[e].name != nm) continue;
                if (tab[e].kind == 1) { ir_replace_push_i64(ir, i, tab[e].val); changed++; }
                else if (tab[e].kind == 2) { ir_replace_push_text(ir, i, tab[e].cidx); changed++; }
                break;
            }
        } else if (op == 41) {
            int w = 0;
            for (int e = 0; e < ntab; e++) {
                if (tab[e].immutable) tab[w++] = tab[e];
            }
            ntab = w;
        } else if (is_cf_boundary(op)) {
            ntab = 0;
        } else if ((op >= 1 && op <= 10) || op == 14 || op == 15 || op == 16 || op == 17 ||
                   (op >= 18 && op <= 40) || (op >= 47 && op <= 55) ||
                   op == 82 || op == 83 || op == 84 || op == 86 || op == 87 || op == 88) {
            /* pure w.r.t. globals */
        } else {
            ntab = 0;
        }
    }
    free(store_cnt);
    return changed;
}

/* ---------- O2 constant folding ---------- */

static int is_foldable(int op) {
    if (op == 18 || op == 19 || op == 20) return 1;
    if (op == 22 || op == 23 || op == 24) return 1;
    if (op == 26 || op == 27 || op == 28 || op == 29 || op == 30) return 1;
    if (op >= 32 && op <= 37) return 1;
    return 0;
}

static int64_t mask_mode(int64_t v, int mode) {
    if (mode == 2) return (int64_t)((uint64_t)v & 0xFFFFFFFFULL);
    return v;
}

/* Fold a op b for integer operands using VM semantics; returns 1 and *out when safe. */
static int fold_binary(int op, int64_t a, int64_t b, int mode, int64_t *out) {
    if (mode == 5) return 0; /* bigint mode keeps bigint promotion semantics */
    /* VM rejects bitwise/shift ops outside integer math modes; keep the runtime error. */
    if (op >= 26 && op <= 30 && !(mode == 0 || mode == 1 || mode == 2)) return 0;
    if (op == 32) { *out = (a == b); return 1; }
    if (op == 33) { *out = (a != b); return 1; }
    if (op == 34) { *out = (a < b); return 1; }
    if (op == 35) { *out = (a <= b); return 1; }
    if (op == 36) { *out = (a > b); return 1; }
    if (op == 37) { *out = (a >= b); return 1; }
    if (op == 26) { *out = mask_mode(a & b, mode); return 1; }
    if (op == 27) { *out = mask_mode(a | b, mode); return 1; }
    if (op == 28) { *out = mask_mode(a ^ b, mode); return 1; }
    if (op == 29) {
        if (b < 0 || b > 63) return 0; /* VM faults: preserve the runtime error */
        int64_t r = (int64_t)((uint64_t)a << b);
        *out = mask_mode(r, mode);
        return 1;
    }
    if (op == 30) {
        if (b < 0 || b > 63) return 0;
        if (mode == 2) *out = (int64_t)(((uint64_t)a & 0xFFFFFFFFULL) >> b);
        else *out = a >> b;
        return 1;
    }
    if (op == 22 || op == 23) {
        if (b == 0) return 0; /* keep division-by-zero fault */
        if (a > 1073741824LL || a < -1073741824LL || b > 1073741824LL || b < -1073741824LL) return 0;
        if (op == 22) {
            int64_t q = a / b, r = a % b;
            if (r != 0 && ((r < 0) != (b < 0))) q -= 1;
            *out = mask_mode(q, mode);
        } else {
            int64_t r = a % b;
            if (r != 0 && ((r < 0) != (b < 0))) r += b;
            *out = mask_mode(r, mode);
        }
        return 1;
    }
    if (op == 24) {
        /* only small non-negative exponents whose result is an exact int64 */
        if (b < 0 || b > 5 || a < -1000 || a > 1000) return 0;
        int64_t r = 1;
        for (int64_t k = 0; k < b; k++) r *= a;
        *out = mask_mode(r, mode);
        return 1;
    }
    if (a > 1073741824LL || a < -1073741824LL || b > 1073741824LL || b < -1073741824LL) return 0;
    if (op == 18) { *out = mask_mode(a + b, mode); return 1; }
    if (op == 19) { *out = mask_mode(a - b, mode); return 1; }
    if (op == 20) { *out = mask_mode(a * b, mode); return 1; }
    return 0;
}

static int fold_unary(int op, int64_t a, int mode, int64_t *out) {
    if (mode == 5) return 0;
    if (op == 25) {
        if (a == INT64_MIN) return 0; /* INT64_MIN negates to bigint */
        *out = mask_mode(-a, mode);
        return 1;
    }
    if (op == 31) {
        if (!(mode == 0 || mode == 1 || mode == 2)) return 0; /* float/complex fault */
        int64_t r = ~a;
        if (mode == 2) r = (int64_t)((uint64_t)r & 0xFFFFFFFFULL);
        *out = r;
        return 1;
    }
    if (op == 40) {
        *out = (a == 0) ? 1 : 0; /* v_truthy(V_INT) */
        return 1;
    }
    return 0;
}

static int pass_const_fold(Ir *ir, const ConstHooks *ch, int initial_mode) {
    int changed = 0;
    int mode = (initial_mode >= 0 && initial_mode <= 5) ? initial_mode : 3;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (op == 84) {
            mode = ir_cptr(ir, i)[1];
            continue;
        }
        if (ir->frozen[i] == 1) continue;
        if (op != 1 || ir->target[i] != 0) continue;
        int k = ir_next(ir, i);
        if (k < 0 || ir->keep[k] != 1 || ir->frozen[k] != 0) continue;
        if (ir_cur_op(ir, k) == 1 && ir->target[k] == 0) {
            int m = ir_next(ir, k);
            if (m >= 0 && ir->keep[m] == 1 && ir->frozen[m] == 0 && ir->target[m] == 0) {
                int mop = ir_cur_op(ir, m);
                int64_t a = ir_i64(ir, i, 1);
                int64_t b = ir_i64(ir, k, 1);
                if (mop == 21) {
                    /* DIV is always floating division; keep ±2^30 so both ints are exact doubles */
                    if (mode != 5 && b != 0 && a >= -1073741824LL && a <= 1073741824LL &&
                        b >= -1073741824LL && b <= 1073741824LL) {
                        double d = (double)a / (double)b;
                        uint64_t bits;
                        memcpy(&bits, &d, 8);
                        uint32_t ci = ch->add_f64_bits(ch->ud, bits);
                        ir_put_u8(ir, i, 0, 2); /* PUSH_F64 (5 bytes) replaces PUSH_I64 (9 bytes) */
                        ir_set_u32(ir, i, 1, ci);
                        ir->olen[i] = 5;
                        ir->keep[k] = 0;
                        ir->keep[m] = 0;
                        changed++;
                        continue;
                    }
                } else if (is_foldable(mop)) {
                    int64_t v;
                    if (fold_binary(mop, a, b, mode, &v)) {
                        ir_set_i64(ir, i, 1, v);
                        ir->keep[k] = 0;
                        ir->keep[m] = 0;
                        changed++;
                        continue;
                    }
                }
            }
        }
        /* unary fold: PUSH_I64 a ; NEG/BITNOT/NOT */
        if (ir_cur_op(ir, k) == 25 || ir_cur_op(ir, k) == 31 || ir_cur_op(ir, k) == 40) {
            if (ir->target[k] == 0) {
                int64_t v;
                if (fold_unary(ir_cur_op(ir, k), ir_i64(ir, i, 1), mode, &v)) {
                    ir_set_i64(ir, i, 1, v);
                    ir->keep[k] = 0;
                    changed++;
                }
            }
        }
    }
    return changed;
}

/* PUSH_I64 0 ; JMP_IF_FALSE t -> deleted; PUSH_I64 v ; JMP_IF_FALSE t -> JMP t */
static int pass_const_branch(Ir *ir) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] == 1 && ir->frozen[i] == 0 && ir_cur_op(ir, i) == 1 && ir->target[i] == 0) {
            int k = ir_next(ir, i);
            if (k >= 0 && ir->keep[k] == 1 && ir->frozen[k] == 0 && ir->target[k] == 0) {
                int kop = ir_cur_op(ir, k);
                if (kop == 43 || kop == 44) {
                    int64_t v = ir_i64(ir, i, 1);
                    int taken = (kop == 43) ? (v == 0) : (v != 0);
                    ir->keep[i] = 0;
                    if (taken) ir_put_u8(ir, k, 0, 42);
                    else ir->keep[k] = 0;
                    changed++;
                }
            }
        }
    }
    return changed;
}

/* PUSH_TEXT a1 ; ... ; PUSH_TEXT an ; CONCAT n -> PUSH_TEXT (a1+...+an) */
static int pass_const_text(Ir *ir, const ConstHooks *ch) {
    int changed = 0;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1 || ir->frozen[i] != 0 || ir->target[i] != 0 || ir_cur_op(ir, i) != 3) continue;
        int count = 0;
        int ok = 1;
        int k = i;
        char *acc = NULL;
        size_t acc_len = 0;
        while (k >= 0 && ir->keep[k] == 1 && ir->frozen[k] == 0 && ir->target[k] == 0 && ir_cur_op(ir, k) == 3) {
            if (count >= 1024) { ok = 0; break; }
            uint32_t idx = ir_u32(ir, k, 1);
            const char *s = ch->const_text_at(ch->ud, idx);
            if (!s) { ok = 0; break; }
            size_t sl = strlen(s);
            char *na = (char *)realloc(acc, acc_len + sl + 1);
            if (!na) { ok = 0; break; }
            acc = na;
            memcpy(acc + acc_len, s, sl + 1);
            acc_len += sl;
            count++;
            k = ir_next(ir, k);
        }
        if (ok && count >= 2 && k >= 0 && ir->keep[k] == 1 && ir->frozen[k] == 0 && ir->target[k] == 0 &&
            ir_cur_op(ir, k) == 83 && ir_u32(ir, k, 1) == (uint32_t)count) {
            uint32_t ci = ch->add_text_const(ch->ud, acc ? acc : "");
            ir_set_u32(ir, i, 1, ci);
            int j = ir_next(ir, i);
            for (int d = 1; d < count && j >= 0; d++) {
                int nxt = ir_next(ir, j);
                ir->keep[j] = 0;
                j = nxt;
            }
            if (j == k) ir->keep[k] = 0;
            changed++;
        }
        free(acc);
    }
    return changed;
}

/* ---------- O3: floating-point constant folding ---------- */

static int op_is_float_cmp(int op) { return op >= 32 && op <= 37; }

static int f64_put_const(Ir *ir, const ConstHooks *ch, int i, double value) {
    uint64_t bits;
    memcpy(&bits, &value, 8);
    uint32_t ci = ch->add_f64_bits(ch->ud, bits);
    unsigned char b[5];
    b[0] = 2; /* PUSH_F64 */
    wr_u32(b + 1, ci);
    ir_replace(ir, i, b, 5);
    ir->olen[i] = 5;
    return 1;
}

/* Fold PUSH_F64 a ; PUSH_F64 b ; op for ADD/SUB/MUL/DIV and comparisons.
 * Only finite operands with finite results are folded (NaN/Inf must fault or
 * propagate like the VM at runtime).  FLOAT32 (mode 6) rounds both operands
 * and the result through binary32 exactly like the VM. */
static int pass_o3_float_fold(Ir *ir, const ConstHooks *ch, int initial_mode) {
    int changed = 0;
    int mode = (initial_mode >= 0 && initial_mode <= 6) ? initial_mode : 3;
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (op == 84) {
            mode = ir_cptr(ir, i)[1];
            continue;
        }
        if (ir->frozen[i] != 0 || op != 2 || ir->target[i] != 0) continue;
        if (mode != 3 && mode != 6) continue;
        int k = ir_next(ir, i);
        if (k < 0 || ir->keep[k] != 1 || ir->frozen[k] != 0 || ir->target[k] != 0 || ir_cur_op(ir, k) != 2) continue;
        int kk = ir_next(ir, k);
        if (kk < 0 || ir->keep[kk] != 1 || ir->frozen[kk] != 0 || ir->target[kk] != 0) continue;
        int kop = ir_cur_op(ir, kk);
        if (!(kop == 18 || kop == 19 || kop == 20 || kop == 21 || op_is_float_cmp(kop) || kop == 25)) continue;
        if (kop == 25) continue; /* NEG: handled only for direct PUSH_F64;NEG below */
        double a = 0, b = 0;
        {
            uint32_t ci = ir_u32(ir, i, 1);
            uint64_t bits = 0;
            /* const pool bits: read via const_text_at side channel is not
             * available; use the helper hook added for O3 (see OptInput). */
            if (!ch->const_f64_bits_at) continue;
            if (ch->const_f64_bits_at(ch->ud, ci, &bits) != 1) continue;
            memcpy(&a, &bits, 8);
            ci = ir_u32(ir, k, 1);
            if (ch->const_f64_bits_at(ch->ud, ci, &bits) != 1) continue;
            memcpy(&b, &bits, 8);
        }
        int is32 = (mode == 6);
        if (is32) { a = (double)(float)a; b = (double)(float)b; }
        int folded = 0;
        double r = 0;
        if (kop == 18 || kop == 19 || kop == 20 || kop == 21) {
            if (kop == 21 && b == 0.0) continue; /* keep div-by-zero fault */
            if (is32) {
                float fa = (float)a, fb = (float)b;
                if (kop == 18) r = (double)(fa + fb);
                else if (kop == 19) r = (double)(fa - fb);
                else if (kop == 20) r = (double)(fa * fb);
                else r = (double)(fa / fb);
            } else {
                if (kop == 18) r = a + b;
                else if (kop == 19) r = a - b;
                else if (kop == 20) r = a * b;
                else r = a / b;
            }
            if (!isfinite(r)) continue;
            if (is32 && !isfinite((float)r)) continue;
            folded = 1;
        } else if (op_is_float_cmp(kop)) {
            /* IEEE semantics: all finite operands, so NaN worries vanish. */
            if (!isfinite(a) || !isfinite(b)) continue;
            int eq = (a == b), lt = (a < b), gt = (a > b), le = (a <= b), ge = (a >= b);
            int v = (kop == 32) ? eq : (kop == 33) ? !eq : (kop == 34) ? lt :
                    (kop == 35) ? le : (kop == 36) ? gt : ge;
            unsigned char buf[9];
            buf[0] = 1;
            wr_i64(buf + 1, v);
            ir_replace(ir, i, buf, 9);
            ir->keep[k] = 0;
            ir->keep[kk] = 0;
            changed++;
            continue;
        }
        if (folded) {
            uint64_t bits;
            memcpy(&bits, &r, 8);
            uint32_t ci = ch->add_f64_bits(ch->ud, bits);
            unsigned char buf[5];
            buf[0] = 2;
            wr_u32(buf + 1, ci);
            ir_replace(ir, i, buf, 5);
            ir->olen[i] = 5;
            ir->keep[k] = 0;
            ir->keep[kk] = 0;
            changed++;
        }
    }
    /* PUSH_F64 ; NEG  ->  PUSH_F64 (-v) */
    for (int i = 0; i < ir->n; i++) {
        if (ir->keep[i] != 1 || ir->frozen[i] != 0 || ir_cur_op(ir, i) != 2 || ir->target[i] != 0) continue;
        int k = ir_next(ir, i);
        if (k < 0 || ir->keep[k] != 1 || ir->frozen[k] != 0 || ir->target[k] != 0 || ir_cur_op(ir, k) != 25) continue;
        uint32_t ci = ir_u32(ir, i, 1);
        uint64_t bits = 0;
        if (!ch->const_f64_bits_at || ch->const_f64_bits_at(ch->ud, ci, &bits) != 1) continue;
        double v;
        memcpy(&v, &bits, 8);
        if (!isfinite(v)) continue;
        v = -v;
        memcpy(&bits, &v, 8);
        uint32_t ni = ch->add_f64_bits(ch->ud, bits);
        ir_set_u32(ir, i, 1, ni);
        ir->keep[k] = 0;
        changed++;
    }
    (void)f64_put_const;
    return changed;
}

/* ---------- O3: limited copy propagation (LOAD_LOCAL a ; STORE_LOCAL b) ---------- */

/* Within a straight-line segment (no targets, no branches/calls/unknown ops),
 * remember `b = a` copies and rewrite later `LOAD_LOCAL b` to `LOAD_LOCAL a`
 * while neither side is overwritten.  Copies are dropped on any opaque op. */
static int pass_o3_copy_prop(Ir *ir) {
    int n = ir->n;
    int maxslot = 0;
    for (int i = 0; i < n; i++) {
        if (ir->keep[i] == 1 && (ir_cur_op(ir, i) == 9 || ir_cur_op(ir, i) == 10)) {
            uint32_t s = ir_u32(ir, i, 1);
            if ((int)s > maxslot) maxslot = (int)s;
        }
    }
    if (maxslot > 512) return 0;
    int *copy_of = (int *)malloc(sizeof(int) * (size_t)(maxslot + 1));
    if (!copy_of) return 0;
    int changed = 0;
    int flush = 1;
    for (int i = 0; i < n; i++) {
        if (ir->keep[i] != 1) continue;
        int op = ir_cur_op(ir, i);
        if (flush || ir->target[i] == 1 || ir->frozen[i] == 1) {
            for (int s = 0; s <= maxslot; s++) copy_of[s] = -1;
            flush = 0;
            if (ir->target[i] == 1 || ir->frozen[i] == 1) { /* still allow straight-line work after */ }
        }
        if (op == 9) { /* LOAD_LOCAL */
            uint32_t s = ir_u32(ir, i, 1);
            if ((int)s <= maxslot) {
                int k = ir_next(ir, i);
                if (k >= 0 && ir->keep[k] == 1 && ir->frozen[k] == 0 && ir->target[k] == 0 &&
                    ir_cur_op(ir, k) == 10) {
                    /* LOAD_LOCAL a ; STORE_LOCAL b -> remember b -> a */
                    uint32_t b = ir_u32(ir, k, 1);
                    if ((int)b <= maxslot) {
                        copy_of[b] = (int)s;
                        for (int t = 0; t <= maxslot; t++) if (t != (int)b && copy_of[t] == (int)b) copy_of[t] = -1;
                    }
                    /* leave pair intact; next instruction still executes */
                } else if (copy_of[s] >= 0) {
                    ir_set_u32(ir, i, 1, (uint32_t)copy_of[s]);
                    changed++;
                }
            }
        } else if (op == 10) { /* STORE_LOCAL */
            uint32_t b = ir_u32(ir, i, 1);
            if ((int)b <= maxslot) {
                for (int t = 0; t <= maxslot; t++) if (t != (int)b && copy_of[t] == (int)b) copy_of[t] = -1;
            }
        } else if (op == 41 || (op >= 42 && op <= 45) || (op >= 53 && op <= 65) || op == 81 ||
                   op == 82 || op == 85 || op == 86 || op == 87 || op == 88 || op == 89 || op == 90 ||
                   op == 91 || op == 92 ||
                   op == 14 || op == 15 || op == 16 || op == 17) {
            /* branches, calls, upvals, last-value/global/tape reads: conservative reset */
            for (int s = 0; s <= maxslot; s++) copy_of[s] = -1;
            if ((op >= 42 && op <= 44) || op == 41) flush = 1;
        }
    }
    free(copy_of);
    return changed;
}

/* ---------- O3: dead store elimination for locals (non-strict only) ---------- */

/* STORE_LOCAL s inside a straight-line segment (not a jump target, no branch,
 * call, or opaque op between) that is overwritten by another STORE_LOCAL s
 * before any LOAD_LOCAL s / upval access -> the first store becomes POP.
 * Only in non-strict code: a strict store can raise on an empty value. */
static int pass_o3_dead_store(Ir *ir, int strict) {
    if (strict) return 0;
    int changed = 0;
    int n = ir->n;
    for (int i = 0; i < n; i++) {
        if (ir->keep[i] != 1 || ir->frozen[i] != 0 || ir_cur_op(ir, i) != 10 || ir->target[i] == 1) continue;
        uint32_t slot = ir_u32(ir, i, 1);
        int k = ir_next(ir, i);
        int dead = 0;
        while (k >= 0 && k < n) {
            if (ir->keep[k] != 1) { k = ir_next(ir, k); continue; }
            if (ir->frozen[k] == 1 || ir->target[k] == 1) break;
            int kop = ir_cur_op(ir, k);
            if (kop == 10) {
                uint32_t s2 = ir_u32(ir, k, 1);
                if (s2 == slot) { dead = 1; break; }
            } else if (kop == 9) {
                if (ir_u32(ir, k, 1) == slot) break; /* read before overwrite */
            } else if (kop == 14 || kop == 15 || kop == 16 || kop == 17 || kop == 41 ||
                       (kop >= 42 && kop <= 46) || kop == 81 || kop == 82 || kop == 85 ||
                       kop == 86 || kop == 87 || kop == 88 || kop == 89 || kop == 90 ||
                       kop == 91 || kop == 92 ||
                       (kop >= 50 && kop <= 65)) {
                /* control flow, calls, globals/last/upval/array ops: stop */
                break;
            }
            k = ir_next(ir, k);
        }
        if (dead) {
            ir_put_u8(ir, i, 0, 6); /* STORE_LOCAL -> POP (keeps stack balance) */
            ir->olen[i] = 1;
            changed++;
        }
    }
    return changed;
}

/* ---------- freeze detection (#%no-precompute / #%no-precompute-next) ---------- */

static int is_ident_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
static int is_ident_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static const char *line_text_for(const OptInput *in, int number) {
    for (int i = 0; i < in->nlines; i++) {
        if (in->lines[i].number == number) return in->lines[i].text;
    }
    return NULL;
}

/* Returns 1 when identifier `name` appears as a whole token in `text` (case-insensitive). */
static int text_mentions(const char *text, const char *name) {
    size_t nl = strlen(name);
    if (!text || nl == 0) return 0;
    for (const char *p = text; *p; p++) {
        if (!is_ident_start((unsigned char)*p)) continue;
        if (p > text && is_ident_char((unsigned char)p[-1])) continue;
        size_t j = 0;
        while (j < nl && p[j]) {
            unsigned char a = (unsigned char)p[j], b = (unsigned char)name[j];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32);
            if (a != b) break;
            j++;
        }
        if (j == nl && !is_ident_char((unsigned char)p[nl])) return 1;
    }
    return 0;
}

static void build_frozen(Ir *ir, const OptInput *in) {
    for (int i = 0; i < ir->n; i++) ir->frozen[i] = 0;
    for (int i = 0; i < ir->n; i++) {
        int ln = (int)ir->line[i];
        /* next-line directives: the first instruction line strictly after the directive */
        for (int d = 0; d < in->nfreeze_next_lines; d++) {
            int dir = in->freeze_next_lines[d];
            int best = -1;
            for (int j = 0; j < ir->n; j++) {
                int lj = (int)ir->line[j];
                if (lj > dir && (best < 0 || lj < best)) best = lj;
            }
            if (best == ln) { ir->frozen[i] = 1; break; }
        }
        if (ir->frozen[i]) continue;
        const char *text = line_text_for(in, ln);
        for (int f = 0; f < in->nfrozen_names; f++) {
            if (text_mentions(text, in->frozen_names[f])) { ir->frozen[i] = 1; break; }
        }
    }
}

/* ---------- re-encoding ---------- */

typedef struct {
    unsigned char *data;
    size_t len, cap;
} ByteBuf;

static void bb_add(ByteBuf *b, const void *p, size_t n) {
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->len + n) cap *= 2;
        b->data = (unsigned char *)realloc(b->data, cap);
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

static uint32_t reloc_pc(const Ir *ir, const ByteBuf *newcode, uint32_t t) {
    int i = ir_find_ge(ir, t);
    while (i < ir->n && ir->keep[i] == 0) i++;
    if (i >= ir->n) return (uint32_t)newcode->len;
    return ir->newpc[i];
}

static uint32_t opt_retarget(Ir *ir, ByteBuf *newcode, int i, uint32_t off) {
    uint32_t oldt = ir_u32(ir, i, off);
    if (oldt != 0xFFFFFFFFu) {
        uint32_t newt = reloc_pc(ir, newcode, oldt);
        wr_u32(newcode->data + ir->newpc[i] + off, newt);
    }
    return 0;
}

/* ---------- driver ---------- */

int cosmic_optimize_code(OptInput *in, int level) {
    if (level <= 0) return 0;
    const unsigned char *code = *in->code;
    size_t code_len = *in->code_len;
    if (!code || code_len == 0) return 0;

    /* decode instruction boundaries (conservative: unknown opcode aborts) */
    int cap = 256, n = 0;
    uint32_t *pc = (uint32_t *)malloc((size_t)cap * sizeof(uint32_t));
    int *olen_orig = (int *)malloc((size_t)cap * sizeof(int));
    size_t p = 0;
    uint32_t li = 0;
    while (p < code_len) {
        unsigned char op = code[p];
        if (op > 92) { free(pc); free(olen_orig); return 0; }
        int len = OP_TOTAL_LEN[op];
        if (p + (size_t)len > code_len) { free(pc); free(olen_orig); return 0; }
        if (n == cap) {
            cap *= 2;
            pc = (uint32_t *)realloc(pc, (size_t)cap * sizeof(uint32_t));
            olen_orig = (int *)realloc(olen_orig, (size_t)cap * sizeof(int));
        }
        pc[n] = (uint32_t)p;
        olen_orig[n] = len;
        n++;
        p += (size_t)len;
    }
    if (n == 0) { free(pc); free(olen_orig); return 0; }
    if (in->nfuncs > n) { free(pc); free(olen_orig); return 0; }

    Ir ir;
    memset(&ir, 0, sizeof(ir));
    ir.code = code;
    ir.code_len = code_len;
    ir.n = n;
    ir.op = (unsigned char *)malloc((size_t)n);
    ir.pc = pc;
    ir.len = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    ir.line = (unsigned int *)malloc((size_t)n * sizeof(unsigned int));
    ir.keep = (unsigned char *)malloc((size_t)n);
    ir.target = (unsigned char *)malloc((size_t)n);
    ir.frozen = (unsigned char *)malloc((size_t)n);
    ir.newpc = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    ir.olen = (uint32_t *)calloc((size_t)n, sizeof(uint32_t));
    ir.rep = (unsigned char **)calloc((size_t)n, sizeof(unsigned char *));

    /* per-instruction line = last line-table entry with entry.pc <= pc */
    for (int i = 0; i < n; i++) {
        ir.op[i] = code[pc[i]];
        ir.len[i] = (uint32_t)olen_orig[i];
        ir.keep[i] = 1;
        ir.target[i] = 0;
        ir.frozen[i] = 0;
        for (int j = 0; j < in->nlt; j++) {
            if (in->line_pc[j] <= pc[i]) li = in->line_num[j];
        }
        ir.line[i] = li;
    }
    free(olen_orig);
    build_frozen(&ir, in);

    ConstHooks ch;
    ch.add_text_const = in->add_text_const;
    ch.add_f64_bits = in->add_f64_bits;
    ch.const_text_at = in->const_text_at;
    ch.const_f64_bits_at = in->const_f64_bits_at;
    ch.ud = in->ud;

    int round = 0;
    while (round < 256) {
        mark_targets(&ir);
        for (int f = 0; f < in->nfuncs; f++) mark_pc(&ir, in->func_entries[f]);
        int changed = 0;
        changed += pass_jump_next(&ir);
        changed += pass_thread(&ir);
        changed += pass_branch_over_jump(&ir);
        changed += pass_math_mode(&ir);
        changed += pass_push_pop(&ir);
        changed += pass_peephole(&ir);
        changed += pass_dead_code(&ir);
        changed += pass_unreachable(&ir, in);
        if (level >= 2) {
            changed += pass_const_prop(&ir, in->initial_mode);
            changed += pass_builtin_precompute(&ir, &ch, in);
            changed += pass_global_const(&ir, in, &ch);
            changed += pass_const_fold(&ir, &ch, in->initial_mode);
            changed += pass_const_branch(&ir);
            changed += pass_const_text(&ir, &ch);
        }
        if (level >= 3) {
            changed += pass_o3_float_fold(&ir, &ch, in->initial_mode);
            changed += pass_o3_copy_prop(&ir);
            changed += pass_o3_dead_store(&ir, in->strict);
            changed += pass_math_mode_o3(&ir);
        }
        if (changed == 0) break;
        round++;
    }

    /* re-encode surviving instructions and rebuild the line table */
    ByteBuf nc;
    memset(&nc, 0, sizeof(nc));
    uint32_t *nlpc = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    uint32_t *nlnum = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    int nnl = 0;
    for (int i = 0; i < n; i++) {
        if (ir.keep[i] == 1) {
            uint32_t newpc = (uint32_t)nc.len;
            ir.newpc[i] = newpc;
            bb_add(&nc, ir_cptr(&ir, i), ir_emit_len(&ir, i));
            uint32_t ln = ir.line[i];
            if (!(nnl > 0 && nlnum[nnl - 1] == ln)) {
                nlpc[nnl] = newpc;
                nlnum[nnl] = ln;
                nnl++;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        if (ir.keep[i] != 1) continue;
        int op = ir_cur_op(&ir, i);
        if (op == 42 || op == 43 || op == 44) {
            opt_retarget(&ir, &nc, i, 1);
        } else if (op == 89) {
            opt_retarget(&ir, &nc, i, 1);
            opt_retarget(&ir, &nc, i, 5);
        }
    }
    for (int f = 0; f < in->nfuncs; f++) {
        in->func_entries[f] = reloc_pc(&ir, &nc, in->func_entries[f]);
    }

    if (nc.len == code_len && (nc.len == 0 || memcmp(nc.data, code, code_len) == 0)) {
        free(nc.data); free(nlpc); free(nlnum);
        for (int i = 0; i < n; i++) free(ir.rep[i]);
        free(ir.rep); free(ir.op); free(ir.pc); free(ir.len); free(ir.line);
        free(ir.keep); free(ir.target); free(ir.frozen); free(ir.newpc); free(ir.olen);
        return 0;
    }

    *in->code = nc.data;
    *in->code_len = nc.len;
    if (in->new_line_pc && in->new_line_num && in->new_nlt) {
        *in->new_line_pc = nlpc;
        *in->new_line_num = nlnum;
        *in->new_nlt = nnl;
    } else {
        free(nlpc); free(nlnum);
    }
    for (int i = 0; i < n; i++) free(ir.rep[i]);
    free(ir.rep); free(ir.op); free(ir.pc); free(ir.len); free(ir.line);
    free(ir.keep); free(ir.target); free(ir.frozen); free(ir.newpc); free(ir.olen);
    return 1;
}
