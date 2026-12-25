#ifndef COSMIC_X64_CODEGEN_H
#define COSMIC_X64_CODEGEN_H

#include <stddef.h>

typedef struct {
    char *message;
    int line;
} AotError;

void aot_error_free(AotError *error);

/* Compile CBC2 bytecode (CBC1 ESU legacy also accepted) into a standalone win-x64 PE executable.
 * Returns 0 on success; on failure returns -1 and fills `error`. */
int x64_aot_compile(
    const unsigned char *bytecode, size_t len, const char *output_path, AotError *error
);

/* v22.2: DLL export declaration (from `#export fn (TYPES) -> TYPE [as SYM]`). */
typedef struct AotExport {
    const char *name;        /* cosmic function name */
    const char *params;      /* comma-separated uppercase parameter types */
    const char *ret;         /* uppercase return type */
    const char *export_name; /* exported symbol */
    int line;
} AotExport;

/* Compile to a win-x64 PE DLL exporting `exports` (each wrapped by a C ABI
 * thunk). export_count must be >= 1. */
int x64_aot_compile_ex(
    const unsigned char *bytecode, size_t len, const char *output_path,
    const AotExport *exports, size_t export_count, AotError *error
);

#endif
