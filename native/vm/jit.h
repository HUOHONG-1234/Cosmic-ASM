#ifndef COSMIC_VM_JIT_H
#define COSMIC_VM_JIT_H

#include <stdint.h>

/* v12 混合 JIT：把热循环（数值 float64 子集）编译成 x86-64 机器码，
 * 复杂操作码留在解释器里（编译期拒绝，不生成半吊子代码）。 */

typedef struct JitRegion JitRegion;
typedef struct Vm Vm;

/* 打开/关闭 JIT；threshold 是同一循环回边多少次后尝试编译。 */
void vm_jit_configure(Vm *vm, int enabled, int threshold, int stats);
void vm_jit_free(Vm *vm);

/* v22.3: 把 src 的 JIT 开关/阈值/统计配置复制到 dst（dst 是新载入的 VM，
 * 例如 task worker）。src 没开 JIT 时什么都不做。 */
void vm_jit_clone_config(Vm *dst, const Vm *src);

/* 每次执行到向后跳转（回边）时由解释器调用。返回可执行的区域，或 NULL。 */
JitRegion *vm_jit_backedge(Vm *vm, uint32_t target, uint32_t latch_pc_after);

/* 运行已编译区域；返回 0 正常跑完循环（vm->pc 指向循环之后），
 * 返回 1 表示中途 deopt（vm->pc 指向需要由解释器接着执行的那条指令）。 */
int vm_jit_run(Vm *vm, JitRegion *region);

void vm_jit_report(Vm *vm);

#endif
