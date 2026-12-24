#ifndef COSMIC_NUMLOOP_CODEGEN_H
#define COSMIC_NUMLOOP_CODEGEN_H

/* v17: x86-64 code generator for NumLoopInfo (shared by the loop JIT and the
 * x64 AOT backend).  Emits a pure register-machine loop:
 *   - numeric locals live in XMM8..XMM15 (up to 8): integer locals keep their
 *     64-bit bits in the low half (movq), F64 locals hold a double, F32 locals
 *     hold a single, NL_T_ANY parameters hold a double
 *   - the evaluation stack lives in XMM0..XMM6 (max depth 7)
 *   - XMM7 is a scratch register
 *
 * No tagged Value memory is touched inside the loop; values are materialised
 * into frame locals / the VM value stack only at entry, exit and deopt. */

#include <stdint.h>
#include "x64.h"
#include "numloop.h"

typedef struct NumLoopCodegen {
    X64Buf *b;
    const NumLoopInfo *loop;
    int reg_vm;            /* GPR already holding Vm* (preserved by the blob) */
    int reg_locals;        /* GPR the entry guard fills with Frame::locals */
    int reg_stack;         /* GPR the entry guard fills with the value-stack top
                            * (not written to vm->sp; the caller re-derives it) */
    /* Labels the caller must bind after the blob:
     *   label_guard_fail     - entry guard failed: XMM6..15 restored, RSP back to
     *                          blob entry, no VM state modified
     *   label_exit_dispatch  - normal loop exit: vm->pc / locals / stack updated
     *   label_deopt_dispatch - deopt: vm->pc points at the instruction to
     *                          re-execute, locals + its operands are on the VM
     *                          stack (caller syncs vm->sp from reg_stack or from
     *                          vm->stack[sp]) */
    int label_guard_fail;
    int label_exit_dispatch;
    int label_deopt_dispatch;
    /* v18.1: CPU tier to compile for (0/v1 = SSE2, COSMIC_CPU_V2+ = VEX).
     * FMA fusion is only enabled when v2a is reached and allow_fma is set. */
    int cpu_tier;
    int allow_fma;
    /* v18: #%reassoc = on - allows float reduction reassociation (multi-accumulator) */
    int allow_reassoc;
} NumLoopCodegen;

void numloop_codegen_emit(const NumLoopCodegen *cg);

#endif
