#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define CPU_X86_64 1
#else
#define CPU_X86_64 0
#endif

#if CPU_X86_64 && (defined(__GNUC__) || defined(__clang__))
static void cpuid_raw(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}
static uint64_t xgetbv0(void) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile(".byte 0x0f, 0x01, 0xd0" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
}
#elif CPU_X86_64 && defined(_MSC_VER)
#include <intrin.h>
static void cpuid_raw(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    int regs[4];
    __cpuidex(regs, (int)leaf, (int)sub);
    *a = (uint32_t)regs[0]; *b = (uint32_t)regs[1]; *c = (uint32_t)regs[2]; *d = (uint32_t)regs[3];
}
static uint64_t xgetbv0(void) { return (uint64_t)_xgetbv(0); }
#else
static void cpuid_raw(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    (void)leaf; (void)sub; *a = *b = *c = *d = 0;
}
static uint64_t xgetbv0(void) { return 0; }
#endif

static CosmicCpuInfo g_info;
static int g_probed;

static void probe(void) {
    if (g_probed) return;
    g_probed = 1;
    memset(&g_info, 0, sizeof(g_info));
#if CPU_X86_64
#if defined(__x86_64__) || defined(_M_X64)
    g_info.caps = CPU_CAP_SSE2; /* x86-64 baseline always has SSE2 */
#endif
    uint32_t a = 0, b = 0, c = 0, d = 0;
    cpuid_raw(0, 0, &a, &b, &c, &d);
    uint32_t max_leaf = a;
    cpuid_raw(1, 0, &a, &b, &c, &d);
    int osxsave = (int)((c >> 27) & 1u);
    int avx_hw = (int)((c >> 28) & 1u);
    int fma_hw = (int)((c >> 12) & 1u);
    int sse41 = (int)((c >> 19) & 1u);
    int sse42 = (int)((c >> 20) & 1u);
    int popcnt = (int)((c >> 23) & 1u);
    int aesni = (int)((c >> 25) & 1u);
    int pclmul = (int)((c >> 1) & 1u);
    int f16c = (int)((c >> 29) & 1u);
    int movbe = (int)((c >> 22) & 1u);
    int rdrand = (int)((c >> 30) & 1u);
    if (sse41) g_info.caps |= CPU_CAP_SSE41;
    if (sse42) g_info.caps |= CPU_CAP_SSE42;
    if (popcnt) g_info.caps |= CPU_CAP_POPCNT;
    if (f16c) g_info.caps |= CPU_CAP_F16C;
    if (movbe) g_info.caps |= CPU_CAP_MOVBE;
    if (rdrand) g_info.caps |= CPU_CAP_RDRAND;
    /* AES-NI/PCLMULQDQ use the SSE state only, so they need no XCR0 check. */
    if (aesni) g_info.caps |= CPU_CAP_AESNI;
    if (pclmul) g_info.caps |= CPU_CAP_PCLMUL;
    uint32_t leaf7a = 0, leaf7b = 0, leaf7c = 0, leaf7d = 0;
    int avx2_hw = 0, avx512_hw = 0;
    int bmi1_hw = 0, bmi2_hw = 0, sha_hw = 0, rdseed_hw = 0, adx_hw = 0;
    if (max_leaf >= 7) {
        cpuid_raw(7, 0, &leaf7a, &leaf7b, &leaf7c, &leaf7d);
        bmi1_hw = (int)((leaf7b >> 3) & 1u);
        avx2_hw = (int)((leaf7b >> 5) & 1u);
        bmi2_hw = (int)((leaf7b >> 8) & 1u);
        avx512_hw = (int)((leaf7b >> 16) & 1u); /* AVX512F */
        rdseed_hw = (int)((leaf7b >> 18) & 1u);
        adx_hw = (int)((leaf7b >> 19) & 1u);
        sha_hw = (int)((leaf7b >> 29) & 1u);
    }
    if (bmi1_hw) g_info.caps |= CPU_CAP_BMI1;
    if (bmi2_hw) g_info.caps |= CPU_CAP_BMI2;
    if (adx_hw) g_info.caps |= CPU_CAP_ADX;
    if (rdseed_hw) g_info.caps |= CPU_CAP_RDSEED;
    if (sha_hw) g_info.caps |= CPU_CAP_SHA;
    uint64_t xcr0 = osxsave ? xgetbv0() : 0;
    int ymm_state = osxsave && ((xcr0 & 0x6) == 0x6); /* XMM + YMM state enabled by OS */
    int zmm_state = osxsave && ((xcr0 & 0xE6) == 0xE6);
    int avx = avx_hw && ymm_state;
    int avx2 = avx && avx2_hw;
    int fma = avx && fma_hw;
    if (avx) g_info.caps |= CPU_CAP_AVX;
    if (avx2) g_info.caps |= CPU_CAP_AVX2;
    if (fma) g_info.caps |= CPU_CAP_FMA3;
    if (avx512_hw && zmm_state) { g_info.has_avx512 = 1; g_info.caps |= CPU_CAP_AVX512; }
#endif
    int tier = COSMIC_CPU_V1;
    if ((g_info.caps & (CPU_CAP_SSE41 | CPU_CAP_SSE42 | CPU_CAP_POPCNT)) ==
        (CPU_CAP_SSE41 | CPU_CAP_SSE42 | CPU_CAP_POPCNT))
        tier = COSMIC_CPU_V1B;
    if ((g_info.caps & CPU_CAP_AVX2) && tier >= COSMIC_CPU_V1)
        tier = COSMIC_CPU_V2;
    if ((g_info.caps & CPU_CAP_FMA3) && tier >= COSMIC_CPU_V2)
        tier = COSMIC_CPU_V2A;
    if ((g_info.caps & (CPU_CAP_AESNI | CPU_CAP_PCLMUL)) == (CPU_CAP_AESNI | CPU_CAP_PCLMUL) &&
        tier >= COSMIC_CPU_V2A)
        tier = COSMIC_CPU_V2B;
    g_info.tier = tier;
}

const CosmicCpuInfo *cosmic_cpu_detect(void) {
    probe();
    return &g_info;
}

int cosmic_cpu_host_tier(void) {
    probe();
    return g_info.tier;
}

const char *cosmic_cpu_tier_name(int tier) {
    switch (tier) {
        case 0: return "auto";
        case COSMIC_CPU_V1: return "v1";
        case COSMIC_CPU_V1B: return "v1b";
        case COSMIC_CPU_V2: return "v2";
        case COSMIC_CPU_V2A: return "v2a";
        case COSMIC_CPU_V2B: return "v2b";
        default: return "unknown";
    }
}

int cosmic_cpu_parse(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "auto") == 0) return 0;
    if (strcmp(name, "v1") == 0 || strcmp(name, "sse2") == 0 || strcmp(name, "CosmicCPUv1") == 0) return COSMIC_CPU_V1;
    if (strcmp(name, "v1b") == 0 || strcmp(name, "sse4") == 0 || strcmp(name, "CosmicCPUv1b") == 0) return COSMIC_CPU_V1B;
    if (strcmp(name, "v2") == 0 || strcmp(name, "avx2") == 0 || strcmp(name, "CosmicCPUv2") == 0) return COSMIC_CPU_V2;
    if (strcmp(name, "v2a") == 0 || strcmp(name, "avx2fma") == 0 || strcmp(name, "CosmicCPUv2a") == 0) return COSMIC_CPU_V2A;
    if (strcmp(name, "v2b") == 0 || strcmp(name, "avx2fma_aes") == 0 || strcmp(name, "aesni") == 0 ||
        strcmp(name, "CosmicCPUv2b") == 0) return COSMIC_CPU_V2B;
    return -1;
}

void cosmic_cpu_caps_text(uint32_t caps, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    static const struct { uint32_t bit; const char *name; } names[] = {
        { CPU_CAP_SSE2, "sse2" }, { CPU_CAP_SSE41, "sse4.1" }, { CPU_CAP_SSE42, "sse4.2" },
        { CPU_CAP_POPCNT, "popcnt" }, { CPU_CAP_AVX, "avx" }, { CPU_CAP_AVX2, "avx2" },
        { CPU_CAP_FMA3, "fma3" }, { CPU_CAP_AVX512, "avx512" },
        { CPU_CAP_AESNI, "aesni" }, { CPU_CAP_PCLMUL, "pclmul" }, { CPU_CAP_F16C, "f16c" },
        { CPU_CAP_BMI1, "bmi1" }, { CPU_CAP_BMI2, "bmi2" }, { CPU_CAP_ADX, "adx" },
        { CPU_CAP_MOVBE, "movbe" }, { CPU_CAP_RDRAND, "rdrand" }, { CPU_CAP_RDSEED, "rdseed" },
        { CPU_CAP_SHA, "sha" },
    };
    size_t used = 0;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!(caps & names[i].bit)) continue;
        size_t n = strlen(names[i].name);
        if (used + n + 2 >= cap) break;
        if (used) { out[used++] = ','; }
        memcpy(out + used, names[i].name, n);
        used += n;
        out[used] = 0;
    }
    if (used == 0 && cap > 5) strcpy(out, "none");
}
