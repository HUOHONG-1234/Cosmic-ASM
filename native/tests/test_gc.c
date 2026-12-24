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
    if (cosmic_compile_source(src, "<gc_test>", &bytes, &len, &diag) != 0) {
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
    char out[4096], err[1024];
    const char *src =
        "print(gc_is_lazy())\n"
        "print(gc_lazy(1))\n"
        "print(gc_is_lazy())\n"
        "gc_pin({a})\n"
        "gc_pin({a})\n"
        "gc_pin({b})\n"
        "print(gc_pinned_count())\n"
        "gc_unpin({a})\n"
        "print(gc_pinned_count())\n"
        "gc_unpin({a})\n"
        "gc_unpin({b})\n"
        "print(gc_pinned_count())\n"
        "The_world(stop)\n"
        "The_world(force)\n"
        "The_world(start)\n"
        "gc_collect()\n"
        "print(gc_lazy(0))\n"
        "print(gc_is_lazy())\n";
    CHECK(run_source(src, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "0\n1\n1\n3\n2\n0\n0\n0\n") != NULL);

    const char *strict_src =
        "#%strict = on\n"
        "print(gc_lazy(1))\n"
        "print(gc_is_lazy())\n"
        "gc_collect()\n";
    CHECK(run_source(strict_src, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(strstr(out, "1\n1\n") != NULL);

    const char *forbidden =
        "#%strict = on\n"
        "gc_pin({x})\n";
    CHECK(run_source(forbidden, out, sizeof(out), err, sizeof(err)) != 0);
    CHECK(strstr(err, "gc_pin is forbidden") != NULL);

    if (failures) { fprintf(stderr, "test_gc: %d failure(s)\n", failures); return 1; }
    printf("test_gc: ok\n");
    return 0;
}
