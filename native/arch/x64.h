#ifndef COSMIC_X64_H
#define COSMIC_X64_H

/* x86-64 machine code emitter shared by the AOT backend (native/back) and the
 * VM's loop JIT (native/vm/jit.c). Only knows how to spell instructions; it
 * never allocates executable memory itself. */

#include <stddef.h>
#include <stdint.h>

/* general purpose registers */
enum {
    X64_RAX = 0, X64_RCX = 1, X64_RDX = 2, X64_RBX = 3,
    X64_RSP = 4, X64_RBP = 5, X64_RSI = 6, X64_RDI = 7,
    X64_R8 = 8, X64_R9 = 9, X64_R10 = 10, X64_R11 = 11,
    X64_R12 = 12, X64_R13 = 13, X64_R14 = 14, X64_R15 = 15
};

/* xmm registers (0..15) */
enum { X64_XMM0 = 0, X64_XMM1 = 1, X64_XMM2 = 2, X64_XMM3 = 3 };

/* condition codes (0F 8x / 0F 9x low nibble) */
enum {
    X64_CC_O = 0x0, X64_CC_NO = 0x1,
    X64_CC_B = 0x2, X64_CC_AE = 0x3, X64_CC_E = 0x4, X64_CC_NE = 0x5,
    X64_CC_BE = 0x6, X64_CC_A = 0x7, X64_CC_S = 0x8, X64_CC_NS = 0x9,
    X64_CC_P = 0xA, X64_CC_NP = 0xB,
    X64_CC_L = 0xC, X64_CC_GE = 0xD, X64_CC_LE = 0xE, X64_CC_G = 0xF
};

typedef struct {
    size_t offset; /* offset of the rel32 field */
    int label;
} X64Fixup;

typedef struct {
    unsigned char *code;
    size_t len;
    size_t cap;
    size_t *labels;     /* label -> code offset, SIZE_MAX while unbound */
    size_t nlabels;
    size_t labels_cap;
    X64Fixup *fixups;
    size_t nfixups;
    size_t fixups_cap;
} X64Buf;

void x64_init(X64Buf *buf);
void x64_free(X64Buf *buf);

int x64_new_label(X64Buf *buf);
void x64_bind(X64Buf *buf, int label);
/* Resolve all rel32 fixups. Returns 0 on success, -1 on a dangling label. */
int x64_resolve(X64Buf *buf);

/* raw bytes */
void x64_u8(X64Buf *buf, unsigned char value);
void x64_u32(X64Buf *buf, uint32_t value);
void x64_u64(X64Buf *buf, uint64_t value);
void x64_bytes(X64Buf *buf, const void *data, size_t size);

/* stack / control */
void x64_push(X64Buf *buf, int reg);
void x64_pop(X64Buf *buf, int reg);
void x64_ret(X64Buf *buf);
void x64_nop(X64Buf *buf);
void x64_int3(X64Buf *buf);
void x64_jmp(X64Buf *buf, int label);
void x64_jcc(X64Buf *buf, int cc, int label);
void x64_call_abs(X64Buf *buf, uint64_t address);
void x64_call_reg(X64Buf *buf, int reg);
void x64_jmp_reg(X64Buf *buf, int reg);
void x64_call_label(X64Buf *buf, int label);

/* integer moves and arithmetic (64-bit unless noted) */
void x64_mov_rr(X64Buf *buf, int dst, int src);
void x64_mov_rr32(X64Buf *buf, int dst, int src); /* 32-bit move, zero-extends */
void x64_mov_ri64(X64Buf *buf, int dst, int64_t value);
void x64_mov_ri32(X64Buf *buf, int dst, int32_t value); /* zero-extends into 64 bits */
/* Always the 10-byte form (REX.W B8+rd imm64); the immediate sits at offset+2. */
void x64_mov_abs(X64Buf *buf, int dst, uint64_t value);
void x64_mov_rm(X64Buf *buf, int dst, int base, int32_t disp);
void x64_mov_mr(X64Buf *buf, int base, int32_t disp, int src);
void x64_mov_rm32(X64Buf *buf, int dst, int base, int32_t disp); /* 32-bit load, zero-extends */
void x64_mov_mr32(X64Buf *buf, int base, int32_t disp, int src); /* 32-bit store */
void x64_mov_mi32(X64Buf *buf, int base, int32_t disp, int32_t value);
void x64_mov_mi64(X64Buf *buf, int base, int32_t disp, int64_t value);
void x64_mov_mi8(X64Buf *buf, int base, int32_t disp, unsigned char value);
void x64_cmp_mi8(X64Buf *buf, int base, int32_t disp, unsigned char value);
void x64_cmp_mi32(X64Buf *buf, int base, int32_t disp, int32_t value);
void x64_add_ri_mem(X64Buf *buf, int base, int32_t disp, int32_t value);
void x64_lea(X64Buf *buf, int dst, int base, int32_t disp);
void x64_add_rr(X64Buf *buf, int dst, int src);
void x64_sub_rr(X64Buf *buf, int dst, int src);
void x64_imul_rr(X64Buf *buf, int dst, int src);
void x64_and_rr(X64Buf *buf, int dst, int src);
void x64_or_rr(X64Buf *buf, int dst, int src);
void x64_xor_rr(X64Buf *buf, int dst, int src);
void x64_add_ri(X64Buf *buf, int dst, int32_t value);
void x64_sub_ri(X64Buf *buf, int dst, int32_t value);
void x64_and_ri(X64Buf *buf, int dst, int32_t value);
void x64_cmp_ri(X64Buf *buf, int reg, int32_t value);
void x64_cmp_rr(X64Buf *buf, int left, int right);
void x64_test_rr(X64Buf *buf, int left, int right);
void x64_test_rr32(X64Buf *buf, int left, int right); /* 32-bit test (for int-returning helpers) */
void x64_shl_ri(X64Buf *buf, int reg, unsigned char count);
void x64_shr_ri(X64Buf *buf, int reg, unsigned char count);
void x64_sar_ri(X64Buf *buf, int reg, unsigned char count);
void x64_neg(X64Buf *buf, int reg);
void x64_not(X64Buf *buf, int reg);
void x64_div_r64(X64Buf *buf, int reg); /* unsigned divide rdx:rax by reg, quotient -> rax */
void x64_movzx_r64_r8(X64Buf *buf, int dst, int src);
void x64_setcc_r8(X64Buf *buf, int cc, int reg);

/* SSE scalar double */
void x64_movsd_xm(X64Buf *buf, int xmm, int base, int32_t disp);
void x64_movsd_mx(X64Buf *buf, int base, int32_t disp, int xmm);
void x64_movsd_xx(X64Buf *buf, int dst, int src);
void x64_addsd(X64Buf *buf, int dst, int src);
void x64_subsd(X64Buf *buf, int dst, int src);
void x64_mulsd(X64Buf *buf, int dst, int src);
void x64_divsd(X64Buf *buf, int dst, int src);
void x64_sqrtsd(X64Buf *buf, int dst, int src);
void x64_ucomisd(X64Buf *buf, int left, int right);
void x64_xorpd(X64Buf *buf, int dst, int src);
void x64_cvtsi2sd(X64Buf *buf, int xmm, int gpr);
void x64_cvttsd2si(X64Buf *buf, int gpr, int xmm);
/* move between a general register and the low 64 bits of an xmm register */
void x64_movq_xr(X64Buf *buf, int xmm, int gpr);
void x64_movq_rx(X64Buf *buf, int gpr, int xmm);

/* Win64 ABI helpers: stack alignment and outgoing-arg registers */
#define X64_WIN64_SHADOW 32

#endif
