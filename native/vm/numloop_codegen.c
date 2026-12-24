/* v17 numeric loop code generator (see numloop_codegen.h).
 *
 * Register conventions inside the emitted blob:
 *   XMM8..XMM15 : numeric locals (slot i -> XMM8+i)
 *   XMM0..XMM6  : virtual evaluation stack (stack[k] -> XMMk)
 *   XMM7        : scratch
 *   RAX/RCX/RDX : scratch GPRs
 * The blob preserves reg_vm, clobbers reg_locals/reg_stack, uses RAX/RCX/RDX
 * and XMM0..XMM15 (XMM6..15 saved/restored with movups), and never calls out.
 *
 * Value representation in registers:
 *   NL_T_INT       int64 bits in the low 64 bits of the XMM register
 *   NL_T_F64/ANY   IEEE-754 double
 *   NL_T_F32       IEEE-754 binary32 in the low 32 bits
 * Arithmetic follows the VM's math rules exactly, including float32 rounding
 * via (float)(double) conversions and NaN-aware comparison results that match
 * v_equal/v_compare. Division by zero, int overflow and unknown value types
 * deopt: locals + the instruction's operands are re-materialised into the VM
 * stack and vm->pc is set to the offending instruction. */
#include "numloop_codegen.h"
#include "vm.h"
#include "cpu.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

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
#define ARR_SIZE        ((int64_t)sizeof(ArrayVal))

typedef struct {
    X64Buf *b;
    const NumLoopInfo *L;
    int reg_vm;
    int reg_loc;
    int reg_st;
    int fail_lbl;
    int exit_dispatch;
    int deopt_dispatch;
    int loop_start;
    int back_target; /* label a back edge jumps to (loop_start, or the unrolled copy) */
    /* v18: multi-accumulator reduction (only with #%reassoc = on) */
    int ma_enabled;      /* a second accumulator is emitted for unrolled copy 1 */
    int ma_li;           /* numeric local index of the accumulator */
    int ma_load_i;       /* instruction index of its accumulation load */
    int ma_store_i;      /* instruction index of its accumulation store */
    int ma_off;          /* native stack slot offset of accumulator 1 */
    int tier;      /* normalized CPU tier: v1 / v1b / v2 / v2a */
    int fma_ok;    /* tier >= v2a && FMA enabled */
    int deopt_lbl[NUMLOOP_MAX_INSNS];
    struct { uint32_t target; int label; } exits[NUMLOOP_MAX_DEPTH * 2 + 8];
    int nexits;
} Cg;

static int cg_vex(const Cg *cg) { return cg->tier >= COSMIC_CPU_V2; }

/* Register-to-register 64-bit XMM copy.  Under SSE2 the legacy movq is fast;
 * under VEX, `vmovsd xmm, xmm, xmm` has a merge dependency on its second
 * source, while `vmovq xmm, xmm` (VEX.F3.0F 7E) is a clean zero-extending
 * move, so VEX copies use vmovq. */
static void emit_xcopy(X64Buf *b, int dst, int src, int vex) {
    if (vex) x64_vmovq_xx(b, dst, src);
    else x64_movq_xx(b, dst, src);
}

static int xloc(const NumLoopInfo *L, int li) { return X64_XMM8 + L->local_reg[li]; }
static int xarr(const NumLoopInfo *L, int li) { return X64_R8 + L->local_reg[li]; }
static int xstk(int k) { return X64_XMM0 + k; }

static void emit_save_xmm(X64Buf *b, int spill_bytes) {
    x64_sub_ri(b, X64_RSP, 160 + spill_bytes);
    for (int r = 6; r <= 15; r++)
        x64_movdqu_store(b, X64_RSP, (r - 6) * 16, r);
}

static void emit_restore_xmm(X64Buf *b, int spill_bytes) {
    for (int r = 6; r <= 15; r++)
        x64_movdqu_load(b, r, X64_RSP, (r - 6) * 16);
    x64_add_ri(b, X64_RSP, 160 + spill_bytes);
}

/* v18: numeric locals beyond the 8 XMM8..15 registers spill to 16-byte slots
 * in the native frame (after the 160-byte XMM save area). */
static int spill_off(const NumLoopInfo *L, int li) {
    return 160 + (L->local_reg[li] - NUMLOOP_MAX_XMM_LOCALS) * 16;
}
static void emit_load_xlocal(Cg *cg, int li, int dst) {
    const NumLoopInfo *L = cg->L;
    if (L->local_reg[li] < NUMLOOP_MAX_XMM_LOCALS) emit_xcopy(cg->b, dst, xloc(L, li), cg_vex(cg));
    else x64_movdqu_load(cg->b, dst, X64_RSP, spill_off(L, li));
}
static void emit_store_xlocal(Cg *cg, int li, int src) {
    const NumLoopInfo *L = cg->L;
    if (L->local_reg[li] < NUMLOOP_MAX_XMM_LOCALS) emit_xcopy(cg->b, xloc(L, li), src, cg_vex(cg));
    else x64_movdqu_store(cg->b, X64_RSP, spill_off(L, li), src);
}

/* vm->sp = (reg_st - vm->stack) / sizeof(Value); clobbers RCX, RDX. */
static void emit_sync_sp(Cg *cg) {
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

/* Convert an XMM value between register representations.  When the code
 * generator is emitting VEX (tier >= v2), the non-destructive 3-operand forms
 * let conversions write straight into the destination register.  Note: VEX
 * scalar ops zero the upper 128 bits of the destination, so conversions must
 * not use the destination as their own merge source. */
static void emit_conv_t(X64Buf *b, int xmm, int from, int to, int tier) {
    if (from == to) return;
    if (from == NL_T_ANY && to == NL_T_F64) return;
    if (from == NL_T_F64 && to == NL_T_ANY) return;
    if (tier >= COSMIC_CPU_V2) {
        if (from == NL_T_INT && (to == NL_T_F64 || to == NL_T_ANY)) {
            x64_vmovq_rx(b, X64_RAX, xmm);
            x64_vcvtsi2sd(b, xmm, xmm, X64_RAX);
            return;
        }
        if (from == NL_T_INT && to == NL_T_F32) {
            x64_vmovq_rx(b, X64_RAX, xmm);
            x64_vcvtsi2sd(b, xmm, xmm, X64_RAX);
            x64_vcvtsd2ss(b, xmm, xmm, xmm);
            return;
        }
        if ((from == NL_T_F64 || from == NL_T_ANY) && to == NL_T_F32) {
            x64_vcvtsd2ss(b, xmm, xmm, xmm);
            return;
        }
        if (from == NL_T_F32 && (to == NL_T_F64 || to == NL_T_ANY)) {
            x64_vcvtss2sd(b, xmm, xmm, xmm);
            return;
        }
        return;
    }
    if (from == NL_T_INT && (to == NL_T_F64 || to == NL_T_ANY)) {
        x64_movq_rx(b, X64_RAX, xmm);
        x64_cvtsi2sd(b, xmm, X64_RAX);
        return;
    }
    if (from == NL_T_INT && to == NL_T_F32) {
        /* mirror the VM: (float)(double)int */
        x64_movq_rx(b, X64_RAX, xmm);
        x64_cvtsi2sd(b, xmm, X64_RAX);
        x64_cvtsd2ss(b, xmm, xmm);
        return;
    }
    if ((from == NL_T_F64 || from == NL_T_ANY) && to == NL_T_F32) {
        x64_cvtsd2ss(b, xmm, xmm);
        return;
    }
    if (from == NL_T_F32 && (to == NL_T_F64 || to == NL_T_ANY)) {
        x64_cvtss2sd(b, xmm, xmm);
        return;
    }
}

static void emit_conv(X64Buf *b, int xmm, int from, int to) {
    emit_conv_t(b, xmm, from, to, COSMIC_CPU_V1);
}

/* RAX = truthy(xmm of type t) as 0/1. Clobbers RAX, RCX, XMM7. */
static void emit_truthy_t(X64Buf *b, int xmm, int t, int tier) {
    if (t == NL_T_INT) {
        if (tier >= COSMIC_CPU_V2) x64_vmovq_rx(b, X64_RAX, xmm);
        else x64_movq_rx(b, X64_RAX, xmm);
        x64_test_rr(b, X64_RAX, X64_RAX);
        x64_setcc_r8(b, X64_CC_NE, X64_RAX);
        x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
        return;
    }
    int f32 = (t == NL_T_F32);
    if (tier >= COSMIC_CPU_V2) {
        x64_vxorps(b, X64_XMM7, X64_XMM7, X64_XMM7);
        if (f32) x64_vucomiss(b, xmm, X64_XMM7);
        else x64_vucomisd(b, xmm, X64_XMM7);
    } else {
        x64_xorps(b, X64_XMM7, X64_XMM7);
        if (f32) x64_ucomiss(b, xmm, X64_XMM7);
        else x64_ucomisd(b, xmm, X64_XMM7);
    }
    x64_setcc_r8(b, X64_CC_NE, X64_RAX);
    x64_setcc_r8(b, X64_CC_P, X64_RCX);
    x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
    x64_movzx_r64_r8(b, X64_RCX, X64_RCX);
    x64_or_rr(b, X64_RAX, X64_RCX);
}

static void emit_truthy(X64Buf *b, int xmm, int t) {
    emit_truthy_t(b, xmm, t, COSMIC_CPU_V1);
}

/* FMA fusion at v2a (#%fma = on only).
 *
 * Canonical numeric loop shape for `acc = acc * k + c`:
 *     OP_MUL     depth d      (stack: acc at d-2, k at d-1)
 *     PUSH/LOAD  depth d-1    (pushes the addend to d-1)
 *     OP_ADD/OP_SUB  depth d  (product at d-2, addend at d-1)
 * The product would normally be rounded by the separate multiply; fusing
 * into vfmadd/vfmsub213 keeps the exact product inside the FMA unit.  The
 * integer case stays exact and is never fused.  Returns 1 when the three
 * instructions were emitted here (caller skips i+1 and i+2). */
static int emit_fma_fused(Cg *cg, int i) {
    X64Buf *b = cg->b;
    const NumLoopInfo *L = cg->L;
    if (!cg->fma_ok) return 0;
    const NumLoopInsn *mul = &L->insns[i];
    if (mul->op != OP_MUL) return 0;
    int d = mul->depth;
    if (d < 2) return 0;
    if (i + 2 >= L->ninsns) return 0;
    const NumLoopInsn *push = &L->insns[i + 1];
    const NumLoopInsn *add = &L->insns[i + 2];
    if (push->depth != d - 1) return 0;
    if (add->op != OP_ADD && add->op != OP_SUB) return 0;
    if (add->depth != d) return 0;
    const int8_t *st = L->stack_types + (size_t)i * NUMLOOP_MAX_DEPTH;
    const int8_t *st2 = L->stack_types + (size_t)(i + 2) * NUMLOOP_MAX_DEPTH;
    int a_t = st[d - 2], b_t = st[d - 1];
    if (a_t == NL_T_INT && b_t == NL_T_INT) return 0; /* keep exact integer path */
    /* the multiply result must be the ADD/SUB left operand; the analyzer's
     * stack type at d-2 is the product's type */
    int r_t = st2[d - 2];
    if (r_t != NL_T_F64 && r_t != NL_T_F32) return 0;
    int add_t = st2[d - 1];
    if (add_t == NL_T_UNKNOWN) return 0;
    /* only a plain single push instruction between the MUL and the ADD */
    int push_ok = 0;
    if (push->op == OP_PUSH_F64 || push->op == OP_PUSH_I64) push_ok = 1;
    else if (push->op == OP_LOAD_LOCAL) {
        int li = L->slot_to_local[push->a];
        if (li >= 0) push_ok = 1;
    }
    if (!push_ok) return 0;

    int da = xstk(d - 2);
    int db = xstk(d - 1);
    /* convert both multiply operands to the result float type; keep b in XMM7
     * because the push below overwrites stack slot d-1 (= db). */
    emit_conv_t(b, da, a_t, r_t, cg->tier);
    emit_conv_t(b, db, b_t, r_t, cg->tier);
    emit_xcopy(b, X64_XMM7, db, cg_vex(cg));
    /* emit the intervening push into stack slot d-1, exactly like the main
     * loop would (the slot will be converted to the result type below) */
    if (push->op == OP_PUSH_F64) {
        x64_mov_abs(b, X64_RAX, push->f64bits);
        if (cg_vex(cg)) {
            x64_vmovq_xr(b, db, X64_RAX);
            if (L->math_mode == MATH_FLOAT32) x64_vcvtsd2ss(b, db, db, db);
        } else {
            x64_movq_xr(b, db, X64_RAX);
            if (L->math_mode == MATH_FLOAT32) x64_cvtsd2ss(b, db, db);
        }
    } else if (push->op == OP_PUSH_I64) {
        x64_mov_ri64(b, X64_RAX, push->imm);
        if (cg_vex(cg)) x64_vmovq_xr(b, db, X64_RAX);
        else x64_movq_xr(b, db, X64_RAX);
    } else {
        int li = L->slot_to_local[push->a];
        emit_load_xlocal(cg, li, db);
    }
    emit_conv_t(b, db, add_t, r_t, cg->tier);
    if (r_t == NL_T_F32) {
        if (add->op == OP_ADD) x64_vfmaddss(b, da, X64_XMM7, db);
        else x64_vfmsub_ss(b, da, X64_XMM7, db);
    } else {
        if (add->op == OP_ADD) x64_vfmaddsd(b, da, X64_XMM7, db);
        else x64_vfmsub_sd(b, da, X64_XMM7, db);
    }
    return 1;
}

/* v18 multi-accumulator merge: acc += acc1 (only when ma is active). */
static void emit_ma_merge(Cg *cg) {
    if (!cg->ma_enabled) return;
    X64Buf *b = cg->b;
    int li = cg->ma_li;
    const NumLoopInfo *L = cg->L;
    if (L->local_reg[li] >= NUMLOOP_MAX_XMM_LOCALS) return; /* accumulator never spills (only 8 XMM limit) */
    int acc = xloc(L, li);
    x64_movdqu_load(b, X64_XMM7, X64_RSP, cg->ma_off);
    if (L->local_type[li] == NL_T_F32) {
        if (cg_vex(cg)) x64_vaddss(b, acc, acc, X64_XMM7);
        else x64_addss(b, acc, X64_XMM7);
    } else {
        if (cg_vex(cg)) x64_vaddsd(b, acc, acc, X64_XMM7);
        else x64_addsd(b, acc, X64_XMM7);
    }
}

/* Store every modified local register into frame->locals.  The v2 (VEX) path
 * keeps a full 128-bit copy of the f64/f32 payload (upper lane 0) and stores
 * it with vmovsd/vmovss; deopt reads only the low lane like the SSE2 path. */
static void emit_store_locals(Cg *cg) {
    X64Buf *b = cg->b;
    const NumLoopInfo *L = cg->L;
    int vex = cg_vex(cg);
    for (int li = 0; li < L->nlocals; li++) {
        if (L->local_readonly[li] || L->local_is_array[li]) continue;
        int slot = (int)L->local_slot[li];
        int32_t d = slot * VSIZE;
        int t = L->local_type[li];
        if (L->local_reg[li] >= NUMLOOP_MAX_XMM_LOCALS) emit_load_xlocal(cg, li, X64_XMM7);
        int xmm = L->local_reg[li] < NUMLOOP_MAX_XMM_LOCALS ? xloc(L, li) : X64_XMM7;
        if (t == NL_T_INT) {
            x64_mov_mi32(b, cg->reg_loc, d + VTAG_OFF, V_INT);
            if (vex) x64_vmovq_rx(b, X64_RAX, xmm);
            else x64_movq_rx(b, X64_RAX, xmm);
            x64_mov_mr(b, cg->reg_loc, d + VDATA_OFF, X64_RAX);
            x64_mov_mi64(b, cg->reg_loc, d + VDATA_OFF + 8, 0);
        } else if (t == NL_T_F32) {
            x64_mov_mi32(b, cg->reg_loc, d + VTAG_OFF, V_FLOAT);
            if (vex) {
                x64_vcvtss2sd(b, X64_XMM7, xmm, xmm);
                x64_vmovsd_mx(b, cg->reg_loc, d + VDATA_OFF, X64_XMM7);
            } else {
                x64_cvtss2sd(b, X64_XMM7, xmm);
                x64_movsd_mx(b, cg->reg_loc, d + VDATA_OFF, X64_XMM7);
            }
            x64_mov_mi64(b, cg->reg_loc, d + VDATA_OFF + 8, 0);
        } else {
            x64_mov_mi32(b, cg->reg_loc, d + VTAG_OFF, V_FLOAT);
            if (vex) x64_vmovsd_mx(b, cg->reg_loc, d + VDATA_OFF, xmm);
            else x64_movsd_mx(b, cg->reg_loc, d + VDATA_OFF, xmm);
            x64_mov_mi64(b, cg->reg_loc, d + VDATA_OFF + 8, 0);
        }
    }
}

/* Push stack values 0..count-1 (typed by `types`) at reg_st and advance it. */
static void emit_materialize_stack(Cg *cg, const int8_t *types, int count, int insn_i) {
    X64Buf *b = cg->b;
    int vex = cg_vex(cg);
    const NumLoopInfo *L = cg->L;
    for (int k = 0; k < count; k++) {
        int32_t d = k * VSIZE;
        int t = types[k];
        int xmm = xstk(k);
        if (t == NL_T_ARRAY) {
            int slot = L->stack_arr[(size_t)insn_i * NUMLOOP_MAX_DEPTH + k];
            int li = slot >= 0 ? L->slot_to_local[slot] : -1;
            int gpr = li >= 0 ? xarr(L, li) : X64_RDX;
            x64_mov_mi32(b, cg->reg_st, d + VTAG_OFF, V_ARRAY);
            x64_mov_mr(b, cg->reg_st, d + VDATA_OFF, gpr);
            x64_mov_mi64(b, cg->reg_st, d + VDATA_OFF + 8, 0);
        } else if (t == NL_T_INT) {
            x64_mov_mi32(b, cg->reg_st, d + VTAG_OFF, V_INT);
            if (vex) x64_vmovq_rx(b, X64_RAX, xmm);
            else x64_movq_rx(b, X64_RAX, xmm);
            x64_mov_mr(b, cg->reg_st, d + VDATA_OFF, X64_RAX);
            x64_mov_mi64(b, cg->reg_st, d + VDATA_OFF + 8, 0);
        } else if (t == NL_T_F32) {
            x64_mov_mi32(b, cg->reg_st, d + VTAG_OFF, V_FLOAT);
            if (vex) {
                x64_vcvtss2sd(b, X64_XMM7, xmm, xmm);
                x64_vmovsd_mx(b, cg->reg_st, d + VDATA_OFF, X64_XMM7);
            } else {
                x64_cvtss2sd(b, X64_XMM7, xmm);
                x64_movsd_mx(b, cg->reg_st, d + VDATA_OFF, X64_XMM7);
            }
            x64_mov_mi64(b, cg->reg_st, d + VDATA_OFF + 8, 0);
        } else {
            x64_mov_mi32(b, cg->reg_st, d + VTAG_OFF, V_FLOAT);
            if (vex) x64_vmovsd_mx(b, cg->reg_st, d + VDATA_OFF, xmm);
            else x64_movsd_mx(b, cg->reg_st, d + VDATA_OFF, xmm);
            x64_mov_mi64(b, cg->reg_st, d + VDATA_OFF + 8, 0);
        }
    }
    if (count > 0) x64_add_ri(b, cg->reg_st, count * VSIZE);
}

static int get_exit_label(Cg *cg, uint32_t target) {
    for (int i = 0; i < cg->nexits; i++)
        if (cg->exits[i].target == target) return cg->exits[i].label;
    if (cg->nexits >= (int)(sizeof(cg->exits) / sizeof(cg->exits[0]))) {
        /* extremely unlikely: fall back to a fresh label */
        return x64_new_label(cg->b);
    }
    int lbl = x64_new_label(cg->b);
    cg->exits[cg->nexits].target = target;
    cg->exits[cg->nexits].label = lbl;
    cg->nexits++;
    return lbl;
}

static int deopt_label(Cg *cg, int i) {
    if (cg->deopt_lbl[i] < 0) cg->deopt_lbl[i] = x64_new_label(cg->b);
    return cg->deopt_lbl[i];
}

/* Materialise a comparison result (0/1) into da.  da/db hold the operands in
 * registers typed a_t/b_t; the result is an int (0/1) in da's low 64 bits. */
static void emit_compare_t(X64Buf *b, int op, int da, int db, int a_t, int b_t, int tier) {
    if (a_t == NL_T_INT && b_t == NL_T_INT) {
        int cc = X64_CC_E;
        if (op == OP_EQ) cc = X64_CC_E;
        else if (op == OP_NE) cc = X64_CC_NE;
        else if (op == OP_LT) cc = X64_CC_L;
        else if (op == OP_LE) cc = X64_CC_LE;
        else if (op == OP_GT) cc = X64_CC_G;
        else cc = X64_CC_GE;
        if (tier >= COSMIC_CPU_V2) {
            x64_vmovq_rx(b, X64_RAX, da);
            x64_vmovq_rx(b, X64_RCX, db);
        } else {
            x64_movq_rx(b, X64_RAX, da);
            x64_movq_rx(b, X64_RCX, db);
        }
        x64_cmp_rr(b, X64_RAX, X64_RCX);
        x64_setcc_r8(b, cc, X64_RAX);
        x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
        if (tier >= COSMIC_CPU_V2) x64_vmovq_xr(b, da, X64_RAX);
        else x64_movq_xr(b, da, X64_RAX);
        return;
    }
    emit_conv_t(b, da, a_t, NL_T_F64, tier);
    emit_conv_t(b, db, b_t, NL_T_F64, tier);
    if (tier >= COSMIC_CPU_V2) x64_vucomisd(b, da, db);
    else x64_ucomisd(b, da, db);
    int c1, c2 = -1;
    int combine_and = 0;
    switch (op) {
        case OP_EQ: c1 = X64_CC_E; c2 = X64_CC_NP; combine_and = 1; break;
        case OP_NE: c1 = X64_CC_NE; c2 = X64_CC_P; combine_and = 0; break;
        case OP_LT: c1 = X64_CC_B; c2 = X64_CC_NP; combine_and = 1; break;
        case OP_LE: c1 = X64_CC_BE; break;
        case OP_GT: c1 = X64_CC_A; break;
        default: c1 = X64_CC_AE; c2 = X64_CC_P; combine_and = 0; break; /* GE */
    }
    x64_setcc_r8(b, c1, X64_RAX);
    x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
    if (c2 >= 0) {
        x64_setcc_r8(b, c2, X64_RCX);
        x64_movzx_r64_r8(b, X64_RCX, X64_RCX);
        if (combine_and) x64_and_rr(b, X64_RAX, X64_RCX);
        else x64_or_rr(b, X64_RAX, X64_RCX);
    }
    if (tier >= COSMIC_CPU_V2) x64_vmovq_xr(b, da, X64_RAX);
    else x64_movq_xr(b, da, X64_RAX);
}

static void emit_compare(X64Buf *b, int op, int da, int db, int a_t, int b_t) {
    emit_compare_t(b, op, da, db, a_t, b_t, COSMIC_CPU_V1);
}

/* Fused compare + conditional branch: jump to `target` when the comparison
 * result (a 0/1 int produced by the VM's compare rules) equals `when_true`. */
static void emit_compare_branch_t(X64Buf *b, int op, int da, int db, int a_t, int b_t,
                                  int when_true, int target, int tier) {
    if (a_t == NL_T_INT && b_t == NL_T_INT) {
        int cc = X64_CC_E;
        if (op == OP_EQ) cc = X64_CC_E;
        else if (op == OP_NE) cc = X64_CC_NE;
        else if (op == OP_LT) cc = X64_CC_L;
        else if (op == OP_LE) cc = X64_CC_LE;
        else if (op == OP_GT) cc = X64_CC_G;
        else cc = X64_CC_GE;
        if (!when_true) {
            if (cc == X64_CC_E) cc = X64_CC_NE;
            else if (cc == X64_CC_NE) cc = X64_CC_E;
            else if (cc == X64_CC_L) cc = X64_CC_GE;
            else if (cc == X64_CC_GE) cc = X64_CC_L;
            else if (cc == X64_CC_LE) cc = X64_CC_G;
            else if (cc == X64_CC_G) cc = X64_CC_LE;
        }
        if (tier >= COSMIC_CPU_V2) {
            x64_vmovq_rx(b, X64_RAX, da);
            x64_vmovq_rx(b, X64_RCX, db);
        } else {
            x64_movq_rx(b, X64_RAX, da);
            x64_movq_rx(b, X64_RCX, db);
        }
        x64_cmp_rr(b, X64_RAX, X64_RCX);
        x64_jcc(b, cc, target);
        return;
    }
    emit_conv_t(b, da, a_t, NL_T_F64, tier);
    emit_conv_t(b, db, b_t, NL_T_F64, tier);
    if (tier >= COSMIC_CPU_V2) x64_vucomisd(b, da, db);
    else x64_ucomisd(b, da, db);
    int skip = x64_new_label(b);
    switch (op) {
        case OP_EQ:
            if (when_true) { x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_E, target); }
            else { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_NE, target); }
            break;
        case OP_NE:
            if (when_true) { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_NE, target); }
            else { x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_E, target); }
            break;
        case OP_LT:
            if (when_true) { x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_B, target); }
            else { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_AE, target); }
            break;
        case OP_LE:
            if (when_true) { x64_jcc(b, X64_CC_P, skip); x64_jcc(b, X64_CC_BE, target); }
            else { x64_jcc(b, X64_CC_P, target); x64_jcc(b, X64_CC_A, target); }
            break;
        case OP_GT:
            x64_jcc(b, when_true ? X64_CC_A : X64_CC_BE, target);
            break;
        default: /* OP_GE */
            x64_jcc(b, when_true ? X64_CC_AE : X64_CC_B, target);
            break;
    }
    x64_bind(b, skip);
}

static void emit_compare_branch(X64Buf *b, int op, int da, int db, int a_t, int b_t,
                                int when_true, int target) {
    emit_compare_branch_t(b, op, da, db, a_t, b_t, when_true, target, COSMIC_CPU_V1);
}

/* v18: find a float reduction local `acc` of the form
 *     LOAD_LOCAL acc ; <pure expr> ; OP_ADD ; STORE_LOCAL acc
 * with acc loaded exactly once and stored exactly once in the loop.  Used for
 * the multi-accumulator rewrite when the caller permits reassociation. */
static int find_multi_acc(const NumLoopInfo *L, int *out_li, int *out_load, int *out_store) {
    int n = L->ninsns;
    for (int li = 0; li < L->nlocals; li++) {
        if (L->local_is_array[li]) continue;
        int t = L->local_type[li];
        if (t != NL_T_F64 && t != NL_T_F32) continue;
        if (L->local_reg[li] >= NUMLOOP_MAX_XMM_LOCALS) continue; /* spilled accumulator: skip */
        int slot = (int)L->local_slot[li];
        int nload = 0, nstore = 0, load_i = -1, store_i = -1;
        for (int i = 0; i < n; i++) {
            const NumLoopInsn *in = &L->insns[i];
            if (in->op == OP_LOAD_LOCAL && (int)in->a == slot) { nload++; load_i = i; }
            else if (in->op == OP_STORE_LOCAL && (int)in->a == slot) { nstore++; store_i = i; }
        }
        if (nload != 1 || nstore != 1) continue;
        if (load_i >= store_i) continue;
        if (L->insns[load_i].depth != 0) continue;
        if (L->insns[store_i].depth != 1) continue;
        if (store_i < 1 || L->insns[store_i - 1].op != OP_ADD || L->insns[store_i - 1].depth != 2) continue;
        /* the value loaded from acc must be the ADD's left operand: the stack
         * must be empty right before the load and the only single push there */
        int ok = 1;
        for (int k = load_i + 1; k < store_i - 1 && ok; k++) {
            const NumLoopInsn *in = &L->insns[k];
            /* The loaded accumulator sits at stack slot 0; no intermediate op
             * may consume it, otherwise reassociation is invalid (e.g. the
             * fused scalar chain x = x * k + c). */
            switch (in->op) {
                case OP_PUSH_I64: case OP_PUSH_F64: case OP_LOAD_LOCAL:
                    break;
                case OP_LOAD_INDEX:
                    if (in->depth < 3) ok = 0;
                    break;
                case OP_STORE_INDEX:
                    if (in->depth < 4) ok = 0;
                    break;
                case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV:
                    if (in->depth < 3) ok = 0;
                    break;
                case OP_NEG: case OP_DUP: case OP_POP:
                case OP_STORE_LOCAL:
                    if (in->depth < 2) ok = 0;
                    break;
                case OP_SWAP:
                    if (in->depth < 3) ok = 0;
                    break;
                default:
                    ok = 0;
                    break;
            }
        }
        if (!ok) continue;
        *out_li = li;
        *out_load = load_i;
        *out_store = store_i;
        return 1;
    }
    return 0;
}

void numloop_codegen_emit(const NumLoopCodegen *in) {
    X64Buf *b = in->b;
    const NumLoopInfo *L = in->loop;
    int n = L->ninsns;
    if (n <= 0) return;

    Cg cg;
    memset(&cg, 0, sizeof(cg));
    cg.b = b;
    cg.L = L;
    cg.reg_vm = in->reg_vm;
    cg.reg_loc = in->reg_locals;
    cg.reg_st = in->reg_stack;
    cg.exit_dispatch = in->label_exit_dispatch;
    cg.deopt_dispatch = in->label_deopt_dispatch;
    cg.tier = (in->cpu_tier >= COSMIC_CPU_V1) ? in->cpu_tier : COSMIC_CPU_V1;
    if (cg.tier > COSMIC_CPU_V2A) cg.tier = COSMIC_CPU_V2A;
    cg.fma_ok = in->allow_fma && cg.tier >= COSMIC_CPU_V2A && b->allow_fma;
    int spill_slots = L->n_numeric - NUMLOOP_MAX_XMM_LOCALS;
    if (spill_slots < 0) spill_slots = 0;
    int spill_bytes = spill_slots * 16;
    cg.ma_enabled = 0;
    if (in->allow_reassoc && !L->backedge_is_cond && L->ninsns <= 512)
        cg.ma_enabled = find_multi_acc(L, &cg.ma_li, &cg.ma_load_i, &cg.ma_store_i);
    cg.ma_off = 160 + spill_bytes;
    int frame_bytes = spill_bytes + (cg.ma_enabled ? 16 : 0);
    for (int i = 0; i < n; i++) cg.deopt_lbl[i] = -1;
    cg.loop_start = x64_new_label(b);
    int guard_fail_stub = x64_new_label(b);
    int loop_ok = x64_new_label(b);

    emit_save_xmm(b, frame_bytes);

    /* ---- entry guard ---- */
    x64_mov_rm32(b, X64_RAX, cg.reg_vm, OFF_VM_NFRAMES);
    x64_cmp_ri(b, X64_RAX, 1);
    x64_jcc(b, X64_CC_L, guard_fail_stub);
    x64_sub_ri(b, X64_RAX, 1);
    x64_mov_ri32(b, X64_RCX, (int32_t)FRAME_SIZE);
    x64_imul_rr(b, X64_RAX, X64_RCX);
    x64_mov_rm(b, X64_RCX, cg.reg_vm, OFF_VM_FRAMES);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_mov_rm32(b, X64_RCX, X64_RAX, OFF_FRAME_NLOC);
    x64_cmp_ri(b, X64_RCX, L->max_slot);
    x64_jcc(b, X64_CC_LE, guard_fail_stub);
    x64_mov_rm(b, cg.reg_loc, X64_RAX, OFF_FRAME_LOC);
    /* stack room: sp + max_depth + 2 <= stack_cap */
    x64_mov_rm32(b, X64_RAX, cg.reg_vm, OFF_VM_SP);
    x64_add_ri(b, X64_RAX, L->max_depth + 2);
    x64_mov_rm32(b, X64_RCX, cg.reg_vm, OFF_VM_STACKCAP);
    x64_cmp_rr(b, X64_RAX, X64_RCX);
    x64_jcc(b, X64_CC_G, guard_fail_stub);
    /* reg_st = vm->stack + sp * 24 */
    x64_mov_rm(b, X64_RDX, cg.reg_vm, OFF_VM_STACK);
    x64_mov_rm32(b, X64_RAX, cg.reg_vm, OFF_VM_SP);
    x64_mov_rr(b, X64_RCX, X64_RAX);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_shl_ri(b, X64_RAX, 3);
    x64_add_rr(b, X64_RDX, X64_RAX);
    x64_mov_rr(b, cg.reg_st, X64_RDX);

    /* load locals into XMM8.. (array locals are loaded into GPRs above); numeric
     * locals beyond XMM15 are loaded into XMM7 and spilled to their stack slot. */
    for (int li = 0; li < L->nlocals; li++) {
        if (L->local_is_array[li]) continue;
        int slot = (int)L->local_slot[li];
        int32_t d = slot * VSIZE;
        int spilled = L->local_reg[li] >= NUMLOOP_MAX_XMM_LOCALS;
        int xmm = spilled ? X64_XMM7 : xloc(L, li);
        int t = L->local_type[li];
        if (t == NL_T_INT) {
            x64_mov_rm32(b, X64_RAX, cg.reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_INT);
            x64_jcc(b, X64_CC_NE, guard_fail_stub);
            x64_mov_rm(b, X64_RDX, cg.reg_loc, d + VDATA_OFF);
            if (cg_vex(&cg)) x64_vmovq_xr(b, xmm, X64_RDX);
            else x64_movq_xr(b, xmm, X64_RDX);
        } else if (t == NL_T_F32) {
            x64_mov_rm32(b, X64_RAX, cg.reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_FLOAT);
            x64_jcc(b, X64_CC_NE, guard_fail_stub);
            if (cg_vex(&cg)) {
                x64_vmovsd_xm(b, X64_XMM7, cg.reg_loc, d + VDATA_OFF);
                x64_vcvtsd2ss(b, xmm, X64_XMM7, X64_XMM7);
            } else {
                x64_movsd_xm(b, X64_XMM7, cg.reg_loc, d + VDATA_OFF);
                x64_cvtsd2ss(b, xmm, X64_XMM7);
            }
        } else if (t == NL_T_F64) {
            x64_mov_rm32(b, X64_RAX, cg.reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_FLOAT);
            x64_jcc(b, X64_CC_NE, guard_fail_stub);
            if (cg_vex(&cg)) x64_vmovsd_xm(b, xmm, cg.reg_loc, d + VDATA_OFF);
            else x64_movsd_xm(b, xmm, cg.reg_loc, d + VDATA_OFF);
        } else { /* NL_T_ANY: read-only number, held as double */
            int is_int = x64_new_label(b);
            int done = x64_new_label(b);
            x64_mov_rm32(b, X64_RAX, cg.reg_loc, d + VTAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_INT);
            x64_jcc(b, X64_CC_E, is_int);
            x64_cmp_ri(b, X64_RAX, V_FLOAT);
            x64_jcc(b, X64_CC_NE, guard_fail_stub);
            if (cg_vex(&cg)) {
                x64_vmovsd_xm(b, xmm, cg.reg_loc, d + VDATA_OFF);
            } else {
                x64_movsd_xm(b, xmm, cg.reg_loc, d + VDATA_OFF);
            }
            x64_jmp(b, done);
            x64_bind(b, is_int);
            x64_mov_rm(b, X64_RDX, cg.reg_loc, d + VDATA_OFF);
            if (cg_vex(&cg)) x64_vcvtsi2sd(b, xmm, xmm, X64_RDX);
            else x64_cvtsi2sd(b, xmm, X64_RDX);
            x64_bind(b, done);
        }
        if (spilled) x64_movdqu_store(b, X64_RSP, spill_off(L, li), X64_XMM7);
    }
    for (int li = 0; li < L->nlocals; li++) {
        if (!L->local_is_array[li]) continue;
        int slot = (int)L->local_slot[li];
        int32_t d = slot * VSIZE;
        int gpr = xarr(L, li);
        x64_mov_rm32(b, X64_RAX, cg.reg_loc, d + VTAG_OFF);
        x64_cmp_ri(b, X64_RAX, V_ARRAY);
        x64_jcc(b, X64_CC_NE, guard_fail_stub);
        x64_mov_rm(b, gpr, cg.reg_loc, d + VDATA_OFF);
        x64_mov_rm(b, X64_RDX, gpr, ARR_DATA_OFF);
        x64_test_rr(b, X64_RDX, X64_RDX);
        x64_jcc(b, X64_CC_E, guard_fail_stub);
    }
    x64_jmp(b, loop_ok);
    x64_bind(b, guard_fail_stub);
    emit_restore_xmm(b, frame_bytes);
    x64_jmp(b, in->label_guard_fail);

    /* ---- loop body ---- */
    x64_bind(b, loop_ok);
    if (cg.ma_enabled) {
        x64_vxorps(b, X64_XMM7, X64_XMM7, X64_XMM7);
        x64_movdqu_store(b, X64_RSP, cg.ma_off, X64_XMM7);
    }
    x64_bind(b, cg.loop_start);
    /* v18: when the back edge is an unconditional JMP, duplicate the region
     * body (unroll x2) so two iterations share one back-edge trip.  Every copy
     * still evaluates the loop predicate at its own top, so semantics and deopt
     * state are unchanged.  Conditional back edges keep the single copy. */
    int unroll = (n <= 512 && !L->backedge_is_cond) ? 2 : 1;
    int copy2_label = unroll == 2 ? x64_new_label(b) : -1;
    for (int copy = 0; copy < unroll; copy++) {
        if (copy == 1) x64_bind(b, copy2_label);
        cg.back_target = (copy == 0 && unroll == 2) ? copy2_label : cg.loop_start;
        int fused_jump = -1;
        for (int i = 0; i < n; i++) {
        const NumLoopInsn *ins = &L->insns[i];
        const int8_t *st = L->stack_types + (size_t)i * NUMLOOP_MAX_DEPTH;
        int d = ins->depth;
        if (i == fused_jump) continue;
        if (ins->op == OP_MUL && emit_fma_fused(&cg, i)) {
            i += 2;
            continue;
        }
        switch (ins->op) {
            case OP_NOP: case OP_MATH_MODE:
                break;
            case OP_PUSH_I64:
                x64_mov_ri64(b, X64_RAX, ins->imm);
                if (cg_vex(&cg)) x64_vmovq_xr(b, xstk(d), X64_RAX);
                else x64_movq_xr(b, xstk(d), X64_RAX);
                break;
            case OP_PUSH_F64: {
                x64_mov_abs(b, X64_RAX, ins->f64bits);
                if (cg_vex(&cg)) {
                    x64_vmovq_xr(b, xstk(d), X64_RAX);
                    if (L->math_mode == MATH_FLOAT32)
                        x64_vcvtsd2ss(b, xstk(d), xstk(d), xstk(d));
                } else {
                    x64_movq_xr(b, xstk(d), X64_RAX);
                    if (L->math_mode == MATH_FLOAT32)
                        x64_cvtsd2ss(b, xstk(d), xstk(d));
                }
                break;
            }
            case OP_LOAD_LOCAL: {
                int li = L->slot_to_local[ins->a];
                if (li < 0 || L->local_is_array[li]) break;
                if (cg.ma_enabled && copy == 1 && i == cg.ma_load_i) {
                    x64_movdqu_load(b, xstk(d), X64_RSP, cg.ma_off);
                    break;
                }
                emit_load_xlocal(&cg, li, xstk(d));
                break;
            }
            case OP_STORE_LOCAL: {
                int li = L->slot_to_local[ins->a];
                if (cg.ma_enabled && copy == 1 && i == cg.ma_store_i) {
                    x64_movdqu_store(b, X64_RSP, cg.ma_off, xstk(d - 1));
                    break;
                }
                emit_store_xlocal(&cg, li, xstk(d - 1));
                break;
            }
            case OP_DUP:
                if (st[d - 1] == NL_T_ARRAY) break;
                emit_xcopy(b, xstk(d), xstk(d - 1), cg_vex(&cg));
                break;
            case OP_POP:
                break;
            case OP_SWAP: {
                int a_is_arr = st[d - 2] == NL_T_ARRAY;
                int b_is_arr = st[d - 1] == NL_T_ARRAY;
                if (a_is_arr && b_is_arr) break;
                if (b_is_arr) { emit_xcopy(b, xstk(d - 1), xstk(d - 2), cg_vex(&cg)); break; }
                if (a_is_arr) { emit_xcopy(b, xstk(d - 2), xstk(d - 1), cg_vex(&cg)); break; }
                emit_xcopy(b, X64_XMM7, xstk(d - 2), cg_vex(&cg));
                emit_xcopy(b, xstk(d - 2), xstk(d - 1), cg_vex(&cg));
                emit_xcopy(b, xstk(d - 1), X64_XMM7, cg_vex(&cg));
                break;
            }
            case OP_LOAD_INDEX: {
                int as = L->stack_arr[(size_t)i * NUMLOOP_MAX_DEPTH + (d - 2)];
                int li = as >= 0 ? L->slot_to_local[as] : -1;
                int arr = li >= 0 ? xarr(L, li) : X64_R11;
                if (cg_vex(&cg)) x64_vmovq_rx(b, X64_RAX, xstk(d - 1));
                else x64_movq_rx(b, X64_RAX, xstk(d - 1));
                x64_cmp_rm(b, X64_RAX, arr, ARR_LEN_OFF);
                x64_jcc(b, X64_CC_AE, deopt_label(&cg, i));
                x64_mov_rm(b, X64_RDX, arr, ARR_DATA_OFF);
                if (cg_vex(&cg)) x64_vmovsd_xmi(b, xstk(d - 2), X64_RDX, X64_RAX, 3, 0);
                else x64_movsd_xmi(b, xstk(d - 2), X64_RDX, X64_RAX, 3, 0);
                break;
            }
            case OP_STORE_INDEX: {
                int as = L->stack_arr[(size_t)i * NUMLOOP_MAX_DEPTH + (d - 3)];
                int li = as >= 0 ? L->slot_to_local[as] : -1;
                int arr = li >= 0 ? xarr(L, li) : X64_R11;
                int val_t = st[d - 1];
                emit_conv_t(b, xstk(d - 1), val_t, NL_T_F64, cg.tier);
                if (cg_vex(&cg)) x64_vmovq_rx(b, X64_RAX, xstk(d - 2));
                else x64_movq_rx(b, X64_RAX, xstk(d - 2));
                x64_cmp_rm(b, X64_RAX, arr, ARR_LEN_OFF);
                x64_jcc(b, X64_CC_AE, deopt_label(&cg, i));
                x64_mov_rm(b, X64_RDX, arr, ARR_DATA_OFF);
                if (cg_vex(&cg)) x64_vmovsd_mxi(b, X64_RDX, X64_RAX, 3, 0, xstk(d - 1));
                else x64_movsd_mxi(b, X64_RDX, X64_RAX, 3, 0, xstk(d - 1));
                break;
            }
            case OP_NEG: {
                int t = st[d - 1];
                int xmm = xstk(d - 1);
                if (t == NL_T_INT) {
                    if (cg_vex(&cg)) x64_vmovq_rx(b, X64_RAX, xmm);
                    else x64_movq_rx(b, X64_RAX, xmm);
                    x64_neg(b, X64_RAX);
                    x64_jcc(b, X64_CC_O, deopt_label(&cg, i));
                    if (cg_vex(&cg)) x64_vmovq_xr(b, xmm, X64_RAX);
                    else x64_movq_xr(b, xmm, X64_RAX);
                } else if (t == NL_T_F32) {
                    if (cg_vex(&cg)) x64_vmovq_rx(b, X64_RAX, xmm);
                    else x64_movq_rx(b, X64_RAX, xmm);
                    x64_mov_abs(b, X64_RCX, 0x80000000ULL);
                    x64_xor_rr(b, X64_RAX, X64_RCX);
                    if (cg_vex(&cg)) x64_vmovq_xr(b, xmm, X64_RAX);
                    else x64_movq_xr(b, xmm, X64_RAX);
                } else {
                    if (cg_vex(&cg)) x64_vmovq_rx(b, X64_RAX, xmm);
                    else x64_movq_rx(b, X64_RAX, xmm);
                    x64_mov_abs(b, X64_RCX, 0x8000000000000000ULL);
                    x64_xor_rr(b, X64_RAX, X64_RCX);
                    if (cg_vex(&cg)) x64_vmovq_xr(b, xmm, X64_RAX);
                    else x64_movq_xr(b, xmm, X64_RAX);
                }
                break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: {
                int a_t = st[d - 2], b_t = st[d - 1];
                int da = xstk(d - 2), db = xstk(d - 1);
                int r_t;
                if (ins->op == OP_DIV) r_t = (L->math_mode == MATH_FLOAT32) ? NL_T_F32 : NL_T_F64;
                else if (a_t == NL_T_INT && b_t == NL_T_INT) r_t = NL_T_INT;
                else r_t = (L->math_mode == MATH_FLOAT32) ? NL_T_F32 : NL_T_F64;
                if (ins->op == OP_DIV) {
                    /* zero divisor check on the raw operand before conversion */
                    if (b_t == NL_T_INT) {
                        if (cg_vex(&cg)) x64_vmovq_rx(b, X64_RAX, db);
                        else x64_movq_rx(b, X64_RAX, db);
                        x64_test_rr(b, X64_RAX, X64_RAX);
                        x64_jcc(b, X64_CC_E, deopt_label(&cg, i));
                    } else if (b_t == NL_T_F32) {
                        int nz = x64_new_label(b);
                        if (cg_vex(&cg)) {
                            x64_vxorps(b, X64_XMM7, X64_XMM7, X64_XMM7);
                            x64_vucomiss(b, db, X64_XMM7);
                        } else {
                            x64_xorps(b, X64_XMM7, X64_XMM7);
                            x64_ucomiss(b, db, X64_XMM7);
                        }
                        x64_jcc(b, X64_CC_P, nz);
                        x64_jcc(b, X64_CC_E, deopt_label(&cg, i));
                        x64_bind(b, nz);
                    } else {
                        int nz = x64_new_label(b);
                        if (cg_vex(&cg)) {
                            x64_vxorps(b, X64_XMM7, X64_XMM7, X64_XMM7);
                            x64_vucomisd(b, db, X64_XMM7);
                        } else {
                            x64_xorps(b, X64_XMM7, X64_XMM7);
                            x64_ucomisd(b, db, X64_XMM7);
                        }
                        x64_jcc(b, X64_CC_P, nz);
                        x64_jcc(b, X64_CC_E, deopt_label(&cg, i));
                        x64_bind(b, nz);
                    }
                    emit_conv_t(b, da, a_t, r_t, cg.tier);
                    emit_conv_t(b, db, b_t, r_t, cg.tier);
                    if (cg_vex(&cg)) {
                        if (r_t == NL_T_F32) x64_vdivss(b, da, da, db);
                        else x64_vdivsd(b, da, da, db);
                    } else {
                        if (r_t == NL_T_F32) x64_divss(b, da, db);
                        else x64_divsd(b, da, db);
                    }
                } else if (r_t == NL_T_INT) {
                    if (cg_vex(&cg)) {
                        x64_vmovq_rx(b, X64_RAX, da);
                        x64_vmovq_rx(b, X64_RCX, db);
                    } else {
                        x64_movq_rx(b, X64_RAX, da);
                        x64_movq_rx(b, X64_RCX, db);
                    }
                    if (ins->op == OP_ADD) x64_add_rr(b, X64_RAX, X64_RCX);
                    else if (ins->op == OP_SUB) x64_sub_rr(b, X64_RAX, X64_RCX);
                    else x64_imul_rr(b, X64_RAX, X64_RCX);
                    x64_jcc(b, X64_CC_O, deopt_label(&cg, i));
                    if (cg_vex(&cg)) x64_vmovq_xr(b, da, X64_RAX);
                    else x64_movq_xr(b, da, X64_RAX);
                } else {
                    emit_conv_t(b, da, a_t, r_t, cg.tier);
                    emit_conv_t(b, db, b_t, r_t, cg.tier);
                    if (cg_vex(&cg)) {
                        if (r_t == NL_T_F32) {
                            if (ins->op == OP_ADD) x64_vaddss(b, da, da, db);
                            else if (ins->op == OP_SUB) x64_vsubss(b, da, da, db);
                            else x64_vmulss(b, da, da, db);
                        } else {
                            if (ins->op == OP_ADD) x64_vaddsd(b, da, da, db);
                            else if (ins->op == OP_SUB) x64_vsubsd(b, da, da, db);
                            else x64_vmulsd(b, da, da, db);
                        }
                    } else {
                        if (r_t == NL_T_F32) {
                            if (ins->op == OP_ADD) x64_addss(b, da, db);
                            else if (ins->op == OP_SUB) x64_subss(b, da, db);
                            else x64_mulss(b, da, db);
                        } else {
                            if (ins->op == OP_ADD) x64_addsd(b, da, db);
                            else if (ins->op == OP_SUB) x64_subsd(b, da, db);
                            else x64_mulsd(b, da, db);
                        }
                    }
                }
                break;
            }
            case OP_BITAND: case OP_BITOR: case OP_BITXOR: {
                int da = xstk(d - 2), db = xstk(d - 1);
                if (cg_vex(&cg)) {
                    x64_vmovq_rx(b, X64_RAX, da);
                    x64_vmovq_rx(b, X64_RCX, db);
                } else {
                    x64_movq_rx(b, X64_RAX, da);
                    x64_movq_rx(b, X64_RCX, db);
                }
                if (ins->op == OP_BITAND) x64_and_rr(b, X64_RAX, X64_RCX);
                else if (ins->op == OP_BITOR) x64_or_rr(b, X64_RAX, X64_RCX);
                else x64_xor_rr(b, X64_RAX, X64_RCX);
                if (cg_vex(&cg)) x64_vmovq_xr(b, da, X64_RAX);
                else x64_movq_xr(b, da, X64_RAX);
                break;
            }
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                int a_t = st[d - 2], b_t = st[d - 1];
                int da = xstk(d - 2), db = xstk(d - 1);
                /* fuse `compare; jmp_if_*` when the jump consumes the result
                 * directly (compare at depth 2, jump at depth 1) */
                if (i + 1 < n && d == 2) {
                    const NumLoopInsn *nx = &L->insns[i + 1];
                    if ((nx->op == OP_JMP_IF_FALSE || nx->op == OP_JMP_IF_TRUE) && nx->depth == 1) {
                        int target = (nx->a == L->start_pc) ? cg.back_target : get_exit_label(&cg, nx->a);
                        emit_compare_branch_t(b, ins->op, da, db, a_t, b_t,
                                              nx->op == OP_JMP_IF_TRUE, target, cg.tier);
                        fused_jump = i + 1;
                        break;
                    }
                }
                emit_compare_t(b, ins->op, da, db, a_t, b_t, cg.tier);
                break;
            }
            case OP_AND: case OP_OR: {
                int a_t = st[d - 2], b_t = st[d - 1];
                emit_truthy_t(b, xstk(d - 2), a_t, cg.tier);
                x64_mov_rr(b, X64_RDX, X64_RAX);
                emit_truthy_t(b, xstk(d - 1), b_t, cg.tier);
                if (ins->op == OP_AND) x64_and_rr(b, X64_RAX, X64_RDX);
                else x64_or_rr(b, X64_RAX, X64_RDX);
                if (cg_vex(&cg)) x64_vmovq_xr(b, xstk(d - 2), X64_RAX);
                else x64_movq_xr(b, xstk(d - 2), X64_RAX);
                break;
            }
            case OP_NOT: {
                int a_t = st[d - 1];
                emit_truthy_t(b, xstk(d - 1), a_t, cg.tier);
                x64_mov_ri32(b, X64_RCX, 1);
                x64_xor_rr(b, X64_RAX, X64_RCX);
                if (cg_vex(&cg)) x64_vmovq_xr(b, xstk(d - 1), X64_RAX);
                else x64_movq_xr(b, xstk(d - 1), X64_RAX);
                break;
            }
            case OP_JMP: {
                if (ins->a == L->start_pc) x64_jmp(b, cg.back_target);
                break;
            }
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
                if (i == fused_jump) break; /* already emitted with the compare */
                int target = (ins->a == L->start_pc) ? cg.back_target : get_exit_label(&cg, ins->a);
                int when_true = (ins->op == OP_JMP_IF_TRUE);
                int a_t = st[d - 1];
                emit_truthy_t(b, xstk(d - 1), a_t, cg.tier);
                x64_test_rr(b, X64_RAX, X64_RAX);
                x64_jcc(b, when_true ? X64_CC_NE : X64_CC_E, target);
                break;
            }
            default:
                break;
        }
        }
    }
    if (L->backedge_is_cond) {
        /* fall-through of a conditional back edge exits at end_pc */
        int elabel = get_exit_label(&cg, L->end_pc);
        x64_jmp(b, elabel);
    }

    /* ---- exit stubs ---- */
    for (int e = 0; e < cg.nexits; e++) {
        x64_bind(b, cg.exits[e].label);
        emit_ma_merge(&cg);
        emit_store_locals(&cg);
        emit_sync_sp(&cg);
        x64_mov_mi64(b, cg.reg_vm, OFF_VM_PC, (int64_t)cg.exits[e].target);
        emit_restore_xmm(b, frame_bytes);
        x64_jmp(b, cg.exit_dispatch);
    }

    /* ---- deopt stubs ---- */
    for (int i = 0; i < n; i++) {
        if (cg.deopt_lbl[i] < 0) continue;
        const NumLoopInsn *ins = &L->insns[i];
        const int8_t *st = L->stack_types + (size_t)i * NUMLOOP_MAX_DEPTH;
        x64_bind(b, cg.deopt_lbl[i]);
        emit_ma_merge(&cg);
        emit_store_locals(&cg);
        emit_materialize_stack(&cg, st, ins->depth, i);
        emit_sync_sp(&cg);
        x64_mov_mi64(b, cg.reg_vm, OFF_VM_PC, (int64_t)ins->pc);
        emit_restore_xmm(b, frame_bytes);
        x64_jmp(b, cg.deopt_dispatch);
    }
}
