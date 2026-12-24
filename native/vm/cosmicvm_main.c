#include "vm.h"
#include "jit.h"
#include "boot.h"
#include <stdio.h>
#include <string.h>

static void print_usage(FILE *out) {
    fputs(
        "usage: cosmicvm <file.cbc> [options] [-- program-args...]\n"
        "\n"
        "Run CBC2 bytecode (hybrid stack + frame-slot ISA; CBC1 ESU legacy readable).\n"
        "  --tolerant               enable tolerant mode (warnings + fallback values)\n"
        "  --no-warnings            suppress runtime warnings\n"
        "  --no-external-commands   reject bash statements\n"
        "  --no-input               reject ask statements\n"
        "  --max-loop-iterations N  safety limit for loops/blocks\n"
        "  --jit / --no-jit         enable (default) or disable the v12 loop JIT\n"
        "  --jit-threshold N        back-edge count before a loop is compiled (default 200)\n"
        "  --jit-stats              print JIT statistics to stderr at exit\n"
        "  --boot-trace             print in-process startup timings to stderr\n"
        "\n"
        "Arguments after the bytecode file (or after `--`) are visible to the\n"
        "program through args_count() / args_at(i).\n", out);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--boot-trace") == 0) boot_trace_force_enable();
    }
    boot_trace_reset();
    boot_trace_mark("entry");
    const char *path = NULL;
    int no_external = 0, no_input = 0;
    int tolerant = 0, no_warnings = 0;
    long max_loop = 0;
    int jit = 1, jit_stats = 0, jit_threshold = 200;
    /* v12.2: everything after the bytecode file (or after `--`) is a program argument */
    int prog_argc = 0;
    const char **prog_argv = NULL;
    int literal = 0;
    for (int i = 1; i < argc; i++) {
        if (!literal && strcmp(argv[i], "--") == 0) { literal = 1; continue; }
        if (!literal) {
            if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) { print_usage(stdout); return 0; }
            else if (strcmp(argv[i], "--no-external-commands") == 0) no_external = 1;
            else if (strcmp(argv[i], "--no-input") == 0) no_input = 1;
            else if (strcmp(argv[i], "--tolerant") == 0) tolerant = 1;
            else if (strcmp(argv[i], "--no-warnings") == 0) no_warnings = 1;
            else if (strcmp(argv[i], "--jit") == 0) jit = 1;
            else if (strcmp(argv[i], "--no-jit") == 0) jit = 0;
            else if (strcmp(argv[i], "--jit-stats") == 0) jit_stats = 1;
            else if (strcmp(argv[i], "--jit-threshold") == 0) {
                if (i + 1 >= argc) { fprintf(stderr, "cosmicvm: missing value for --jit-threshold\n"); return 2; }
                jit_threshold = atoi(argv[++i]);
            }
            else if (strcmp(argv[i], "--max-loop-iterations") == 0) {
                if (i + 1 >= argc) { fprintf(stderr, "cosmicvm: missing value for --max-loop-iterations\n"); return 2; }
                max_loop = atol(argv[++i]);
            }
            else if (strcmp(argv[i], "--boot-trace") == 0) boot_trace_force_enable();
            else if (argv[i][0] == '-') { fprintf(stderr, "cosmicvm: unknown option '%s'\n", argv[i]); return 2; }
        }
        if (!path) { path = argv[i]; continue; }
        prog_argv = (const char **)xrealloc(prog_argv, (size_t)(prog_argc + 1) * sizeof(*prog_argv));
        prog_argv[prog_argc++] = argv[i];
    }
    if (!path) { print_usage(stderr); return 2; }
    size_t len = 0;
    char *data = read_file_text(path, &len);
    if (!data) { fprintf(stderr, "cosmicvm: cannot read %s\n", path); return 1; }
    boot_trace_mark("read");
    char *err = NULL;
    Vm *vm = vm_load((const unsigned char *)data, len, &err);
    if (!vm) {
        fprintf(stderr, "cosmicvm: %s\n", err ? err : "invalid bytecode");
        free(err); free(data);
        return 1;
    }
    boot_trace_mark("loaded");
    if (vm->strict && (vm->tolerant || tolerant)) {
        fprintf(stderr, "cosmicvm: strict and tolerant are mutually exclusive\n");
        vm_free(vm); free(data);
        return 1;
    }
    if (tolerant) vm_set_tolerant(vm, 1);
    if (no_warnings) vm_set_no_warnings(vm, 1);
    vm->allow_external_commands = !no_external;
    vm->no_input = no_input;
    vm->max_loop_iterations = max_loop;
    vm->prog_argc = prog_argc;
    vm->prog_argv = prog_argv;
    vm_jit_configure(vm, jit, jit_threshold, jit_stats);
    int exit_code = 0;
    boot_trace_mark("run");
    int rc = vm_run(vm, &exit_code, &err);
    boot_trace_mark("done");
    boot_trace_dump("cosmicvm");
    vm_jit_report(vm);
    if (rc != 0) {
        fprintf(stderr, "%s\n", err ? err : "runtime error");
        free(err);
        free(data);
        return 1;
    }
    free(data);
    return exit_code;
}
