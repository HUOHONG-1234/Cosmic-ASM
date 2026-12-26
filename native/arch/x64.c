#include "x64.h"
#include "cpu.h"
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

/* ModRM + SIB for [base + index*scale + disp] (v18 array addressing).
 * scale_log is 0/1/2/3 (x1/x2/x4/x8).  index is never rsp/r12 (the encoding
 * uses index=4 as "no index"); callers pass a real index register.  VEX
 * encoding requires X=1 for the same reason (see vex3). */
static void modrm_sib(X64Buf *buf, int reg, int base, int index, int scale_log, int32_t disp) {
    int low_base = base & 7;
    int mod;
    if (disp == 0 && low_base != 5) mod = 0;
    else if (disp >= -128 && disp <= 127) mod = 1;
    else mod = 2;
    x64_u8(buf, (unsigned char)((mod << 6) | ((reg & 7) << 3) | 4));
    x64_u8(buf, (unsigned char)(((scale_log & 3) << 6) | ((index & 7) << 3) | low_base));
    if (mod == 1) x64_u8(buf, (unsigned char)(disp & 0xFF));
    else if (mod == 2) x64_u32(buf, (uint32_t)disp);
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
void x64_cmp_rm(X64Buf *buf, int reg, int base, int32_t disp) {
    rex(buf, 1, reg, base);
    x64_u8(buf, 0x3B);
    modrm_mem(buf, reg, base, disp);
}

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
void x64_test_ri(X64Buf *buf, int reg, int32_t value) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, 0xF7);
    modrm_reg(buf, 0, reg);
    uint32_t v = (uint32_t)value;
    x64_u8(buf, (unsigned char)(v & 0xFF));
    x64_u8(buf, (unsigned char)((v >> 8) & 0xFF));
    x64_u8(buf, (unsigned char)((v >> 16) & 0xFF));
    x64_u8(buf, (unsigned char)((v >> 24) & 0xFF));
}
void x64_cmovz_rr(X64Buf *buf, int dst, int src) {
    rex(buf, 1, dst, src);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x44);
    modrm_reg(buf, dst, src);
}
void x64_cmovnz_rr(X64Buf *buf, int dst, int src) {
    rex(buf, 1, dst, src);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x45);
    modrm_reg(buf, dst, src);
}
void x64_cmovcc_rr(X64Buf *buf, int cc, int dst, int src) {
    rex(buf, 1, dst, src);
    x64_u8(buf, 0x0F);
    x64_u8(buf, (unsigned char)(0x40 | (cc & 0xF)));
    modrm_reg(buf, dst, src);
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

void x64_movq_xx(X64Buf *buf, int dst, int src) {
    x64_u8(buf, 0xF3);
    if (dst >= 8 || src >= 8)
        x64_u8(buf, (unsigned char)(0x40 | ((dst & 8) ? 4 : 0) | ((src & 8) ? 1 : 0)));
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x7E);
    modrm_reg(buf, dst, src);
}

void x64_movdqu_store(X64Buf *buf, int base, int32_t disp, int xmm) {
    /* movups [base+disp], xmm (no prefix; works for saving XMM6..15) */
    if (xmm >= 8 || base >= 8)
        x64_u8(buf, (unsigned char)(0x40 | ((xmm & 8) ? 4 : 0) | ((base & 8) ? 1 : 0)));
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x11);
    modrm_mem(buf, xmm, base, disp);
}

void x64_movdqu_load(X64Buf *buf, int xmm, int base, int32_t disp) {
    if (xmm >= 8 || base >= 8)
        x64_u8(buf, (unsigned char)(0x40 | ((xmm & 8) ? 4 : 0) | ((base & 8) ? 1 : 0)));
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x10);
    modrm_mem(buf, xmm, base, disp);
}

/* ---------- SSE scalar single (v17 float32) ---------- */

void x64_movss_xm(X64Buf *buf, int xmm, int base, int32_t disp) { sse_rm(buf, 0xF3, 0x10, xmm, base, disp); }
void x64_movss_mx(X64Buf *buf, int base, int32_t disp, int xmm) { sse_rm(buf, 0xF3, 0x11, xmm, base, disp); }
void x64_movss_xx(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF3, 0x10, dst, src); }
void x64_addss(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF3, 0x58, dst, src); }
void x64_subss(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF3, 0x5C, dst, src); }
void x64_mulss(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF3, 0x59, dst, src); }
void x64_divss(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF3, 0x5E, dst, src); }
void x64_sqrtss(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF3, 0x51, dst, src); }
static void sse_xx0(X64Buf *buf, unsigned char opcode, int dst, int src) {
    /* SSE instruction without a mandatory prefix (ucomiss / xorps). */
    if (dst >= 8 || src >= 8) {
        x64_u8(buf, (unsigned char)(0x40 | ((dst & 8) ? 4 : 0) | ((src & 8) ? 1 : 0)));
    }
    x64_u8(buf, 0x0F);
    x64_u8(buf, opcode);
    modrm_reg(buf, dst, src);
}
void x64_ucomiss(X64Buf *buf, int left, int right) { sse_xx0(buf, 0x2E, left, right); }
void x64_xorps(X64Buf *buf, int dst, int src) { sse_xx0(buf, 0x57, dst, src); }
void x64_cvtsi2ss(X64Buf *buf, int xmm, int gpr) {
    x64_u8(buf, 0xF3);
    rex(buf, 1, xmm, gpr);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x2A);
    modrm_reg(buf, xmm, gpr);
}
void x64_cvttss2si(X64Buf *buf, int gpr, int xmm) {
    x64_u8(buf, 0xF3);
    rex(buf, 1, gpr, xmm);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x2C);
    modrm_reg(buf, gpr, xmm);
}
void x64_cvtss2sd(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF3, 0x5A, dst, src); }
void x64_cvtsd2ss(X64Buf *buf, int dst, int src) { sse_xx(buf, 0xF2, 0x5A, dst, src); }
void x64_cvtss2sd_m(X64Buf *buf, int xmm, int base, int32_t disp) {
    /* single-precision memory -> double in xmm (F3 0F 5A) */
    x64_u8(buf, 0xF3);
    if (xmm >= 8 || base >= 8) x64_u8(buf, (unsigned char)(0x40 | ((xmm & 8) ? 4 : 0) | ((base & 8) ? 1 : 0)));
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x5A);
    modrm_mem(buf, xmm, base, disp);
}
void x64_addss_xx(X64Buf *buf, int dst, int src) { x64_addss(buf, dst, src); }

void x64_cmq(X64Buf *buf, int cc, int dst, int src) {
    rex(buf, 1, dst, src);
    x64_u8(buf, 0x0F);
    x64_u8(buf, (unsigned char)(0x40 + (cc & 0xF)));
    modrm_reg(buf, dst, src);
}
void x64_inc_r(X64Buf *buf, int reg) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, 0xFF);
    modrm_reg(buf, 0, reg);
}
void x64_dec_r(X64Buf *buf, int reg) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, 0xFF);
    modrm_reg(buf, 1, reg);
}
void x64_or_ri(X64Buf *buf, int reg, int32_t value) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, (unsigned char)(0x81 | ((reg & 7) == 0 ? 0 : 0))); /* 81 /1 */
    modrm_reg(buf, 1, reg);
    x64_u32(buf, (uint32_t)value);
}
void x64_xor_ri(X64Buf *buf, int reg, int32_t value) {
    rex(buf, 1, 0, reg);
    x64_u8(buf, 0x81);
    modrm_reg(buf, 6, reg);
    x64_u32(buf, (uint32_t)value);
}
void x64_setcc_m8(X64Buf *buf, int cc, int base, int32_t disp) {
    if (base >= 8) x64_u8(buf, (unsigned char)(0x41));
    x64_u8(buf, 0x0F);
    x64_u8(buf, (unsigned char)(0x90 + (cc & 0xF)));
    modrm_mem(buf, 0, base, disp);
}
void x64_movzx_r32_m8(X64Buf *buf, int dst, int base, int32_t disp) {
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0xB6);
    modrm_mem(buf, dst, base, disp);
}
void x64_addsd_m(X64Buf *buf, int xmm, int base, int32_t disp) { sse_rm(buf, 0xF2, 0x58, xmm, base, disp); }
void x64_mulsd_m(X64Buf *buf, int xmm, int base, int32_t disp) { sse_rm(buf, 0xF2, 0x59, xmm, base, disp); }
void x64_movsxd_rr(X64Buf *buf, int dst, int src) {
    rex(buf, 1, dst, src);
    x64_u8(buf, 0x63);
    modrm_reg(buf, dst, src);
}
void x64_movsd_std(X64Buf *buf, int xmm, int gpr) {
    x64_u8(buf, 0x66);
    rex(buf, 1, xmm, gpr);
    x64_u8(buf, 0x0F);
    x64_u8(buf, 0x6E);
    modrm_reg(buf, xmm, gpr);
}

/* ---------- v18.1: VEX / AVX / AVX2 / FMA3 scalar instructions ---------- */

int x64_buf_tier(const X64Buf *buf) {
    return (buf && buf->cpu_tier >= COSMIC_CPU_V1) ? buf->cpu_tier : COSMIC_CPU_V1;
}

static void vex3(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w,
                 int vvvv, int reg, int rm) {
    x64_u8(buf, 0xC4);
    /* VEX.R/X/B are inverted. X=1 (no SIB index extension) so that a SIB byte
     * with index=100b means "no index" (with X=0 it would select r12). */
    x64_u8(buf, (unsigned char)(0x40 | ((rm & 8) ? 0 : 0x20) | ((reg & 8) ? 0 : 0x80) | (map & 0x1F)));
    x64_u8(buf, (unsigned char)((w ? 0x80 : 0) | ((~vvvv & 0xF) << 3) | (pp & 0x3)));
}

static void vex_rr(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w,
                   int dst, int src1, int src2, unsigned char opcode) {
    vex3(buf, pp, map, w, src1, dst, src2);
    x64_u8(buf, opcode);
    modrm_reg(buf, dst, src2);
}

static void vex_rm(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w,
                   int dst, int src1, int base, int32_t disp, unsigned char opcode) {
    vex3(buf, pp, map, w, src1, dst, base);
    x64_u8(buf, opcode);
    modrm_mem(buf, dst, base, disp);
}

void x64_vaddsd(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 3, 1, 0, dst, src1, src2, 0x58); }
void x64_vsubsd(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 3, 1, 0, dst, src1, src2, 0x5C); }
void x64_vmulsd(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 3, 1, 0, dst, src1, src2, 0x59); }
void x64_vmulsd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp) {
    vex_rm(buf, 3, 1, 0, dst, src1, base, disp, 0x59);
}
void x64_vaddsd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp) {
    vex_rm(buf, 3, 1, 0, dst, src1, base, disp, 0x58);
}
void x64_vsubsd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp) {
    vex_rm(buf, 3, 1, 0, dst, src1, base, disp, 0x5C);
}
static void vex_sib_r(X64Buf *buf, unsigned char pp, unsigned char opcode, unsigned char w,
                      int dst, int src1, int base, int index, int scale_log, int32_t disp) {
    vex3(buf, pp, 1, w, src1, dst, base);
    x64_u8(buf, opcode);
    modrm_sib(buf, dst, base, index, scale_log, disp);
}
void x64_vaddsd_xmi(X64Buf *buf, int dst, int src1, int base, int index, int scale_log, int32_t disp) {
    vex_sib_r(buf, 3, 0x58, 0, dst, src1, base, index, scale_log, disp);
}
void x64_vsubsd_xmi(X64Buf *buf, int dst, int src1, int base, int index, int scale_log, int32_t disp) {
    vex_sib_r(buf, 3, 0x5C, 0, dst, src1, base, index, scale_log, disp);
}
void x64_vcvtsd2ss_xmi(X64Buf *buf, int dst, int src1_merge, int base, int index, int scale_log, int32_t disp) {
    vex_sib_r(buf, 3, 0x5A, 0, dst, src1_merge, base, index, scale_log, disp);
}
void x64_vfmadd231sd_m(X64Buf *buf, int dst, int src2, int base, int32_t disp) {
    vex_rm(buf, 1, 2, 1, dst, src2, base, disp, 0xB9);
}
void x64_vfmadd213sd_m(X64Buf *buf, int dst, int mul, int base, int32_t disp) {
    vex_rm(buf, 1, 2, 1, dst, mul, base, disp, 0xA9);
}
void x64_vfmsub213sd_m(X64Buf *buf, int dst, int mul, int base, int32_t disp) {
    vex_rm(buf, 1, 2, 1, dst, mul, base, disp, 0xAB);
}
void x64_vfmadd132sd_m(X64Buf *buf, int dst, int add, int base, int32_t disp) {
    vex_rm(buf, 1, 2, 1, dst, add, base, disp, 0x99);
}
void x64_vfmsub132sd_m(X64Buf *buf, int dst, int add, int base, int32_t disp) {
    vex_rm(buf, 1, 2, 1, dst, add, base, disp, 0x9B);
}
void x64_vdivsd(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 3, 1, 0, dst, src1, src2, 0x5E); }
void x64_vsqrtsd(X64Buf *buf, int dst, int src1) { vex_rr(buf, 3, 1, 0, dst, src1, src1, 0x51); }
void x64_vaddss(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 2, 1, 0, dst, src1, src2, 0x58); }
void x64_vsubss(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 2, 1, 0, dst, src1, src2, 0x5C); }
void x64_vmulss(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 2, 1, 0, dst, src1, src2, 0x59); }
void x64_vdivss(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 2, 1, 0, dst, src1, src2, 0x5E); }
void x64_vsqrtss(X64Buf *buf, int dst, int src1) { vex_rr(buf, 2, 1, 0, dst, src1, src1, 0x51); }
/* VUCOMISD: VEX.128.66.0F.WIG 2E /r; VEX.vvvv must be 1111b (use 0). */
void x64_vucomisd(X64Buf *buf, int left, int right) { vex_rr(buf, 1, 1, 0, left, 0, right, 0x2E); }
void x64_vucomiss(X64Buf *buf, int left, int right) { vex_rr(buf, 0, 1, 0, left, 0, right, 0x2E); }
static void vex_mov(X64Buf *buf, unsigned char pp, int dst, int base, int32_t disp, unsigned char opcode) {
    vex_rm(buf, pp, 1, 0, dst, 0, base, disp, opcode);
}
void x64_vmovsd_xx(X64Buf *buf, int dst, int src) { vex_rr(buf, 3, 1, 0, dst, 0, src, 0x10); }
void x64_vmovss_xx(X64Buf *buf, int dst, int src) { vex_rr(buf, 2, 1, 0, dst, 0, src, 0x10); }
void x64_vmovsd_xm(X64Buf *buf, int dst, int base, int32_t disp) { vex_mov(buf, 3, dst, base, disp, 0x10); }
void x64_vmovsd_mx(X64Buf *buf, int base, int32_t disp, int src) { vex_mov(buf, 3, src, base, disp, 0x11); }
void x64_vmovss_xm(X64Buf *buf, int dst, int base, int32_t disp) { vex_mov(buf, 2, dst, base, disp, 0x10); }
void x64_vmovss_mx(X64Buf *buf, int base, int32_t disp, int src) { vex_mov(buf, 2, src, base, disp, 0x11); }
/* VMOVQ xmm, gpr / gpr, xmm: VEX.128.66.0F.W1 6E/7E (GPR is a register rm) */
static void vex_rr_gpr(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w,
                       int reg, int vvvv, int gpr, unsigned char opcode) {
    vex3(buf, pp, map, w, vvvv, reg, gpr);
    x64_u8(buf, opcode);
    modrm_reg(buf, reg, gpr);
}
void x64_vmovq_xr(X64Buf *buf, int dst, int gpr) { vex_rr_gpr(buf, 1, 1, 1, dst, 0, gpr, 0x6E); }
void x64_vmovq_rx(X64Buf *buf, int gpr, int src) { vex_rr_gpr(buf, 1, 1, 1, src, 0, gpr, 0x7E); }
void x64_vmovq_xx(X64Buf *buf, int dst, int src) { vex_rr(buf, 2, 1, 0, dst, 0, src, 0x7E); }
/* VCVTSI2SD/SS xmm1, xmm2, r64/r32 (GPR is a register rm) */
void x64_vcvtsi2sd(X64Buf *buf, int dst, int src1_merge, int gpr) { vex_rr_gpr(buf, 3, 1, 1, dst, src1_merge, gpr, 0x2A); }
void x64_vcvtsi2ss(X64Buf *buf, int dst, int src1_merge, int gpr) { vex_rr_gpr(buf, 2, 1, 1, dst, src1_merge, gpr, 0x2A); }
void x64_vcvtsd2ss(X64Buf *buf, int dst, int src1_merge, int src2) { vex_rr(buf, 3, 1, 0, dst, src1_merge, src2, 0x5A); }
void x64_vcvtss2sd(X64Buf *buf, int dst, int src1_merge, int src2) { vex_rr(buf, 2, 1, 0, dst, src1_merge, src2, 0x5A); }
void x64_vxorpd(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 1, 1, 0, dst, src1, src2, 0x57); }
void x64_vxorps(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 0, 1, 0, dst, src1, src2, 0x57); }

/* ---------- v22.2: VEX.256 (AVX2) packed instructions ---------- */

/* Like vex3 but with an explicit L bit and a real SIB index extension:
 * VEX.X is the inverted bit 3 of the index register (or 1 when no index). */
static void vex3_l(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w, int l,
                   int vvvv, int reg, int rm, int index) {
    unsigned char b1 = (unsigned char)(map & 0x1F);
    if (!(rm & 8)) b1 |= 0x20;                  /* VEX.B = !rm[3] */
    if (!(reg & 8)) b1 |= 0x80;                 /* VEX.R = !reg[3] */
    if (index < 0 || !(index & 8)) b1 |= 0x40;  /* VEX.X = !index[3] (1 = no index) */
    x64_u8(buf, 0xC4);
    x64_u8(buf, b1);
    x64_u8(buf, (unsigned char)((w ? 0x80 : 0) | (l ? 0x04 : 0) | ((~vvvv & 0xF) << 3) | (pp & 0x3)));
}

static void vex256_rr(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w,
                      int dst, int src1, int src2, unsigned char opcode) {
    vex3_l(buf, pp, map, w, 1, src1, dst, src2, -1);
    x64_u8(buf, opcode);
    modrm_reg(buf, dst, src2);
}

static void vex256_rm(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w,
                      int dst, int src1, int base, int32_t disp, unsigned char opcode) {
    vex3_l(buf, pp, map, w, 1, src1, dst, base, -1);
    x64_u8(buf, opcode);
    modrm_mem(buf, dst, base, disp);
}

static void vex256_sib(X64Buf *buf, unsigned char pp, unsigned char opcode, unsigned char w,
                       int reg, int vvvv, int base, int index, int scale_log, int32_t disp) {
    vex3_l(buf, pp, 1, w, 1, vvvv, reg, base, index);
    x64_u8(buf, opcode);
    modrm_sib(buf, reg, base, index, scale_log, disp);
}

void x64_vmovupd_ym(X64Buf *buf, int ymm, int base, int32_t disp) {
    vex256_rm(buf, 1, 1, 0, ymm, 0, base, disp, 0x10);
}
void x64_vmovupd_my(X64Buf *buf, int base, int32_t disp, int ymm) {
    vex256_rm(buf, 1, 1, 0, ymm, 0, base, disp, 0x11);
}
void x64_vmovupd_ymr(X64Buf *buf, int ymm, int base, int index, int scale_log, int32_t disp) {
    vex256_sib(buf, 1, 0x10, 0, ymm, 0, base, index, scale_log, disp);
}
void x64_vmovupd_mry(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int ymm) {
    vex256_sib(buf, 1, 0x11, 0, ymm, 0, base, index, scale_log, disp);
}
void x64_vbroadcastsd_ym(X64Buf *buf, int ymm, int base, int32_t disp) {
    /* VEX.256.66.0F38.W0 19 /r: ymm <- [base+disp] (8 bytes broadcast) */
    vex256_rm(buf, 1, 2, 0, ymm, 0, base, disp, 0x19);
}
void x64_vmulpd(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0x59); }
void x64_vaddpd(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0x58); }
void x64_vsubpd(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0x5C); }
void x64_vmulpd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp) {
    vex256_rm(buf, 1, 1, 0, dst, src1, base, disp, 0x59);
}
void x64_vaddpd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp) {
    vex256_rm(buf, 1, 1, 0, dst, src1, base, disp, 0x58);
}
void x64_vfmadd213pd(X64Buf *buf, int dst, int mul, int add) {
    vex256_rr(buf, 1, 2, 1, dst, mul, add, 0xA8);
}
void x64_vfmadd231pd(X64Buf *buf, int dst, int src2, int src3) {
    vex256_rr(buf, 1, 2, 1, dst, src2, src3, 0xB8);
}
void x64_vfmadd213pd_m(X64Buf *buf, int dst, int mul, int base, int32_t disp) {
    vex256_rm(buf, 1, 2, 1, dst, mul, base, disp, 0xA8);
}
void x64_vaddps(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 0, 1, 0, dst, src1, src2, 0x58); }
void x64_vcvtpd2ps(X64Buf *buf, int dst_xmm, int src_ymm) {
    /* VEX.256.66.0F.WIG 5A /r: xmm <- 4 x f32 from 4 x f64 (upper lanes zeroed) */
    vex256_rr(buf, 1, 1, 0, dst_xmm, 0, src_ymm, 0x5A);
}

/* ---------- v22.3: packed f32 loads/stores/mul/fma + 64-bit integer ops ---------- */
void x64_vmovups_ym(X64Buf *buf, int ymm, int base, int32_t disp) {
    vex256_rm(buf, 0, 1, 0, ymm, 0, base, disp, 0x10);
}
void x64_vmovups_my(X64Buf *buf, int base, int32_t disp, int ymm) {
    vex256_rm(buf, 0, 1, 0, ymm, 0, base, disp, 0x11);
}
void x64_vmovups_ymr(X64Buf *buf, int ymm, int base, int index, int scale_log, int32_t disp) {
    vex256_sib(buf, 0, 0x10, 0, ymm, 0, base, index, scale_log, disp);
}
void x64_vmovups_mry(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int ymm) {
    vex256_sib(buf, 0, 0x11, 0, ymm, 0, base, index, scale_log, disp);
}
void x64_vmulps(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 0, 1, 0, dst, src1, src2, 0x59); }
void x64_vfmadd231ps(X64Buf *buf, int dst, int src2, int src3) {
    vex256_rr(buf, 1, 2, 0, dst, src2, src3, 0xB8);
}
void x64_vfmadd213ps(X64Buf *buf, int dst, int mul, int add) {
    vex256_rr(buf, 1, 2, 0, dst, mul, add, 0xA8);
}
void x64_vbroadcastss_ym(X64Buf *buf, int ymm, int base, int32_t disp) {
    /* VEX.256.66.0F38.W0 18 /r: ymm <- [base+disp] (4 bytes broadcast) */
    vex256_rm(buf, 1, 2, 0, ymm, 0, base, disp, 0x18);
}
void x64_vpaddq(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 1, dst, src1, src2, 0xD4); }
void x64_vpand(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0xDB); }
void x64_vpxor(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0xEF); }
void x64_vpcmpeqq(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 2, 0, dst, src1, src2, 0x29); }
void x64_vblendvpd(X64Buf *buf, int dst, int src1, int src2, int mask) {
    /* VEX.256.66.0F3A.W0 4B /r ib: imm8[7:4] selects the mask register */
    vex3_l(buf, 1, 3, 0, 1, src1, dst, src2, -1);
    x64_u8(buf, 0x4B);
    modrm_reg(buf, dst, src2);
    x64_u8(buf, (unsigned char)((mask & 0xF) << 4));
}
void x64_vpbroadcastq(X64Buf *buf, int ymm, int base, int32_t disp) {
    /* VEX.256.66.0F38.W0 59 /r: ymm <- [base+disp] (8 bytes broadcast) */
    vex256_rm(buf, 1, 2, 0, ymm, 0, base, disp, 0x59);
}
void x64_vpbroadcastq_xx(X64Buf *buf, int dst_ymm, int src_xmm) {
    /* VEX.256.66.0F38.W0 59 /r with a register source: ymm <- 4x xmm[63:0] */
    vex256_rr(buf, 1, 2, 0, dst_ymm, 0, src_xmm, 0x59);
}
void x64_vmovupd_rr(X64Buf *buf, int dst, int src) {
    /* VEX.256.66.0F.WIG 10 /r (vvvv = 1111 encoded as 0 here) */
    vex256_rr(buf, 1, 1, 0, dst, 0, src, 0x10);
}
void x64_vpcmpgtq(X64Buf *buf, int dst, int src1, int src2) {
    vex256_rr(buf, 1, 2, 0, dst, src1, src2, 0x37);
}
void x64_vmovmskpd(X64Buf *buf, int gpr, int ymm) {
    /* VEX.256.66.0F.WIG 50 /r: r32 <- sign bits of the 4 double lanes */
    vex3_l(buf, 1, 1, 0, 1, 0, gpr, ymm, -1);
    x64_u8(buf, 0x50);
    modrm_reg(buf, gpr, ymm);
}
void x64_vextractf128(X64Buf *buf, int dst_xmm, int src_ymm, int imm8) {
    /* VEX.256.66.0F3A.W0 19 /r ib: reg = src ymm, rm = dst xmm */
    vex3_l(buf, 1, 3, 0, 1, 0, src_ymm, dst_xmm, -1);
    x64_u8(buf, 0x19);
    modrm_reg(buf, src_ymm, dst_xmm);
    x64_u8(buf, (unsigned char)imm8);
}
void x64_vpermilpd(X64Buf *buf, int dst, int src1, int imm8) {
    /* VEX.256.66.0F3A.W0 05 /r ib: reg = dst, rm = src */
    vex3_l(buf, 1, 3, 0, 1, 0, dst, src1, -1);
    x64_u8(buf, 0x05);
    modrm_reg(buf, dst, src1);
    x64_u8(buf, (unsigned char)imm8);
}
void x64_vzeroupper(X64Buf *buf) {
    x64_u8(buf, 0xC5);
    x64_u8(buf, 0xF8);
    x64_u8(buf, 0x77);
}

/* FMA3 213 form: dst = dst * mul + add (or - add). VEX.128.66/67.0F38.W0/W1
 * A9 (VFMADD213SD/SS), AB (VFMSUB213SD/SS). */
void x64_vfmaddsd(X64Buf *buf, int dst, int mul, int add) {
    vex3(buf, 1, 2, 1, mul, dst, add);
    x64_u8(buf, 0xA9);
    modrm_reg(buf, dst, add);
}
void x64_vfmsub_sd(X64Buf *buf, int dst, int mul, int add) {
    vex3(buf, 1, 2, 1, mul, dst, add);
    x64_u8(buf, 0xAB);
    modrm_reg(buf, dst, add);
}
void x64_vfmaddss(X64Buf *buf, int dst, int mul, int add) {
    /* VEX.128.66.0F38.W0 A9 (FMA scalar single uses 66, W=0) */
    vex3(buf, 1, 2, 0, mul, dst, add);
    x64_u8(buf, 0xA9);
    modrm_reg(buf, dst, add);
}
void x64_vfmsub_ss(X64Buf *buf, int dst, int mul, int add) {
    vex3(buf, 1, 2, 0, mul, dst, add);
    x64_u8(buf, 0xAB);
    modrm_reg(buf, dst, add);
}
void x64_vfmadd231sd(X64Buf *buf, int dst, int src2, int src3) {
    vex3(buf, 1, 2, 1, src2, dst, src3);
    x64_u8(buf, 0xB9);
    modrm_reg(buf, dst, src3);
}
void x64_vfmadd231ss(X64Buf *buf, int dst, int src2, int src3) {
    vex3(buf, 1, 2, 0, src2, dst, src3);
    x64_u8(buf, 0xB9);
    modrm_reg(buf, dst, src3);
}

/* ---------- v18: SIB indexed load/store ([base + index*scale + disp]) ---------- */

static void sse_rm_sib(X64Buf *buf, unsigned char prefix, unsigned char opcode, int xmm,
                       int base, int index, int scale_log, int32_t disp) {
    x64_u8(buf, prefix);
    if (xmm >= 8 || base >= 8 || index >= 8) {
        x64_u8(buf, (unsigned char)(0x40 | ((xmm & 8) ? 4 : 0) | ((index & 8) ? 2 : 0) | ((base & 8) ? 1 : 0)));
    }
    x64_u8(buf, 0x0F);
    x64_u8(buf, opcode);
    modrm_sib(buf, xmm, base, index, scale_log, disp);
}

void x64_movsd_xmi(X64Buf *buf, int xmm, int base, int index, int scale_log, int32_t disp) {
    sse_rm_sib(buf, 0xF2, 0x10, xmm, base, index, scale_log, disp);
}
void x64_movsd_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int xmm) {
    sse_rm_sib(buf, 0xF2, 0x11, xmm, base, index, scale_log, disp);
}
void x64_movss_xmi(X64Buf *buf, int xmm, int base, int index, int scale_log, int32_t disp) {
    sse_rm_sib(buf, 0xF3, 0x10, xmm, base, index, scale_log, disp);
}
void x64_movss_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int xmm) {
    sse_rm_sib(buf, 0xF3, 0x11, xmm, base, index, scale_log, disp);
}
/* VEX.128 scalar moves with SIB: VEX.NDS.LIG.{66,F3,F2}.0F 10/11 */
static void vex_rm_sib(X64Buf *buf, unsigned char pp, unsigned char opcode, int xmm,
                       int base, int index, int scale_log, int32_t disp) {
    vex3(buf, pp, 1, 0, 0, xmm, base);
    x64_u8(buf, opcode);
    modrm_sib(buf, xmm, base, index, scale_log, disp);
}
void x64_vmovsd_xmi(X64Buf *buf, int dst, int base, int index, int scale_log, int32_t disp) {
    vex_rm_sib(buf, 3, 0x10, dst, base, index, scale_log, disp);
}
void x64_vmovsd_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int src) {
    vex_rm_sib(buf, 3, 0x11, src, base, index, scale_log, disp);
}
void x64_vmovss_xmi(X64Buf *buf, int dst, int base, int index, int scale_log, int32_t disp) {
    vex_rm_sib(buf, 2, 0x10, dst, base, index, scale_log, disp);
}
void x64_vmovss_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int src) {
    vex_rm_sib(buf, 2, 0x11, src, base, index, scale_log, disp);
}

/* ---------- v22.4: float vector helpers (AVX2 + 128-bit scalar lanes) ---------- */
static void vex256_rr_imm(X64Buf *buf, unsigned char pp, unsigned char map, unsigned char w,
                          int dst, int src1, int src2, unsigned char opcode, unsigned char imm) {
    vex3_l(buf, pp, map, w, 1, src1, dst, src2, -1);
    x64_u8(buf, opcode);
    modrm_reg(buf, dst, src2);
    x64_u8(buf, imm);
}
void x64_vcvtps2pd(X64Buf *buf, int dst_ymm, int src_xmm) {
    /* VEX.256.0F.WIG 5A /r: ymm <- 4 x f64 from 4 x f32 */
    vex256_rr(buf, 0, 1, 0, dst_ymm, 0, src_xmm, 0x5A);
}
void x64_vsqrtpd(X64Buf *buf, int dst, int src) { vex256_rr(buf, 1, 1, 0, dst, 0, src, 0x51); }
void x64_vsqrtps(X64Buf *buf, int dst, int src) { vex256_rr(buf, 0, 1, 0, dst, 0, src, 0x51); }
void x64_vandpd(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0x54); }
void x64_vandpd_128(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 1, 1, 0, dst, src1, src2, 0x54); }
void x64_vandps_128(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 0, 1, 0, dst, src1, src2, 0x54); }
void x64_vmaxpd(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0x5F); }
void x64_vminpd(X64Buf *buf, int dst, int src1, int src2) { vex256_rr(buf, 1, 1, 0, dst, src1, src2, 0x5D); }
void x64_vcmppd(X64Buf *buf, int dst, int src1, int src2, unsigned char imm) {
    vex256_rr_imm(buf, 1, 1, 0, dst, src1, src2, 0xC2, imm);
}
void x64_vroundpd(X64Buf *buf, int dst, int src, unsigned char imm) {
    vex256_rr_imm(buf, 1, 3, 0, dst, 0, src, 0x09, imm);
}
void x64_vroundsd(X64Buf *buf, int dst, int src1_merge, int src2, unsigned char imm) {
    /* VEX.128.66.0F3A.WIG 0B /r ib; vvvv is reserved (1111) for ROUNDSD */
    (void)src1_merge;
    vex_rr(buf, 1, 3, 0, dst, 0, src2, 0x0B);
    x64_u8(buf, imm);
}
void x64_vroundss(X64Buf *buf, int dst, int src1_merge, int src2, unsigned char imm) {
    (void)src1_merge;
    vex_rr(buf, 1, 3, 0, dst, 0, src2, 0x0A);
    x64_u8(buf, imm);
}
void x64_vmulps_128(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 0, 1, 0, dst, src1, src2, 0x59); }
void x64_vaddps_128(X64Buf *buf, int dst, int src1, int src2) { vex_rr(buf, 0, 1, 0, dst, src1, src2, 0x58); }
void x64_vbroadcastss_xm(X64Buf *buf, int xmm, int base, int32_t disp) {
    /* VEX.128.66.0F38.W0 18 /r: xmm <- [base+disp] (4 bytes broadcast) */
    vex_rm(buf, 1, 2, 0, xmm, 0, base, disp, 0x18);
}
void x64_vmulsd_xmi(X64Buf *buf, int dst, int src1, int base, int index, int scale_log, int32_t disp) {
    vex_sib_r(buf, 3, 0x59, 0, dst, src1, base, index, scale_log, disp);
}
