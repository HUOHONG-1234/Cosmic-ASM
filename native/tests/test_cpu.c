/* v18.1: CosmicCPU tier detection (CPUID/XGETBV) unit tests. */
#include "cpu.h"
#include "x64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
static void check(int condition, const char *what) {
    if (condition) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        failures++;
    }
}

int main(void) {
    const CosmicCpuInfo *info = cosmic_cpu_detect();
    check(info != NULL, "detect returns an info struct");
    check(info->tier >= COSMIC_CPU_V1 && info->tier <= COSMIC_CPU_V2B, "host tier in v1..v2b");
    check((info->caps & CPU_CAP_SSE2) != 0, "x86-64 baseline reports SSE2");

    check(strcmp(cosmic_cpu_tier_name(COSMIC_CPU_V1), "v1") == 0, "tier name v1");
    check(strcmp(cosmic_cpu_tier_name(COSMIC_CPU_V1B), "v1b") == 0, "tier name v1b");
    check(strcmp(cosmic_cpu_tier_name(COSMIC_CPU_V2), "v2") == 0, "tier name v2");
    check(strcmp(cosmic_cpu_tier_name(COSMIC_CPU_V2A), "v2a") == 0, "tier name v2a");
    check(strcmp(cosmic_cpu_tier_name(COSMIC_CPU_V2B), "v2b") == 0, "tier name v2b");
    check(strcmp(cosmic_cpu_tier_name(0), "auto") == 0, "tier name auto");
    check(strcmp(cosmic_cpu_tier_name(6), "unknown") == 0, "tier name unknown for v3 (undefined)");

    check(cosmic_cpu_parse("auto") == 0, "parse auto");
    check(cosmic_cpu_parse("v1") == COSMIC_CPU_V1, "parse v1");
    check(cosmic_cpu_parse("v1b") == COSMIC_CPU_V1B, "parse v1b");
    check(cosmic_cpu_parse("v2") == COSMIC_CPU_V2, "parse v2");
    check(cosmic_cpu_parse("v2a") == COSMIC_CPU_V2A, "parse v2a");
    check(cosmic_cpu_parse("CosmicCPUv2a") == COSMIC_CPU_V2A, "parse CosmicCPUv2a alias");
    check(cosmic_cpu_parse("v2b") == COSMIC_CPU_V2B, "parse v2b");
    check(cosmic_cpu_parse("CosmicCPUv2b") == COSMIC_CPU_V2B, "parse CosmicCPUv2b alias");
    check(cosmic_cpu_parse("aesni") == COSMIC_CPU_V2B, "parse aesni alias");
    check(cosmic_cpu_parse("sse4") == COSMIC_CPU_V1B, "parse sse4 alias");
    check(cosmic_cpu_parse("v3") == -1, "v3 is undefined / rejected");
    check(cosmic_cpu_parse("bogus") == -1, "bogus tier rejected");

    char caps[128];
    cosmic_cpu_caps_text(info->caps, caps, sizeof(caps));
    check(strstr(caps, "sse2") != NULL, "caps text contains sse2");
    check(info->tier < COSMIC_CPU_V2 || strstr(caps, "avx2") != NULL, "v2+ reports avx2");
    check(info->tier < COSMIC_CPU_V2A || strstr(caps, "fma3") != NULL, "v2a reports fma3");
    check(info->tier < COSMIC_CPU_V2B || (strstr(caps, "aesni") != NULL && strstr(caps, "pclmul") != NULL),
          "v2b reports aesni and pclmul");
    check(info->has_avx512 == 0 || (info->caps & CPU_CAP_AVX512) != 0, "avx512 flag consistent");

    /* emitter tier normalization: 0 means v1 */
    X64Buf buf;
    x64_init(&buf);
    check(x64_buf_tier(&buf) == COSMIC_CPU_V1, "X64Buf default tier is v1");
    buf.cpu_tier = COSMIC_CPU_V2A;
    check(x64_buf_tier(&buf) == COSMIC_CPU_V2A, "X64Buf tier v2a");
    buf.cpu_tier = COSMIC_CPU_V2B;
    check(x64_buf_tier(&buf) == COSMIC_CPU_V2B, "X64Buf tier v2b");
    x64_free(&buf);

    if (failures) {
        printf("test_cpu: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_cpu: all checks passed (detected %s)\n", cosmic_cpu_tier_name(info->tier));
    return 0;
}
