/* v20: NIR loop emitter entry point.
 *
 * The optimising emitter is still being rebuilt (see plan v20/v21).  Until it
 * lands, return 0 so callers fall back to the verified legacy emitter
 * (numloop_codegen_emit) and the rest of the toolchain stays green. */
#include "nir.h"

int nir_emit_loop(const NumLoopCodegen *cg) {
    (void)cg;
    return 0;
}
