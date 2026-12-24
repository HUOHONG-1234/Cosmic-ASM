#ifndef COSMIC_NUMLOOP_H
#define COSMIC_NUMLOOP_H

/* v17: shared numeric loop analyzer for the loop JIT (native/vm/jit.c) and the
 * AOT backend (native/back/x64_codegen.c).
 *
 * Recognises a natural loop [start, end) whose back edge is the last
 * instruction of the region and which only uses pure numeric instructions on
 * local scalar variables.  The generated register machine keeps every numeric
 * local in a register across iterations (no tagged Value traffic inside the
 * loop); tagged values are materialised only at entry, exit and deopt. */

#include <stdint.h>
#include "isa.h"

#define NUMLOOP_MAX_LOCALS 24 /* numeric locals (8 XMM + spill slots) + array locals (4 GPR) */
#define NUMLOOP_MAX_ARRAYS 4
#define NUMLOOP_MAX_NUMERIC 20 /* 8 in XMM8..15, the rest in native spill slots */
#define NUMLOOP_MAX_XMM_LOCALS 8
/* v20: integer locals live in GPRs instead of XMMs (no vmovq round-trips for
 * compare / address arithmetic).  These are the GPRs available inside the
 * emitted blob: the two scratch registers RAX/RCX/RDX, plus (when the array
 * locals use fewer than 4 registers) the remaining R8..R11 array slots. */
#define NUMLOOP_MAX_GPR_LOCALS 4
#define NUMLOOP_MAX_DEPTH  7 /* XMM0..XMM6 stack, XMM7 scratch, XMM8..XMM15 locals */
#define NUMLOOP_MAX_INSNS  4096

/* Static slot type. */
enum {
    NL_T_UNKNOWN = 0, /* not resolved (unused stack slot) */
    NL_T_INT,         /* V_INT (int64 bits kept in the register) */
    NL_T_F64,         /* V_FLOAT double */
    NL_T_F32,         /* V_FLOAT binary32 (float bits in the low 32 bits) */
    NL_T_ANY,         /* read-only number (e.g. function parameter): held as
                       * double; only used where the VM itself converts to
                       * double (comparisons, division, mixed arithmetic,
                       * truthiness). In float32 mode the use site converts
                       * it to single precision like the VM does. */
    NL_T_ARRAY,       /* v18: V_ARRAY local, held as ArrayVal* in a GPR.  Array
                       * locals are never reassigned inside the loop, so a value
                       * on the virtual stack is always identical to its local. */
    NL_T_NUM          /* conflicting types: rejected */
};

typedef struct NumLoopInsn {
    uint32_t pc;
    uint8_t op;
    int8_t depth;   /* virtual stack depth before the instruction */
    uint32_t a, b;
    int64_t imm;
    uint64_t f64bits; /* OP_PUSH_F64: IEEE-754 double bits of the constant */
    uint32_t next;
} NumLoopInsn;

typedef struct NumLoopInfo {
    uint32_t start_pc, end_pc;
    int ninsns;
    NumLoopInsn *insns;
    /* Stack types before each instruction (ninsns * NUMLOOP_MAX_DEPTH;
     * NL_T_UNKNOWN where the slot is unused). */
    int8_t *stack_types;
    int64_t local_slot[NUMLOOP_MAX_LOCALS]; /* register index -> local slot */
    uint8_t local_type[NUMLOOP_MAX_LOCALS];
    uint8_t local_readonly[NUMLOOP_MAX_LOCALS]; /* 1 = never stored in the loop */
    int nlocals;
    int n_numeric;          /* numeric locals (XMM8..XMM15 ordinal) */
    int n_array;            /* array locals (R8..R11 ordinal) */
    int n_int;              /* v20: integer locals held in GPRs (RBX/RSI/RDI...) */
    int8_t local_is_array[NUMLOOP_MAX_LOCALS];
    int8_t local_is_gpr[NUMLOOP_MAX_LOCALS]; /* v20: integer local held in a GPR */
    int8_t local_reg[NUMLOOP_MAX_LOCALS]; /* numeric: XMM ordinal 0..7; array/GPR: ordinal */
    int slot_to_local[256]; /* local slot -> register index, -1 otherwise */
    int max_slot;
    int max_depth;
    int uses_f32;
    int has_fp;
    int has_int;
    int math_mode;          /* MATH_FLOAT64 or MATH_FLOAT32 */
    /* v18: stack source slot for NL_T_ARRAY stack entries (ninsns * NUMLOOP_MAX_DEPTH,
     * -1 elsewhere).  Codegen reads the array pointer straight from that local's
     * GPR; array stack entries never occupy an XMM. */
    int16_t *stack_arr;
    uint32_t backedge_pc;   /* pc of the back edge instruction (jmp/jcc to start) */
    int backedge_is_cond;
} NumLoopInfo;

/* Returns 1 when [start, end) can be compiled as a numeric register loop.
 * `f64bits` maps constant index -> IEEE-754 double bits (only CONST_F64 entries
 * matter) with `f64bits_count` entries.  `max_slot` is the enclosing function's
 * local count (slots must be < max_slot).  `math_mode` is the region's math mode
 * (only FLOAT64 and FLOAT32 are accepted).  `strict` disables specialisation. */
int numloop_analyze(const unsigned char *code, uint32_t code_len, uint32_t start, uint32_t end,
                    int math_mode, int strict, int max_slot, const uint64_t *f64bits,
                    uint32_t f64bits_count, NumLoopInfo *out);

void numloop_free(NumLoopInfo *info);

/* Decode one instruction at pc. */
int numloop_decode(const unsigned char *code, uint32_t code_len, uint32_t pc,
                   uint32_t *next, uint8_t *op, uint32_t *a, uint32_t *b, int64_t *imm);

#endif
