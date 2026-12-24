/* v18: SIB indexed addressing emitter tests ([base + index*scale + disp]).
 * Encoding is checked unconditionally; on win-x64 the emitted code is executed
 * for real (SSE2 and, when the host supports it, VEX forms). */
#include "cpu.h"
#include "x64.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

static int failures = 0;
static void check(int cond, const char *what) {
    if (cond) printf("  ok   %s\n", what);
    else { printf("  FAIL %s\n", what); failures++; }
}

static void emit_bytes(const X64Buf *b, unsigned char *out, size_t n) {
    for (size_t i = 0; i < n && i < b->len; i++) out[i] = b->code[i];
}

int main(void) {
    /* --- encoding: movsd xmm0, [rcx + rdx*8] -> F2 0F 10 04 D1 --- */
    {
        X64Buf b; x64_init(&b);
        x64_movsd_xmi(&b, X64_XMM0, X64_RCX, X64_RDX, 3, 0);
        x64_ret(&b);
        const unsigned char want[] = { 0xF2, 0x0F, 0x10, 0x04, 0xD1, 0xC3 };
        check(b.len == sizeof(want) && memcmp(b.code, want, sizeof(want)) == 0,
              "SSE2 movsd xmm0, [rcx+rdx*8] encoding");
        x64_free(&b);
    }
    /* --- encoding: high registers + disp (base r8, index r9, disp 16) --- */
    {
        X64Buf b; x64_init(&b);
        x64_movsd_xmi(&b, X64_XMM10, X64_R8, X64_R9, 3, 16);
        /* F2 REX(X,R,B) 0F 10 ModRM(mod=1,reg=2,rm=0) SIB(scale=3,index=1,base=0) disp8 */
        const unsigned char want[] = { 0xF2, 0x47, 0x0F, 0x10, 0x54, 0xC8, 0x10 };
        check(b.len == sizeof(want) && memcmp(b.code, want, sizeof(want)) == 0,
              "SSE2 movsd xmm10, [r8+r9*8+16] encoding");
        x64_free(&b);
    }
    /* --- encoding: VEX movsd xmm0, [rcx+rdx*8] --- */
    {
        X64Buf b; x64_init(&b);
        b.cpu_tier = COSMIC_CPU_V2;
        x64_vmovsd_xmi(&b, X64_XMM0, X64_RCX, X64_RDX, 3, 0);
        const unsigned char want[] = { 0xC4, 0xE1, 0x7B, 0x10, 0x04, 0xD1 };
        check(b.len == sizeof(want) && memcmp(b.code, want, sizeof(want)) == 0,
              "VEX vmovsd xmm0, [rcx+rdx*8] encoding");
        x64_free(&b);
    }

#ifdef _WIN32
    typedef double (*LoadFn)(double *arr, long idx);
    typedef void (*StoreFn)(double *arr, long idx, double v);
    typedef double (*LoadScaleFn)(double *arr, long idx);

    void *mem = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    check(mem != NULL, "executable memory");
    if (mem) {
        double arr[8] = { 1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5 };

        /* SSE2 load */
        X64Buf b; x64_init(&b);
        x64_movsd_xmi(&b, X64_XMM0, X64_RCX, X64_RDX, 3, 0);
        x64_ret(&b);
        check(x64_resolve(&b) == 0, "SSE2 load resolve");
        memcpy(mem, b.code, b.len);
        FlushInstructionCache(GetCurrentProcess(), mem, b.len);
        LoadFn lf = (LoadFn)mem;
        check(lf(arr, 3) == 4.5, "SSE2 indexed load executes");
        x64_free(&b);

        /* SSE2 store: void f(double *a, long i, double v) - third arg v is XMM2 */
        x64_init(&b);
        x64_movsd_mxi(&b, X64_RCX, X64_RDX, 3, 0, X64_XMM2);
        x64_ret(&b);
        check(x64_resolve(&b) == 0, "SSE2 store resolve");
        memcpy(mem, b.code, b.len);
        FlushInstructionCache(GetCurrentProcess(), mem, b.len);
        StoreFn sf = (StoreFn)mem;
        sf(arr, 2, 42.25);
        check(arr[2] == 42.25, "SSE2 indexed store executes");
        arr[2] = 3.5;
        x64_free(&b);

        /* scale 2 (x4) load: index rdx*4 + 8 */
        x64_init(&b);
        x64_movsd_xmi(&b, X64_XMM0, X64_RCX, X64_RDX, 2, 8);
        x64_ret(&b);
        check(x64_resolve(&b) == 0, "SSE2 scale-4 resolve");
        memcpy(mem, b.code, b.len);
        FlushInstructionCache(GetCurrentProcess(), mem, b.len);
        LoadScaleFn lf2 = (LoadScaleFn)mem;
        /* rdx=1 -> byte offset 4 + 8 = 12 -> arr[1] (double index) -- use idx as byte*4;
         * here just verify the address arithmetic: arr base + 8 + 4*1 = arr + 12 bytes
         * which is not 8-aligned, so instead use rdx=2 -> 8+8=16 -> arr[2]. */
        check(lf2(arr, 2) == 3.5, "SSE2 scale-4 + disp load executes");

        /* VEX load on AVX2 hosts */
        if (cosmic_cpu_host_tier() >= COSMIC_CPU_V2) {
            x64_init(&b);
            b.cpu_tier = COSMIC_CPU_V2;
            x64_vmovsd_xmi(&b, X64_XMM0, X64_RCX, X64_RDX, 3, 0);
            x64_ret(&b);
            check(x64_resolve(&b) == 0, "VEX load resolve");
            memcpy(mem, b.code, b.len);
            FlushInstructionCache(GetCurrentProcess(), mem, b.len);
            LoadFn vf = (LoadFn)mem;
            check(vf(arr, 5) == 6.5, "VEX indexed load executes");

            x64_init(&b);
            b.cpu_tier = COSMIC_CPU_V2;
            x64_vmovsd_mxi(&b, X64_RCX, X64_RDX, 3, 0, X64_XMM2);
            x64_ret(&b);
            check(x64_resolve(&b) == 0, "VEX store resolve");
            memcpy(mem, b.code, b.len);
            FlushInstructionCache(GetCurrentProcess(), mem, b.len);
            StoreFn vs = (StoreFn)mem;
            vs(arr, 4, 77.5);
            check(arr[4] == 77.5, "VEX indexed store executes");
        }
        x64_free(&b);
        VirtualFree(mem, 0, MEM_RELEASE);
    }
#endif
    if (failures) { printf("test_sib: %d failure(s)\n", failures); return 1; }
    printf("test_sib: all ok\n");
    return 0;
}
