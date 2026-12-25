/* v22.2: Linux x86-64 AOT runtime entry point.
 *
 * cosmicrt is linked as a complete static non-PIE executable (libc crt runs
 * first). `cosmic build --x64` copies its PT_LOAD segments into the output ELF
 * at the same virtual addresses, patches the config slot below to point at the
 * generated code, and lets the normal crt `_start` reach `main` here. */
#include "vm.h"
#include <stdint.h>
#include <stdio.h>

#define COSMIC_ELF_MAGIC 0x434F534D49434C46ULL /* "COSMICLF" */

/* 8 x u64 slot defined in rt_exports.c (kept in .data so the AOT compiler can
 * patch the file): magic, entry, cbc, cbc_len, pc_map, code_base, rdata_base. */
extern uint64_t cosmic_rt_elf_config[8];

void *cosmic_rt_vm_new(const unsigned char *cbc, uint32_t len, char **err);
void cosmic_rt_vm_free(void *vm);
int cosmic_rt_run(void *vm_ptr, void (*entry)(void *), const uint32_t *pc_map,
                  const void *code_base, int *exit_code);

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (cosmic_rt_elf_config[0] != COSMIC_ELF_MAGIC) {
        fprintf(stderr, "cosmic: this executable is not a patched AOT image\n");
        return 2;
    }
    char *err = NULL;
    void *vm = cosmic_rt_vm_new((const unsigned char *)(uintptr_t)cosmic_rt_elf_config[2],
                                (uint32_t)cosmic_rt_elf_config[3], &err);
    if (!vm) {
        fprintf(stderr, "cosmic: %s\n", err ? err : "invalid bytecode");
        return 1;
    }
    int exit_code = 0;
    int rc = cosmic_rt_run(vm, (void (*)(void *))(uintptr_t)cosmic_rt_elf_config[1],
                           (const uint32_t *)(uintptr_t)cosmic_rt_elf_config[4],
                           (const void *)(uintptr_t)cosmic_rt_elf_config[5], &exit_code);
    cosmic_rt_vm_free(vm);
    return rc ? 1 : exit_code;
}
