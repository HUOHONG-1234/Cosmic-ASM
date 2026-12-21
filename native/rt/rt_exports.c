/* v12 Tabby Cat: 内嵌运行时（cosmicrt 镜像）对外暴露给 AOT 生成机器码的 C ABI。
 *
 * 这个文件被编进 cosmicrt 镜像（固定 RVA、无 CRT 启动），生成 exe 的入口桩和
 * dispatch 逻辑只通过这里的函数（以及 vm.c 里的 vm_do_* 辅助）进入运行时。 */
#include "vm.h"
#include "jit.h"
#include "boot.h"
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* 让链接器有入口符号（永远不会被调用；真正的入口由生成 exe 的 PE 头指定）。 */
void cosmic_rt_entry_stub(void) {}

/* ---------- 启动计时钩子（生成代码在入口/第一条指令/退出前调用） ---------- */
void cosmic_rt_boot_begin(void) {
    boot_trace_reset();
    boot_trace_mark("entry");
}

void cosmic_rt_boot_first(void) { boot_trace_mark("first_insn"); }

void cosmic_rt_boot_end(void) {
    boot_trace_mark("done");
    boot_trace_dump("aot");
}

/* 用内嵌的 CBC1 字节码建 Vm。失败时返回 NULL，并把消息写到 *err（可为 NULL）。
 * 预分配一块栈：vm_load 本身不建栈（解释器在第一次 vm_push 时才分配），
 * 而 AOT 代码一进来就要把 r15/r12 指向 vm->stack。 */
void *cosmic_rt_vm_new(const unsigned char *cbc, uint32_t len, char **err) {
    Vm *vm = vm_load(cbc, (size_t)len, err);
    if (vm) {
        vm->stack_cap = 1024;
        vm->stack = (Value *)xcalloc(1024, sizeof(Value));
    }
    boot_trace_mark("vm_loaded");
    return vm;
}

void cosmic_rt_vm_free(void *vm) { vm_free((Vm *)vm); }

/* 执行生成的机器码，并在出错时按 trap 表恢复——语义与 vm_run 完全一致：
 * cosmic_entry(vm) 会按 vm->pc 和 pc_map 跳到对应的本机指令。
 * 返回 0 正常结束，-1 表示未捕获错误（已打印到 stderr）。 */
/* v12.2: AOT executables have no CRT startup, so their command line is read here
 * (Windows: GetCommandLineA; other platforms: /proc/self/cmdline) and split the same
 * way the shell does, skipping argv[0], into vm->prog_argc / vm->prog_argv. */
static void rt_set_arg(Vm *vm, const char *start, size_t len) {
    char *copy = (char *)xmalloc(len + 1);
    memcpy(copy, start, len);
    copy[len] = 0;
    const char **argv = (const char **)xrealloc((void *)vm->prog_argv,
                                               (size_t)(vm->prog_argc + 1) * sizeof(*argv));
    argv[vm->prog_argc++] = copy;
    vm->prog_argv = argv;
}
static void rt_split_args(Vm *vm, const char *line) {
    const char *p = line;
    int seen_first = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (!*p) break;
        const char *start = p;
        char *buf = (char *)xmalloc(strlen(p) + 1);
        size_t n = 0;
        int in_quote = 0;
        while (*p) {
            if (*p == '"') { in_quote = !in_quote; p++; continue; }
            if (!in_quote && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) break;
            buf[n++] = *p++;
        }
        (void)start;
        if (!seen_first) { seen_first = 1; free(buf); continue; }
        rt_set_arg(vm, buf, n);
        free(buf);
    }
}
static void cosmic_rt_load_args(Vm *vm) {
    if (vm->prog_argc > 0) return;
#ifdef _WIN32
    rt_split_args(vm, GetCommandLineA());
#else
    FILE *f = fopen("/proc/self/cmdline", "rb");
    if (f) {
        char *buf = (char *)xmalloc(65536);
        size_t n = fread(buf, 1, 65535, f);
        fclose(f);
        buf[n] = 0;
        int first = 1;
        size_t i = 0;
        while (i < n) {
            size_t len = strlen(buf + i);
            if (first) first = 0;
            else if (len > 0) rt_set_arg(vm, buf + i, len);
            i += len + 1;
        }
        free(buf);
    }
#endif
}

int cosmic_rt_run(void *vm_ptr, void (*entry)(void *), const uint32_t *pc_map,
                  const void *code_base, int *exit_code) {
    Vm *vm = (Vm *)vm_ptr;
    cosmic_rt_load_args(vm);
    (void)pc_map;
    (void)code_base;
    volatile int rc = 0;
    for (;;) {
        jmp_buf jb;
        vm->err_jmp = &jb;
        if (setjmp(jb) == 0) {
            entry(vm);
            vm->err_jmp = NULL;
            if (exit_code) *exit_code = vm->exit_code;
            rc = 0;
            break;
        }
        vm->err_jmp = NULL;
        if (vm->ntrap > 0) {
            Trap *t = &vm->traps[--vm->ntrap];
            vm->sp = t->sp;
            while (vm->nframes > t->nframes) vm->nframes--;
            vm->ctx = t->ctx;
            if (t->catch_pc != 0xFFFFFFFFu) {
                vm->pc = t->catch_pc;
                vm->error_flag = 0;
                continue;
            }
            if (t->finally_pc != 0xFFFFFFFFu) {
                vm->pc = t->finally_pc;
                vm->error_flag = 0;
                continue;
            }
        }
        fprintf(stderr, "line %d: %s\n", vm->error_line, vm->error_message);
        rc = -1;
        if (exit_code) *exit_code = 1;
        break;
    }
    vm->err_jmp = NULL;
    return rc;
}

/* dispatch 命中了一个不是指令边界的 pc：按 VM 的报错风格失败。 */
void cosmic_rt_bad_pc(Vm *vm, uint32_t pc) {
    vm->pc = pc;
    vm_fail(vm, "AOT dispatch: pc %u is not an instruction boundary", pc);
}
