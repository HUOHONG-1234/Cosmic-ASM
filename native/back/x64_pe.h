#ifndef COSMIC_X64_PE_H
#define COSMIC_X64_PE_H

/* Minimal PE32+ (win-x64) executable writer for the v12 native backend.
 * Only what a console exe needs: generated code + data sections, optional extra
 * sections copied from the fixed-RVA runtime image, an import directory and no
 * relocations (fixed image base, no DYNAMIC_BASE). */

#include "cb.h"
#include <stdint.h>

#define PE_IMAGE_BASE 0x140000000ULL
#define PE_TEXT_RVA 0x1000u

typedef struct {
    const char *dll;
    const char *symbol;
} PeImport;

/* An extra section copied verbatim at a fixed RVA (name field is 8 raw bytes so
 * ld-style names such as "/4" survive). */
typedef struct {
    char name[8];
    uint32_t rva;
    uint32_t vsize;
    uint32_t raw_size;          /* bytes copied from `raw`; 0 for pure .bss */
    const unsigned char *raw;
    uint32_t chars;
} PeSection;

typedef struct {
    const unsigned char *text;
    size_t text_size;
    const unsigned char *rdata;
    size_t rdata_size;
    uint32_t text_rva;   /* 0 = PE_TEXT_RVA */
    uint32_t rdata_rva;  /* 0 = right after .text */
    uint32_t entry_rva;
    uint32_t import_rva;
    uint32_t import_size;
    uint32_t stack_reserve;
    const PeSection *extra_sections;
    size_t nextra_sections;
} PeImage;

/* RVA of the data section when the code section has `text_size` bytes. */
uint32_t pe_rdata_rva(size_t text_size);

/* Append import descriptor tables (ILT/IAT/hint-name/dll names) to `out`,
 * assuming `out` starts at RVA `rva_base`. `extra_rows` (extra_row_count raw
 * 20-byte descriptors taken from the runtime image) are appended right after
 * our own descriptors so the loader resolves both sets.
 * iat_rvas[i] receives the RVA of the IAT slot for imports[i].
 * Returns 0 on success; the import directory RVA goes to *import_rva_out and its
 * byte size to *import_size_out. */
int pe_build_imports(
    const PeImport *imports, size_t count,
    const unsigned char *extra_rows, size_t extra_row_count,
    uint32_t rva_base, StrBuf *out,
    uint32_t *iat_rvas, uint32_t *import_rva_out, uint32_t *import_size_out
);

/* Write the finished image to `path`. Returns 0 on success. */
int pe_write(const char *path, const PeImage *image, char **err);

#endif
