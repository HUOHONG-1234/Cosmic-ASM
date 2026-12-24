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

#endif
