#include "front.h"
#include "vm.h"

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static int run_source(const char *src, char *out, size_t outsz, char *err, size_t errsz) {
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = {0, NULL, NULL};
    out[0] = 0; err[0] = 0;
    if (cosmic_compile_source(src, "<task_test>", &bytes, &len, &diag) != 0) {
        snprintf(err, errsz, "line %d: %s", diag.line, diag.message ? diag.message : "compile error");
        front_diag_free(&diag);
        return -1;
    }
    char *load_err = NULL;
    Vm *vm = vm_load(bytes, len, &load_err);
    if (!vm) {
        snprintf(err, errsz, "%s", load_err ? load_err : "load failed");
        free(load_err); free(bytes); front_diag_free(&diag);
        return -1;
    }
    FILE *sink = tmpfile();
    vm->out = sink;
    vm->errout = sink;
    vm->allow_external_commands = 0;
    vm->no_input = 1;
    char *run_err = NULL;
    int exit_code = 0;
    int rc = vm_run(vm, &exit_code, &run_err);
    if (run_err) { snprintf(err, errsz, "%s", run_err); free(run_err); }
    if (sink) {
        rewind(sink);
        size_t n = fread(out, 1, outsz - 1, sink);
        out[n] = 0;
        fclose(sink);
    }
    vm_free(vm);
    free(bytes);
    front_diag_free(&diag);
    return rc;
}

int main(void) {
    char out[8192], err[1024];
    const char *basic =
        "function worker(ch, n)\n{\n"
        "    chan_send(ch, text_concat(\"v\", to_text(n * 2)))\n"
        "    return n + 1\n"
        "}\n"
        "var ch = chan_new(0)\n"
        "var t = task_start(\"worker\", ch, 21)\n"
        "print(chan_recv(ch))\n"
        "print(task_wait(t))\n"
        "print(task_status(t))\n"
        "task_release(t)\n"
        "print(task_count())\n";
    CHECK(run_source(basic, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "v42\n22\ndone\n0\n") != NULL);

    const char *atomic_src =
        "var a = atomic_new(0)\n"
        "function bump(a)\n{\n"
        "    let i = 0\n"
        "    while (i < 300)\n    {\n"
        "        atomic_add(a, 1)\n"
        "        set i = i + 1\n"
        "    }\n"
        "    return atomic_get(a)\n"
        "}\n"
        "var t1 = task_start(\"bump\", a)\n"
        "var t2 = task_start(\"bump\", a)\n"
        "task_wait(t1)\n"
        "task_wait(t2)\n"
        "print(atomic_get(a))\n"
        "print(atomic_cas(a, 600, 7))\n"
        "print(atomic_get(a))\n"
        "var m = mutex_new()\n"
        "mutex_lock(m)\n"
        "print(mutex_try_lock(m))\n"
        "mutex_unlock(m)\n"
        "print(mutex_try_lock(m))\n"
        "mutex_unlock(m)\n";
    CHECK(run_source(atomic_src, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "600\n600\n7\n0\n1\n") != NULL);

    const char *cancel_src =
        "function nap()\n{\n    await(5000)\n    return 1\n}\n"
        "var t = task_start(\"nap\")\n"
        "await(20)\n"
        "print(task_status(t))\n"
        "task_cancel(t)\n"
        "await(80)\n"
        "print(task_status(t))\n"
        "print(task_error(t))\n"
        "task_release(t)\n";
    CHECK(run_source(cancel_src, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "running\nstopped\n") != NULL);

    const char *error_src =
        "function bad()\n{\n    return nope()\n}\n"
        "var t = task_start(\"bad\")\n"
        "await(50)\n"
        "print(task_status(t))\n"
        "print(strlen(task_error(t)) > 0)\n"
        "task_release(t)\n";
    CHECK(run_source(error_src, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "error\n1\n") != NULL);

    const char *chan_src =
        "var ch = chan_new(2)\n"
        "chan_send(ch, 10)\n"
        "chan_send(ch, 20)\n"
        "print(chan_len(ch))\n"
        "print(chan_try_recv(ch))\n"
        "chan_close(ch)\n"
        "print(chan_recv(ch))\n"
        "print(is_none(chan_recv(ch)))\n";
    CHECK(run_source(chan_src, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "2\n10\n20\n1\n") != NULL);

    const char *deep_src =
        "function echo(a)\n{\n    return a\n}\n"
        "var arr = array_fill(3, 1)\n"
        "var t = task_start(\"echo\", arr)\n"
        "var r = task_wait(t)\n"
        "print(array_sum(r))\n";
    CHECK(run_source(deep_src, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "3\n") != NULL);

    const char *missing =
        "var t = task_start(\"does_not_exist\")\n";
    CHECK(run_source(missing, out, sizeof(out), err, sizeof(err)) != 0);
    CHECK(strstr(err, "unknown task function") != NULL);

    if (failures) { fprintf(stderr, "test_task: %d failure(s)\n", failures); return 1; }
    printf("test_task: ok\n");
    return 0;
}
