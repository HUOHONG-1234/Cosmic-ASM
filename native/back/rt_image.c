#include "rt_image.h"
#include "cb.h"
#include <stdio.h>
#include <string.h>

static uint16_t rd16(const unsigned char *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

/* ELF64 little-endian x86-64 executable: turn PT_LOAD segments into RtSections. */
static int rt_image_parse_elf(const unsigned char *image, size_t size, RtImage *out, char **err) {
    if (size < 64) {
        if (err) *err = xstrdup("runtime image is a truncated ELF file");
        return -1;
    }
    if (image[4] != 2 /* ELFCLASS64 */ || image[5] != 1 /* ELFDATA2LSB */) {
        if (err) *err = xstrdup("runtime image is not a 64-bit little-endian ELF");
        return -1;
    }
    if (rd16(image + 16) != 2 /* ET_EXEC */ || rd16(image + 18) != 62 /* EM_X86_64 */) {
        if (err) *err = xstrdup("runtime image is not a static x86-64 executable");
        return -1;
    }
    uint64_t phoff = rd64(image + 32);
    uint16_t phentsize = rd16(image + 54);
    uint16_t phnum = rd16(image + 56);
    if (phentsize < 56 || phnum == 0 || phnum > 32) {
        if (err) *err = xstrdup("runtime image has an unsupported program header count");
        return -1;
    }
    if (phoff + (uint64_t)phentsize * phnum > size) {
        if (err) *err = xstrdup("runtime image is truncated");
        return -1;
    }
    out->is_elf = 1;
    out->entry = rd64(image + 24);
    out->image_base = 0;
    for (uint16_t i = 0; i < phnum; ++i) {
        const unsigned char *ph = image + phoff + (size_t)i * phentsize;
        uint32_t type = rd32(ph + 0);
        if (type != 1 /* PT_LOAD */) continue;
        if (out->nsections >= 32) {
            if (err) *err = xstrdup("runtime image has too many segments");
            return -1;
        }
        uint32_t flags = rd32(ph + 4);
        uint64_t off = rd64(ph + 8);
        uint64_t vaddr = rd64(ph + 16);
        uint64_t filesz = rd64(ph + 32);
        uint64_t memsz = rd64(ph + 40);
        if (vaddr > 0xFFFFFFFFULL || memsz > 0xFFFFFFFFULL || off + filesz > size) {
            if (err) *err = xstrdup("runtime image segment does not fit the fixed address layout");
            return -1;
        }
        RtSection *s = &out->sections[out->nsections++];
        snprintf(s->name, sizeof(s->name), ".seg%d", (int)(out->nsections - 1));
        s->rva = (uint32_t)vaddr;
        s->vsize = (uint32_t)memsz;
        s->raw_size = (uint32_t)filesz;
        s->raw_off = (uint32_t)off;
        s->chars = flags; /* PF_R=4, PF_W=2, PF_X=1 */
    }
    if (out->nsections == 0) {
        if (err) *err = xstrdup("runtime image has no loadable segments");
        return -1;
    }
    return 0;
}

int rt_image_parse(const unsigned char *image, size_t size, RtImage *out, char **err) {
    memset(out, 0, sizeof(*out));
    out->image = image;
    out->image_size = size;
    if (!image || size < 0x100) {
        if (err) *err = xstrdup("runtime image is empty");
        return -1;
    }
    if (size >= 4 && image[0] == 0x7F && image[1] == 'E' && image[2] == 'L' && image[3] == 'F')
        return rt_image_parse_elf(image, size, out, err);
    if (image[0] != 'M' || image[1] != 'Z') {
        if (err) *err = xstrdup("runtime image has no MZ or ELF header");
        return -1;
    }
    uint32_t pe_off = rd32(image + 0x3C);
    if ((size_t)pe_off + 24 > size || memcmp(image + pe_off, "PE\0\0", 4) != 0) {
        if (err) *err = xstrdup("runtime image has no PE header");
        return -1;
    }
    const unsigned char *coff = image + pe_off + 4;
    int nsections = (int)rd16(coff + 2);
    int opt_size = (int)rd16(coff + 16);
    const unsigned char *opt = coff + 20;
    if ((size_t)(opt - image) + (size_t)opt_size > size) {
        if (err) *err = xstrdup("runtime image is truncated");
        return -1;
    }
    if (rd16(opt) != 0x20B) {
        if (err) *err = xstrdup("runtime image is not PE32+");
        return -1;
    }
    out->image_base = rd64(opt + 24);
    /* data directory 1 = import table */
    out->import_rva = rd32(opt + 112 + 8);
    out->import_size = rd32(opt + 112 + 12);
    if (nsections <= 0 || nsections > 32) {
        if (err) *err = xstrdup("runtime image has an unsupported section count");
        return -1;
    }
    out->nsections = nsections;
    const unsigned char *sec = opt + opt_size;
    for (int i = 0; i < nsections; ++i) {
        RtSection *s = &out->sections[i];
        memcpy(s->name, sec + i * 40, 8);
        s->name[8] = '\0';
        s->vsize = rd32(sec + i * 40 + 8);
        s->rva = rd32(sec + i * 40 + 12);
        s->raw_size = rd32(sec + i * 40 + 16);
        s->raw_off = rd32(sec + i * 40 + 20);
        s->chars = rd32(sec + i * 40 + 36);
        if ((size_t)s->raw_off + s->raw_size > size) {
            if (err) *err = xstrdup("runtime image section points outside the image");
            return -1;
        }
    }
    return 0;
}

const unsigned char *rt_image_section_raw(const RtImage *img, int index) {
    if (index < 0 || index >= img->nsections) return NULL;
    const RtSection *s = &img->sections[index];
    if (s->raw_size == 0) return NULL;
    return img->image + s->raw_off;
}

const unsigned char *rt_image_rva_bytes(const RtImage *img, uint32_t rva, size_t *available) {
    for (int i = 0; i < img->nsections; ++i) {
        const RtSection *s = &img->sections[i];
        uint32_t span = s->raw_size ? s->raw_size : s->vsize;
        if (rva >= s->rva && rva < s->rva + span) {
            if (available) *available = (size_t)(s->rva + span - rva);
            if (rva - s->rva >= s->raw_size) return NULL; /* inside zero-filled tail */
            return img->image + s->raw_off + (rva - s->rva);
        }
    }
    if (available) *available = 0;
    return NULL;
}

uint32_t rt_image_first_rva(const RtImage *img) {
    uint32_t best = 0xFFFFFFFFu;
    for (int i = 0; i < img->nsections; ++i) {
        if (img->sections[i].rva < best) best = img->sections[i].rva;
    }
    return best;
}

unsigned char *rt_image_patch_ptr(const RtImage *img, unsigned char *copy, uint32_t rva) {
    for (int i = 0; i < img->nsections; ++i) {
        const RtSection *s = &img->sections[i];
        if (rva >= s->rva && rva < s->rva + s->raw_size) {
            return copy + s->raw_off + (rva - s->rva);
        }
    }
    return NULL;
}
