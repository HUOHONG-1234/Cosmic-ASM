/* End-to-end checks for the v11 frontend + CBС1 VM. */
#include "front.h"
#include "vm.h"

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static int run_source(const char *src, char *out, size_t outsz, char *err, size_t errsz, int *rc_out) {
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    if (out) out[0] = 0;
    if (err) err[0] = 0;
    if (cosmic_compile_source(src, "<test>", &bytes, &len, &diag) != 0) {
        if (err) snprintf(err, errsz, "line %d: %s", diag.line, diag.message ? diag.message : "compile error");
        front_diag_free(&diag);
        return -1;
    }
    char *load_err = NULL;
    Vm *vm = vm_load(bytes, len, &load_err);
    if (!vm) {
        if (err) snprintf(err, errsz, "%s", load_err ? load_err : "load failed");
        free(load_err);
        free(bytes);
        front_diag_free(&diag);
        return -1;
    }
    FILE *sink = tmpfile();
    vm->out = sink;
    vm->errout = sink;
    vm->allow_external_commands = 0;
    vm->no_input = 1;
    char *run_err = NULL;
    int exit_code = 0;
    int result = vm_run(vm, &exit_code, &run_err);
    if (run_err) {
        if (err) snprintf(err, errsz, "%s", run_err);
        free(run_err);
    }
    if (out && sink) {
        rewind(sink);
        size_t n = fread(out, 1, outsz - 1, sink);
        out[n] = 0;
    }
    if (sink) fclose(sink);
    if (rc_out) *rc_out = exit_code;
    vm_free(vm);
    free(bytes);
    front_diag_free(&diag);
    return result;
}

static void expect_output(const char *src, const char *want) {
    char out[4096], err[1024];
    int rc = 0;
    int r = run_source(src, out, sizeof(out), err, sizeof(err), &rc);
    if (r != 0) {
        fprintf(stderr, "FAIL run_source: %s\n", err);
        failures++;
        return;
    }
    if (strcmp(out, want) != 0) {
        fprintf(stderr, "FAIL output mismatch\n  want: %s\n  got : %s\n", want, out);
        failures++;
    }
}

static void expect_error(const char *src, const char *needle) {
    char out[1024], err[1024];
    int rc = 0;
    int r = run_source(src, out, sizeof(out), err, sizeof(err), &rc);
    if (r == 0) {
        fprintf(stderr, "FAIL expected error containing '%s' but program succeeded\n", needle);
        failures++;
        return;
    }
    if (!strstr(err, needle)) {
        fprintf(stderr, "FAIL error mismatch: want substring '%s', got '%s'\n", needle, err);
        failures++;
    }
}

static void test_arithmetic_and_print(void) {
    expect_output(
        "math_run 6 * 7 = ?\n"
        "if up = (ok) goto (push ({r} = {(in = up}))\n"
        "print (<{\"r=\"} (and) {r}>)\n",
        "r=42\n");
}

static void test_uint32_wrap_per_operator(void) {
    expect_output(
        "#%math = uint32\n"
        "math_run 4294967295 + 2 = ?\n"
        "if up = (ok) goto (push ({w} = {(in = up}))\n"
        "print (<{w}>)\n"
        "math_run (1 << 31) >> 1 = ?\n"
        "if up = (ok) goto (push ({s} = {(in = up}))\n"
        "print (<{s}>)\n",
        "1\n1073741824\n");
}

static void test_precision_roundtrip(void) {
    /* Python formats each math_run result with #%precision and re-parses it */
    expect_output(
        "#%precision = 5\n"
        "math_run 1 / 3 = ?\n"
        "if up = (ok) goto (push ({a} = {(in = up}))\n"
        "print (<{a}>)\n"
        "math_run {a} * 3 = ?\n"
        "if up = (ok) goto (push ({b} = {(in = up}))\n"
        "print (<{b}>)\n",
        "0.33333\n0.99999\n");
}

static void test_functions_and_recursion(void) {
    expect_output(
        "function fact(n)\n"
        "{\n"
        "    if (n <= 1)\n"
        "    {\n"
        "        return 1\n"
        "    }\n"
        "    return n * fact(n - 1)\n"
        "}\n"
        "math_run fact(10) = ?\n"
        "if up = (ok) goto (push ({f} = {(in = up}))\n"
        "print (<{f}>)\n",
        "3628800\n");
}

static void test_records_and_operators(void) {
    expect_output(
        "record Point { x, y }\n"
        "operator + Point = { left.x + right.x, left.y + right.y }\n"
        "function demo()\n"
        "{\n"
        "    let a = Point(1, 2)\n"
        "    let b = Point(3, 4)\n"
        "    let c = a + b\n"
        "    return c.x * 10 + c.y\n"
        "}\n"
        "math_run demo() = ?\n"
        "if up = (ok) goto (push ({v} = {(in = up}))\n"
        "print (<{v}>)\n",
        "46\n");
}

static void test_complex_result_formatting(void) {
    expect_output(
        "math_run complex(1, 2) * complex(3, 4) = ? -complex\n"
        "if up = (ok) goto (push ({z} = {(in = up}))\n"
        "print (<{z}>)\n",
        "-5+10i\n");
}

static void test_try_catch(void) {
    expect_output(
        "try\n"
        "{\n"
        "    math_run 1 / 0 = ?\n"
        "}\n"
        "catch\n"
        "{\n"
        "    push ({caught} = {\"ok\"})\n"
        "}\n"
        "print (<{caught}>)\n",
        "ok\n");
}

static void test_try_finally_runs_on_success(void) {
    expect_output(
        "try\n"
        "{\n"
        "    push ({stage} = {\"try\"})\n"
        "}\n"
        "catch\n"
        "{\n"
        "    push ({stage} = {\"catch\"})\n"
        "}\n"
        "finally\n"
        "{\n"
        "    push ({cleanup} = {\"done\"})\n"
        "}\n"
        "print (<{stage} (and) {\" finally=\"} (and) {cleanup}>)\n",
        "try finally=done\n");
}

static void test_block_and_dog(void) {
    expect_output(
        "#atom\n"
        "call = (atom)\n"
        "push ({counter} = {\"0\"})\n"
        "father = up\n"
        "start(normal) = {worker}\n"
        "{\n"
        "    math_run {counter} + 1 = ? -int64\n"
        "    if up = (ok) goto (push ({counter} = {(in = up}))\n"
        "}\n"
        "proton {chain} = {worker} -> {worker}\n"
        "nuclear_reactor {main} = {chain}\n"
        "dog(worker) = (pass : ok) (error : error)\n"
        "print (<{counter}>)\n",
        "2\n");
}

static void test_errors(void) {
    expect_error("math_run 1 / 0 = ?\n", "division by zero");
    expect_error("#%target = android-arm64\n", "Windows x64 / Linux x64");
    expect_error("#%asm\n", "inline assembly");
}

/* v12.1: bytecode compiled here is portable, and a host-stamped mismatching
 * header is still refused. */
static void test_portable_target(void) {
    const char *src = "print ({\"hi\"})\n";
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    CHECK(cosmic_compile_source(src, "<test>", &bytes, &len, &diag) == 0);
    if (!bytes) return;
    CHECK(bytes[12] == TARGET_PORTABLE);

    uint8_t host =
#ifdef _WIN32
        TARGET_WIN64;
#else
        TARGET_LINUX64;
#endif
    uint8_t other = host == TARGET_WIN64 ? TARGET_LINUX64 : TARGET_WIN64;

    /* the host platform's own header is accepted as well */
    bytes[12] = host;
    cbc_put_u32(bytes + 60, 0);
    cbc_put_u32(bytes + 60, crc32_compute(bytes, len));
    char *err = NULL;
    Vm *vm = vm_load(bytes, len, &err);
    CHECK(vm != NULL);
    free(err);
    if (vm) vm_free(vm);

    /* a header stamped for the other platform is still rejected */
    bytes[12] = other;
    cbc_put_u32(bytes + 60, 0);
    cbc_put_u32(bytes + 60, crc32_compute(bytes, len));
    err = NULL;
    vm = vm_load(bytes, len, &err);
    CHECK(vm == NULL);
    CHECK(err && strstr(err, "different platform target"));
    free(err);

    /* unknown target ids are rejected too */
    bytes[12] = 99;
    cbc_put_u32(bytes + 60, 0);
    cbc_put_u32(bytes + 60, crc32_compute(bytes, len));
    err = NULL;
    vm = vm_load(bytes, len, &err);
    CHECK(vm == NULL);
    CHECK(err && strstr(err, "different platform target"));
    free(err);

    free(bytes);
    front_diag_free(&diag);

    /* the host-target policy still stamps the host platform */
    cosmic_compile_set_host_target(1);
    unsigned char *host_bytes = NULL;
    len = 0;
    CHECK(cosmic_compile_source(src, "<test>", &host_bytes, &len, &diag) == 0);
    if (host_bytes) {
        CHECK(host_bytes[12] == host);
        free(host_bytes);
    }
    cosmic_compile_set_host_target(0);
    front_diag_free(&diag);
}

/* v12.2: the builtins the self-hosted compiler needs (program arguments, binary
 * file IO, growable bytes buffers, f64 bit patterns). */
static void test_self_hosting_builtins(void) {
    static const char *src =
        "#%math = int64\n"
        "function gtest()\n"
        "{\n"
        "    let b = bytes_alloc(0)\n"
        "    let i = 0\n"
        "    while (i < 1000)\n"
        "    {\n"
        "        let r = bytes_append(b, i & 255)\n"
        "        let a = bytes_set(b, i, i & 255)\n"
        "        set i = i + 1\n"
        "    }\n"
        "    return bytes_len(b) + bytes_get(b, 999) * 10000\n"
        "}\n"
        "math_run gtest() = ? -int64\n"
        "if up = (ok) goto (push ({grown} = {(in = up}))\n"
        "print (<{grown}>)\n"
        "math_run sha256_hex(\"abc\") = ?\n"
        "if up = (ok) goto (push ({digest} = {(in = up}))\n"
        "print (<{digest}>)\n"
        "math_run args_count() = ? -int64\n"
        "if up = (ok) goto (push ({n} = {(in = up}))\n"
        "print (<{n}>)\n"
        "math_run args_at(0) = ?\n"
        "if up = (ok) goto (push ({a} = {(in = up}))\n"
        "print (<{a}>)\n"
        "math_run f64_bits(1.5) = ? -int64\n"
        "if up = (ok) goto (push ({bits} = {(in = up}))\n"
        "print (<{bits}>)\n"
        "math_run bits_f64({bits}) = ? -float64\n"
        "if up = (ok) goto (push ({back} = {(in = up}))\n"
        "print (<{back}>)\n"
        "math_run write_bytes(\"test_vm_tmp.bin\", bytes_alloc(3)) = ? -int64\n"
        "if up = (ok) goto (push ({w} = {(in = up}))\n"
        "print (<{w}>)\n"
        "math_run bytes_len(read_bytes(\"test_vm_tmp.bin\")) = ? -int64\n"
        "if up = (ok) goto (push ({r} = {(in = up}))\n"
        "print (<{r}>)\n";
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    CHECK(cosmic_compile_source(src, "<test>", &bytes, &len, &diag) == 0);
    if (!bytes) { front_diag_free(&diag); return; }
    char *load_err = NULL;
    Vm *vm = vm_load(bytes, len, &load_err);
    CHECK(vm != NULL);
    if (vm) {
        const char *argv[] = { "first" };
        vm->prog_argc = 1;
        vm->prog_argv = argv;
        vm->allow_external_commands = 0;
        vm->no_input = 1;
        FILE *sink = tmpfile();
        vm->out = sink;
        vm->errout = sink;
        char *run_err = NULL;
        int exit_code = 0;
        CHECK(vm_run(vm, &exit_code, &run_err) == 0);
        if (run_err) { fprintf(stderr, "FAIL run: %s\n", run_err); failures++; free(run_err); }
        char out[512] = {0};
        if (sink) {
            rewind(sink);
            size_t n = fread(out, 1, sizeof(out) - 1, sink);
            out[n] = 0;
            fclose(sink);
        }
        const char *want =
            "2311000\n"
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
            "1\nfirst\n4609434218613702656\n1.5\n3\n3\n";
        if (strcmp(out, want) != 0) {
            fprintf(stderr, "FAIL self-hosting builtins\n  want: %s\n  got : %s\n", want, out);
            failures++;
        }
        vm_free(vm);
    }
    free(load_err);
    free(bytes);
    front_diag_free(&diag);
    remove("test_vm_tmp.bin");
}

int main(void) {
    test_arithmetic_and_print();
    test_uint32_wrap_per_operator();
    test_precision_roundtrip();
    test_functions_and_recursion();
    test_records_and_operators();
    test_complex_result_formatting();
    test_try_catch();
    test_try_finally_runs_on_success();
    test_block_and_dog();
    test_errors();
    test_portable_target();
    test_self_hosting_builtins();
    if (failures == 0) printf("test_vm: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
