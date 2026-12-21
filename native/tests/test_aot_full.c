/* v12 Tabby Cat: AOT 后端的全语法对拍测试。
 *
 * 对 examples/ 里每个可无头运行的示例：先在前端编成 CBC1，再
 *   (1) 在当前进程里用解释器跑（把 vm->out 重定向到临时文件）；
 *   (2) 用 x64_aot_compile 生成 win-x64 exe 并真实执行；
 * 两者的 stdout 与退出码必须逐字节一致。 */
#include "cb.h"
#include "front.h"
#include "vm.h"
#include "x64_codegen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#else
#include <unistd.h>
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

static const char *const EXAMPLES[] = {
    "advanced_math", "aes128", "atom_chain", "atom_counter", "basel", "bitops",
    "bubble_sort", "caesar", "euler_identity", "fibonacci", "full_syntax",
    "linear_algebra", "machin", "miller_rabin", "nbody", "numerical",
    "pi_leibniz", "pi_machin", "scientific_tape", "sha256", "sort4",
    "unicode_conversion", "v10_omega", "v7_features", "v9_delta", "vigenere",
    NULL,
};

/* 去掉回车，统一换行比较（Windows 文本模式会多出 \r） */
static char *normalize_newlines(const char *data, size_t len) {
    char *out = (char *)xmalloc(len + 1);
    size_t n = 0;
    for (size_t i = 0; i < len; ++i) {
        if (data[i] == '\r') continue;
        out[n++] = data[i];
    }
    out[n] = '\0';
    return out;
}

typedef struct {
    char *output;
    int exit_code;
    int ok;
} RunResult;

static void run_result_free(RunResult *r) {
    free(r->output);
    r->output = NULL;
}

/* 在当前进程里用解释器跑字节码 */
static RunResult run_vm(const unsigned char *cbc, size_t len) {
    RunResult r;
    memset(&r, 0, sizeof(r));
    char *err = NULL;
    Vm *vm = vm_load(cbc, len, &err);
    if (!vm) {
        free(err);
        return r;
    }
    FILE *sink = tmpfile();
    if (!sink) {
        vm_free(vm);
        return r;
    }
    vm->out = sink;
    vm->errout = sink;
    int exit_code = 0;
    int rc = vm_run(vm, &exit_code, &err);
    free(err);
    long size = ftell(sink);
    if (size < 0) size = 0;
    fseek(sink, 0, SEEK_SET);
    char *buffer = (char *)xmalloc((size_t)size + 1);
    size_t got = fread(buffer, 1, (size_t)size, sink);
    buffer[got] = '\0';
    fclose(sink);
    r.output = normalize_newlines(buffer, got);
    free(buffer);
    r.exit_code = rc == 0 ? exit_code : 1;
    r.ok = rc == 0;
    vm_free(vm);
    return r;
}

#ifdef _WIN32
/* 生成 AOT exe 并真实执行 */
static RunResult run_aot(const unsigned char *cbc, size_t len, const char *path) {
    RunResult r;
    memset(&r, 0, sizeof(r));
    AotError error;
    memset(&error, 0, sizeof(error));
    if (x64_aot_compile(cbc, len, path, &error) != 0) {
        printf("    aot compile error: %s\n", error.message ? error.message : "(none)");
        aot_error_free(&error);
        return r;
    }
    aot_error_free(&error);
    char command[512];
    snprintf(command, sizeof(command), "\"%s\" 2>&1", path);
    FILE *pipe = _popen(command, "r");
    if (!pipe) return r;
    StrBuf sb;
    sb_init(&sb);
    char chunk[4096];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), pipe)) > 0) sb_add(&sb, chunk, got);
    int exit_code = _pclose(pipe);
    r.output = normalize_newlines(sb.data ? sb.data : "", sb.len);
    sb_free(&sb);
    r.exit_code = exit_code;
    r.ok = 1;
    return r;
}
#endif

static int compare_case(const char *name) {
    char source_path[512];
    snprintf(source_path, sizeof(source_path), "examples/%s.cos", name);
    unsigned char *cbc = NULL;
    size_t cbc_len = 0;
    FrontDiag diag;
    memset(&diag, 0, sizeof(diag));
    if (cosmic_compile_path(source_path, &cbc, &cbc_len, &diag) != 0) {
        printf("  FAIL %-22s (frontend: %s)\n", name, diag.message ? diag.message : "error");
        front_diag_free(&diag);
        failures++;
        return -1;
    }
    front_diag_free(&diag);

    RunResult vm = run_vm(cbc, cbc_len);
#ifdef _WIN32
    RunResult aot = run_aot(cbc, cbc_len, "test_aot_full_tmp.exe");
    remove("test_aot_full_tmp.exe");
    int match = vm.ok && aot.ok && vm.exit_code == aot.exit_code &&
                vm.output && aot.output && strcmp(vm.output, aot.output) == 0;
    if (match) {
        printf("  ok   %-22s (%d lines)\n", name, (int)(strchr(vm.output, '\n') ? 1 : 0));
    } else {
        printf("  FAIL %s\n", name);
        printf("    vm  rc=%d out=%.300s\n", vm.exit_code, vm.output ? vm.output : "(null)");
        printf("    aot rc=%d out=%.300s\n", aot.exit_code, aot.output ? aot.output : "(null)");
        failures++;
    }
    run_result_free(&aot);
#else
    (void)vm;
    printf("  skip %s (x64 AOT only runs on win-x64)\n", name);
#endif
    run_result_free(&vm);
    free(cbc);
    return 0;
}

int main(void) {
    /* 示例里的相对路径（build/xxx.txt 等）是按仓库根目录写的；ctest 的工作目录是 native/build */
#ifdef _WIN32
    _chdir("..\\..");
#else
    (void)chdir("../..");
#endif
    printf("[aot full syntax sweep]\n");
    for (int i = 0; EXAMPLES[i]; ++i) compare_case(EXAMPLES[i]);
    if (failures) {
        printf("test_aot_full: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_aot_full: all checks passed\n");
    return 0;
}

