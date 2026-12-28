#ifndef COSMIC_CPU_H
#define COSMIC_CPU_H

/* v18.1 CosmicCPU tiers: SSE2 baseline up to AVX2+FMA3 (+AES-NI/PCLMUL in v2b).
 *
 *   v1   CosmicCPUv1   SSE2 (x86-64 baseline, always available)
 *   v1b  CosmicCPUv1b  SSE4 (SSE4.1 + SSE4.2 / POPCNT)
 *   v2   CosmicCPUv2   AVX2
 *   v2a  CosmicCPUv2a  AVX2 + FMA3
 *   v2b  CosmicCPUv2b  v2a + AES-NI + PCLMULQDQ (v23: the crypto/constant-time
 *                      kernels dispatch on this; the extra caps below are
 *                      reported and used where they pay off)
 *   v3   undefined (AVX-512) - reserved, not accepted by the CLI yet
 *
 * Detection always uses raw CPUID + XGETBV (no -mavx flags needed). The tier
 * recorded in a CBC header is 0 (auto / CPU independent); AOT builds emit a v1
 * baseline loop plus a tier-specialised loop dispatched at runtime from
 * vm->cpu_tier. JIT compiles for the host tier capped by the CLI target. */

#include <stddef.h>
#include <stdint.h>

#define COSMIC_CPU_V1   1
#define COSMIC_CPU_V1B  2
#define COSMIC_CPU_V2   3
#define COSMIC_CPU_V2A  4
#define COSMIC_CPU_V2B  5
#define COSMIC_CPU_MAX_TIER COSMIC_CPU_V2B

/* capability bits (CPU_CAP_*) */
#define CPU_CAP_SSE2   0x0001u
#define CPU_CAP_SSE41  0x0002u
#define CPU_CAP_SSE42  0x0004u
#define CPU_CAP_POPCNT 0x0008u
#define CPU_CAP_AVX    0x0010u
#define CPU_CAP_AVX2   0x0020u
#define CPU_CAP_FMA3   0x0040u
#define CPU_CAP_AVX512 0x0080u /* detected for information only; v3 is undefined */
/* v23 CosmicCPUv2b: extension caps. AESNI + PCLMUL raise the tier to v2b; the
 * rest are reported by cpu_caps() and used where they are worth it. */
#define CPU_CAP_AESNI  0x0100u
#define CPU_CAP_PCLMUL 0x0200u
#define CPU_CAP_F16C   0x0400u
#define CPU_CAP_BMI1   0x0800u
#define CPU_CAP_BMI2   0x1000u
#define CPU_CAP_ADX    0x2000u
#define CPU_CAP_MOVBE  0x4000u
#define CPU_CAP_RDRAND 0x8000u
#define CPU_CAP_RDSEED 0x10000u
#define CPU_CAP_SHA    0x20000u /* SHA-NI; detected and reported only */

typedef struct {
    uint32_t caps;
    int tier; /* highest usable tier (v2a cap) */
    int has_avx512; /* informational only */
} CosmicCpuInfo;

const CosmicCpuInfo *cosmic_cpu_detect(void);
int cosmic_cpu_host_tier(void);
const char *cosmic_cpu_tier_name(int tier); /* "v1".."v2b", "auto", "unknown" */
int cosmic_cpu_parse(const char *name);     /* 0=auto, 1..5, -1=invalid/unsupported */
void cosmic_cpu_caps_text(uint32_t caps, char *out, size_t cap);

#endif
