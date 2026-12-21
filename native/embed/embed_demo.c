/* embed_demo.c — a minimal host program for the v12.1 embeddable VM.
 *
 * Build (Linux, from the cosmic-embed-* bundle):
 *   cc embed_demo.c -I../include -L../lib -lcosmic_vm -o embed_demo
 *   LD_LIBRARY_PATH=../lib ./embed_demo program.cbc
 * Build (Windows, MinGW):
 *   gcc embed_demo.c -I..\include ..\lib\libcosmic_vm.a -o embed_demo.exe
 *   embed_demo.exe program.cbc
 *
 * The bundle also ships a CMake package config:
 *   find_package(cosmic_vm REQUIRED)
 *   target_link_libraries(app PRIVATE cosmic_vm::cosmic_vm_shared)
 */
#include "cosmic/vm.h"

#include <stdio.h>
#include <string.h>

static void on_write(void *ud, const char *bytes, size_t len) {
    (void)ud;
    fwrite(bytes, 1, len, stdout);
}

/* A host function callable from `.cos` as `host_add(a, b)`. */
static int host_add(CosmicVm *vm, void *ud, const CosmicValue *const *args, size_t argc,
                    CosmicValue **result) {
    (void)vm;
    (void)ud;
    if (argc != 2) {
        cosmic_vm_raise(vm, "host_add expects 2 arguments");
        return 1;
    }
    int ok_a = 0, ok_b = 0;
    int64_t a = cosmic_value_as_int(args[0], &ok_a);
    int64_t b = cosmic_value_as_int(args[1], &ok_b);
    if (!ok_a || !ok_b) {
        cosmic_vm_raise(vm, "host_add expects numbers");
        return 1;
    }
    *result = cosmic_value_int(a + b);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <program.cbc>\n", argv[0]);
        return 2;
    }
    CosmicVm *vm = cosmic_vm_new();
    CosmicHooks hooks = { NULL, on_write, NULL, NULL };
    cosmic_vm_set_hooks(vm, &hooks);
    cosmic_vm_register(vm, "host_add", host_add, NULL);

    int rc = cosmic_vm_load_file(vm, argv[1]);
    if (rc == COSMIC_OK) rc = cosmic_vm_run(vm, NULL);
    if (rc != COSMIC_OK) {
        fprintf(stderr, "error: %s\n", cosmic_vm_last_error(vm));
        cosmic_vm_free(vm);
        return 1;
    }

    /* Call a `.cos` function by name with plain C values, no stack involved. */
    if (cosmic_vm_has_function(vm, "triple")) {
        CosmicValue *arg = cosmic_value_int(21);
        CosmicValue *out = NULL;
        if (cosmic_vm_call(vm, "triple", (const CosmicValue *const *)&arg, 1, &out) == COSMIC_OK) {
            int ok = 0;
            printf("triple(21) = %lld\n", (long long)cosmic_value_as_int(out, &ok));
            cosmic_value_free(out);
        }
        cosmic_value_free(arg);
    }

    cosmic_vm_free(vm);
    return 0;
}
