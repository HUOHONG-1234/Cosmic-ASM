/* v14: stage0 bytecode optimiser (native/front/opt.c) end-to-end checks. */
#include "front.h"
#include "vm.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

/* Compile at `opt`, run on the VM, capture stdout + exit code + runtime error status. */
static int compile_and_run(const char *src, int opt, char *out, size_t outsz, int *exit_code,
                           int *runtime_error, unsigned char **bytes_out, size_t *len_out) {
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    if (out && outsz) out[0] = 0;
    if (bytes_out) *bytes_out = NULL;
    if (len_out) *len_out = 0;
    cosmic_compile_set_opt_level(opt);
    if (cosmic_compile_source(src, "<test>", &bytes, &len, &diag) != 0) {
        fprintf(stderr, "compile error at line %d: %s\n", diag.line, diag.message ? diag.message : "?");
        front_diag_free(&diag);
        return -1;
    }
    front_diag_free(&diag);
    if (bytes_out) *bytes_out = bytes;
    if (len_out) *len_out = len;
    char *load_err = NULL;
    Vm *vm = vm_load(bytes, len, &load_err);
    if (!vm) {
        fprintf(stderr, "load failed: %s\n", load_err ? load_err : "?");
        free(load_err);
        return -1;
    }
    FILE *sink = tmpfile();
    vm->out = sink;
    vm->errout = sink;
    vm->allow_external_commands = 0;
    vm->no_input = 1;
    char *run_err = NULL;
    int ec = 0;
    int rc = vm_run(vm, &ec, &run_err);
    if (runtime_error) *runtime_error = (rc != 0);
    if (exit_code) *exit_code = ec;
    if (out && outsz && sink) {
        rewind(sink);
        size_t n = fread(out, 1, outsz - 1, sink);
        out[n] = 0;
    }
    if (sink) fclose(sink);
    if (run_err) free(run_err);
    vm_free(vm);
    if (!bytes_out) free(bytes);
    return 0;
}

static void expect_opt(const char *src, const char *want, int exit_code) {
    int levels[3] = { 0, 1, 2 };
    for (int k = 0; k < 3; k++) {
        char out[2048];
        int ec = -1, rerr = 0;
        int rc = compile_and_run(src, levels[k], out, sizeof(out), &ec, &rerr, NULL, NULL);
        if (rc != 0) { failures++; continue; }
        if (rerr || ec != exit_code || strcmp(out, want) != 0) {
            fprintf(stderr, "FAIL -O%d: got rc=%d err=%d exit=%d out=[%s], want exit=%d out=[%s]\n",
                    levels[k], rc, rerr, ec, out, exit_code, want);
            failures++;
        }
    }
}

/* Returns 1 when the bytecode contains `needle` as a byte at an instruction boundary. */
static int count_opcode(const unsigned char *bytes, size_t len, int op) {
    static const unsigned char oplen[93] = {
        1,9,5,5,5,1,1,1,1,5,5,5,5,5,5,5,1,5,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1,1,1,9,5,5,5,1,1,1,2,1,9,5,5,5,5,5,5,13,6,9,5,9,10,
        5,5,5,5,6,5,5,2,9,1,9,9,9,6,5,14,17,1,5,5,2,9,5,5,9,9,1,1,1
    };
    if (len < CBC_HEADER_SIZE) return 0;
    uint32_t code_off = cbc_get_u32(bytes + 52);
    uint32_t code_count = cbc_get_u32(bytes + 24);
    if ((size_t)code_off + code_count > len) return 0;
    size_t p = code_off, end = (size_t)code_off + code_count;
    int n = 0;
    while (p < end) {
        int o = bytes[p];
        if (o > 92) break;
        if (o == op) n++;
        p += oplen[o];
    }
    return n;
}

int main(void) {
    /* baseline: -O0 is the default behaviour and results agree across levels */
    expect_opt("print(2 + 3 * 4)\n", "14\n", 0);
    expect_opt("#%math = int64\nprint(-7 // 2)\nprint(-7 % 2)\nprint(7 // -2)\nprint(7 % -2)\n", "-4\n1\n-4\n-1\n", 0);
    expect_opt("#%math = uint32\nmath_run 0 - 1 = ? -uint32\nif up = (ok) goto (push ({w} = {(in = up)}))\nprint (<{w}>)\nmath_run (0 - 1) >> 1 = ? -uint32\nif up = (ok) goto (push ({s} = {(in = up)}))\nprint (<{s}>)\n", "4294967295\n2147483647\n", 0);
    expect_opt("#%math = int64\nprint(~5)\nprint(2 ** 10)\nprint(-(3 + 4))\nprint(not 0)\nprint(not 7)\n", "-6\n1024\n-7\n1\n0\n", 0);
    expect_opt("#%math = float64\nprint(7 / 2)\nprint(1 / 4)\n", "3.5\n0.25\n", 0);
    expect_opt("print(<{\"a\"} (and) {\"b\"} (and) {\"c\"}>)\n", "abc\n", 0);
    expect_opt("#%math = int64\nif (1 + 1 == 2)\n{\nprint(\"yes\")\n}\n", "yes\n", 0);

    /* B1: in-place branch rewrites must be visible to later passes */
    expect_opt("function f()\n{\n    if (1)\n    {\n    }\n    else\n    {\n        return 99\n    }\n    return 42\n}\nmath_run f() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n", "42\n", 0);
    /* B2: bitwise ops outside integer math modes keep their runtime error */
    {
        char out[256]; int ec = 0, rerr = 0;
        compile_and_run("print(5 & 3)\n", 2, out, sizeof(out), &ec, &rerr, NULL, NULL);
        CHECK(rerr == 1);
        rerr = 0; ec = 0;
        compile_and_run("print(5 << 2)\n", 2, out, sizeof(out), &ec, &rerr, NULL, NULL);
        CHECK(rerr == 1);
    }
    expect_opt("#%math = int64\nmath_run 10 / 2 & 3 = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n", "1\n", 0);

    /* M1: local constant propagation + strength reduction + peephole + unreachable blocks */
    expect_opt("function f()\n{\n    let a = 5\n    let b = 7\n    return a + b\n}\nmath_run f() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n", "12\n", 0);
    expect_opt("print(crc32(\"123456789\"))\nprint(base64_encode(\"hi\"))\n", "3421780262\naGk=\n", 0);
    expect_opt("var G = args_count()\nfunction f()\n{\n    let x = (G == G)\n    return x + 0\n}\nmath_run f() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n", "1\n", 0);
    {
        unsigned char *m0 = NULL, *m2 = NULL; size_t lm0 = 0, lm2 = 0;
        const char *src = "function f()\n{\n    let a = 5\n    let b = 7\n    return a + b\n}\nmath_run f() = ? -int64\nif up = (ok) goto (push ({r} = {(in = up)}))\nprint (<{r}>)\n";
        compile_and_run(src, 0, NULL, 0, NULL, NULL, &m0, &lm0);
        compile_and_run(src, 2, NULL, 0, NULL, NULL, &m2, &lm2);
        CHECK(m0 && m2 && lm2 < lm0);
        CHECK(count_opcode(m0, lm0, 9) >= 1);
        CHECK(count_opcode(m2, lm2, 9) == 0);
        CHECK(count_opcode(m0, lm0, 18) >= 1);
        CHECK(count_opcode(m2, lm2, 18) == 0);
        free(m0); free(m2);
    }
    {
        unsigned char *b0 = NULL, *b2 = NULL; size_t lb0 = 0, lb2 = 0;
        const char *src = "print(crc32(\"123456789\"))\nprint(hex_encode(\"abc\"))\nprint(sha256_hex(\"abc\"))\n";
        compile_and_run(src, 0, NULL, 0, NULL, NULL, &b0, &lb0);
        compile_and_run(src, 2, NULL, 0, NULL, NULL, &b2, &lb2);
        CHECK(b0 && b2);
        CHECK(count_opcode(b2, lb2, 41) == 0);
        free(b0); free(b2);
    }

    /* -O2 shrinks folded constant expressions */
    unsigned char *b0 = NULL, *b2 = NULL;
    size_t l0 = 0, l2 = 0;
    compile_and_run("print(2 + 3 * 4)\n", 0, NULL, 0, NULL, NULL, &b0, &l0);
    compile_and_run("print(2 + 3 * 4)\n", 2, NULL, 0, NULL, NULL, &b2, &l2);
    CHECK(b0 && b2 && l2 < l0);
    CHECK(count_opcode(b2, l2, 18) == 0 && count_opcode(b2, l2, 20) == 0);
    CHECK(count_opcode(b0, l0, 20) >= 1);
    free(b0); free(b2);

    /* DIV folding must produce an F64 constant, not an integer */
    b0 = b2 = NULL;
    compile_and_run("#%math = float64\nprint(1 / 4)\n", 0, NULL, 0, NULL, NULL, &b0, &l0);
    compile_and_run("#%math = float64\nprint(1 / 4)\n", 2, NULL, 0, NULL, NULL, &b2, &l2);
    CHECK(b0 && b2 && l2 < l0);
    CHECK(count_opcode(b2, l2, 21) == 0);
    free(b0); free(b2);

    /* errors must survive optimisation: division by zero / invalid shift still fault */
    {
        char out[256]; int ec = 0, rerr = 0;
        compile_and_run("#%math = int64\nmath_run 1 // 0 = ? -int64\n", 2, out, sizeof(out), &ec, &rerr, NULL, NULL);
        CHECK(rerr == 1);
        rerr = 0; ec = 0;
        compile_and_run("#%math = int64\nmath_run 1 << 64 = ? -int64\n", 2, out, sizeof(out), &ec, &rerr, NULL, NULL);
        CHECK(rerr == 1);
    }

    /* #%no-precompute-next keeps the next statement's computation at -O2 */
    {
        unsigned char *p0 = NULL, *p2 = NULL, *pn = NULL;
        size_t lp0 = 0, lp2 = 0, lpn = 0;
        const char *plain = "print(2 + 3)\n";
        const char *frozen = "#%no-precompute-next\nprint(2 + 3)\n";
        compile_and_run(plain, 2, NULL, 0, NULL, NULL, &p2, &lp2);
        compile_and_run(frozen, 2, NULL, 0, NULL, NULL, &pn, &lpn);
        compile_and_run(plain, 0, NULL, 0, NULL, NULL, &p0, &lp0);
        CHECK(p2 && pn && p0);
        CHECK(count_opcode(p2, lp2, 18) == 0);
        CHECK(count_opcode(pn, lpn, 18) == 1);
        CHECK(lpn == lp0);
        free(p0); free(p2); free(pn);
        expect_opt(frozen, "5\n", 0);
    }

    /* #%no-precompute <var>: lines mentioning the variable are frozen */
    {
        unsigned char *p2 = NULL, *pn = NULL;
        size_t lp2 = 0, lpn = 0;
        const char *plain = "#%math = int64\nvar x = {\"0\"}\nmath_run {x} + (2 + 3) = ? -int64\nif up = (ok) goto (push ({y} = {(in = up)}))\nprint (<{y}>)\n";
        const char *frozen = "#%no-precompute x\n#%math = int64\nvar x = {\"0\"}\nmath_run {x} + (2 + 3) = ? -int64\nif up = (ok) goto (push ({y} = {(in = up)}))\nprint (<{y}>)\n";
        compile_and_run(plain, 2, NULL, 0, NULL, NULL, &p2, &lp2);
        compile_and_run(frozen, 2, NULL, 0, NULL, NULL, &pn, &lpn);
        CHECK(p2 && pn);
        CHECK(count_opcode(p2, lp2, 18) == 1); /* only the outer x + 5 survives */
        CHECK(count_opcode(pn, lpn, 18) == 2); /* frozen line keeps 2 + 3 */
        free(p2); free(pn);
        expect_opt(frozen, "5\n", 0);
    }

    /* the directive itself emits no bytecode at -O0 */
    {
        unsigned char *b = NULL; size_t l = 0;
        size_t l_plain = 0;
        compile_and_run("print(1)\n", 0, NULL, 0, NULL, NULL, &b, &l_plain);
        free(b); b = NULL;
        compile_and_run("#%no-precompute-next\nprint(1)\n", 0, NULL, 0, NULL, NULL, &b, &l);
        CHECK(b && l == l_plain);
        free(b);
    }

    cosmic_compile_set_opt_level(0);
    if (failures) {
        fprintf(stderr, "test_opt: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_opt: all checks passed\n");
    return 0;
}
