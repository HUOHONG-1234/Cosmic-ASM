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
enum { X64_XMM0 = 0, X64_XMM1 = 1, X64_XMM2 = 2, X64_XMM3 = 3,
       X64_XMM4 = 4, X64_XMM5 = 5, X64_XMM6 = 6, X64_XMM7 = 7,
       X64_XMM8 = 8, X64_XMM9 = 9, X64_XMM10 = 10, X64_XMM11 = 11,
       X64_XMM12 = 12, X64_XMM13 = 13, X64_XMM14 = 14, X64_XMM15 = 15 };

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
    int cpu_tier; /* v18.1: COSMIC_CPU_* target for VEX/FMA emission (0 treated as v1) */
    int allow_fma; /* #%fma = on: v2a may fuse mul+add */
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
void x64_cmp_rm(X64Buf *buf, int reg, int base, int32_t disp); /* cmp reg, [base+disp] */
void x64_cmp_rr(X64Buf *buf, int left, int right);
void x64_test_rr(X64Buf *buf, int left, int right);
void x64_test_rr32(X64Buf *buf, int left, int right); /* 32-bit test (for int-returning helpers) */
void x64_test_ri(X64Buf *buf, int reg, int32_t value);
void x64_cmovz_rr(X64Buf *buf, int dst, int src);
void x64_cmovnz_rr(X64Buf *buf, int dst, int src);
/* v22.3: CMOVcc r64, r64 with an arbitrary condition code (X64_CC_*) */
void x64_cmovcc_rr(X64Buf *buf, int cc, int dst, int src);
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
void x64_movsxd_rr(X64Buf *buf, int dst, int src); /* movsxd r64, r/m32 */
void x64_movq_xr(X64Buf *buf, int xmm, int gpr);
void x64_movq_rx(X64Buf *buf, int gpr, int xmm);
void x64_movq_xx(X64Buf *buf, int dst, int src); /* movq xmm, xmm (copies low 64 bits, zero-extends) */
void x64_movdqu_store(X64Buf *buf, int base, int32_t disp, int xmm); /* movups [base+disp], xmm */
void x64_movdqu_load(X64Buf *buf, int xmm, int base, int32_t disp);  /* movups xmm, [base+disp] */

/* scalar single (v17 float32) */
void x64_movss_xm(X64Buf *buf, int xmm, int base, int32_t disp);
void x64_movss_mx(X64Buf *buf, int base, int32_t disp, int xmm);
void x64_movss_xx(X64Buf *buf, int dst, int src);
void x64_addss(X64Buf *buf, int dst, int src);
void x64_subss(X64Buf *buf, int dst, int src);
void x64_mulss(X64Buf *buf, int dst, int src);
void x64_divss(X64Buf *buf, int dst, int src);
void x64_sqrtss(X64Buf *buf, int dst, int src);
void x64_ucomiss(X64Buf *buf, int left, int right);
void x64_xorps(X64Buf *buf, int dst, int src);
void x64_cvtsi2ss(X64Buf *buf, int xmm, int gpr);
void x64_cvttss2si(X64Buf *buf, int gpr, int xmm);
void x64_cvtss2sd(X64Buf *buf, int dst, int src);
void x64_cvtsd2ss(X64Buf *buf, int dst, int src);
void x64_cvtss2sd_m(X64Buf *buf, int xmm, int base, int32_t disp); /* float32 memory -> double in xmm */
void x64_addss_xx(X64Buf *buf, int dst, int src); /* alias of addss */

/* integer conditional moves / increment / decrement */
void x64_cmq(X64Buf *buf, int cc, int dst, int src);
void x64_inc_r(X64Buf *buf, int reg);
void x64_dec_r(X64Buf *buf, int reg);
void x64_or_ri(X64Buf *buf, int reg, int32_t value);
void x64_xor_ri(X64Buf *buf, int reg, int32_t value);
void x64_setcc_m8(X64Buf *buf, int cc, int base, int32_t disp);
void x64_movzx_r32_m8(X64Buf *buf, int dst, int base, int32_t disp);
void x64_addsd_m(X64Buf *buf, int xmm, int base, int32_t disp);
void x64_mulsd_m(X64Buf *buf, int xmm, int base, int32_t disp);
void x64_vmulsd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp);
void x64_vaddsd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp);
void x64_vsubsd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp);
void x64_vaddsd_xmi(X64Buf *buf, int dst, int src1, int base, int index, int scale_log, int32_t disp);
void x64_vsubsd_xmi(X64Buf *buf, int dst, int src1, int base, int index, int scale_log, int32_t disp);
void x64_vcvtsd2ss_xmi(X64Buf *buf, int dst, int src1_merge, int base, int index, int scale_log, int32_t disp);
void x64_vfmadd231sd_m(X64Buf *buf, int dst, int src2, int base, int32_t disp);
void x64_vfmadd213sd_m(X64Buf *buf, int dst, int mul, int base, int32_t disp);
void x64_vfmsub213sd_m(X64Buf *buf, int dst, int mul, int base, int32_t disp);
void x64_vfmadd132sd_m(X64Buf *buf, int dst, int add, int base, int32_t disp);
void x64_vfmsub132sd_m(X64Buf *buf, int dst, int add, int base, int32_t disp);
void x64_movsd_std(X64Buf *buf, int xmm, int gpr);

/* ---------- v18.1: VEX / AVX / AVX2 / FMA3 scalar instructions ----------
 * Emitted when buf->cpu_tier >= COSMIC_CPU_V2 (AVX2). 128-bit VEX scalar forms
 * (3-operand where the ISA has an NDS form) so they interoperate with the
 * existing XMM register allocation and XMM6..15 save/restore.
 * FMA helpers use the 213 form: dst = dst * mul + add  (or dst * mul - add) and
 * are only emitted when buf->cpu_tier >= v2a and buf->allow_fma is set. */
void x64_vaddsd(X64Buf *buf, int dst, int src1, int src2);
void x64_vsubsd(X64Buf *buf, int dst, int src1, int src2);
void x64_vmulsd(X64Buf *buf, int dst, int src1, int src2);
void x64_vdivsd(X64Buf *buf, int dst, int src1, int src2);
void x64_vsqrtsd(X64Buf *buf, int dst, int src1);
void x64_vaddss(X64Buf *buf, int dst, int src1, int src2);
void x64_vsubss(X64Buf *buf, int dst, int src1, int src2);
void x64_vmulss(X64Buf *buf, int dst, int src1, int src2);
void x64_vdivss(X64Buf *buf, int dst, int src1, int src2);
void x64_vsqrtss(X64Buf *buf, int dst, int src1);
void x64_vucomisd(X64Buf *buf, int left, int right);
void x64_vucomiss(X64Buf *buf, int left, int right);
void x64_vmovsd_xx(X64Buf *buf, int dst, int src);
void x64_vmovss_xx(X64Buf *buf, int dst, int src);
void x64_vmovsd_xm(X64Buf *buf, int dst, int base, int32_t disp);
void x64_vmovsd_mx(X64Buf *buf, int base, int32_t disp, int src);
void x64_vmovss_xm(X64Buf *buf, int dst, int base, int32_t disp);
void x64_vmovss_mx(X64Buf *buf, int base, int32_t disp, int src);
void x64_vmovq_xr(X64Buf *buf, int dst, int gpr);
void x64_vmovq_rx(X64Buf *buf, int gpr, int src);
void x64_vmovq_xx(X64Buf *buf, int dst, int src);
void x64_vcvtsi2sd(X64Buf *buf, int dst, int src1_merge, int gpr);
void x64_vcvtsi2ss(X64Buf *buf, int dst, int src1_merge, int gpr);
void x64_vcvtsd2ss(X64Buf *buf, int dst, int src1_merge, int src2);
void x64_vcvtss2sd(X64Buf *buf, int dst, int src1_merge, int src2);
void x64_vxorpd(X64Buf *buf, int dst, int src1, int src2);
void x64_vxorps(X64Buf *buf, int dst, int src1, int src2);
/* FMA3 213 form: dst = dst * mul + add / dst = dst * mul - add */
void x64_vfmaddsd(X64Buf *buf, int dst, int mul, int add);
void x64_vfmsub_sd(X64Buf *buf, int dst, int mul, int add);
void x64_vfmaddss(X64Buf *buf, int dst, int mul, int add);
void x64_vfmsub_ss(X64Buf *buf, int dst, int mul, int add);
/* FMA3 231 form: dst = src2 * src3 + dst */
void x64_vfmadd231sd(X64Buf *buf, int dst, int src2, int src3);
void x64_vfmadd231ss(X64Buf *buf, int dst, int src2, int src3);
int x64_buf_tier(const X64Buf *buf); /* normalized tier (0 -> v1) */

/* ---------- v18: SIB indexed memory ([base + index*scale + disp]) ----------
 * scale_log is 0/1/2/3 for x1/x2/x4/x8; index must not be rsp/r12.  The SSE2
 * forms work at every tier; the VEX forms require tier >= v2. */
void x64_movsd_xmi(X64Buf *buf, int xmm, int base, int index, int scale_log, int32_t disp);
void x64_movsd_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int xmm);
void x64_movss_xmi(X64Buf *buf, int xmm, int base, int index, int scale_log, int32_t disp);
void x64_movss_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int xmm);
void x64_vmovsd_xmi(X64Buf *buf, int dst, int base, int index, int scale_log, int32_t disp);
void x64_vmovsd_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int src);
void x64_vmovss_xmi(X64Buf *buf, int dst, int base, int index, int scale_log, int32_t disp);
void x64_vmovss_mxi(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int src);

/* ---------- v22.2: AVX2 256-bit packed double/float instructions ----------
 * YMM registers use the same numbers as XMM (0..15); require tier >= v2
 * (FMA forms additionally require v2a + allow_fma). Only YMM0..5 are meant to
 * be used as scratch so the Windows non-volatile XMM6..15 stay untouched. */
void x64_vmovupd_ym(X64Buf *buf, int ymm, int base, int32_t disp);
void x64_vmovupd_my(X64Buf *buf, int base, int32_t disp, int ymm);
void x64_vmovupd_ymr(X64Buf *buf, int ymm, int base, int index, int scale_log, int32_t disp);
void x64_vmovupd_mry(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int ymm);
void x64_vbroadcastsd_ym(X64Buf *buf, int ymm, int base, int32_t disp);
void x64_vmulpd(X64Buf *buf, int dst, int src1, int src2);
void x64_vaddpd(X64Buf *buf, int dst, int src1, int src2);
void x64_vsubpd(X64Buf *buf, int dst, int src1, int src2);
void x64_vmulpd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp);
void x64_vaddpd_m(X64Buf *buf, int dst, int src1, int base, int32_t disp);
void x64_vfmadd213pd(X64Buf *buf, int dst, int mul, int add); /* dst = dst * mul + add */
void x64_vfmadd231pd(X64Buf *buf, int dst, int src2, int src3); /* dst = src2 * src3 + dst */
void x64_vfmadd213pd_m(X64Buf *buf, int dst, int mul, int base, int32_t disp);
void x64_vaddps(X64Buf *buf, int dst, int src1, int src2); /* 8 x f32 */
void x64_vcvtpd2ps(X64Buf *buf, int dst_xmm, int src_ymm); /* 4 x f64 -> 4 x f32 */

/* ---------- v22.3: AVX2 packed f32 + 64-bit integer instructions ---------- */
void x64_vmovups_ym(X64Buf *buf, int ymm, int base, int32_t disp);
void x64_vmovups_my(X64Buf *buf, int base, int32_t disp, int ymm);
void x64_vmovups_ymr(X64Buf *buf, int ymm, int base, int index, int scale_log, int32_t disp);
void x64_vmovups_mry(X64Buf *buf, int base, int index, int scale_log, int32_t disp, int ymm);
void x64_vmulps(X64Buf *buf, int dst, int src1, int src2);
void x64_vfmadd231ps(X64Buf *buf, int dst, int src2, int src3);
void x64_vfmadd213ps(X64Buf *buf, int dst, int mul, int add); /* dst = dst * mul + add */
void x64_vbroadcastss_ym(X64Buf *buf, int ymm, int base, int32_t disp);
void x64_vpaddq(X64Buf *buf, int dst, int src1, int src2);
void x64_vpand(X64Buf *buf, int dst, int src1, int src2);
void x64_vpxor(X64Buf *buf, int dst, int src1, int src2);
void x64_vpcmpeqq(X64Buf *buf, int dst, int src1, int src2);
void x64_vblendvpd(X64Buf *buf, int dst, int src1, int src2, int mask);
void x64_vpbroadcastq(X64Buf *buf, int ymm, int base, int32_t disp);
void x64_vpbroadcastq_xx(X64Buf *buf, int dst_ymm, int src_xmm); /* ymm <- 4x low qword of xmm */
void x64_vmovupd_rr(X64Buf *buf, int dst, int src);              /* 256-bit reg-reg move */
void x64_vpcmpgtq(X64Buf *buf, int dst, int src1, int src2);
void x64_vmovmskpd(X64Buf *buf, int gpr, int ymm);
void x64_vextractf128(X64Buf *buf, int dst_xmm, int src_ymm, int imm8);
void x64_vpermilpd(X64Buf *buf, int dst, int src1, int imm8);
void x64_vzeroupper(X64Buf *buf);

/* Win64 ABI helpers: stack alignment and outgoing-arg registers */
#define X64_WIN64_SHADOW 32

#endif

/* v22.4: float vector helpers for the numeric loop family */
void x64_vcvtps2pd(X64Buf *buf, int dst_ymm, int src_xmm);
void x64_vsqrtpd(X64Buf *buf, int dst, int src);
void x64_vsqrtps(X64Buf *buf, int dst, int src);
void x64_vandpd(X64Buf *buf, int dst, int src1, int src2);
void x64_vandpd_128(X64Buf *buf, int dst, int src1, int src2);
void x64_vandps_128(X64Buf *buf, int dst, int src1, int src2);
void x64_vmaxpd(X64Buf *buf, int dst, int src1, int src2);
void x64_vminpd(X64Buf *buf, int dst, int src1, int src2);
void x64_vcmppd(X64Buf *buf, int dst, int src1, int src2, unsigned char imm);
void x64_vroundpd(X64Buf *buf, int dst, int src, unsigned char imm);
void x64_vroundsd(X64Buf *buf, int dst, int src1_merge, int src2, unsigned char imm);
void x64_vroundss(X64Buf *buf, int dst, int src1_merge, int src2, unsigned char imm);
void x64_vmulps_128(X64Buf *buf, int dst, int src1, int src2);
void x64_vaddps_128(X64Buf *buf, int dst, int src1, int src2);
void x64_vbroadcastss_xm(X64Buf *buf, int xmm, int base, int32_t disp);
void x64_vmulsd_xmi(X64Buf *buf, int dst, int src1, int base, int index, int scale_log, int32_t disp);
