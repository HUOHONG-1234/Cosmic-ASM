#ifndef COSMIC_FRONT_OPT_H
#define COSMIC_FRONT_OPT_H

#include <stddef.h>
#include <stdint.h>

/* v14 compiler optimiser (C stage0). Mirrors the pass pipeline of the bootstrap
 * compiler (native/front/asm/cosmicc.cos) so that -O1/-O2 bytecode is identical. */

typedef struct {
    int number;       /* 1-based source line number */
    const char *text; /* trimmed source line */
} OptSourceLine;

typedef struct {
    void *ud;
    /* Constant pool hooks: text constants dedupe (add_text_const); F64 constants
     * append a new slot from raw IEEE-754 bits (never deduped). */
    uint32_t (*add_text_const)(void *ud, const char *s);
    uint32_t (*add_f64_bits)(void *ud, uint64_t bits);
    /* Returns the text of a CONST_TEXT slot, or NULL when the index/kind is not text. */
    const char *(*const_text_at)(void *ud, uint32_t idx);
    /* O3: returns 1 and *bits (raw IEEE-754) for a CONST_F64 slot. */
    int (*const_f64_bits_at)(void *ud, uint32_t idx, uint64_t *bits);
    /* Returns 1 when a user function with this name exists (shadows a builtin). */
    int (*has_func)(void *ud, const char *name);

    uint32_t *func_entries; /* in/out function entry pcs */
    int nfuncs;
    int nconsts; /* constant pool size (for global name immutability pre-scan) */

    const uint32_t *line_pc;  /* old line table (pc -> line) */
    const uint32_t *line_num;
    int nlt;

    const OptSourceLine *lines;
    int nlines;

    const char **frozen_names; /* lower-case variable names from #%no-precompute */
    int nfrozen_names;
    const int *freeze_next_lines; /* line numbers of #%no-precompute-next directives */
    int nfreeze_next_lines;

    int initial_mode; /* program default math mode (header) for code before the first MATH_MODE */
    int strict; /* program compiled in strict mode: O3 skips dead-store elimination */
    unsigned char **code; /* in/out: replaced with xmalloc'd optimised code when changed */
    size_t *code_len;

    /* Line table rebuilt by the optimiser (malloc'd arrays; caller frees). Filled when
     * the optimiser replaces the code; the rebuild matches the bootstrap compiler's
     * add_line_entry (adjacent equal lines are coalesced). */
    uint32_t **new_line_pc;
    uint32_t **new_line_num;
    int *new_nlt;
} OptInput;

/* Optimise in->code for the given level (1 = C1 cleanup, 2 = C1 + C2 precompute).
 * Level <= 0 is a no-op. Returns 1 when the code buffer was replaced. */
int cosmic_optimize_code(OptInput *in, int level);

#endif
