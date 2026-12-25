#ifndef COSMIC_X64_ELF_H
#define COSMIC_X64_ELF_H

/* v22.2: ELF64 (x86-64) writer for the Linux AOT backend.
 *
 * The output is a fixed-address ET_EXEC image (non-PIE): generated .text and
 * .rdata are placed at the low VAs chosen by the compiler, and the static
 * cosmicrt runtime image is copied in at its original virtual addresses so its
 * baked absolute addresses stay valid without relocations. */

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t va;
    uint64_t memsz;
    uint32_t file_off; /* offset inside the runtime image buffer */
    uint32_t filesz;
    uint32_t flags; /* PF_X=1, PF_W=2, PF_R=4 */
} ElfSegment;

typedef struct {
    const unsigned char *text;
    size_t text_size;
    const unsigned char *rdata;
    size_t rdata_size;
    uint64_t text_va;
    uint64_t rdata_va;
    uint64_t entry; /* rt image e_entry (libc crt _start) */
    const unsigned char *rt_image;
    const ElfSegment *rt_segments;
    int rt_nsegments;
} ElfImage;

/* Write the finished executable to `path` (and mark it executable). Returns 0
 * on success; on failure returns -1 and fills *err with a malloc'd message. */
int elf_write(const char *path, const ElfImage *img, char **err);

#endif
