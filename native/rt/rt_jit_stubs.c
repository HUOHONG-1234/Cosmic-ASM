/* v12 Tabby Cat: cosmicrt 镜像里没有 JIT/发射器，这里给 vm.c 引用的 vm_jit_* 提供空桩。 */
#include "vm.h"
#include "jit.h"
#include <stdint.h>

#ifdef COSMIC_RT_BUILD
/* -nostartfiles 构建：libmingwex 的 misc.o 引用了 atexit，这里给个空桩。
 * 只有 cosmicrt 镜像需要它；别处（如 -DCOSMIC_EMBED_NO_JIT 的嵌入库）不能覆盖 CRT 的 atexit。 */
int atexit(void (*fn)(void)) { (void)fn; return 0; }
#endif

JitRegion *vm_jit_backedge(Vm *vm, uint32_t target, uint32_t latch_pc_after) {
    (void)vm;
    (void)target;
    (void)latch_pc_after;
    return NULL;
}

int vm_jit_run(Vm *vm, JitRegion *region) {
    (void)vm;
    (void)region;
    return 1;
}

void vm_jit_configure(Vm *vm, int enabled, int threshold, int stats) {
    (void)vm;
    (void)enabled;
    (void)threshold;
    (void)stats;
}

void vm_jit_free(Vm *vm) { (void)vm; }

void vm_jit_clone_config(Vm *dst, const Vm *src) { (void)dst; (void)src; }

void vm_jit_report(Vm *vm) { (void)vm; }
