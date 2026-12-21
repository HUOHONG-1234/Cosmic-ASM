#include "x64.h"
#include <stdlib.h>
#include <string.h>

/* ---------- buffer ---------- */

static void ensure(X64Buf *buf, size_t extra) {
    if (buf->len + extra <= buf->cap) return;
    size_t cap = buf->cap ? buf->cap : 256;
    while (cap < buf->len + extra) cap *= 2;
    buf->code = (unsigned char *)realloc(buf->code, cap);
    if (!buf->code) abort();
    buf->cap = cap;
}

void x64_init(X64Buf *buf) {
    memset(buf, 0, sizeof(*buf));
}

void x64_free(X64Buf *buf) {
    free(buf->code);
    free(buf->labels);
    free(buf->fixups);
    memset(buf, 0, sizeof(*buf));
}

void x64_u8(X64Buf *buf, unsigned char value) {
    ensure(buf, 1);
    buf->code[buf->len++] = value;
}

void x64_u32(X64Buf *buf, uint32_t value) {
    ensure(buf, 4);
    buf->code[buf->len++] = (unsigned char)(value & 0xFF);
    buf->code[buf->len++] = (unsigned char)((value >> 8) & 0xFF);
    buf->code[buf->len++] = (unsigned char)((value >> 16) & 0xFF);
    buf->code[buf->len++] = (unsigned char)((value >> 24) & 0xFF);
}

void x64_u64(X64Buf *buf, uint64_t value) {
    x64_u32(buf, (uint32_t)(value & 0xFFFFFFFFu));
    x64_u32(buf, (uint32_t)(value >> 32));
}

void x64_bytes(X64Buf *buf, const void *data, size_t size) {
    ensure(buf, size);
    memcpy(buf->code + buf->len, data, size);
    buf->len += size;
}

/* ---------- labels ---------- */

int x64_new_label(X64Buf *buf) {
    if (buf->nlabels == buf->labels_cap) {
        buf->labels_cap = buf->labels_cap ? buf->labels_cap * 2 : 32;
        buf->labels = (size_t *)realloc(buf->labels, buf->labels_cap * sizeof(size_t));
        if (!buf->labels) abort();
    }
    buf->labels[buf->nlabels] = SIZE_MAX;
    return (int)buf->nlabels++;
}

void x64_bind(X64Buf *buf, int label) {
    if (label < 0 || (size_t)label >= buf->nlabels) abort();
    buf->labels[label] = buf->len;
}

static void add_fixup(X64Buf *buf, size_t offset, int label) {
    if (buf->nfixups == buf->fixups_cap) {
        buf->fixups_cap = buf->fixups_cap ? buf->fixups_cap * 2 : 32;
        buf->fixups = (X64Fixup *)realloc(buf->fixups, buf->fixups_cap * sizeof(X64Fixup));
        if (!buf->fixups) abort();
    }
    buf->fixups[buf->nfixups].offset = offset;
    buf->fixups[buf->nfixups].label = label;
    buf->nfixups++;
}

int x64_resolve(X64Buf *buf) {
    for (size_t i = 0; i < buf->nfixups; ++i) {
        X64Fixup *fix = &buf->fixups[i];
        if (fix->label < 0 || (size_t)fix->label >= buf->nlabels) return -1;
        size_t target = buf->labels[fix->label];
        if (target == SIZE_MAX) continue;
        long long rel = (long long)target - (long long)(fix->offset + 4);
        uint32_t value = (uint32_t)(int32_t)rel;
        buf->code[fix->offset + 0] = (unsigned char)(value & 0xFF);
        buf->code[fix->offset + 1] = (unsigned char)((value >> 8) & 0xFF);
        buf->code[fix->offset + 2] = (unsigned char)((value >> 16) & 0xFF);
        buf->code[fix->offset + 3] = (unsigned char)((value >> 24) & 0xFF);
    }
    for (size_t i = 0; i < buf->nlabels; ++i) {
        if (buf->labels[i] == SIZE_MAX) return -1;
    }
    return 0;
}

/* ---------- encoders ---------- */

static void rex(X64Buf *buf, int w, int reg, int rm) {
    unsigned char value = (unsigned char)(0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | ((rm & 8) ? 1 : 0));
    if (value != 0x40) x64_u8(buf, value);
}

/* ModRM(+SIB+disp) for [base + disp] */
static void modrm_mem(X64Buf *buf, int reg, int base, int32_t disp) {
    int low_base = base & 7;
    int mod;
    if (disp == 0 && low_base != 5) mod = 0;
    else if (disp >= -128 && disp <= 127) mod = 1;
    else mod = 2;
    x64_u8(buf, (unsigned char)((mod << 6) | ((reg & 7) << 3) | low_base));
    if (low_base == 4) x64_u8(buf, 0x24); /* SIB: scale 0, no index, base=rsp/r12 */
    if (mod == 1) x64_u8(buf, (unsigned char)(disp & 0xFF));
    else if (mod == 2) x64_u32(buf, (uint32_t)disp);
}

static void modrm_reg(X64Buf *buf, int reg, int rm) {
    x64_u8(buf, (unsigned char)(0xC0 | ((reg & 7) << 3) | (rm & 7)));
}

/* ---------- stack / control ---------- */

void x64_push(X64Buf *buf, int reg) {
    if (reg >= 8) x64_u8(buf, 0x41);
    x64_u8(buf, (unsigned char)(0x50 + (reg & 7)));
}

void x64_pop(X64Buf *buf, int reg) {
    if (reg >= 8) x64_u8(buf, 0x41);
    x64_u8(buf, (unsigned char)(0x58 + (reg & 7)));
}

void x64_ret(X64Buf *buf) { x64_u8(buf, 0xC3); }
void x64_nop(X64Buf *buf) { x64_u8(buf, 0x90); }
void x64_int3(X64Buf *buf) { x64_u8(buf, 0xCC); }

void x64_jmp(X64Buf *buf, int label) {
    x64_u8(buf, 0xE9);
    add_fixup(buf, buf->len, label);
    x64_u32(buf, 0);
}

void x64_jcc(X64Buf *buf, int cc, int label) {
    x64_u8(buf, 0x0F);
    x64_u8(buf, (unsigned char)(0x80 + (cc & 0xF)));
    add_fixup(buf, buf->len, label);
    x64_u32(buf, 0);
}

void x64_call_abs(X64Buf *buf, uint64_t address) {
    x64_mov_ri64(buf, X64_RAX, (int64_t)address);
    x64_call_reg(buf, X64_RAX);
}

void x64_call_reg(X64Buf *buf, int reg) {
    rex(buf, 0, 0, reg);
    x64_u8(buf, 0xFF);
    modrm_reg(buf, 2, reg);
}

void x64_jmp_reg(X64Buf *buf, int reg) {
    rex(buf, 0, 0, reg);
    x64_u8(buf, 0xFF);
    modrm_reg(buf, 4, reg);
}

void x64_call_label(X64Buf *buf, int label) {
    x64_u8(buf, 0xE8);
    add_fixup(buf, buf->len, label);
    x64_u32(buf, 0);
}

/* ---------- integer moves ---------- */

void x64_mov_rr(X64Buf *buf, int dst, int src) {
    rex(buf, 1, src, dst);
    x64_u8(buf, 0x89);
    modrm_reg(buf, src, dst);
}

void x64_mov_rr32(X64Buf *buf, int dst, int src) {
    rex(buf, 0, src, dst);
    x64_u8(buf, 0x89);
    modrm_reg(buf, src, dst);
}

void x64_mov_ri64(X64Buf *buf, int dst, int64_t value) {
    if (value >= -2147483648LL && value <= 2147483647LL) {
        rex(buf, 1, 0, dst);
        x64_u8(buf, 0xC7);
        modrm_reg(buf, 0, dst);
        x64_u32(buf, (uint32_t)(int32_t)value);
        return;
    }
    rex(buf, 1, 0, dst);
    x64_u8(buf, (unsigned char)(0xB8 + (dst & 7)));
    x64_u64(buf, (uint64_t)value);
}

void x64_mov_ri32(X64Buf *buf, int dst, int32_t value) {
    rex(buf, 0, 0, dst);
    x64_u8(buf, (unsigned char)(0xB8 + (dst & 7)));
    x64_u32(buf, (uint32_t)value);
}

void x64_mov_abs(X64Buf *buf, int dst, uint64_t value) {
    rex(buf, 1, 0, dst);
    x64_u8(buf, (unsigned char)(0xB8 + (dst & 7)));
    x64_u64(buf, value);
}

void x64_mov_rm(X64Buf *buf, int dst, int base, int32_t disp) {
    rex(buf, 1, dst, base);
    x64_u8(buf, 0x8B);
    modrm_mem(buf, dst, base, disp);
}

void x64_mov_mr(X64Buf *buf, int base, int32_t disp, int src) {
    rex(buf, 1, src, base);
    x64_u8(buf, 0x89);
    modrm_mem(buf, src, base, disp);
}

void x64_mov_rm32(X64Buf *buf, int dst, int base, int32_t disp) {
    rex(buf, 0, dst, base);
    x64_u8(buf, 0x8B);
    modrm_mem(buf, dst, base, disp);
}

void x64_mov_mr32(X64Buf *buf, int base, int32_t disp, int src) {
    rex(buf, 0, src, base);
    x64_u8(buf, 0x89);
    modrm_mem(buf, src, base, disp);
}

void x64_mov_mi32(X64Buf *buf, int base, int32_t disp, int32_t value) {
    rex(buf, 0, 0, base);
    x64_u8(buf, 0xC7);
    modrm_mem(buf, 0, base, disp);
    x64_u32(buf, (uint32_t)value);
}

void x64_mov_mi64(X64Buf *buf, int base, int32_t disp, int64_t value) {
    rex(buf, 1, 0, base);
    x64_u8(buf, 0xC7);
    modrm_mem(buf, 0, base, disp);
    x64_u32(buf, (uint32_t)(int32_t)value);
}

void x64_mov_mi8(X64Buf *buf, int base, int32_t disp, unsigned char value) {
    rex(buf, 0, 0, base);
    x64_u8(buf, 0xC6);
    modrm_mem(buf, 0, base, disp);
    x64_u8(buf, value);
}

void x64_cmp_mi8(X64Buf *buf, int base, int32_t disp, unsigned char value) {
    rex(buf, 0, 0, base);
    x64_u8(buf, 0x80);
    modrm_mem(buf, 7, base, disp);
    x64_u8(buf, value);
}

void x64_cmp_mi32(X64Buf *buf, int base, int32_t disp, int32_t value) {
    rex(buf, 0, 0, base);
    x64_u8(buf, 0x81);
    modrm_mem(buf, 7, base, disp);
    x64_u32(buf, (uint32_t)value);
}

void x64_add_ri_mem(X64Buf *buf, int base, int32_t disp, int32_t value) {
    rex(buf, 1, 0, base);
    x64_u8(buf, 0x81);
    modrm_mem(buf, 0, base, disp);
    x64_u32(buf, (uint32_t)value);
}

void x64_lea(X64Buf *buf, int dst, int base, int32_t disp) {
    rex(buf, 1, dst, base);
    x64_u8(buf, 0x8D);
    modrm_mem(buf, dst, base, disp);
}

/* ---------- integer arithmetic ---------- */

static void arith_rr(X64Buf *buf, unsigned char opcode, int dst, int src) {
    rex(buf, 1, src, dst);
    x64_u8(buf, opcode);
    modrm_reg(buf, src, dst);
}

void x64_add_rr(X64Buf *buf, int dst, int src) { arith_rr(buf, 0x01, dst, src); }
void x64_sub_rr(X64Buf *buf, int dst, int src) { arith_rr(buf, 0x29, dst, src); }
void x64_and_rr(X64Buf *buf, int dst, int src) { arith_rr(buf, 0x21, dst, src); }
void x64_or_rr(X64Buf *buf, int dst, int src) { arith_rr(buf, 0x09, dst, src); }
void x64_xor_rr(X64Buf *buf, int dst, int src) { arith_rr(buf, 0x31, dst, src); }

void x64_imul_rr(X64Buf *buf, int dst, int src) {
    rex(buf, 1, dst, src);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0xAF);
    modrm_reg(buf, dst, src);
}

static void arith_ri(X64Buf *buf, int extension, int dst, int32_t value) {
    rex(buf, 1, 0, dst);
    if (value >= -128 && value <= 127) {
        x64_u8(buf, 0x83);
        modrm_reg(buf, extension, dst);
        x64_u8(buf, (unsigned char)(value & 0xFF));
        return;
    }
    x64_u8(buf, 0x81);
    modrm_reg(buf, extension, dst);
    x64_u32(buf, (uint32_t)value);
}

void x64_add_ri(X64Buf *buf, int dst, int32_t value) { arith_ri(buf, 0, dst, value); }
void x64_sub_ri(X64Buf *buf, int dst, int32_t value) { arith_ri(buf, 5, dst, value); }
void x64_and_ri(X64Buf *buf, int dst, int32_t value) { arith_ri(buf, 4, dst, value); }
void x64_cmp_ri(X64Buf *buf, int reg, int32_t value) { arith_ri(buf, 7, reg, value); }

void x64_cmp_rr(X64Buf *buf, int left, int right) {
    rex(buf, 1, right, left);
    x64_u8(buf, 0x39);
    modrm_reg(buf, right, left);
}

void x64_test_rr(X64Buf *buf, int left, int right) {
    rex(buf, 1, right, left);
    x64_u8(buf, 0x85);
    modrm_reg(buf, right, left);
}

void x64_test_rr32(X64Buf *buf, int left, int right) {
    rex(buf, 0, right, left);
    x64_u8(buf, 0x85);
    modrm_reg(buf, right, left);
}

static void shift_ri(X64Buf *buf, int extension, int reg, unsigned char count) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, 0xC1);
    modrm_reg(buf, extension, reg);
    x64_u8(buf, count);
}

void x64_shl_ri(X64Buf *buf, int reg, unsigned char count) { shift_ri(buf, 4, reg, count); }
void x64_shr_ri(X64Buf *buf, int reg, unsigned char count) { shift_ri(buf, 5, reg, count); }
void x64_sar_ri(X64Buf *buf, int reg, unsigned char count) { shift_ri(buf, 7, reg, count); }

static void group3(X64Buf *buf, int extension, int reg) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, 0xF7);
    modrm_reg(buf, extension, reg);
}

void x64_neg(X64Buf *buf, int reg) { group3(buf, 3, reg); }
void x64_not(X64Buf *buf, int reg) { group3(buf, 2, reg); }

void x64_div_r64(X64Buf *buf, int reg) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, 0xF7);
    modrm_reg(buf, 6, reg);
}

void x64_movzx_r64_r8(X64Buf *buf, int dst, int src) {
    rex(buf, 1, dst, src);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0xB6);
    modrm_reg(buf, dst, src);
}

void x64_setcc_r8(X64Buf *buf, int cc, int reg) {
    if (reg >= 4) x64_u8(buf, 0x40); /* REX so 4..7 mean SPL/BPL/SIL/DIL */
    x64_u8(buf, 0x0F);
    x64_u8(buf, (unsigned char)(0x90 + (cc & 0xF)));
    modrm_reg(buf, 0, reg);
}

/* ---------- SSE scalar double ---------- */

static void sse_rm(X64Buf *buf, unsigned char prefix, unsigned char opcode, int xmm, int base, int32_t disp) {
    x64_u8(buf, prefix);
    if (xmm >= 8 || base >= 8) {
        x64_u8(buf, (unsigned char)(0x40 | ((xmm & 8) ? 4 : 0) | ((base & 8) ? 1 : 0)));
    }
    x64_u8(buf, 0x0F);
    x64_u8(buf, opcode);
    modrm_mem(buf, xmm, base, disp);
}

static void sse_xx(X64Buf *buf, unsigned char prefix, unsigned char opcode, int dst, int src) {
    x64_u8(buf, prefix);
    if (dst >= 8 || src >= 8) {
        x64_u8(buf, (unsigned char)(0x40 | ((dst & 8) ? 4 : 0) | ((src & 8) ? 1 : 0)));
    }
    x64_u8(buf, 0x0F);
    x64_u8(buf, opcode);
    modrm_reg(buf, dst, src);
}

void x64_movsd_xm(X64Buf *buf, int xmm, int base, int32_t disp) {
    sse_rm(buf, 0xF2, 0x10, xmm, base, disp);
}

void x64_movsd_mx(X64Buf *buf, int base, int32_t disp, int xmm) {
    sse_rm(buf, 0xF2, 0x11, xmm, base, disp);
}

void x64_movsd_xx(X64Buf *buf, int dst, int src) {
    sse_xx(buf, 0xF2, 0x10, dst, src);
}

void x64_addsd(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF2, 0x58, dst, src); }
void x64_subsd(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF2, 0x5C, dst, src); }
void x64_mulsd(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF2, 0x59, dst, src); }
void x64_divsd(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF2, 0x5E, dst, src); }
void x64_sqrtsd(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF2, 0x51, dst, src); }
void x64_ucomisd(X64Buf *buf, int left, int right) { sse_xx(buf, 0x66, 0x2E, left, right); }
void x64_xorpd(X64Buf *buf, int dst, int src) { sse_xx(buf, 0x66, 0x57, dst, src); }

void x64_cvtsi2sd(X64Buf *buf, int xmm, int gpr) {
    x64_u8(buf, 0xF2);
    rex(buf, 1, xmm, gpr);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x2A);
    modrm_reg(buf, xmm, gpr);
}

void x64_cvttsd2si(X64Buf *buf, int gpr, int xmm) {
    x64_u8(buf, 0xF2);
    rex(buf, 1, gpr, xmm);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x2C);
    modrm_reg(buf, gpr, xmm);
}

void x64_movq_xr(X64Buf *buf, int xmm, int gpr) {
    x64_u8(buf, 0x66);
    rex(buf, 1, xmm, gpr);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x6E);
    modrm_reg(buf, xmm, gpr);
}

void x64_movq_rx(X64Buf *buf, int gpr, int xmm) {
    x64_u8(buf, 0x66);
    rex(buf, 1, xmm, gpr);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x7E);
    modrm_reg(buf, xmm, gpr);
}
