/* v12: x86-64 发射器 / PE 写入器 / AOT 编译器的测试（只有 win-x64 会真正执行机器码）。 */
#include "cb.h"
#include "front.h"
#include "x64.h"
#include "x64_codegen.h"
#include "x64_pe.h"
#include "cpu.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

static int failures = 0;

static void check(int condition, const char *what) {
    if (condition) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        failures++;
    }
}

#ifdef _WIN32
static void *exec_alloc(X64Buf *buf) {
    if (x64_resolve(buf) != 0) return NULL;
    void *memory = VirtualAlloc(
        NULL, buf->len ? buf->len : 1, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE
    );
    if (!memory) return NULL;
    memcpy(memory, buf->code, buf->len);
    DWORD old = 0;
    VirtualProtect(memory, buf->len, PAGE_EXECUTE_READ, &old);
    return memory;
}

typedef int64_t (*IntFn)(int64_t, int64_t);
typedef double (*DoubleFn)(double, double);
#endif

static void build_mul_add(X64Buf *buf) {
    /* int64_t f(int64_t x) { return x * 3 + 7; } */
    x64_mov_rr(buf, X64_RAX, X64_RCX);
    x64_mov_ri64(buf, X64_RDX, 3);
    x64_imul_rr(buf, X64_RAX, X64_RDX);
    x64_add_ri(buf, X64_RAX, 7);
    x64_ret(buf);
}

static void build_sum_to(X64Buf *buf) {
    /* int64_t g(int64_t n) { int64_t total = 0; while (n > 0) { total += n; n--; } return total; } */
    int loop = x64_new_label(buf);
    int done = x64_new_label(buf);
    x64_mov_ri64(buf, X64_RAX, 0);
    x64_bind(buf, loop);
    x64_cmp_ri(buf, X64_RCX, 0);
    x64_jcc(buf, X64_CC_LE, done);
    x64_add_rr(buf, X64_RAX, X64_RCX);
    x64_sub_ri(buf, X64_RCX, 1);
    x64_jmp(buf, loop);
    x64_bind(buf, done);
    x64_ret(buf);
}

static void build_mul_add_double(X64Buf *buf) {
    /* double h(double a, double b) { return a * b + 1.0; } */
    uint64_t one_bits = 0;
    double one = 1.0;
    memcpy(&one_bits, &one, sizeof(one_bits));
    x64_mulsd(buf, X64_XMM0, X64_XMM1);
    x64_mov_ri64(buf, X64_RAX, (int64_t)one_bits);
    x64_movq_xr(buf, X64_XMM2, X64_RAX);
    x64_addsd(buf, X64_XMM0, X64_XMM2);
    x64_ret(buf);
}

static void build_ymm_map(X64Buf *buf) {
    /* void f(double *a) { for (int i = 0; i < 4; i++) a[i] = a[i] * 2.0 + 1.0; } */
    uint64_t two_bits = 0, one_bits = 0;
    double two = 2.0, one = 1.0;
    memcpy(&two_bits, &two, sizeof(two_bits));
    memcpy(&one_bits, &one, sizeof(one_bits));
    x64_sub_ri(buf, X64_RSP, 32);
    x64_mov_ri64(buf, X64_RAX, (int64_t)two_bits);
    x64_mov_mr(buf, X64_RSP, 0, X64_RAX);
    x64_mov_ri64(buf, X64_RAX, (int64_t)one_bits);
    x64_mov_mr(buf, X64_RSP, 8, X64_RAX);
    x64_vbroadcastsd_ym(buf, X64_XMM1, X64_RSP, 0);
    x64_vbroadcastsd_ym(buf, X64_XMM2, X64_RSP, 8);
    x64_vmovupd_ym(buf, X64_XMM0, X64_RCX, 0);
    x64_vmulpd(buf, X64_XMM0, X64_XMM0, X64_XMM1);
    x64_vaddpd(buf, X64_XMM0, X64_XMM0, X64_XMM2);
    x64_vmovupd_my(buf, X64_RCX, 0, X64_XMM0);
    x64_vzeroupper(buf);
    x64_add_ri(buf, X64_RSP, 32);
    x64_ret(buf);
}

static void build_ymm_f32_scale(X64Buf *buf) {
    /* void f(float *a) { for (int i = 0; i < 8; i++) a[i] = a[i] * 2.0f + 1.0f; } */
    float two = 2.0f, one = 1.0f;
    uint32_t two_bits = 0, one_bits = 0;
    memcpy(&two_bits, &two, 4);
    memcpy(&one_bits, &one, 4);
    x64_sub_ri(buf, X64_RSP, 32);
    x64_mov_mi32(buf, X64_RSP, 0, (int32_t)two_bits);
    x64_mov_mi32(buf, X64_RSP, 4, (int32_t)one_bits);
    x64_vbroadcastss_ym(buf, X64_XMM1, X64_RSP, 0);
    x64_vbroadcastss_ym(buf, X64_XMM2, X64_RSP, 4);
    x64_vmovups_ym(buf, X64_XMM0, X64_RCX, 0);
    x64_vmulps(buf, X64_XMM0, X64_XMM0, X64_XMM1);
    x64_vaddps(buf, X64_XMM0, X64_XMM0, X64_XMM2);
    x64_vmovups_my(buf, X64_RCX, 0, X64_XMM0);
    x64_vzeroupper(buf);
    x64_add_ri(buf, X64_RSP, 32);
    x64_ret(buf);
}

static void build_ymm_int_branch(X64Buf *buf) {
    /* int64_t f(void) { sum over i in [0,4) of ((i & 3) == 0 ? i : 3) } = 9 */
    x64_sub_ri(buf, X64_RSP, 80);
    x64_mov_mi64(buf, X64_RSP, 0, 0);
    x64_mov_mi64(buf, X64_RSP, 8, 1);
    x64_mov_mi64(buf, X64_RSP, 16, 2);
    x64_mov_mi64(buf, X64_RSP, 24, 3);
    x64_mov_mi64(buf, X64_RSP, 32, 3);
    x64_mov_mi64(buf, X64_RSP, 40, 3);
    x64_mov_mi64(buf, X64_RSP, 48, 3);
    x64_mov_mi64(buf, X64_RSP, 56, 3);
    x64_mov_mi64(buf, X64_RSP, 64, 0);
    x64_vmovupd_ym(buf, X64_XMM0, X64_RSP, 0);      /* [0,1,2,3] */
    x64_vpbroadcastq(buf, X64_XMM1, X64_RSP, 32);   /* 3 in all lanes */
    x64_vpand(buf, X64_XMM2, X64_XMM0, X64_XMM1);   /* i & 3 */
    x64_vpxor(buf, X64_XMM3, X64_XMM3, X64_XMM3);
    x64_vpcmpeqq(buf, X64_XMM2, X64_XMM2, X64_XMM3); /* all-ones where (i&3)==0 */
    x64_vmovupd_ym(buf, X64_XMM4, X64_RSP, 32);     /* [3,3,3,3] */
    x64_vblendvpd(buf, X64_XMM0, X64_XMM0, X64_XMM4, X64_XMM2);
    x64_vmovupd_my(buf, X64_RSP, 32, X64_XMM0);
    x64_vzeroupper(buf);
    x64_xor_rr(buf, X64_RAX, X64_RAX);
    x64_mov_rm(buf, X64_RDX, X64_RSP, 32);
    x64_add_rr(buf, X64_RAX, X64_RDX);
    x64_mov_rm(buf, X64_RDX, X64_RSP, 40);
    x64_add_rr(buf, X64_RAX, X64_RDX);
    x64_mov_rm(buf, X64_RDX, X64_RSP, 48);
    x64_add_rr(buf, X64_RAX, X64_RDX);
    x64_mov_rm(buf, X64_RDX, X64_RSP, 56);
    x64_add_rr(buf, X64_RAX, X64_RDX);
    x64_add_ri(buf, X64_RSP, 80);
    x64_ret(buf);
}

static void build_alloca_probe(X64Buf *buf) {
    /* int64_t k(int64_t x) { volatile int64_t pad[8]; pad[0] = x; return pad[0] + 1; } */
    x64_push(buf, X64_RBP);
    x64_mov_rr(buf, X64_RBP, X64_RSP);
    x64_sub_ri(buf, X64_RSP, 64);
    x64_mov_mr(buf, X64_RSP, 0, X64_RCX);
    x64_mov_rm(buf, X64_RAX, X64_RSP, 0);
    x64_add_ri(buf, X64_RAX, 1);
    x64_mov_rr(buf, X64_RSP, X64_RBP);
    x64_pop(buf, X64_RBP);
    x64_ret(buf);
}

static void test_emitter(void) {
    printf("[emitter]\n");
    X64Buf buf;
#ifdef _WIN32
    x64_init(&buf);
    build_mul_add(&buf);
    void *code = exec_alloc(&buf);
    check(code != NULL, "mul_add: code allocated");
    if (code) {
        IntFn fn = (IntFn)code;
        check(fn(10, 0) == 37, "mul_add(10) == 37");
        check(fn(-4, 0) == -5, "mul_add(-4) == -5");
        VirtualFree(code, 0, MEM_RELEASE);
    }
    x64_free(&buf);

    x64_init(&buf);
    build_sum_to(&buf);
    code = exec_alloc(&buf);
    check(code != NULL, "sum_to: code allocated");
    if (code) {
        IntFn fn = (IntFn)code;
        check(fn(100, 0) == 5050, "sum_to(100) == 5050");
        check(fn(0, 0) == 0, "sum_to(0) == 0");
        check(fn(100000, 0) == 5000050000LL, "sum_to(100000) == 5000050000");
        VirtualFree(code, 0, MEM_RELEASE);
    }
    x64_free(&buf);

    x64_init(&buf);
    build_mul_add_double(&buf);
    code = exec_alloc(&buf);
    check(code != NULL, "mul_add_double: code allocated");
    if (code) {
        DoubleFn fn = (DoubleFn)code;
        check(fn(3.0, 4.0) == 13.0, "mul_add_double(3, 4) == 13");
        check(fn(-0.5, 2.0) == 0.0, "mul_add_double(-0.5, 2) == 0");
        VirtualFree(code, 0, MEM_RELEASE);
    }
    x64_free(&buf);

    x64_init(&buf);
    build_alloca_probe(&buf);
    code = exec_alloc(&buf);
    check(code != NULL, "alloca_probe: code allocated");
    if (code) {
        IntFn fn = (IntFn)code;
        check(fn(41, 0) == 42, "alloca_probe(41) == 42");
        VirtualFree(code, 0, MEM_RELEASE);
    }
    x64_free(&buf);

    if (cosmic_cpu_host_tier() >= COSMIC_CPU_V2) {
        x64_init(&buf);
        build_ymm_map(&buf);
        code = exec_alloc(&buf);
        check(code != NULL, "ymm_map: code allocated");
        if (code) {
            double a[4] = { 1.0, -2.5, 0.0, 7.25 };
            void (*fn)(double *) = (void (*)(double *))code;
            fn(a);
            check(a[0] == 3.0 && a[1] == -4.0 && a[2] == 1.0 && a[3] == 15.5,
                  "ymm_map: 4 doubles *2+1");
            VirtualFree(code, 0, MEM_RELEASE);
        }
        x64_free(&buf);

        x64_init(&buf);
        build_ymm_f32_scale(&buf);
        code = exec_alloc(&buf);
        check(code != NULL, "ymm_f32_scale: code allocated");
        if (code) {
            float f[8] = { 1.0f, -2.5f, 0.0f, 7.25f, 0.5f, -1.0f, 3.0f, 10.0f };
            void (*fn)(float *) = (void (*)(float *))code;
            fn(f);
            check(f[0] == 3.0f && f[1] == -4.0f && f[2] == 1.0f && f[3] == 15.5f &&
                      f[4] == 2.0f && f[5] == -1.0f && f[6] == 7.0f && f[7] == 21.0f,
                  "ymm_f32_scale: 8 floats *2+1");
            VirtualFree(code, 0, MEM_RELEASE);
        }
        x64_free(&buf);

        x64_init(&buf);
        build_ymm_int_branch(&buf);
        code = exec_alloc(&buf);
        check(code != NULL, "ymm_int_branch: code allocated");
        if (code) {
            IntFn fn = (IntFn)code;
            check(fn(0, 0) == 9, "ymm_int_branch: blend+vcmpeqq sum == 9");
            VirtualFree(code, 0, MEM_RELEASE);
        }
        x64_free(&buf);
    }
#else
    x64_init(&buf);
    build_mul_add(&buf);
    check(buf.len > 0 && x64_resolve(&buf) == 0, "mul_add: code emitted");
    x64_free(&buf);
#endif
    (void)build_sum_to;
    (void)build_mul_add_double;
}

/* ---------- PE 写入器 ---------- */

static uint32_t rd_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static unsigned char *read_file(const char *path, size_t *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *data = (unsigned char *)malloc((size_t)size + 1);
    if (!data) { fclose(f); return NULL; }
    size_t got = fread(data, 1, (size_t)size, f);
    fclose(f);
    *size_out = got;
    return data;
}

static void test_pe_image(const char *exe_path) {
    printf("[pe]\n");
    size_t size = 0;
    unsigned char *data = read_file(exe_path, &size);
    check(data != NULL && size > 0x200, "pe: executable written");
    if (!data) return;
    check(data[0] == 'M' && data[1] == 'Z', "pe: MZ signature");
    uint32_t pe = rd_u32(data + 0x3C);
    check(pe + 24 + 96 <= size && memcmp(data + pe, "PE\0\0", 4) == 0, "pe: PE signature");
    if (pe + 24 + 96 > size) { free(data); return; }
    check(data[pe + 4] == 0x64 && data[pe + 5] == 0x86, "pe: machine == AMD64");
    uint32_t opt = pe + 24;
    check((rd_u32(data + opt) & 0xFFFF) == 0x20B, "pe: PE32+ optional header");
    uint32_t entry = rd_u32(data + opt + 16);
    uint32_t section_align = rd_u32(data + opt + 32);
    check(section_align == 0x200000u, "pe: section alignment is 2 MB (runtime image layout)");
    uint16_t nsections = (uint16_t)(data[pe + 6] | (data[pe + 7] << 8));
    uint32_t opt_size = (uint32_t)(data[pe + 20] | (data[pe + 21] << 8));
    const unsigned char *sections = data + opt + opt_size;
    check(nsections >= 7, "pe: sections include the embedded runtime image");
    /* entry point must lie inside some executable section */
    int entry_ok = 0;
    for (int i = 0; i < nsections; ++i) {
        const unsigned char *h = sections + (size_t)i * 40;
        uint32_t vsize = rd_u32(h + 8), rva = rd_u32(h + 12), chars = rd_u32(h + 36);
        if ((chars & 0x20000000u) && entry >= rva && entry < rva + vsize) entry_ok = 1;
    }
    check(entry_ok, "pe: entry point inside an executable section");
    check(rd_u32(data + opt + 24) == 0x40000000u && rd_u32(data + opt + 28) == 1,
          "pe: image base 0x140000000");
    check(data[opt + 68] == 3, "pe: console subsystem");
    /* Windows requires the section chain to be contiguous at SectionAlignment granularity */
    int contiguous = 1;
    for (int i = 1; i < nsections; ++i) {
        const unsigned char *prev = sections + (size_t)(i - 1) * 40;
        const unsigned char *cur = sections + (size_t)i * 40;
        uint32_t prev_rva = rd_u32(prev + 12), prev_vsize = rd_u32(prev + 8);
        uint32_t cur_rva = rd_u32(cur + 12);
        uint32_t expected = (prev_rva + (prev_vsize ? prev_vsize : 1) + section_align - 1) / section_align * section_align;
        if (cur_rva != expected) contiguous = 0;
    }
    check(contiguous, "pe: section RVAs are contiguous at SectionAlignment granularity");
    free(data);
}

/* ---------- AOT 编译 + 真实执行 ---------- */

static const char *AOT_SOURCE =
    "math_run 0 = ? -float64\n"
    "if up = (ok) goto (push ({i} = {(in = up)}))\n"
    "math_run 0 = ? -float64\n"
    "if up = (ok) goto (push ({s} = {(in = up)}))\n"
    "while ({i} < 100)\n"
    "{\n"
    "    math_run {s} + {i} = ? -float64\n"
    "    if up = (ok) goto (push ({s} = {(in = up)}))\n"
    "    math_run {i} + 1 = ? -float64\n"
    "    if up = (ok) goto (push ({i} = {(in = up)}))\n"
    "}\n"
    "print (<{s}>)\n"
    "print (<{i}>)\n";

static int aot_build(const char *source, const char *path, char **error_out) {
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag;
    memset(&diag, 0, sizeof(diag));
    if (cosmic_compile_source(source, "test_x64.cos", &bytes, &len, &diag) != 0) {
        if (error_out) *error_out = diag.message ? diag.message : xstrdup("frontend failed");
        front_diag_free(&diag);
        return -1;
    }
    front_diag_free(&diag);
    AotError error;
    memset(&error, 0, sizeof(error));
    int rc = x64_aot_compile(bytes, len, path, &error);
    free(bytes);
    if (rc != 0) {
        if (error_out) *error_out = error.message ? error.message : xstrdup("aot failed");
        error.message = NULL;
        aot_error_free(&error);
        return -1;
    }
    aot_error_free(&error);
    return 0;
}

static void test_aot(void) {
    printf("[aot]\n");
#ifndef _WIN32
    /* the x64 AOT backend embeds the win-x64 cosmicrt image: it only exists on Windows */
    printf("  skip aot: the x64 AOT backend is win-x64 only\n");
    return;
#else
    const char *path = "test_x64_aot.exe";
    char *error = NULL;
    check(aot_build(AOT_SOURCE, path, &error) == 0, "aot: float64 program compiled");
    if (error) { printf("  (%s)\n", error); free(error); error = NULL; }
    test_pe_image(path);

    char command[256];
    snprintf(command, sizeof(command), "\"%s\"", path);
    FILE *pipe = _popen(command, "r");
    check(pipe != NULL, "aot: executable runs");
    if (pipe) {
        char buffer[256] = {0};
        size_t got = fread(buffer, 1, sizeof(buffer) - 1, pipe);
        buffer[got] = '\0';
        _pclose(pipe);
        check(strcmp(buffer, "4950\n100\n") == 0, "aot: prints the same 4950 / 100 as the VM");
        if (strcmp(buffer, "4950\n100\n") != 0) printf("  got %s\n", buffer);
    }
    remove(path);

    /* 全语法：文本/数组/记录等走运行时兜底，同样的源也能编译运行 */
    char *error2 = NULL;
    check(aot_build("print (<{\"hi\"}>)\n", "test_x64_text.exe", &error2) == 0,
          "aot: text program compiled (full syntax)");
    if (error2) { printf("  (%s)\n", error2); free(error2); error2 = NULL; }
    pipe = _popen("\"test_x64_text.exe\"", "r");
    if (pipe) {
        char buffer[64] = {0};
        size_t got = fread(buffer, 1, sizeof(buffer) - 1, pipe);
        buffer[got] = '\0';
        _pclose(pipe);
        check(strcmp(buffer, "hi\n") == 0, "aot: text program prints hi");
    } else {
        check(0, "aot: text program runs");
    }
    remove("test_x64_text.exe");

    /* 损坏的字节码仍然必须报错，而不是写出坏 exe */
    unsigned char garbage[64];
    memset(garbage, 0xAB, sizeof(garbage));
    AotError bad_error;
    memset(&bad_error, 0, sizeof(bad_error));
    check(x64_aot_compile(garbage, sizeof(garbage), "test_x64_bad.exe", &bad_error) != 0,
          "aot: corrupt bytecode rejected");
    check(bad_error.message != NULL, "aot: rejection carries a message");
    aot_error_free(&bad_error);
    remove("test_x64_bad.exe");
#endif
}

int main(void) {
    test_emitter();
    test_aot();
    if (failures) {
        printf("test_x64: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_x64: all checks passed\n");
    return 0;
}
