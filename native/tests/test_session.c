/* v15: tests for the forgiving full-stack CosmicSession embedding API. */
#include "cosmic/runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#  include <windows.h>
#  include <direct.h>
#else
#  include <pthread.h>
#  include <unistd.h>
#endif

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

typedef struct OutCap {
    char buf[8192];
    size_t len;
} OutCap;

static void cap_reset(OutCap *c) {
    c->len = 0;
    c->buf[0] = 0;
}

static void cap_write(void *ud, const char *bytes, size_t len) {
    OutCap *c = (OutCap *)ud;
    if (!c || !bytes) return;
    size_t room = sizeof(c->buf) - 1 - c->len;
    if (len > room) len = room;
    if (len) memcpy(c->buf + c->len, bytes, len);
    c->len += len;
    c->buf[c->len] = 0;
}

static CosmicRunOptions make_opts(int opt, int strict) {
    CosmicRunOptions o;
    memset(&o, 0, sizeof(o));
    o.struct_size = sizeof(o);
    o.abi_version = COSMIC_RUNTIME_ABI_VERSION;
    o.opt_level = opt;
    o.strict = strict;
    o.no_input = -1;
    return o;
}

static CosmicHostTable make_host(void *ud, CosmicWriteFn write,
                                 CosmicReadLineFn read_line,
                                 const CosmicHostFnDecl *fns, uint32_t n) {
    CosmicHostTable h;
    memset(&h, 0, sizeof(h));
    h.struct_size = sizeof(h);
    h.abi_version = COSMIC_RUNTIME_ABI_VERSION;
    h.userdata = ud;
    h.write = write;
    h.read_line = read_line;
    h.functions = fns;
    h.function_count = n;
    return h;
}

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "cannot write %s\n", path);
        failures++;
        return;
    }
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static char g_dir[260];
static char g_lib[300], g_main[300], g_rtlib[300], g_rtmain[300];

static void make_paths(void) {
#ifdef _WIN32
    const char *tmp = getenv("TEMP");
    if (!tmp || !*tmp) tmp = ".";
    snprintf(g_dir, sizeof(g_dir), "%s", tmp);
    char sep = '\\';
#else
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    snprintf(g_dir, sizeof(g_dir), "%s", tmp);
    char sep = '/';
#endif
    size_t dlen = strlen(g_dir);
    while (dlen > 1 && (g_dir[dlen - 1] == '/' || g_dir[dlen - 1] == '\\')) {
        if (dlen == 3 && g_dir[1] == ':') break;
        g_dir[--dlen] = 0;
    }
    unsigned seed = (unsigned)time(NULL) ^ (unsigned)(size_t)&failures;
    snprintf(g_lib, sizeof(g_lib), "%s%ctest_sess_lib_%u.cos", g_dir, sep, seed);
    snprintf(g_main, sizeof(g_main), "%s%ctest_sess_main_%u.cos", g_dir, sep, seed);
    snprintf(g_rtlib, sizeof(g_rtlib), "%s%ctest_sess_rtlib_%u.cos", g_dir, sep, seed);
    snprintf(g_rtmain, sizeof(g_rtmain), "%s%ctest_sess_rtmain_%u.cos", g_dir, sep, seed);
}

static void write_fixtures(void) {
    write_file(g_lib, "function triple(x) = x * 3\n");
    char src[1200];
    const char *lib_name = strrchr(g_lib, '\\');
    if (!lib_name) lib_name = strrchr(g_lib, '/');
    lib_name = lib_name ? lib_name + 1 : g_lib;
    snprintf(src, sizeof(src),
             "#%%include = \"%s\"\nprint(triple(2))\nopen_file \"x.txt\" to contents\n",
             lib_name);
    write_file(g_main, src);

    write_file(g_rtlib, "\n\nmath_run 1 // 0 = ? -int64\n");
    const char *rt_name = strrchr(g_rtlib, '\\');
    if (!rt_name) rt_name = strrchr(g_rtlib, '/');
    rt_name = rt_name ? rt_name + 1 : g_rtlib;
    snprintf(src, sizeof(src), "#%%include = \"%s\"\nprint(1)\n", rt_name);
    write_file(g_rtmain, src);
}

static void cleanup_fixtures(void) {
    remove(g_lib);
    remove(g_main);
    remove(g_rtlib);
    remove(g_rtmain);
}

static void test_abi_and_basic(void) {
    CHECK(cosmic_runtime_abi_version() == COSMIC_RUNTIME_ABI_VERSION);
    CHECK(cosmic_runtime_version_string() != NULL && cosmic_runtime_version_string()[0] != 0);

    OutCap cap;
    memset(&cap, 0, sizeof(cap));
    CosmicHostTable h = make_host(&cap, cap_write, NULL, NULL, 0);
    CosmicRunOptions o = make_opts(2, -1);
    CosmicSession s = cosmic_session_new(&o, &h);
    CHECK(s != 0);
    /* new() copied the tables: overwrite them immediately */
    memset(&h, 0, sizeof(h));
    memset(&o, 0, sizeof(o));

    static const char *src = "print(40 + 2)\n";
    CHECK(cosmic_session_compile_source(s, "mem.cos", src, strlen(src)) == 0);
    CHECK(cosmic_session_diagnostic_count(s) == 0);
    CHECK(cosmic_session_run(s) == COSMIC_RUN_OK);
    CHECK(strcmp(cap.buf, "42\n") == 0);
    const CosmicRunResult *r = cosmic_session_result(s);
    CHECK(r != NULL);
    CHECK(cosmic_result_status(r) == COSMIC_RUN_OK);
    CHECK(cosmic_result_exit_code(r) == 0);

    /* NULL declarations are valid and default-safe */
    CosmicSession s0 = cosmic_session_new(NULL, NULL);
    CHECK(s0 != 0);
    CHECK(cosmic_session_compile_source(s0, "mem.cos", "print(1)\n", 10) == 0);
    CHECK(cosmic_session_run(s0) == COSMIC_RUN_OK);
    CHECK(cosmic_session_free(s0) == 0);

    /* stale/double free and invalid handles never crash */
    CHECK(cosmic_session_free(s) == 0);
    CHECK(cosmic_session_free(s) != 0);
    CHECK(cosmic_session_free(0) != 0);
    CHECK(cosmic_session_compile(s, "x.cos") < 0);
    CHECK(cosmic_session_compile_source(s, "x.cos", "x", 1) < 0);
    CHECK(cosmic_session_check(s, "x.cos") < 0);
    CHECK(cosmic_session_preprocess(s, "x.cos") < 0);
    CHECK(cosmic_session_build_exe(s, "x.cos", "y.exe") < 0);
    CHECK(cosmic_session_run(s) == COSMIC_RUN_INVALID);
    CHECK(cosmic_session_compile_and_run(s, "x.cos") == COSMIC_RUN_INVALID);
    CHECK(cosmic_session_request_stop(s) < 0);
    CHECK(cosmic_session_reset(s) < 0);
    CHECK(cosmic_session_diagnostic_count(s) == 0);
    CHECK(cosmic_session_diagnostic(s, 0) == NULL);
    CHECK(cosmic_session_result(s) == NULL);
    CHECK(cosmic_session_preprocessed_text(s) == NULL);
    CHECK(cosmic_session_bytecode(s, NULL) == NULL);
    CHECK(cosmic_session_line_map_count(s) == 0);
    CHECK(cosmic_session_free(s) != 0);
}

static void test_files_hop_and_snapshots(void) {
    CosmicSession s = cosmic_session_new(NULL, NULL);
    CHECK(s != 0);

    CHECK(cosmic_session_preprocess(s, g_main) == 0);
    const char *pre = cosmic_session_preprocessed_text(s);
    CHECK(pre != NULL && strstr(pre, "read_text") != NULL);
    CHECK(cosmic_session_line_map_count(s) >= 3);
    const char *mf = NULL;
    int ml = 0;
    CHECK(cosmic_session_map_line(s, 1, &mf, &ml) == 0);
    CHECK(mf != NULL && ml == 1);
    CHECK(cosmic_session_map_line(s, 99999, &mf, &ml) < 0);

    /* Keep a pointer to the first preprocessed snapshot: later operations
     * must not invalidate it. */
    const char *pre_keep = pre;
    size_t pre_keep_len = strlen(pre);

    CHECK(cosmic_session_compile(s, g_main) == 0);
    CHECK(cosmic_session_diagnostic_count(s) == 0);
    size_t bc_len = 0;
    const unsigned char *bc = cosmic_session_bytecode(s, &bc_len);
    CHECK(bc != NULL && bc_len > 8);
    unsigned char first_bc_byte = bc ? bc[0] : 0;
    CHECK(cosmic_session_line_map_count(s) >= 3);

    /* Compile another program: old bytecode and preprocessed text snaps stay valid. */
    static const char *other = "print(5)\n";
    CHECK(cosmic_session_compile_source(s, "other.cos", other, strlen(other)) == 0);
    CHECK(bc != NULL && bc[0] == first_bc_byte);
    CHECK(pre_keep != NULL && strlen(pre_keep) == pre_keep_len);
    CHECK(strstr(pre_keep, "read_text") != NULL);

    /* Strict failure + diagnostics, including old diagnostics staying valid. */
    static const char *bad = "#%strict = on\nprint(1 + \"a\")\n";
    CHECK(cosmic_session_compile_source(s, "bad.cos", bad, strlen(bad)) == 1);
    CHECK(cosmic_session_diagnostic_count(s) == 1);
    const CosmicDiagnostic *d0 = cosmic_session_diagnostic(s, 0);
    CHECK(d0 != NULL);
    const char *d0msg = cosmic_diagnostic_message(d0);
    const char *d0file = cosmic_diagnostic_file(d0);
    CHECK(strstr(d0msg, "strict") != NULL);
    /* failed compile clears the previous bytecode */
    CHECK(cosmic_session_bytecode(s, &bc_len) == NULL);

    CHECK(cosmic_session_compile_source(s, "good2.cos", other, strlen(other)) == 0);
    CHECK(cosmic_session_diagnostic_count(s) == 0);
    CHECK(d0 != NULL && strcmp(cosmic_diagnostic_message(d0), d0msg) == 0);
    CHECK(d0 != NULL && strcmp(cosmic_diagnostic_file(d0), d0file) == 0);
    CHECK(d0 != NULL && strstr(cosmic_diagnostic_message(d0), "strict") != NULL);

    /* check API reports the same diagnostic without replacing compiled bytecode */
    CHECK(cosmic_session_check(s, g_main) == 0);
    CHECK(cosmic_session_diagnostic_count(s) == 0);
    CHECK(cosmic_session_bytecode(s, &bc_len) != NULL && bc_len > 8);

    CHECK(cosmic_session_free(s) == 0);
}

static void test_runtime_error_mapping(void) {
    OutCap cap;
    memset(&cap, 0, sizeof(cap));
    CosmicHostTable h = make_host(&cap, cap_write, NULL, NULL, 0);
    CosmicRunOptions o = make_opts(0, -1);
    o.working_dir = g_dir;
    CosmicSession s = cosmic_session_new(&o, &h);
    CHECK(s != 0);
    int rc = cosmic_session_compile_and_run(s, g_rtmain);
    CHECK(rc == COSMIC_RUN_RUNTIME_ERROR);
    const CosmicRunResult *r = cosmic_session_result(s);
    CHECK(r != NULL && cosmic_result_status(r) == COSMIC_RUN_RUNTIME_ERROR);
    if (r) {
        CHECK(strstr(cosmic_result_error_file(r), "test_sess_rtlib_") != NULL);
        CHECK(cosmic_result_error_line(r) == 3);
        CHECK(strstr(cosmic_result_error_message(r), "division") != NULL ||
              strstr(cosmic_result_error_message(r), "zero") != NULL);
    }
    CHECK(cosmic_session_free(s) == 0);
}

static void test_strict_opt_cwd_argv(void) {
    /* strict forced by options overrides #%strict = off */
    OutCap cap;
    memset(&cap, 0, sizeof(cap));
    CosmicHostTable h = make_host(&cap, cap_write, NULL, NULL, 0);
    CosmicRunOptions o = make_opts(2, 1);
    CosmicSession s = cosmic_session_new(&o, &h);
    CHECK(s != 0);
    static const char *off = "#%strict = off\nprint(1 + \"a\")\n";
    CHECK(cosmic_session_compile_source(s, "off.cos", off, strlen(off)) == 1);
    CHECK(cosmic_session_diagnostic_count(s) == 1);
    CHECK(cosmic_session_free(s) == 0);

    /* working_dir and argv are copied; host buffers can be clobbered immediately */
    char wd[280];
    snprintf(wd, sizeof(wd), "%s", g_dir);
    char a0[32] = "one";
    char a1[32] = "two";
    const char *av[2] = { a0, a1 };
    CosmicRunOptions o2 = make_opts(0, -1);
    o2.working_dir = wd;
    o2.argc = 2;
    o2.argv = av;
    OutCap cap2;
    memset(&cap2, 0, sizeof(cap2));
    CosmicHostTable h2 = make_host(&cap2, cap_write, NULL, NULL, 0);
#ifdef _WIN32
    char cwd_before[1024];
    CHECK(_getcwd(cwd_before, sizeof(cwd_before)) != NULL);
#else
    char cwd_before[1024];
    CHECK(getcwd(cwd_before, sizeof(cwd_before)) != NULL);
#endif
    CosmicSession s2 = cosmic_session_new(&o2, &h2);
    CHECK(s2 != 0);
    memset(wd, 'X', sizeof(wd) - 1);
    wd[sizeof(wd) - 1] = 0;
    strcpy(a0, "CLOBBERED");
    strcpy(a1, "CLOBBERED");
    static const char *argv_src =
        "print(cwd())\n"
        "print(args_count())\n"
        "print(args_at(0))\n"
        "print(args_at(1))\n";
    CHECK(cosmic_session_compile_source(s2, "argv.cos", argv_src, strlen(argv_src)) == 0);
    CHECK(cosmic_session_run(s2) == COSMIC_RUN_OK);
    if (!strstr(cap2.buf, g_dir)) fprintf(stderr, "cwd output=[%s] expected dir=[%s]\n", cap2.buf, g_dir);
    CHECK(strstr(cap2.buf, g_dir) != NULL);
    CHECK(strstr(cap2.buf, "2\n") != NULL);
    CHECK(strstr(cap2.buf, "one\n") != NULL);
    CHECK(strstr(cap2.buf, "two\n") != NULL);
    CHECK(strstr(cap2.buf, "CLOBBERED") == NULL);
#ifdef _WIN32
    char cwd_after[1024];
    CHECK(_getcwd(cwd_after, sizeof(cwd_after)) != NULL);
#else
    char cwd_after[1024];
    CHECK(getcwd(cwd_after, sizeof(cwd_after)) != NULL);
#endif
    CHECK(strcmp(cwd_before, cwd_after) == 0);
    CHECK(cosmic_session_free(s2) == 0);

    /* partial struct_size tables are accepted and missing fields use defaults */
    CosmicRunOptions partial;
    memset(&partial, 0, sizeof(partial));
    partial.struct_size = (uint32_t)(offsetof(CosmicRunOptions, opt_level) + sizeof(partial.opt_level));
    partial.opt_level = 2;
    CosmicHostTable ph;
    memset(&ph, 0, sizeof(ph));
    ph.struct_size = (uint32_t)(offsetof(CosmicHostTable, abi_version) + sizeof(ph.abi_version));
    CosmicSession s3 = cosmic_session_new(&partial, &ph);
    CHECK(s3 != 0);
    CHECK(cosmic_session_compile_source(s3, "partial.cos", "print(3)\n", 9) == 0);
    CHECK(cosmic_session_run(s3) == COSMIC_RUN_OK);
    CHECK(cosmic_session_free(s3) == 0);
}

typedef struct HostState {
    int calls;
    char text_buf[128];
} HostState;

static int host_double_fn(void *ud, const CosmicValueSpec *args, size_t argc,
                          CosmicValueSpec *result) {
    HostState *st = (HostState *)ud;
    if (!st || !result || argc != 1 || args[0].kind != COSMIC_VK_INT) return 1;
    st->calls++;
    result->kind = COSMIC_VK_INT;
    result->i = args[0].i * 2;
    return 0;
}

static int host_text_fn(void *ud, const CosmicValueSpec *args, size_t argc,
                        CosmicValueSpec *result) {
    HostState *st = (HostState *)ud;
    if (!st || !result || argc != 1 || args[0].kind != COSMIC_VK_TEXT || !args[0].text) return 1;
    static const char suffix[] = "!";
    size_t n = args[0].text_len ? args[0].text_len : strlen(args[0].text);
    if (n > sizeof(st->text_buf) - 2) n = sizeof(st->text_buf) - 2;
    memcpy(st->text_buf, args[0].text, n);
    memcpy(st->text_buf + n, suffix, sizeof(suffix));
    result->kind = COSMIC_VK_TEXT;
    result->text = st->text_buf;
    result->text_len = 0; /* exercise strlen fallback */
    return 0;
}

static int host_fail_fn(void *ud, const CosmicValueSpec *args, size_t argc,
                        CosmicValueSpec *result) {
    (void)ud; (void)args; (void)argc; (void)result;
    return 1;
}

static int host_unknown_kind_fn(void *ud, const CosmicValueSpec *args, size_t argc,
                                CosmicValueSpec *result) {
    (void)ud; (void)args; (void)argc;
    result->kind = 999;
    return 0;
}

static void test_host_functions(void) {
    HostState st;
    memset(&st, 0, sizeof(st));
    CosmicHostFnDecl decls[6];
    memset(decls, 0, sizeof(decls));
    decls[0].name = "host_double";
    decls[0].fn = host_double_fn;
    decls[0].userdata = &st;
    decls[1].name = "host_text";
    decls[1].fn = host_text_fn;
    decls[1].userdata = &st;
    decls[2].name = "host_fail";
    decls[2].fn = host_fail_fn;
    decls[3].name = "host_unknown_kind";
    decls[3].fn = host_unknown_kind_fn;
    decls[4].name = NULL; /* invalid entries are skipped */
    decls[4].fn = host_double_fn;
    decls[5].name = "host_no_fn";
    decls[5].fn = NULL;

    OutCap cap;
    memset(&cap, 0, sizeof(cap));
    CosmicHostTable h = make_host(&cap, cap_write, NULL, decls, 6);
    CosmicRunOptions o = make_opts(0, -1);
    CosmicSession s = cosmic_session_new(&o, &h);
    CHECK(s != 0);

    static const char *src =
        "print(host_double(21))\n"
        "print(host_text(\"hi\"))\n"
        "print(host_unknown_kind())\n";
    CHECK(cosmic_session_compile_source(s, "host.cos", src, strlen(src)) == 0);
    CHECK(cosmic_session_run(s) == COSMIC_RUN_OK);
    CHECK(st.calls == 1);
    CHECK(strstr(cap.buf, "42\n") != NULL);
    CHECK(strstr(cap.buf, "hi!\n") != NULL);

    /* callback failure -> normal runtime error; the session stays reusable */
    static const char *fail_src =
        "function use_host()\n"
        "{\n"
        "    return host_fail()\n"
        "}\n"
        "print(use_host())\n";
    CHECK(cosmic_session_compile_source(s, "host_fail.cos", fail_src, strlen(fail_src)) == 0);
    CHECK(cosmic_session_run(s) == COSMIC_RUN_RUNTIME_ERROR);
    const CosmicRunResult *r = cosmic_session_result(s);
    CHECK(r != NULL && strstr(cosmic_result_error_message(r), "host_fail") != NULL);
    CHECK(cosmic_session_free(s) == 0);
}

static void test_call_into_cos(void) {
    CosmicHostTable h = make_host(NULL, NULL, NULL, NULL, 0);
    CosmicRunOptions o = make_opts(0, -1);
    CosmicSession s = cosmic_session_new(&o, &h);
    CHECK(s != 0);
    static const char *src =
        "function add(a, b)\n"
        "{\n"
        "    return a + b\n"
        "}\n"
        "function greet()\n"
        "{\n"
        "    return \"hello\"\n"
        "}\n";
    CHECK(cosmic_session_compile_source(s, "call.cos", src, strlen(src)) == 0);
    CosmicValueSpec args[2];
    memset(args, 0, sizeof(args));
    args[0].kind = COSMIC_VK_INT;
    args[0].i = 20;
    args[1].kind = COSMIC_VK_INT;
    args[1].i = 22;
    CosmicValueSpec out;
    CHECK(cosmic_session_call(s, "add", args, 2, &out) == 0);
    CHECK(out.kind == COSMIC_VK_INT && out.i == 42);
    out.kind = 0;
    CHECK(cosmic_session_call(s, "greet", NULL, 0, &out) == 0);
    CHECK(out.kind == COSMIC_VK_TEXT && out.text && strcmp(out.text, "hello") == 0);
    CHECK(cosmic_session_call(s, "nope", NULL, 0, &out) != 0);
    CHECK(cosmic_session_free(s) == 0);
}

#ifdef _WIN32
static DWORD WINAPI stop_thread_proc(LPVOID p) {
    CosmicSession s = *(CosmicSession *)p;
    Sleep(70);
    cosmic_session_request_stop(s);
    return 0;
}
#else
static void *stop_thread_proc(void *p) {
    CosmicSession s = *(CosmicSession *)p;
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 70 * 1000 * 1000;
    nanosleep(&ts, NULL);
    cosmic_session_request_stop(s);
    return NULL;
}
#endif

static void test_stop_reset_recover(void) {
    OutCap cap;
    memset(&cap, 0, sizeof(cap));
    CosmicHostTable h = make_host(&cap, cap_write, NULL, NULL, 0);
    CosmicRunOptions o = make_opts(2, -1);
    CosmicSession s = cosmic_session_new(&o, &h);
    CHECK(s != 0);
    static const char *spin =
        "#%math = int64\n"
        "function spin()\n"
        "{\n"
        "    let i = 0\n"
        "    while (i < 1000000000)\n"
        "    {\n"
        "        set i = i + 1\n"
        "    }\n"
        "    return i\n"
        "}\n"
        "print(spin())\n";
    CHECK(cosmic_session_compile_source(s, "spin.cos", spin, strlen(spin)) == 0);
    CosmicSession stop_arg = s;
#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 0, stop_thread_proc, &stop_arg, 0, NULL);
    CHECK(th != NULL);
#else
    pthread_t th;
    CHECK(pthread_create(&th, NULL, stop_thread_proc, &stop_arg) == 0);
#endif
    CHECK(cosmic_session_run(s) == COSMIC_RUN_STOPPED);
    const CosmicRunResult *r = cosmic_session_result(s);
    CHECK(r != NULL && cosmic_result_status(r) == COSMIC_RUN_STOPPED);
    CHECK(r != NULL && strstr(cosmic_result_error_message(r), "stopped") != NULL);
#ifdef _WIN32
    WaitForSingleObject(th, 5000);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif
    /* no manual reset needed: stop flag is cleared for the next run */
    cap_reset(&cap);
    static const char *after = "print(11)\n";
    CHECK(cosmic_session_compile_source(s, "after_stop.cos", after, strlen(after)) == 0);
    CHECK(cosmic_session_run(s) == COSMIC_RUN_OK);
    CHECK(strcmp(cap.buf, "11\n") == 0);
    CHECK(cosmic_session_reset(s) == COSMIC_SESSION_OK);
    CHECK(cosmic_session_request_stop(s) == COSMIC_SESSION_OK);
    CHECK(cosmic_session_free(s) == 0);
}

static void test_run_once(void) {
    char path[320];
    snprintf(path, sizeof(path), "%s%ctest_sess_once_%u.cos", g_dir,
#ifdef _WIN32
             '\\',
#else
             '/',
#endif
             (unsigned)time(NULL));
    write_file(path, "print(9)\n");
    OutCap cap;
    memset(&cap, 0, sizeof(cap));
    CosmicHostTable h = make_host(&cap, cap_write, NULL, NULL, 0);
    CosmicRunOptions o = make_opts(0, -1);
    CosmicRunSummary sum;
    memset(&sum, 0, sizeof(sum));
    sum.struct_size = sizeof(sum);
    int rc = cosmic_run_once(path, &h, &o, &sum);
    CHECK(rc == COSMIC_RUN_OK);
    CHECK(sum.status == COSMIC_RUN_OK);
    CHECK(strstr(cap.buf, "9") != NULL);
    remove(path);

    memset(&sum, 0, sizeof(sum));
    sum.struct_size = sizeof(sum);
    rc = cosmic_run_once("definitely_not_here_session.cos", &h, &o, &sum);
    CHECK(rc != COSMIC_RUN_OK);
    CHECK(sum.diagnostic_count >= 0);
}

int main(void) {
    make_paths();
    write_fixtures();
    test_abi_and_basic();
    test_files_hop_and_snapshots();
    test_runtime_error_mapping();
    test_strict_opt_cwd_argv();
    test_host_functions();
    test_call_into_cos();
    test_stop_reset_recover();
    test_run_once();
    cleanup_fixtures();
    if (failures == 0) printf("test_session: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
