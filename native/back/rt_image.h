#ifndef COSMIC_RT_IMAGE_H
#define COSMIC_RT_IMAGE_H

/* v12 Tabby Cat: 解析内嵌的 cosmicrt 运行时镜像（一个构建期用 gcc 产出的固定 RVA PE 映像）。
 * AOT 编译器把它的各个 section 原样搬到输出 exe 的相同 RVA（基址相同 → 不需要重定位），
 * 并把它的导入描述符接到自己的导入表后面。 */

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char name[9]; /* NUL-terminated section name (ld may emit "/4" style names) */
    uint32_t rva;
    uint32_t vsize;
    uint32_t raw_size;
    uint32_t raw_off;
    uint32_t chars;
} RtSection;

typedef struct {
    const unsigned char *image;
    size_t image_size;
    uint64_t image_base;
    RtSection sections[32];
    int nsections;
    uint32_t import_rva;
    uint32_t import_size;
    /* v22.2: Linux x86-64 ELF images (sections are PT_LOAD segments; rva fields
     * hold absolute virtual addresses and image_base is 0). */
    int is_elf;
    uint64_t entry; /* ELF e_entry (0 for PE) */
} RtImage;

/* Parse a PE32+ or ELF64 x86-64 image embedded in memory. Returns 0 on success,
 * -1 with *err set. */
int rt_image_parse(const unsigned char *image, size_t size, RtImage *out, char **err);

/* File bytes of a section (raw_size bytes); NULL when the section has no raw data. */
const unsigned char *rt_image_section_raw(const RtImage *img, int index);

/* Pointer to the in-memory bytes at `rva` (must lie inside a section's raw data). */
const unsigned char *rt_image_rva_bytes(const RtImage *img, uint32_t rva, size_t *available);

/* Smallest section RVA (used to make sure generated code + rdata stay below the blob). */
uint32_t rt_image_first_rva(const RtImage *img);

/* Pointer to writable bytes at `rva` inside a mutable copy of the image (NULL if not raw data). */
unsigned char *rt_image_patch_ptr(const RtImage *img, unsigned char *copy, uint32_t rva);

#endif
