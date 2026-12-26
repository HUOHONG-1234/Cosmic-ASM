#ifndef COSMIC_VM_V22LOOP_H
#define COSMIC_VM_V22LOOP_H

/* v22.1 fast loop compiler: typed GPR/XMM register machine with structured
 * CFG support, entry-guarded bounds-check elimination and optional inlined
 * numeric leaf calls.  Used by the VM JIT and the x64 AOT backend before the
 * legacy numloop/NIR emitters; returns 0 when the region is not supported so
 * callers can fall back. */

#include <stdint.h>
#include <stddef.h>
#include "x64.h"
#include "numloop_codegen.h"
#include "typeinfo.h"

typedef struct V22FuncView {
    uint32_t entry;
    uint32_t argc;
    uint32_t locals;
    uint32_t flags;
    const char *name;
} V22FuncView;

typedef struct V22LoopEnv {
    const unsigned char *data; /* CBC2 image base (for constant pool lookup) */
    size_t data_len;
    const unsigned char *code;
    uint32_t code_len;
    const uint32_t *const_off; /* constant index -> offset in data */
    uint32_t const_count;
    int math_mode;
    int strict;
    int tolerant;
    int cpu_tier;
    int allow_fma;
    int allow_reassoc; /* #%reassoc: reassociated reductions (real execution) */
    int allow_fold;    /* #%fold: closed-form loop folding (implies reassoc) */
    uint32_t max_slot; /* enclosing function local count (valid slots < max_slot) */
    int nfuncs;
    const V22FuncView *funcs;
    const TypeInfo *types;
} V22LoopEnv;

/* Emit a fast loop blob for [start, end) into cg->b using the same prologue/
 * epilogue label contract as numloop_codegen_emit.  Returns 1 when emitted,
 * 0 when unsupported (no code is emitted in that case).  *out_max_depth (if
 * non-NULL) receives the maximum operand stack depth used for vm stack room. */
int v22_emit_loop(const V22LoopEnv *env, uint32_t start, uint32_t end,
                  NumLoopCodegen *cg, int *out_max_depth);

/* v22.2 reassociation-only closed forms.  Given an inner loop, look for the
 * enclosing loop and, when it is a repeated inner affine map or a repeated
 * inner reduction, emit one blob for the whole outer loop (same prologue /
 * epilogue label contract).  Returns 1 when emitted, 0 with no code emitted
 * otherwise (unsupported shape, nested bounds check, or reassoc disabled). */
int v22_emit_nested_collapse(const V22LoopEnv *env, uint32_t outer_start, uint32_t outer_end,
                             NumLoopCodegen *cg, int *out_max_depth);


#endif
