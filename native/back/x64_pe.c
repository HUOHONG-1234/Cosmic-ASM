#include "x64_pe.h"
#include <stdio.h>
#include <string.h>

static size_t align_up(size_t value, size_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

static void put_u16(unsigned char *p, uint32_t value) {
    p[0] = (unsigned char)(value & 0xFF);
    p[1] = (unsigned char)((value >> 8) & 0xFF);
}

static void put_u32(unsigned char *p, uint32_t value) {
    p[0] = (unsigned char)(value & 0xFF);
    p[1] = (unsigned char)((value >> 8) & 0xFF);
    p[2] = (unsigned char)((value >> 16) & 0xFF);
    p[3] = (unsigned char)((value >> 24) & 0xFF);
}

static void put_u64(unsigned char *p, uint64_t value) {
    put_u32(p, (uint32_t)(value & 0xFFFFFFFFu));
    put_u32(p + 4, (uint32_t)(value >> 32));
}

uint32_t pe_rdata_rva(size_t text_size) {
    return (uint32_t)(PE_TEXT_RVA + align_up(text_size ? text_size : 1, 0x1000));
}

static void sb_append_zeros(StrBuf *out, size_t count) {
    for (size_t i = 0; i < count; ++i) sb_addc(out, 0);
}

static void sb_patch_u32(StrBuf *out, size_t offset, uint32_t value) {
    if (offset + 4 > out->len) return;
    put_u32((unsigned char *)out->data + offset, value);
}

int pe_build_imports(
    const PeImport *imports, size_t count,
    const unsigned char *extra_rows, size_t extra_row_count,
    uint32_t rva_base, StrBuf *out,
    uint32_t *iat_rvas, uint32_t *import_rva_out, uint32_t *import_size_out
) {
    /* group by dll, preserving order of first appearance */
    typedef struct { const char *dll; size_t first, count; } Group;
    Group *groups = (Group *)xcalloc(count ? count : 1, sizeof(Group));
    size_t ngroups = 0;
    for (size_t i = 0; i < count; ++i) {
        size_t g = ngroups;
        for (size_t k = 0; k < ngroups; ++k) {
            if (str_ieq(groups[k].dll, imports[i].dll)) { g = k; break; }
        }
        if (g == ngroups) {
            groups[ngroups].dll = imports[i].dll;
            groups[ngroups].first = i;
            groups[ngroups].count = 0;
            ngroups++;
        }
        groups[g].count++;
    }
    /* the imports must be contiguous per dll for the descriptor layout below */
    for (size_t g = 0; g < ngroups; ++g) {
        for (size_t k = 0; k < groups[g].count; ++k) {
            if (groups[g].first + k >= count || !str_ieq(imports[groups[g].first + k].dll, groups[g].dll)) {
                free(groups);
                return -1;
            }
        }
    }

    size_t desc_rows = ngroups + extra_row_count;
    size_t desc_bytes = (desc_rows + 1) * 20;
    size_t ilt_bytes = 0, iat_bytes = 0, names_bytes = 0, hint_bytes = 0;
    for (size_t g = 0; g < ngroups; ++g) {
        ilt_bytes += (groups[g].count + 1) * 8;
        iat_bytes += (groups[g].count + 1) * 8;
        names_bytes += strlen(groups[g].dll) + 1;
    }
    for (size_t i = 0; i < count; ++i) {
        hint_bytes += align_up(2 + strlen(imports[i].symbol) + 1, 2);
    }

    size_t base = out->len;
    size_t desc_off = base;
    size_t ilt_off = desc_off + desc_bytes;
    size_t iat_off = ilt_off + ilt_bytes;
    size_t names_off = iat_off + iat_bytes;
    size_t hint_off = names_off + names_bytes;

    sb_append_zeros(out, desc_bytes + ilt_bytes + iat_bytes + names_bytes + hint_bytes);

    size_t cursor = ilt_off;
    size_t iat_cursor = iat_off;
    size_t name_cursor = names_off;
    size_t hint_cursor = hint_off;
    for (size_t g = 0; g < ngroups; ++g) {
        Group *group = &groups[g];
        size_t descriptor = desc_off + g * 20;
        sb_patch_u32(out, descriptor + 0, rva_base + (uint32_t)(cursor - base));
        sb_patch_u32(out, descriptor + 12, rva_base + (uint32_t)(name_cursor - base));
        sb_patch_u32(out, descriptor + 16, rva_base + (uint32_t)(iat_cursor - base));
        size_t dll_length = strlen(group->dll);
        memcpy(out->data + name_cursor, group->dll, dll_length);
        name_cursor += dll_length + 1;
        for (size_t k = 0; k < group->count; ++k) {
            size_t i = group->first + k;
            size_t symbol_length = strlen(imports[i].symbol);
            put_u16((unsigned char *)out->data + hint_cursor, 0);
            memcpy(out->data + hint_cursor + 2, imports[i].symbol, symbol_length + 1);
            uint32_t hint_rva = rva_base + (uint32_t)(hint_cursor - base);
            put_u64((unsigned char *)out->data + cursor, hint_rva);
            put_u64((unsigned char *)out->data + iat_cursor, hint_rva);
            if (iat_rvas) iat_rvas[i] = rva_base + (uint32_t)(iat_cursor - base);
            cursor += 8;
            iat_cursor += 8;
            hint_cursor += align_up(2 + symbol_length + 1, 2);
        }
        cursor += 8;      /* ILT terminator */
        iat_cursor += 8;  /* IAT terminator */
    }
    if (extra_rows && extra_row_count) {
        memcpy(out->data + desc_off + ngroups * 20, extra_rows, extra_row_count * 20);
    }

    if (import_rva_out) *import_rva_out = rva_base + (uint32_t)(desc_off - base);
    if (import_size_out) *import_size_out = (uint32_t)desc_bytes;
    free(groups);
    return 0;
}

int pe_build_exports(const PeExport *exports, size_t count, const char *dll_name,
                     uint32_t rva_base, StrBuf *out,
                     uint32_t *export_rva, uint32_t *export_size) {
    if (count == 0) return 0;
    while (out->len % 4 != 0) sb_addc(out, 0);
    size_t dir_off = out->len;
    size_t arr_funcs = dir_off + 40;
    size_t arr_names = arr_funcs + count * 4;
    size_t arr_ords = arr_names + count * 4;
    size_t names_off = arr_ords + count * 2;
    while (names_off % 4 != 0) names_off++;

    /* sorted index list (PE name table must be ascending for GetProcAddress) */
    size_t *order = (size_t *)xcalloc(count, sizeof(size_t));
    for (size_t i = 0; i < count; i++) order[i] = i;
    for (size_t i = 1; i < count; i++) {
        size_t v = order[i];
        size_t j = i;
        while (j > 0 && strcmp(exports[order[j - 1]].name, exports[v].name) > 0) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = v;
    }
    size_t total = names_off;
    size_t *name_off = (size_t *)xcalloc(count, sizeof(size_t));
    for (size_t i = 0; i < count; i++) {
        name_off[i] = total;
        total += strlen(exports[i].name) + 1;
    }
    size_t dll_off = total;
    total += strlen(dll_name ? dll_name : "cosmic.dll") + 1;
    while (total % 4 != 0) total++;
    sb_append_zeros(out, total - out->len);

    unsigned char *dir = (unsigned char *)out->data + dir_off;
    memset(dir, 0, 40);
    put_u32(dir + 12, rva_base + (uint32_t)dll_off); /* Name */
    put_u32(dir + 16, 1);                            /* Base ordinal */
    put_u32(dir + 20, (uint32_t)count);              /* NumberOfFunctions */
    put_u32(dir + 24, (uint32_t)count);              /* NumberOfNames */
    put_u32(dir + 28, rva_base + (uint32_t)arr_funcs);
    put_u32(dir + 32, rva_base + (uint32_t)arr_names);
    put_u32(dir + 36, rva_base + (uint32_t)arr_ords);
    for (size_t i = 0; i < count; i++) {
        const PeExport *e = &exports[order[i]];
        sb_patch_u32(out, arr_funcs + i * 4, e->rva);
        sb_patch_u32(out, arr_names + i * 4, rva_base + (uint32_t)name_off[order[i]]);
        put_u16((unsigned char *)out->data + arr_ords + i * 2, (uint32_t)i);
        memcpy(out->data + name_off[order[i]], e->name, strlen(e->name) + 1);
    }
    memcpy(out->data + dll_off, dll_name ? dll_name : "cosmic.dll",
           strlen(dll_name ? dll_name : "cosmic.dll") + 1);
    if (export_rva) *export_rva = rva_base + (uint32_t)dir_off;
    if (export_size) *export_size = (uint32_t)(total - dir_off);
    free(order);
    free(name_off);
    return 0;
}

int pe_build_reloc(const uint32_t *rvas, size_t count, StrBuf *out) {
    if (count == 0) return 0;
    uint32_t *sorted = (uint32_t *)xcalloc(count, sizeof(uint32_t));
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        uint32_t v = rvas[i];
        size_t j = n;
        while (j > 0 && sorted[j - 1] > v) { sorted[j] = sorted[j - 1]; j--; }
        sorted[j] = v;
        n++;
    }
    /* dedup in place */
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        if (m == 0 || sorted[m - 1] != sorted[i]) sorted[m++] = sorted[i];
    }
    size_t i = 0;
    while (i < m) {
        uint32_t page = sorted[i] & ~0xFFFu;
        size_t j = i;
        while (j < m && (sorted[j] & ~0xFFFu) == page) j++;
        size_t entries = j - i;
        int pad = (entries & 1) != 0; /* blocks are 4-byte aligned */
        size_t block = 8 + entries * 2 + (pad ? 2 : 0);
        unsigned char hdr[8];
        put_u32(hdr, page);
        put_u32(hdr + 4, (uint32_t)block);
        sb_add(out, (const char *)hdr, 8);
        for (size_t k = i; k < j; k++) {
            unsigned char e[2];
            put_u16(e, (10u << 12) | (sorted[k] & 0xFFFu)); /* IMAGE_REL_BASED_DIR64 */
            sb_add(out, (const char *)e, 2);
        }
        if (pad) {
            unsigned char z[2] = { 0, 0 };
            sb_add(out, (const char *)z, 2);
        }
        i = j;
    }
    free(sorted);
    return 0;
}

int pe_write(const char *path, const PeImage *image, char **err) {
    if (err) *err = NULL;
    /* Windows 加载器要求 section 链在 SectionAlignment 粒度上连续无空洞；
     * 运行时镜像的 section 是 2 MB 对齐的，所以整个镜像都用 2 MB 对齐。 */
    const uint32_t section_align = 0x200000u;
    const uint32_t text_rva = image->text_rva ? image->text_rva : PE_TEXT_RVA;
    const uint32_t rdata_rva = image->rdata_rva ? image->rdata_rva : pe_rdata_rva(image->text_size);
    size_t nsec = 2 + image->nextra_sections + (image->reloc_size ? 1 : 0);
    if (nsec > 96) {
        if (err) *err = xstrdup("too many PE sections");
        return -1;
    }

    typedef struct {
        char name[8];
        uint32_t rva, vsize, raw_size, raw_off, chars;
        const unsigned char *raw;
        size_t copy_len;
    } OutSec;
    OutSec *secs = (OutSec *)xcalloc(nsec, sizeof(OutSec));

    memcpy(secs[0].name, ".text\0\0\0", 8);
    secs[0].rva = text_rva;
    secs[0].vsize = (uint32_t)image->text_size;
    secs[0].raw_size = (uint32_t)align_up(image->text_size ? image->text_size : 1, 0x200);
    secs[0].chars = 0x60000020; /* code | execute | read */
    secs[0].raw = image->text;
    secs[0].copy_len = image->text_size;

    memcpy(secs[1].name, ".rdata\0\0", 8);
    secs[1].rva = rdata_rva;
    secs[1].vsize = (uint32_t)image->rdata_size;
    secs[1].raw_size = (uint32_t)align_up(image->rdata_size ? image->rdata_size : 1, 0x200);
    secs[1].chars = 0xC0000040; /* initialized data | read | write */
    secs[1].raw = image->rdata;
    secs[1].copy_len = image->rdata_size;

    for (size_t i = 0; i < image->nextra_sections; ++i) {
        const PeSection *in = &image->extra_sections[i];
        OutSec *out = &secs[2 + i];
        memcpy(out->name, in->name, 8);
        out->rva = in->rva;
        out->vsize = in->vsize ? in->vsize : in->raw_size;
        out->raw_size = in->raw_size ? (uint32_t)align_up(in->raw_size, 0x200) : 0;
        out->chars = in->chars;
        out->raw = in->raw;
        out->copy_len = in->raw_size;
        if (in->raw_size && !in->raw) {
            free(secs);
            if (err) *err = xstrdup("extra section has a raw size but no data");
            return -1;
        }
    }
    size_t reloc_index = 0;
    if (image->reloc_size) {
        OutSec *prev = &secs[nsec - 2];
        uint32_t rva = (uint32_t)align_up((size_t)prev->rva + (prev->vsize ? prev->vsize : 1), section_align);
        OutSec *out = &secs[nsec - 1];
        reloc_index = nsec - 1;
        memcpy(out->name, ".reloc\0\0", 8);
        out->rva = rva;
        out->vsize = (uint32_t)image->reloc_size;
        out->raw_size = (uint32_t)align_up(image->reloc_size, 0x200);
        out->chars = 0x42000040; /* initialized data | discardable | read */
        out->raw = image->reloc;
        out->copy_len = image->reloc_size;
    }
    /* 每个 section 的 RVA 必须是 SectionAlignment 的倍数，且紧接上一个 section 的结尾 */
    for (size_t i = 0; i < nsec; ++i) {
        if (secs[i].rva % section_align != 0) {
            free(secs);
            if (err) *err = xstrdup("PE section RVA is not aligned to SectionAlignment");
            return -1;
        }
        if (i > 0) {
            uint32_t expected = (uint32_t)align_up((size_t)secs[i - 1].rva + (secs[i - 1].vsize ? secs[i - 1].vsize : 1),
                                                   section_align);
            if (secs[i].rva != expected) {
                free(secs);
                if (err) *err = xstrdup("PE sections must be contiguous at SectionAlignment granularity");
                return -1;
            }
        }
    }

    const size_t headers_size = align_up(0x188 + nsec * 40, 0x200);
    size_t cursor = headers_size;
    for (size_t i = 0; i < nsec; ++i) {
        if (secs[i].raw_size == 0) {
            secs[i].raw_off = 0; /* pure .bss-style section: no file bytes */
            continue;
        }
        secs[i].raw_off = (uint32_t)cursor;
        cursor += secs[i].raw_size;
    }
    size_t file_size = cursor;

    uint32_t image_size = 0;
    size_t code_total = 0, init_total = 0;
    for (size_t i = 0; i < nsec; ++i) {
        uint32_t end = secs[i].rva + (uint32_t)align_up(secs[i].vsize ? secs[i].vsize : 1, section_align);
        if (end > image_size) image_size = end;
        if (i == 0) code_total += secs[i].raw_size;
        else init_total += secs[i].raw_size;
    }

    unsigned char *file = (unsigned char *)xcalloc(1, file_size);
    file[0] = 'M';
    file[1] = 'Z';
    put_u32(file + 0x3C, 0x80);
    memcpy(file + 0x80, "PE\0\0", 4);
    unsigned char *coff = file + 0x84;
    put_u16(coff + 0, 0x8664);           /* machine: x86-64 */
    put_u16(coff + 2, (uint32_t)nsec);   /* number of sections */
    put_u16(coff + 16, 240);             /* size of optional header */
    put_u16(coff + 18, image->is_dll ? 0x2062 : 0x0023); /* DLL|EXE|LAA|DYNAMIC_BASE vs exe */
    unsigned char *opt = file + 0x98;
    put_u16(opt + 0, 0x20B);             /* PE32+ */
    opt[2] = 1; opt[3] = 0;              /* linker version */
    put_u32(opt + 4, (uint32_t)code_total);
    put_u32(opt + 8, (uint32_t)init_total);
    put_u32(opt + 12, 0);
    put_u32(opt + 16, image->entry_rva);
    put_u32(opt + 20, text_rva);
    put_u64(opt + 24, PE_IMAGE_BASE);
    put_u32(opt + 32, section_align);    /* SectionAlignment */
    put_u32(opt + 36, 0x200);            /* FileAlignment */
    put_u16(opt + 40, 6); put_u16(opt + 42, 0);
    put_u16(opt + 44, 6); put_u16(opt + 46, 0);
    put_u16(opt + 48, 6); put_u16(opt + 50, 0);
    put_u32(opt + 52, 0);
    put_u32(opt + 56, image_size);
    put_u32(opt + 60, (uint32_t)headers_size);
    put_u32(opt + 64, 0);                /* CheckSum */
    put_u16(opt + 68, 3);                /* console subsystem */
    put_u16(opt + 70, image->is_dll ? 0x0160 : 0x0100); /* NX; DLLs may load anywhere */
    put_u64(opt + 72, image->stack_reserve ? image->stack_reserve : 0x800000);
    put_u64(opt + 80, 0x1000);
    put_u64(opt + 88, 0x100000);
    put_u64(opt + 96, 0x1000);
    put_u32(opt + 104, 0);
    put_u32(opt + 108, 16);
    if (image->import_rva) {
        put_u32(opt + 112 + 8, image->import_rva);
        put_u32(opt + 112 + 12, image->import_size);
    }
    if (image->export_rva) {
        put_u32(opt + 112 + 0, image->export_rva);
        put_u32(opt + 112 + 4, image->export_size);
    }
    if (image->reloc_size && reloc_index) {
        put_u32(opt + 112 + 40, secs[reloc_index].rva);
        put_u32(opt + 112 + 44, (uint32_t)image->reloc_size);
    }
    unsigned char *sections = file + 0x188;
    for (size_t i = 0; i < nsec; ++i) {
        unsigned char *h = sections + i * 40;
        memcpy(h, secs[i].name, 8);
        put_u32(h + 8, secs[i].vsize);
        put_u32(h + 12, secs[i].rva);
        put_u32(h + 16, secs[i].raw_size);
        put_u32(h + 20, secs[i].raw_off);
        put_u32(h + 36, secs[i].chars);
        if (secs[i].raw && secs[i].raw_size) {
            size_t copy = secs[i].copy_len;
            if (copy > secs[i].raw_size) copy = secs[i].raw_size;
            if (copy) memcpy(file + secs[i].raw_off, secs[i].raw, copy);
        }
    }

    int rc = write_file_text(path, (const char *)file, file_size);
    free(file);
    free(secs);
    if (rc != 0) {
        if (err) *err = xstrdup("cannot write the PE image");
        return -1;
    }
    return 0;
}
