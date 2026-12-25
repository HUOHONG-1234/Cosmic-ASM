#include "x64_elf.h"
#include "cb.h"
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

#define PF_X 1u
#define PF_W 2u
#define PF_R 4u

#define PT_LOAD 1u
#define PT_GNU_STACK 0x6474e551u

#define ELF_PAGE 0x1000u

typedef struct {
    uint64_t va, memsz;
    uint32_t flags;
    const unsigned char *src;
    size_t filesz;
} OutSeg;

static void put16(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static void put64(unsigned char *p, uint64_t v) {
    put32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

int elf_write(const char *path, const ElfImage *img, char **err) {
    if (err) *err = NULL;
    int cap = img->rt_nsegments + 3;
    OutSeg *segs = (OutSeg *)xcalloc((size_t)cap, sizeof(OutSeg));
    int n = 0;
    if (img->text_size > 0) {
        segs[n].va = img->text_va;
        segs[n].memsz = img->text_size;
        segs[n].filesz = img->text_size;
        segs[n].flags = PF_R | PF_X;
        segs[n].src = img->text;
        n++;
    }
    if (img->rdata_size > 0) {
        segs[n].va = img->rdata_va;
        segs[n].memsz = img->rdata_size;
        segs[n].filesz = img->rdata_size;
        segs[n].flags = PF_R;
        segs[n].src = img->rdata;
        n++;
    }
    for (int i = 0; i < img->rt_nsegments; i++) {
        const ElfSegment *s = &img->rt_segments[i];
        if (s->memsz == 0) continue;
        /* overlap guard: generated code/data must stay below the runtime image */
        if (s->va < 0xFFFFFFFFull) {
            for (int k = 0; k < n; k++) {
                uint64_t a0 = segs[k].va, a1 = segs[k].va + align_up(segs[k].memsz, ELF_PAGE);
                uint64_t b0 = s->va, b1 = s->va + align_up(s->memsz, ELF_PAGE);
                if (a0 < b1 && b0 < a1) {
                    if (err) *err = xstrdup("generated code overlaps the runtime image layout");
                    free(segs);
                    return -1;
                }
            }
        }
        segs[n].va = s->va;
        segs[n].memsz = s->memsz;
        segs[n].filesz = s->filesz;
        segs[n].flags = s->flags;
        segs[n].src = s->filesz ? img->rt_image + s->file_off : NULL;
        n++;
    }

    size_t phnum = (size_t)n + 1; /* + PT_GNU_STACK */
    size_t hdr_end = 64 + phnum * 56;
    uint64_t off = align_up(hdr_end, ELF_PAGE);
    uint64_t *seg_off = (uint64_t *)xcalloc((size_t)n, sizeof(uint64_t));
    for (int i = 0; i < n; i++) {
        uint64_t want = segs[i].va % ELF_PAGE;
        uint64_t o = align_up(off, ELF_PAGE) + want;
        if ((o % ELF_PAGE) != want) o += ELF_PAGE;
        seg_off[i] = o;
        off = o + segs[i].filesz;
    }
    uint64_t file_size = off;
    if (file_size > (uint64_t)1 << 31) {
        if (err) *err = xstrdup("ELF image is too large");
        free(segs);
        free(seg_off);
        return -1;
    }

    unsigned char *file = (unsigned char *)xcalloc(1, (size_t)file_size);
    /* ELF header */
    file[0] = 0x7F;
    file[1] = 'E';
    file[2] = 'L';
    file[3] = 'F';
    file[4] = 2; /* ELFCLASS64 */
    file[5] = 1; /* ELFDATA2LSB */
    file[6] = 1; /* EV_CURRENT */
    file[7] = 0; /* ELFOSABI_SYSV */
    put16(file + 16, 2);          /* ET_EXEC */
    put16(file + 18, 62);         /* EM_X86_64 */
    put32(file + 20, 1);          /* EV_CURRENT */
    put64(file + 24, img->entry); /* e_entry */
    put64(file + 32, 64);         /* e_phoff */
    put64(file + 40, 0);          /* e_shoff */
    put32(file + 48, 0);          /* e_flags */
    put16(file + 52, 64);         /* e_ehsize */
    put16(file + 54, 56);         /* e_phentsize */
    put16(file + 56, (uint32_t)phnum);
    put16(file + 58, 64);         /* e_shentsize */
    put16(file + 60, 0);          /* e_shnum */
    put16(file + 62, 0);          /* e_shstrndx */

    unsigned char *ph = file + 64;
    for (int i = 0; i < n; i++) {
        unsigned char *p = ph + (size_t)i * 56;
        put32(p + 0, PT_LOAD);
        put32(p + 4, segs[i].flags);
        put64(p + 8, seg_off[i]);
        put64(p + 16, segs[i].va);
        put64(p + 24, segs[i].va);
        put64(p + 32, segs[i].filesz);
        put64(p + 40, segs[i].memsz);
        put64(p + 48, ELF_PAGE);
        if (segs[i].filesz && segs[i].src)
            memcpy(file + seg_off[i], segs[i].src, segs[i].filesz);
    }
    /* PT_GNU_STACK: non-executable stack */
    unsigned char *sp = ph + (size_t)n * 56;
    put32(sp + 0, PT_GNU_STACK);
    put32(sp + 4, PF_R | PF_W);
    put64(sp + 48, ELF_PAGE);

    FILE *f = fopen(path, "wb");
    if (!f) {
        if (err) *err = xstrdup("cannot create the output file");
        free(file);
        free(segs);
        free(seg_off);
        return -1;
    }
    int bad = fwrite(file, 1, (size_t)file_size, f) != (size_t)file_size;
    if (fclose(f) != 0) bad = 1;
    free(file);
    free(segs);
    free(seg_off);
    if (bad) {
        if (err) *err = xstrdup("cannot write the output file");
        return -1;
    }
#ifndef _WIN32
    chmod(path, 0755);
#endif
    return 0;
}
