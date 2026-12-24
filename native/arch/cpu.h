#ifndef COSMIC_CPU_H
#define COSMIC_CPU_H

/* v18.1 CosmicCPU tiers: SSE2 baseline up to AVX2+FMA3.
 *
 *   v1   CosmicCPUv1   SSE2 (x86-64 baseline, always available)
 *   v1b  CosmicCPUv1b  SSE4 (SSE4.1 + SSE4.2 / POPCNT)
 *   v2   CosmicCPUv2   AVX2
 *   v2a  CosmicCPUv2a  AVX2 + FMA3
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
#define COSMIC_CPU_MAX_TIER COSMIC_CPU_V2A

/* capability bits (CPU_CAP_*) */
#define CPU_CAP_SSE2   0x0001u
#define CPU_CAP_SSE41  0x0002u
#define CPU_CAP_SSE42  0x0004u
#define CPU_CAP_POPCNT 0x0008u
#define CPU_CAP_AVX    0x0010u
#define CPU_CAP_AVX2   0x0020u
#define CPU_CAP_FMA3   0x0040u
#define CPU_CAP_AVX512 0x0080u /* detected for information only; v3 is undefined */

typedef struct {
    uint32_t caps;
    int tier; /* highest usable tier (v2a cap) */
    int has_avx512; /* informational only */
} CosmicCpuInfo;

const CosmicCpuInfo *cosmic_cpu_detect(void);
int cosmic_cpu_host_tier(void);
const char *cosmic_cpu_tier_name(int tier); /* "v1".."v2a", "auto", "unknown" */
int cosmic_cpu_parse(const char *name);     /* 0=auto, 1..4, -1=invalid/unsupported */
void cosmic_cpu_caps_text(uint32_t caps, char *out, size_t cap);

#endif
