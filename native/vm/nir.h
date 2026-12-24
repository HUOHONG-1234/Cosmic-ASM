#ifndef COSMIC_NIR_H
#define COSMIC_NIR_H

/* v20: SSA-style loop IR and optimising code generator for numeric loops.
 *
 * Replaces the legacy "stack-machine straight translation" for loops whose
 * shape it can handle; callers fall back to numloop_codegen_emit() otherwise.
 *
 * What it does on top of the legacy emitter:
 *   - loop-carried integer locals live in GPRs (no vmovq round-trips per
 *     compare/address)
 *   - GVN: the loop predicate, address bases and constants are computed once;
 *     duplicated pure expressions collapse into a single value
 *   - LICM: loop-invariant constants and array data/length values are loaded
 *     in the preheader
 *   - BCE + loop versioning: when the induction variable is proven in range
 *     (`iv = iv0; iv < bound; iv += 1` with `0 <= iv0` and `bound <= a.len`),
 *     the per-element bounds checks are dropped from the fast loop and a
 *     preheader guard routes failing cases to a slow version that still checks
 *   - loop inversion + unrolling x2/x4: the exit test runs once per group of
 *     iterations instead of once per iteration
 *   - PBQP register allocation: values are coloured by cost (loop frequency
 *     weighted), interference pairs forbid the same register; values with no
 *     register spill to a native stack slot
 */
#include <stdint.h>
#include "x64.h"
#include "numloop.h"
#include "numloop_codegen.h"

/* Try to emit the optimised loop.  Returns 1 when the loop was emitted
 * (labels bound, guard/exit/deopt labels referenced) and 0 when the loop shape
 * is not supported (caller emits the legacy version). */
int nir_emit_loop(const NumLoopCodegen *cg);

#endif
