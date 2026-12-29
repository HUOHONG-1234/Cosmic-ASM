#ifndef COSMIC_VM_FUNCJIT_H
#define COSMIC_VM_FUNCJIT_H

/* v23.8: native function compiler for pure numeric Cosmic functions.
 *
 * A function is compiled when it only uses int64/float64 locals, arithmetic,
 * comparisons, jumps (if/while), returns and calls to other compiled
 * functions.  Compiled functions use a real native call/ret sequence, so a
 * recursive call costs a handful of cycles instead of an interpreter frame.
 * Anything outside that subset (arrays, text, globals, division, ...) keeps
 * running in the interpreter; a runtime guard (int64 overflow) falls back to
 * the interpreter for that call as well. */

#include <stddef.h>
#include <stdint.h>

struct Vm;
struct Value;

/* Try to run `fi` natively from the interpreter.  `args` points at `argc`
 * consecutive argument values; on success the boxed result is stored in *out
 * and 1 is returned.  Returns 0 when the call must take the normal path
 * (not compiled, argument count/type mismatch, or a bailout occurred). */
int funcjit_call_value(struct Vm *vm, uint32_t fi, const struct Value *args, int argc,
                       struct Value *out);

/* Free all native code and metadata owned by the VM. */
void funcjit_free(struct Vm *vm);

/* Number of functions compiled so far (diagnostics). */
int funcjit_compiled_count(struct Vm *vm);

#endif
