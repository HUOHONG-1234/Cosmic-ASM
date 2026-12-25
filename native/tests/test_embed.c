/* v12.1: tests for the embeddable VM public API (include/cosmic/vm.h).
 *
 * Only the public header is used for the VM; the front-end is linked so the
 * test can compile small `.cos` snippets to bytecode in memory.
 */
#include "cosmic/vm.h"
#include "front.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static unsigned char *compile_src(const char *src, size_t *len_out) {
    FrontDiag diag = { 0, NULL, NULL };
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (cosmic_compile_source(src, "<embed>", &bytes, &len, &diag) != 0) {
        fprintf(stderr, "FAIL compile: line %d: %s\n", diag.line, diag.message ? diag.message : "error");
        failures++;
        front_diag_free(&diag);
        return NULL;
    }
    front_diag_free(&diag);
    *len_out = len;
    return bytes;
}

/* ---------- capture helpers ---------- */

typedef struct Cap {
    char buf[8192];
    size_t len;
} Cap;

static void cap_write(void *ud, const char *bytes, size_t len) {
    Cap *c = (Cap *)ud;
    if (c->len + len < sizeof(c->buf)) {
        memcpy(c->buf + c->len, bytes, len);
        c->len += len;
    }
    c->buf[c->len] = 0;
}

static const char *g_input_line;
static int hook_read_line(void *ud, char *buf, size_t cap) {
    (void)ud;
    if (!g_input_line) return 0;
    snprintf(buf, cap, "%s", g_input_line);
    g_input_line = NULL;
    return 1;
}

static char g_exec_out[256];
static int g_exec_calls;
static int hook_exec(void *ud, const char *cmd, char *out, size_t cap, size_t *out_len) {
    (void)ud;
    g_exec_calls++;
    snprintf(g_exec_out, sizeof(g_exec_out), "ran:%s", cmd);
    size_t n = strlen(g_exec_out);
    if (n >= cap) n = cap - 1;
    memcpy(out, g_exec_out, n);
    out[n] = 0;
    *out_len = n;
    return 0;
}

/* ---------- tests ---------- */

static void test_run_with_output_hook(void) {
    size_t len = 0;
    unsigned char *bc = compile_src("push ({x} = {\"1\"})\nprint (<{x}>)\n", &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    CosmicHooks hooks = { cap, cap_write, NULL, NULL };
    CHECK(cosmic_vm_set_hooks(vm, &hooks) == COSMIC_OK);
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    int exit_code = -1;
    CHECK(cosmic_vm_run(vm, &exit_code) == COSMIC_OK);
    CHECK(strcmp(cap->buf, "1\n") == 0);
    CHECK(exit_code == 0);
    CHECK(cosmic_vm_last_error(vm) == NULL);
    cosmic_vm_free(vm);
    free(cap);
    free(bc);
}

static void test_exit_code_passthrough(void) {
    size_t len = 0;
    unsigned char *bc = compile_src("print (<{\"bye\"}>)\nexit(7)\n", &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    CosmicHooks hooks = { cap, cap_write, NULL, NULL };
    cosmic_vm_set_hooks(vm, &hooks);
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    int exit_code = -1;
    CHECK(cosmic_vm_run(vm, &exit_code) == COSMIC_OK);
    CHECK(exit_code == 7);
    CHECK(cosmic_vm_exit_code(vm) == 7);
    cosmic_vm_free(vm);
    free(cap);
    free(bc);
}

static void test_call_functions_with_values(void) {
    static const char *src =
        "record Pair { a, b }\n"
        "function add(x, y)\n"
        "{\n"
        "    return x + y\n"
        "}\n"
        "function shout(name)\n"
        "{\n"
        "    return text_concat(\"hi \", name)\n"
        "}\n"
        "function nums()\n"
        "{\n"
        "    return [1, 2, 3]\n"
        "}\n"
        "function mkpair()\n"
        "{\n"
        "    let p = Pair(7, 8)\n"
        "    return p\n"
        "}\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_has_function(vm, "add"));
    CHECK(!cosmic_vm_has_function(vm, "nope"));
    CHECK(cosmic_vm_function_arity(vm, "add") == 2);
    CHECK(cosmic_vm_function_arity(vm, "nope") == -1);

    /* ints in, int out, no stack anywhere */
    CosmicValue *args[2] = { cosmic_value_int(20), cosmic_value_int(22) };
    CosmicValue *res = NULL;
    CHECK(cosmic_vm_call(vm, "add", (const CosmicValue *const *)args, 2, &res) == COSMIC_OK);
    if (res) {
        int ok = 0;
        CHECK(cosmic_value_tag(res) == COSMIC_INT);
        CHECK(cosmic_value_as_int(res, &ok) == 42 && ok);
        cosmic_value_free(res);
    }
    cosmic_value_free(args[0]);
    cosmic_value_free(args[1]);

    /* text in, text out */
    CosmicValue *targ[1] = { cosmic_value_text("cosmic") };
    res = NULL;
    CHECK(cosmic_vm_call(vm, "shout", (const CosmicValue *const *)targ, 1, &res) == COSMIC_OK);
    if (res) {
        CHECK(cosmic_value_tag(res) == COSMIC_TEXT);
        CHECK(strcmp(cosmic_value_as_text(res), "hi cosmic") == 0);
        cosmic_value_free(res);
    }
    cosmic_value_free(targ[0]);

    /* array out */
    res = NULL;
    CHECK(cosmic_vm_call(vm, "nums", NULL, 0, &res) == COSMIC_OK);
    if (res) {
        CHECK(cosmic_value_tag(res) == COSMIC_ARRAY);
        CHECK(cosmic_value_count(res) == 3);
        int ok = 0;
        CHECK(cosmic_value_array_at(res, 1, &ok) == 2.0 && ok);
        CHECK(!cosmic_value_is_matrix(res, NULL, NULL));
        cosmic_value_free(res);
    }

    /* record out (positional) */
    res = NULL;
    CHECK(cosmic_vm_call(vm, "mkpair", NULL, 0, &res) == COSMIC_OK);
    if (res) {
        CHECK(cosmic_value_tag(res) == COSMIC_RECORD);
        CHECK(cosmic_value_count(res) == 2);
        CosmicValue *f1 = cosmic_value_record_get(res, 1);
        int ok = 0;
        CHECK(f1 && cosmic_value_as_int(f1, &ok) == 8 && ok);
        cosmic_value_free(f1);
        cosmic_value_free(res);
    }

    /* wrong arity and unknown names are reported, not crashed on */
    CHECK(cosmic_vm_call(vm, "add", (const CosmicValue *const *)targ, 1, NULL) == COSMIC_ERR_INVALID_ARG);
    CHECK(cosmic_vm_call(vm, "nope", NULL, 0, NULL) == COSMIC_ERR_UNKNOWN_FUNCTION);

    cosmic_vm_free(vm);
    free(bc);
}

static void test_input_hooks(void) {
    /* ask reads from the host hook, and the VM does not need --no-input then */
    size_t len = 0;
    unsigned char *bc = compile_src("ask ({name})\nprint (<{name}>)\n", &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    g_input_line = "ada";
    CosmicHooks hooks = { cap, cap_write, hook_read_line, NULL };
    cosmic_vm_set_hooks(vm, &hooks);
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
    CHECK(strcmp(cap->buf, "ada\n") == 0);

    /* without a read_line hook the embed default is "no input" */
    g_input_line = "ada";
    cosmic_vm_set_hooks(vm, NULL);
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_ERR_RUNTIME);
    CHECK(cosmic_vm_last_error(vm) && strstr(cosmic_vm_last_error(vm), "ask requires input"));
    cosmic_vm_free(vm);
    free(cap);
    free(bc);
}

static int host_double(CosmicVm *vm, void *ud, const CosmicValue *const *args, size_t argc,
                       CosmicValue **result) {
    (void)vm;
    (void)ud;
    int ok = 0;
    int64_t v = argc >= 1 ? cosmic_value_as_int(args[0], &ok) : 0;
    if (!ok) return 1;
    *result = cosmic_value_int(v * 2);
    return 0;
}

static int host_concat(CosmicVm *vm, void *ud, const CosmicValue *const *args, size_t argc,
                       CosmicValue **result) {
    (void)vm;
    (void)ud;
    if (argc != 2) return 1;
    const char *a = cosmic_value_as_text(args[0]);
    const char *b = cosmic_value_as_text(args[1]);
    if (!a || !b) return 1;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s%s", a, b);
    *result = cosmic_value_text(buf);
    return 0;
}

static int host_fail(CosmicVm *vm, void *ud, const CosmicValue *const *args, size_t argc,
                     CosmicValue **result) {
    (void)ud; (void)args; (void)argc; (void)result;
    cosmic_vm_raise(vm, "host exploded");
    return 1;
}

typedef struct StopCtx { int armed; } StopCtx;

static int host_stop(CosmicVm *vm, void *ud, const CosmicValue *const *args, size_t argc,
                     CosmicValue **result) {
    (void)args; (void)argc;
    StopCtx *ctx = (StopCtx *)ud;
    if (ctx && ctx->armed) cosmic_vm_request_stop(vm);
    *result = cosmic_value_int(0);
    return 0;
}

static void test_stop_request(void) {
    static const char *src =
        "function stop_now()\n"
        "{\n"
        "    return host_stop()\n"
        "}\n"
        "function spin()\n"
        "{\n"
        "    let i = 0\n"
        "    while (i < 10000000)\n"
        "    {\n"
        "        set i = i + 1\n"
        "    }\n"
        "    return i\n"
        "}\n"
        "print(stop_now())\n"
        "print(spin())\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    CosmicHooks hooks = { cap, cap_write, NULL, NULL };
    CHECK(cosmic_vm_set_hooks(vm, &hooks) == COSMIC_OK);
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    StopCtx stop = { 1 };
    CHECK(cosmic_vm_register(vm, "host_stop", host_stop, &stop) == COSMIC_OK);

    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_ERR_STOPPED);
    CHECK(cosmic_vm_last_error(vm) && strstr(cosmic_vm_last_error(vm), "execution stopped"));
    CHECK(strcmp(cosmic_status_string(COSMIC_ERR_STOPPED), "execution stopped") == 0);

    /* reset clears the stop state and runs normally once the host stops arming it */
    stop.armed = 0;
    CHECK(cosmic_vm_reset(vm) == COSMIC_OK);
    int ec = -1;
    CHECK(cosmic_vm_run(vm, &ec) == COSMIC_OK);
    CHECK(ec == 0);
    CHECK(strcmp(cap->buf, "0\n10000000\n") == 0);

    cosmic_vm_free(vm);
    free(cap);
    free(bc);
}

static void test_host_functions(void) {
    static const char *src =
        "function usehost()\n"
        "{\n"
        "    return host_double(21)\n"
        "}\n"
        "function join()\n"
        "{\n"
        "    return host_concat(\"a\", \"b\")\n"
        "}\n"
        "function boom()\n"
        "{\n"
        "    return host_fail()\n"
        "}\n"
        "function missing()\n"
        "{\n"
        "    return not_a_host_function(1)\n"
        "}\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_register(vm, "host_double", host_double, NULL) == COSMIC_OK);
    CHECK(cosmic_vm_register(vm, "host_concat", host_concat, NULL) == COSMIC_OK);
    CHECK(cosmic_vm_register(vm, "host_fail", host_fail, NULL) == COSMIC_OK);

    CosmicValue *res = NULL;
    CHECK(cosmic_vm_call(vm, "usehost", NULL, 0, &res) == COSMIC_OK);
    int ok = 0;
    CHECK(res && cosmic_value_as_int(res, &ok) == 42 && ok);
    cosmic_value_free(res);

    res = NULL;
    CHECK(cosmic_vm_call(vm, "join", NULL, 0, &res) == COSMIC_OK);
    CHECK(res && cosmic_value_tag(res) == COSMIC_TEXT && strcmp(cosmic_value_as_text(res), "ab") == 0);
    cosmic_value_free(res);

    /* raising from a host function becomes a normal runtime error with a message */
    CHECK(cosmic_vm_call(vm, "boom", NULL, 0, NULL) == COSMIC_ERR_RUNTIME);
    CHECK(cosmic_vm_last_error(vm) && strstr(cosmic_vm_last_error(vm), "host exploded"));

    /* ...and `.cos` try/catch can catch it */
    {
        static const char *try_src =
            "push ({g} = {\"0\"})\n"
            "try\n"
            "{\n"
            "    math_run host_fail() = ?\n"
            "}\n"
            "catch\n"
            "{\n"
            "    push ({g} = {\"77\"})\n"
            "}\n"
            "print (<{g}>)\n";
        size_t tlen = 0;
        unsigned char *tbc = compile_src(try_src, &tlen);
        if (tbc) {
            CosmicVm *tvm = cosmic_vm_new();
            Cap *tcap = (Cap *)calloc(1, sizeof(Cap));
            CosmicHooks thooks = { tcap, cap_write, NULL, NULL };
            cosmic_vm_set_hooks(tvm, &thooks);
            CHECK(cosmic_vm_load(tvm, tbc, tlen) == COSMIC_OK);
            CHECK(cosmic_vm_register(tvm, "host_fail", host_fail, NULL) == COSMIC_OK);
            CHECK(cosmic_vm_run(tvm, NULL) == COSMIC_OK);
            CHECK(strcmp(tcap->buf, "77\n") == 0);
            cosmic_vm_free(tvm);
            free(tcap);
            free(tbc);
        }
    }

    /* an unregistered name is still an unknown-function error */
    CHECK(cosmic_vm_call(vm, "missing", NULL, 0, NULL) == COSMIC_ERR_RUNTIME);
    CHECK(cosmic_vm_last_error(vm) && strstr(cosmic_vm_last_error(vm), "unknown function"));

    /* unregister restores that behaviour too */
    CHECK(cosmic_vm_unregister(vm, "host_double") == COSMIC_OK);
    CHECK(cosmic_vm_call(vm, "usehost", NULL, 0, NULL) == COSMIC_ERR_RUNTIME);

    cosmic_vm_free(vm);
    free(bc);
}

static int host_reenter(CosmicVm *vm, void *ud, const CosmicValue *const *args, size_t argc,
                        CosmicValue **result) {
    (void)ud; (void)args; (void)argc;
    CosmicValue *inner = cosmic_value_int(5);
    CosmicValue *out = NULL;
    int rc = cosmic_vm_call(vm, "triple", (const CosmicValue *const *)&inner, 1, &out);
    cosmic_value_free(inner);
    if (rc != COSMIC_OK || !out) return 1;
    int ok = 0;
    int64_t v = cosmic_value_as_int(out, &ok);
    cosmic_value_free(out);
    if (!ok) return 1;
    *result = cosmic_value_int(v + 1);
    return 0;
}

static void test_reentrancy_and_instances(void) {
    static const char *src =
        "function triple(x)\n"
        "{\n"
        "    return x * 3\n"
        "}\n"
        "function host_chain()\n"
        "{\n"
        "    return host_reenter(0)\n"
        "}\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;

    CosmicVm *vm1 = cosmic_vm_new();
    CosmicVm *vm2 = cosmic_vm_new();
    CHECK(cosmic_vm_load(vm1, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_load(vm2, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_register(vm1, "host_reenter", host_reenter, NULL) == COSMIC_OK);

    /* a host function that calls back into `.cos` on the same VM */
    CosmicValue *res = NULL;
    CHECK(cosmic_vm_call(vm1, "host_chain", NULL, 0, &res) == COSMIC_OK);
    int ok = 0;
    CHECK(res && cosmic_value_as_int(res, &ok) == 16 && ok); /* triple(5) + 1 */
    cosmic_value_free(res);

    /* two VMs do not share state: vm2 has no host function registered */
    CHECK(cosmic_vm_call(vm2, "host_chain", NULL, 0, NULL) == COSMIC_ERR_RUNTIME);

    /* ...and globals are per-instance */
    CosmicValue *g = cosmic_value_int(11);
    CHECK(cosmic_vm_set_global(vm1, "g", g) == COSMIC_OK);
    cosmic_value_free(g);
    CHECK(cosmic_vm_has_global(vm1, "g"));
    CHECK(!cosmic_vm_has_global(vm2, "g"));

    cosmic_vm_free(vm1);
    cosmic_vm_free(vm2);
    free(bc);
}

static void test_globals(void) {
    static const char *src =
        "function read_g()\n"
        "{\n"
        "    return g + 1\n"
        "}\n"
        "push ({out} = {\"set\"})\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CosmicValue *g = cosmic_value_int(41);
    CHECK(cosmic_vm_set_global(vm, "g", g) == COSMIC_OK);
    cosmic_value_free(g);

    CosmicValue *res = NULL;
    CHECK(cosmic_vm_call(vm, "read_g", NULL, 0, &res) == COSMIC_OK);
    int ok = 0;
    CHECK(res && cosmic_value_as_int(res, &ok) == 42 && ok);
    cosmic_value_free(res);

    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    CosmicHooks hooks = { cap, cap_write, NULL, NULL };
    cosmic_vm_set_hooks(vm, &hooks);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);

    CosmicValue *out = NULL;
    CHECK(cosmic_vm_get_global(vm, "out", &out) == COSMIC_OK);
    CHECK(out && cosmic_value_tag(out) == COSMIC_TEXT && strcmp(cosmic_value_as_text(out), "set") == 0);
    cosmic_value_free(out);
    CHECK(cosmic_vm_get_global(vm, "nothing_here", &out) == COSMIC_ERR_INVALID_ARG);
    CHECK(out == NULL);

    cosmic_vm_free(vm);
    free(cap);
    free(bc);
}

static void test_runtime_error_details(void) {
    static const char *src =
        "function bad()\n"
        "{\n"
        "    return 1 / 0\n"
        "}\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_call(vm, "bad", NULL, 0, NULL) == COSMIC_ERR_RUNTIME);
    const char *err = cosmic_vm_last_error(vm);
    CHECK(err && strstr(err, "division by zero"));
    CHECK(cosmic_vm_last_error_line(vm) > 0);

    /* bad bytecode is rejected with a message, not a crash */
    unsigned char junk[8] = { 'X', 'X', 'X', 'X', 0, 0, 0, 0 };
    CHECK(cosmic_vm_load(vm, junk, sizeof(junk)) == COSMIC_ERR_BAD_BYTECODE);
    CHECK(cosmic_vm_last_error(vm) != NULL);

    /* a VM without bytecode reports that too */
    CosmicVm *empty = cosmic_vm_new();
    CHECK(cosmic_vm_run(empty, NULL) == COSMIC_ERR_NOT_LOADED);
    cosmic_vm_free(empty);

    cosmic_vm_free(vm);
    free(bc);
}

static void test_options_and_reset(void) {
    size_t len = 0;
    unsigned char *bc = compile_src("print (<{\"a\"}>)\nprint (<{\"b\"}>)\n", &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();

    int64_t value = -1;
    CHECK(cosmic_vm_get_option(vm, COSMIC_OPT_ALLOW_EXTERNAL, &value) == COSMIC_OK && value == 0);
    CHECK(cosmic_vm_get_option(vm, COSMIC_OPT_JIT, &value) == COSMIC_OK && value == 0);
    CHECK(cosmic_vm_get_option(vm, COSMIC_OPT_JIT_THRESHOLD, &value) == COSMIC_OK && value == 200);
    CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_ALLOW_EXTERNAL, 1) == COSMIC_OK);
    CHECK(cosmic_vm_get_option(vm, COSMIC_OPT_ALLOW_EXTERNAL, &value) == COSMIC_OK && value == 1);
    CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_MAX_LOOP_ITERATIONS, 3) == COSMIC_OK);
    CHECK(cosmic_vm_get_option(vm, COSMIC_OPT_MAX_LOOP_ITERATIONS, &value) == COSMIC_OK && value == 3);
    CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_PRECISION, 7) == COSMIC_OK);
    CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_JIT_THRESHOLD, 0) == COSMIC_ERR_INVALID_ARG);
    CHECK(cosmic_vm_set_option(vm, (CosmicOption)999, 0) == COSMIC_ERR_UNSUPPORTED);

    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    CosmicHooks hooks = { cap, cap_write, NULL, NULL };
    cosmic_vm_set_hooks(vm, &hooks);
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
    CHECK(strcmp(cap->buf, "a\nb\n") == 0);

    /* reset re-runs the same bytecode from scratch */
    cap->len = 0;
    cap->buf[0] = 0;
    CHECK(cosmic_vm_reset(vm) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
    CHECK(strcmp(cap->buf, "a\nb\n") == 0);

    cosmic_vm_free(vm);
    free(cap);
    free(bc);
}

static void test_exec_hook_and_policy(void) {
    /* The `bash` statement goes through the host exec hook when one is set; the
     * default embed policy keeps external commands disabled. The syntax below is
     * the smallest program that reaches OP_BASH. */
    static const char *src =
        "out = bash = echo hi\n"
        "print (<{out}>)\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    g_exec_calls = 0;
    CosmicHooks hooks = { cap, cap_write, NULL, hook_exec };
    cosmic_vm_set_hooks(vm, &hooks);

    /* default: external commands are disabled in the embed library */
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_ERR_RUNTIME);
    CHECK(cosmic_vm_last_error(vm) && strstr(cosmic_vm_last_error(vm), "external command execution is disabled"));
    CHECK(g_exec_calls == 0);

    /* opt in: the hook is called and its output becomes the statement result */
    CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_ALLOW_EXTERNAL, 1) == COSMIC_OK);
    CHECK(cosmic_vm_reset(vm) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
    CHECK(g_exec_calls == 1);
    CHECK(strcmp(cap->buf, "ran:echo hi\n") == 0);

    cosmic_vm_free(vm);
    free(cap);
    free(bc);
}

static void test_strict_mode_option(void) {
    /* Non-strict bytecode compiled ahead of time (header flag 0); the embed host
     * can force strict runtime checks with COSMIC_OPT_STRICT = 1. */
    static const char *src =
        "function nothing()\n{\n    let q = 1\n}\n"
        "function demo()\n{\n    let p = nothing()\n    return 0\n}\n"
        "print(demo())\n";
    size_t len = 0;
    unsigned char *bc = compile_src(src, &len);
    if (!bc) return;
    CHECK((bc[6] & 1) == 0);
    {
        CosmicVm *vm = cosmic_vm_new();
        Cap *cap = (Cap *)calloc(1, sizeof(Cap));
        CosmicHooks hooks = { cap, cap_write, NULL, NULL };
        cosmic_vm_set_hooks(vm, &hooks);
        CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
        CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_STRICT, 1) == COSMIC_OK);
        CHECK(cosmic_vm_run(vm, NULL) == COSMIC_ERR_RUNTIME);
        CHECK(cosmic_vm_last_error(vm) &&
              strstr(cosmic_vm_last_error(vm), "strict mode: cannot store an empty value"));
        CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_STRICT, 0) == COSMIC_OK);
        CHECK(cosmic_vm_reset(vm) == COSMIC_OK);
        CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
        CHECK(strcmp(cap->buf, "0\n") == 0);
        cosmic_vm_free(vm);
        free(cap);
    }
    free(bc);

    /* A #%strict = on header sets the default option when no override is set. */
    size_t slen = 0;
    unsigned char *sbc = compile_src("#%strict = on\nprint(1)\n", &slen);
    if (!sbc) return;
    CHECK((sbc[6] & 1) != 0);
    {
        CosmicVm *vm = cosmic_vm_new();
        CHECK(cosmic_vm_load(vm, sbc, slen) == COSMIC_OK);
        int64_t value = -1;
        CHECK(cosmic_vm_get_option(vm, COSMIC_OPT_STRICT, &value) == COSMIC_OK);
        CHECK(value == 1);
        CHECK(cosmic_vm_set_option(vm, COSMIC_OPT_STRICT, 2) == COSMIC_ERR_INVALID_ARG);
        cosmic_vm_free(vm);
    }
    free(sbc);
}

static void test_portable_bytecode(void) {
    size_t len = 0;
    unsigned char *bc = compile_src("print (<{\"portable\"}>)\n", &len);
    if (!bc) return;
    CHECK(bc[12] == TARGET_PORTABLE);

    /* the default build is portable: loads and runs here */
    {
        CosmicVm *vm = cosmic_vm_new();
        Cap *cap = (Cap *)calloc(1, sizeof(Cap));
        CosmicHooks hooks = { cap, cap_write, NULL, NULL };
        cosmic_vm_set_hooks(vm, &hooks);
        CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
        CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
        CHECK(strcmp(cap->buf, "portable\n") == 0);
        cosmic_vm_free(vm);
        free(cap);
    }

    /* a header stamped for the *other* platform is refused, even though the
     * bytecode itself is portable */
    uint8_t host =
#ifdef _WIN32
        TARGET_WIN64;
#else
        TARGET_LINUX64;
#endif
    bc[12] = host == TARGET_WIN64 ? TARGET_LINUX64 : TARGET_WIN64;
    cbc_put_u32(bc + 60, 0);
    cbc_put_u32(bc + 60, crc32_compute(bc, len));
    {
        CosmicVm *vm = cosmic_vm_new();
        CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_ERR_BAD_BYTECODE);
        CHECK(cosmic_vm_last_error(vm) && strstr(cosmic_vm_last_error(vm), "different platform target"));
        cosmic_vm_free(vm);
    }
    free(bc);
}

static void test_value_roundtrip(void) {
    /* constructors / inspectors that do not need a VM */
    CosmicValue *v = cosmic_value_complex(1.5, -2.5);
    double re = 0, im = 0;
    int ok = 0;
    CHECK(cosmic_value_as_complex(v, &re, &im, &ok) == 1 && ok);
    CHECK(re == 1.5 && im == -2.5);
    cosmic_value_free(v);

    double data[4] = { 1, 2, 3, 4 };
    CosmicValue *m = cosmic_value_matrix(data, 2, 2);
    size_t rows = 0, cols = 0;
    CHECK(cosmic_value_is_matrix(m, &rows, &cols));
    CHECK(rows == 2 && cols == 2 && cosmic_value_count(m) == 4);
    CHECK(cosmic_value_array_at(m, 3, &ok) == 4 && ok);
    cosmic_value_free(m);
    CHECK(cosmic_value_matrix(data, 0, 2) == NULL);

    CosmicValue *b = cosmic_value_bytes("abc", 3);
    size_t blen = 0;
    const unsigned char *bp = cosmic_value_bytes_data(b, &blen);
    CHECK(bp && blen == 3 && memcmp(bp, "abc", 3) == 0);
    cosmic_value_free(b);

    CosmicValue *big = cosmic_value_bigint("123456789012345678901234567890");
    double d = cosmic_value_as_double(big, &ok);
    CHECK(ok && d > 1.2e29);
    CHECK(strcmp(cosmic_value_as_text(big), "123456789012345678901234567890") == 0);
    cosmic_value_free(big);

    CosmicValue *rec = cosmic_value_record(2);
    CosmicValue *f0 = cosmic_value_text("x");
    CHECK(cosmic_value_record_set(rec, 0, f0) == COSMIC_OK);
    cosmic_value_free(f0);
    CHECK(cosmic_value_record_set(rec, 5, f0) == COSMIC_ERR_INVALID_ARG);
    CosmicValue *copy = cosmic_value_copy(rec);
    CosmicValue *got = cosmic_value_record_get(copy, 0);
    CHECK(got && strcmp(cosmic_value_as_text(got), "x") == 0);
    cosmic_value_free(got);
    cosmic_value_free(copy);
    cosmic_value_free(rec);

    char *s = cosmic_value_to_string(cosmic_value_int(42));
    CHECK(s && strcmp(s, "42") == 0);
    cosmic_free(s);

    CHECK(cosmic_vm_abi_version() == COSMIC_VM_ABI_VERSION);
    CHECK(strstr(cosmic_vm_version_string(), "6.0.0") != NULL);
    CHECK(strcmp(cosmic_status_string(COSMIC_ERR_RUNTIME), "runtime error") == 0);
}

static void test_set_args(void) {
    size_t len = 0;
    unsigned char *bc = compile_src("print(args_count())\nprint(args_at(0))\n", &len);
    if (!bc) return;
    CosmicVm *vm = cosmic_vm_new();
    Cap *cap = (Cap *)calloc(1, sizeof(Cap));
    CosmicHooks hooks = { cap, cap_write, NULL, NULL };
    cosmic_vm_set_hooks(vm, &hooks);
    const char *argv[] = { "first", "second" };
    CHECK(cosmic_vm_set_args(vm, 2, argv) == COSMIC_OK);
    CHECK(cosmic_vm_set_args(vm, -1, argv) == COSMIC_ERR_INVALID_ARG);
    CHECK(cosmic_vm_load(vm, bc, len) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
    CHECK(strcmp(cap->buf, "2\nfirst\n") == 0);

    /* reset keeps the arguments */
    CHECK(cosmic_vm_reset(vm) == COSMIC_OK);
    cap->len = 0;
    cap->buf[0] = 0;
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
    CHECK(strcmp(cap->buf, "2\nfirst\n") == 0);
    cosmic_vm_free(vm);
    free(cap);
    free(bc);

    /* clearing arguments: args_count() becomes 0 */
    unsigned char *bc2 = compile_src("print(args_count())\n", &len);
    if (!bc2) return;
    vm = cosmic_vm_new();
    cap = (Cap *)calloc(1, sizeof(Cap));
    hooks.userdata = cap; /* the hook struct was built for the previous capture buffer */
    cosmic_vm_set_hooks(vm, &hooks);
    cosmic_vm_set_args(vm, 2, argv);
    CHECK(cosmic_vm_set_args(vm, 0, NULL) == COSMIC_OK);
    CHECK(cosmic_vm_load(vm, bc2, len) == COSMIC_OK);
    CHECK(cosmic_vm_run(vm, NULL) == COSMIC_OK);
    CHECK(strcmp(cap->buf, "0\n") == 0);
    cosmic_vm_free(vm);
    free(cap);
    free(bc2);
}

int main(void) {
    test_value_roundtrip();
    test_run_with_output_hook();
    test_exit_code_passthrough();
    test_call_functions_with_values();
    test_input_hooks();
    test_host_functions();
    test_stop_request();
    test_reentrancy_and_instances();
    test_globals();
    test_runtime_error_details();
    test_options_and_reset();
    test_exec_hook_and_policy();
    test_strict_mode_option();
    test_portable_bytecode();
    test_set_args();
    if (failures == 0) printf("test_embed: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
