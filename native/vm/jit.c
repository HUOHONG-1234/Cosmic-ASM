/* v12 混合 JIT：把热循环编译成 x86-64 机器码。
 *
 * 触发：解释器执行到向后跳转（回边）时调用 vm_jit_backedge；同一循环回边次数达到阈值后
 * 尝试把 [header, latch) 整段循环编译成机器码。只有数值（float64 语义）操作码被内联，
 * 其余（文本/数组/调用/打印/异常/嵌套块…）会让该循环永久留在解释器里。
 *
 * 运行时值仍是 VM 的 16 字节 tagged Value（tag 在 +0，数据在 +8），JIT 代码直接读写
 * vm->stack；sp 缓存在 r12，退回解释器前写回 vm->sp。值类型不符（例如本应是数值却是文本）
 * 时 deopt：把 vm->pc 指到出问题的那条字节码，交回解释器重新执行（报错与原来完全一致）。 */
#include "jit.h"
#include "vm.h"
#include "x64.h"
#include "numloop.h"
#include "numloop_codegen.h"
#include "nir.h"
#include "cpu.h"
#include "disasm.h"
#include "feedback.h"
#include "v22loop.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define JIT_ABI_ARG0 X64_RCX
#define JIT_ABI_ARG1 X64_RDX
#define JIT_ABI_ARG2 X64_R8
#define JIT_ABI_ARG3 X64_R9
#else
#include <sys/mman.h>
#define JIT_ABI_ARG0 X64_RDI
#define JIT_ABI_ARG1 X64_RSI
#define JIT_ABI_ARG2 X64_RDX
#define JIT_ABI_ARG3 X64_RCX
#endif

#define JIT_MAX_GLOBALS 64
#define JIT_MAX_INSNS 8192
#define JIT_DEOPT_LIMIT 8

#define VTAG_OFF ((int32_t)offsetof(Value, tag))
#define VDATA_OFF ((int32_t)offsetof(Value, u))
#define VS ((int32_t)sizeof(Value))

typedef struct {
    uint32_t pc;
    unsigned char op;
    uint32_t a, b;
    int64_t imm;
    uint32_t next;
    int depth;
    int label;
} JitInsn;

struct JitRegion {
    uint32_t start_pc, end_pc;
    int compiled; /* 0 未编译, 1 已编译, -1 放弃 */
    int hot_count;
    int deopt_count;
    int compile_attempts; /* v22: bounded retries instead of one-shot abandon */
    int retry_at;
    void *code;
    size_t code_size;
    int max_depth;
    int uses_locals;
    int nglobals;
    uint32_t global_const[JIT_MAX_GLOBALS];
    VarDef *global_ptrs[JIT_MAX_GLOBALS];
    NumLoopInfo *numloop; /* v17: numeric register loop (NULL = generic JIT) */
    struct VmFeedbackRegion *feedback; /* v22: runtime type feedback */
};

typedef struct JitState {
    int enabled;
    int threshold;
    int stats;
    JitRegion **regions; /* 按 pc 索引 */
    size_t region_slots;
    long long compiled_count;
    long long exec_count;
    long long deopt_count;
} JitState;

/* ---------- 可执行内存 ---------- */

static void *exec_alloc(size_t size, void **handle_out) {
#ifdef _WIN32
    void *memory = VirtualAlloc(NULL, size ? size : 1, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!memory) return NULL;
    *handle_out = NULL;
    return memory;
#else
    void *memory = mmap(NULL, size ? size : 1, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return NULL;
    *handle_out = NULL;
    return memory;
#endif
}

static void exec_protect_read(void *memory, size_t size) {
#ifdef _WIN32
    DWORD old = 0;
    VirtualProtect(memory, size ? size : 1, PAGE_EXECUTE_READ, &old);
#else
    if (memory && size) mprotect(memory, size, PROT_READ | PROT_EXEC);
#endif
}

static void exec_free(void *memory, size_t size) {
#ifdef _WIN32
    (void)size;
    VirtualFree(memory, 0, MEM_RELEASE);
#else
    if (memory) munmap(memory, size ? size : 1);
#endif
}

/* ---------- 给 JIT 代码调用的 C 辅助函数 ---------- */

static const char *jit_text(Vm *vm, uint32_t index) {
    if (index >= vm->const_count) return NULL;
    uint32_t off = vm->const_off[index];
    const unsigned char *p = vm->data + off;
    if (*p != CONST_TEXT && *p != CONST_BIGINT) return NULL;
    return vm_const_text(vm, index);
}

static void jit_bind_globals(JitRegion *region, Vm *vm) {
    for (int i = 0; i < region->nglobals; ++i) {
        const char *name = jit_text(vm, region->global_const[i]);
        region->global_ptrs[i] = name ? vm_find_var(vm->ctx, name) : NULL;
    }
}

static int jit_debug_enabled(void) {
    static int cached = -1;
    if (cached < 0) cached = getenv("COSMIC_JIT_DEBUG") != NULL ? 1 : 0;
    return cached;
}

static double jit_round_precision(Vm *vm, double value) {
    if (!isfinite(value)) return value;
    int precision = vm->precision;
    if (precision < 1) precision = 1;
    if (precision > 17) precision = 17;
    if (precision >= 17) return value; /* "%.17g" 起任何 double 都能原样往返 */
    if (value == floor(value) && value > -1e17 && value < 1e17) {
        double limit = 1.0;
        for (int i = 0; i < precision; ++i) limit *= 10.0;
        if (value > -limit && value < limit) return value;
    }
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.*g", precision, value);
    return strtod(buffer, NULL);
}

/* OP_SET_LAST：弹出栈顶，校验并四舍五入到 precision，设为 last。返回非 0 表示 deopt。 */
int jit_set_last(Vm *vm) {
    if (vm->sp < 1) return 1;
    Value value = vm->stack[vm->sp - 1];
    if (value.tag == V_INT) {
        vm->sp--;
        vm_set_last(vm, LAST_OK, value, 1);
        return 0;
    }
    if (value.tag == V_FLOAT) {
        if (!isfinite(value.u.f)) return 1; /* 交给解释器报 not finite */
        value.u.f = jit_round_precision(vm, value.u.f);
        vm->sp--;
        vm_set_last(vm, LAST_OK, value, 1);
        return 0;
    }
    return 1;
}

/* OP_STORE_GLOBAL：写全局并刷新 last；命中缓存槽时不做名字查找与重新绑定。 */
void jit_store_global(JitRegion *region, Vm *vm, uint32_t slot, const Value *value) {
    Value copy = *value;
    VarDef *target = slot < JIT_MAX_GLOBALS ? region->global_ptrs[slot] : NULL;
    if (jit_debug_enabled() && slot < JIT_MAX_GLOBALS) {
        const char *name = jit_text(vm, region->global_const[slot]);
        fprintf(stderr, "[jit] store_global %s tag=%d int=%lld sp=%d\n", name ? name : "?", (int)copy.tag,
                (long long)copy.u.i, vm->sp);
    }
    if (!target) {
        const char *name = jit_text(vm, region->global_const[slot]);
        vm_set_var(vm->ctx, name ? name : "", copy, NULL);
        jit_bind_globals(region, vm);
    } else {
        target->value = copy;
        target->state = 1;
    }
    vm->last_status = LAST_OK;
    vm->last_value = copy;
    vm->last_has = 1;
}

/* 该 OP_CALL 是否是可内联调用的内置函数（用户函数/未知函数都不行）。 */
static int jit_builtin_ok(Vm *vm, uint32_t name_idx, uint32_t argc) {
    if (argc > 8) return 0;
    int fi = -1;
    BuiltinFn bf = NULL;
    return vm_resolve_call(vm, name_idx, &fi, &bf) == 2;
}

/* OP_CALL：调用内置函数（数学/杂项）。用户函数与未知函数返回非 0 → deopt 交回解释器。 */
int jit_call_builtin(Vm *vm, uint32_t name_idx, uint32_t argc) {
    if (argc > 8) return 1;
    int fi = -1;
    BuiltinFn bf = NULL;
    if (vm_resolve_call(vm, name_idx, &fi, &bf) != 2) return 1;
    Value args[8];
    for (uint32_t i = 0; i < argc; ++i) args[i] = vm->stack[vm->sp - (int)argc + (int)i];
    Value result = vm_builtin_call(vm, bf, args, (int)argc);
    vm->sp -= (int)argc;
    vm_push(vm, result);
    if (vm->gc_due) vm_gc_maybe(vm);
    return 0;
}

Value *jit_current_locals(Vm *vm) {
    if (vm->nframes <= 0) return NULL;
    return vm->frames[vm->nframes - 1].locals;
}

/* ---------- 状态管理 ---------- */

void vm_jit_configure(Vm *vm, int enabled, int threshold, int stats) {
    JitState *state = (JitState *)vm->jit;
    if (!enabled) {
        if (state) state->enabled = 0;
        return;
    }
    if (!state) {
        state = (JitState *)xcalloc(1, sizeof(JitState));
        /* the pc -> region table is allocated on the first hot backedge so that
         * programs that never loop pay nothing at startup */
        state->region_slots = vm->code_len ? vm->code_len : 1;
        vm->jit = state;
    }
    state->enabled = 1;
    if (threshold > 0) state->threshold = threshold;
    if (state->threshold <= 0) state->threshold = 200;
    if (stats) state->stats = 1;
}

/* v22.3: a task worker gets a freshly loaded Vm whose JitState is NULL, so it
 * would silently run in the interpreter.  Copy the parent's JIT configuration
 * (enabled / threshold / stats) so workers compile loops like the main VM. */
void vm_jit_clone_config(Vm *dst, const Vm *src) {
    if (!dst || !src) return;
    const JitState *s = (const JitState *)src->jit;
    if (!s || !s->enabled) return;
    vm_jit_configure(dst, 1, s->threshold, s->stats);
}

void vm_jit_free(Vm *vm) {
    JitState *state = (JitState *)vm->jit;
    if (!state) return;
    for (size_t i = 0; state->regions && i < state->region_slots; ++i) {
        JitRegion *region = state->regions[i];
        if (!region) continue;
        if (region->code) exec_free(region->code, region->code_size);
        if (region->numloop) { numloop_free(region->numloop); free(region->numloop); }
        free(region);
    }
    free(state->regions);
    free(state);
    vm->jit = NULL;
}

void vm_jit_report(Vm *vm) {
    JitState *state = (JitState *)vm->jit;
    if (!state || !state->stats) return;
    fprintf(stderr, "[jit] compiled=%lld execs=%lld deopts=%lld threshold=%d\n",
            state->compiled_count, state->exec_count, state->deopt_count, state->threshold);
    if (vm->feedback) feedback_report((VmFeedback *)vm->feedback, stderr);
}

static void jit_ensure_stack(Vm *vm, int need) {
    if (need <= vm->stack_cap) return;
    int cap = vm->stack_cap ? vm->stack_cap : 256;
    while (cap < need) cap *= 2;
    vm->stack = (Value *)xrealloc(vm->stack, (size_t)cap * sizeof(Value));
    vm->stack_cap = cap;
}

/* ---------- 编译期 ---------- */

typedef struct {
    Vm *vm;
    JitRegion *region;
    X64Buf *b;
    JitInsn *insns;
    int ninsns;
    int label_exit;
    int label_deopt;
    int label_epilogue;
    int func_locals;
} JitCompile;

static void emit_deopt_at(JitCompile *jc, uint32_t pc) {
    x64_mov_mi64(jc->b, X64_RBX, (int32_t)offsetof(Vm, pc), (int64_t)pc);
    x64_jmp(jc->b, jc->label_deopt);
}

static void emit_push_imm(JitCompile *jc, int tag, uint64_t bits) {
    X64Buf *b = jc->b;
    x64_mov_mi64(b, X64_R12, VTAG_OFF, tag);
    x64_mov_abs(b, X64_RAX, bits);
    x64_mov_mr(b, X64_R12, VDATA_OFF, X64_RAX);
    x64_add_ri(b, X64_R12, VS);
}

static void emit_copy_value(X64Buf *b, int dst_base, int32_t dst_disp, int src_base, int32_t src_disp) {
    /* 临时寄存器用 RCX：src_base 可能是 RAX（VarDef 指针），不能被写坏 */
    for (int offset = 0; offset < VS; offset += 8) {
        x64_mov_rm(b, X64_RCX, src_base, src_disp + offset);
        x64_mov_mr(b, dst_base, dst_disp + offset, X64_RCX);
    }
}

/* 把 [base+disp] 的数值 Value 载入 xmm；类型不符（或要求排除 V_INT 时）deopt。 */
static void emit_load_number(JitCompile *jc, int xmm, int base, int32_t disp, int reject_int, uint32_t pc) {
    X64Buf *b = jc->b;
    int is_float = x64_new_label(b);
    int is_int = x64_new_label(b);
    int done = x64_new_label(b);
    x64_mov_rm32(b, X64_RAX, base, disp + VTAG_OFF);
    x64_cmp_ri(b, X64_RAX, V_FLOAT);
    x64_jcc(b, X64_CC_E, is_float);
    x64_cmp_ri(b, X64_RAX, V_INT);
    x64_jcc(b, X64_CC_E, is_int);
    emit_deopt_at(jc, pc);
    x64_bind(b, is_float);
    x64_movsd_xm(b, xmm, base, disp + VDATA_OFF);
    x64_jmp(b, done);
    x64_bind(b, is_int);
    if (reject_int) emit_deopt_at(jc, pc);
    x64_mov_rm(b, X64_RAX, base, disp + VDATA_OFF);
    x64_cvtsi2sd(b, xmm, X64_RAX);
    x64_bind(b, done);
}

/* 计算 [base+disp] 的真假值到 eax（0/1）；非数值 deopt。 */
static void emit_truthy(JitCompile *jc, int base, int32_t disp, uint32_t pc) {
    X64Buf *b = jc->b;
    int is_float = x64_new_label(b);
    int is_int = x64_new_label(b);
    int done = x64_new_label(b);
    x64_mov_rm32(b, X64_RAX, base, disp + VTAG_OFF);
    x64_cmp_ri(b, X64_RAX, V_FLOAT);
    x64_jcc(b, X64_CC_E, is_float);
    x64_cmp_ri(b, X64_RAX, V_INT);
    x64_jcc(b, X64_CC_E, is_int);
    emit_deopt_at(jc, pc);
    x64_bind(b, is_float);
    x64_movsd_xm(b, X64_XMM0, base, disp + VDATA_OFF);
    x64_xorpd(b, X64_XMM1, X64_XMM1);
    x64_ucomisd(b, X64_XMM0, X64_XMM1);
    x64_setcc_r8(b, X64_CC_NE, X64_RAX);
    x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
    x64_jmp(b, done);
    x64_bind(b, is_int);
    x64_mov_rm(b, X64_RAX, base, disp + VDATA_OFF);
    x64_test_rr(b, X64_RAX, X64_RAX);
    x64_setcc_r8(b, X64_CC_NE, X64_RAX);
    x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
    x64_bind(b, done);
}

static void emit_sync_sp(JitCompile *jc) {
    X64Buf *b = jc->b;
    x64_mov_rm(b, X64_RCX, X64_RBX, (int32_t)offsetof(Vm, stack));
    x64_mov_rr(b, X64_RAX, X64_R12);
    x64_sub_rr(b, X64_RAX, X64_RCX);
    x64_xor_rr(b, X64_RDX, X64_RDX);
    x64_mov_ri32(b, X64_RCX, VS);
    x64_div_r64(b, X64_RCX);
    x64_mov_mr32(b, X64_RBX, (int32_t)offsetof(Vm, sp), X64_RAX);
}

static void emit_reload_sp(JitCompile *jc) {
    X64Buf *b = jc->b;
    x64_mov_rm(b, X64_RAX, X64_RBX, (int32_t)offsetof(Vm, stack));
    x64_mov_rm32(b, X64_RDX, X64_RBX, (int32_t)offsetof(Vm, sp));
    x64_mov_rr(b, X64_R8, X64_RDX);
    x64_add_rr(b, X64_R8, X64_RDX);
    x64_add_rr(b, X64_R8, X64_RDX);
    x64_shl_ri(b, X64_R8, 3);
    x64_mov_rr(b, X64_R12, X64_RAX);
    x64_add_rr(b, X64_R12, X64_R8);
}

static int jit_target_label(JitCompile *jc, uint32_t target, int *ok) {
    if (target == jc->region->end_pc) {
        *ok = 1;
        return jc->label_exit;
    }
    for (int i = 0; i < jc->ninsns; ++i) {
        if (jc->insns[i].pc == target && jc->insns[i].depth >= 0) {
            *ok = 1;
            return jc->insns[i].label;
        }
    }
    *ok = 0;
    return -1;
}

static int jit_op_ok(unsigned char op) {
    switch (op) {
        case OP_NOP: case OP_MATH_MODE: case OP_PUSH_I64: case OP_PUSH_F64:
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_DUP: case OP_POP: case OP_SWAP:
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_NEG:
        case OP_LOAD_INDEX: case OP_STORE_INDEX:
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
        case OP_AND: case OP_OR: case OP_NOT:
        case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL: case OP_LOAD_LAST:
        case OP_SET_LAST: case OP_SET_LAST_NONE: case OP_SET_LAST_STATUS: case OP_MATCH_STATUS:
        case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: case OP_CALL:
            return 1;
        default:
            return 0;
    }
}

static void jit_decode(Vm *vm, uint32_t pc, JitInsn *out) {
    memset(out, 0, sizeof(*out));
    out->pc = pc;
    out->op = vm->code[pc];
    uint32_t bytes = cbc_operand_bytes(out->op);
    out->next = pc + 1 + bytes;
    const unsigned char *body = vm->code + pc + 1;
    switch (out->op) {
        case OP_PUSH_I64: {
            uint64_t raw = (uint64_t)body[0] | ((uint64_t)body[1] << 8) | ((uint64_t)body[2] << 16) |
                           ((uint64_t)body[3] << 24) | ((uint64_t)body[4] << 32) |
                           ((uint64_t)body[5] << 40) | ((uint64_t)body[6] << 48) |
                           ((uint64_t)body[7] << 56);
            out->imm = (int64_t)raw;
            break;
        }
        case OP_PUSH_F64: case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_GLOBAL:
        case OP_STORE_GLOBAL: case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
        case OP_MATCH_STATUS:
            if (bytes >= 4) out->a = cbc_get_u32(body);
            break;
        case OP_CALL:
            if (bytes >= 8) {
                out->a = cbc_get_u32(body);
                out->b = cbc_get_u32(body + 4);
            }
            break;
        case OP_MATH_MODE: case OP_SET_LAST_STATUS:
            if (bytes >= 1) out->a = body[0];
            break;
        default:
            break;
    }
}

/* v22.1: try the typed GPR/XMM loop compiler (CFG, BCE, FMA). Returns 1 when
 * it emitted and installed code; 0 lets the legacy numloop path try. */
static int jit_compile_v22_numeric(Vm *vm, JitRegion *region) {
    uint32_t start = region->start_pc, end = region->end_pc;
    if (end <= start || end > vm->code_len) return 0;
    if (vm->strict || vm->tolerant) return 0;
    if (vm->math_mode != MATH_FLOAT64 && vm->math_mode != MATH_FLOAT32 && vm->math_mode != MATH_INT64) return 0;
    int func_locals = 0;
    {
        int found = -1;
        uint32_t best_entry = 0;
        for (int i = 0; i < vm->nfuncs; ++i) {
            if (vm->funcs[i].entry <= start && vm->funcs[i].entry >= best_entry) {
                best_entry = vm->funcs[i].entry;
                found = i;
            }
        }
        if (found >= 0) func_locals = (int)vm->funcs[found].locals;
    }
    if (func_locals <= 0) return 0;
    V22FuncView *fv = (V22FuncView *)xcalloc((size_t)(vm->nfuncs ? vm->nfuncs : 1), sizeof(V22FuncView));
    for (int i = 0; i < vm->nfuncs; i++) {
        fv[i].entry = vm->funcs[i].entry;
        fv[i].argc = vm->funcs[i].argc;
        fv[i].locals = vm->funcs[i].locals;
        fv[i].flags = vm->funcs[i].flags;
        fv[i].name = vm->funcs[i].name;
    }
    V22LoopEnv env;
    memset(&env, 0, sizeof(env));
    env.data = vm->data;
    env.data_len = vm->data_len;
    env.code = vm->code;
    env.code_len = vm->code_len;
    env.const_off = vm->const_off;
    env.const_count = vm->const_count;
    env.math_mode = vm->math_mode;
    env.strict = vm->strict;
    env.tolerant = vm->tolerant;
    env.cpu_tier = vm->cpu_tier;
    env.allow_fma = vm->fma_allowed;
    env.allow_reassoc = vm->reassoc_allowed;
    env.allow_fold = vm->fold_allowed;
    env.max_slot = (uint32_t)func_locals;
    env.nfuncs = vm->nfuncs;
    env.funcs = fv;
    env.types = vm_get_typeinfo(vm);

    X64Buf buf;
    x64_init(&buf);
    int jit_tier = vm->cpu_tier >= COSMIC_CPU_V1 ? vm->cpu_tier : cosmic_cpu_host_tier();
    if (jit_tier > COSMIC_CPU_V2B) jit_tier = COSMIC_CPU_V2B;
    if (jit_tier < COSMIC_CPU_V1) jit_tier = COSMIC_CPU_V1;
    buf.cpu_tier = jit_tier;
    buf.allow_fma = vm->fma_allowed;
    x64_push(&buf, X64_RBX);
    x64_push(&buf, X64_R12);
    x64_push(&buf, X64_R13);
    x64_mov_rr(&buf, X64_RBX, JIT_ABI_ARG0);
    int l_guard_fail = x64_new_label(&buf);
    int l_exit_dispatch = x64_new_label(&buf);
    int l_deopt_dispatch = x64_new_label(&buf);
    int l_epilogue = x64_new_label(&buf);
    NumLoopCodegen cg;
    memset(&cg, 0, sizeof(cg));
    cg.b = &buf;
    cg.reg_vm = X64_RBX;
    cg.reg_locals = X64_R12;
    cg.reg_stack = X64_R13;
    cg.label_guard_fail = l_guard_fail;
    cg.label_exit_dispatch = l_exit_dispatch;
    cg.label_deopt_dispatch = l_deopt_dispatch;
    cg.cpu_tier = jit_tier;
    cg.allow_fma = vm->fma_allowed;
    cg.allow_reassoc = vm->reassoc_allowed;
    int max_depth = 0;
    int emitted = 0;
    if (vm->fold_allowed) {
        int md = 0;
        /* the region is entered at its header, so the collapsed whole-loop
         * form sees the same clean state as the interpreter does */
        emitted = v22_emit_nested_collapse(&env, start, end, &cg, &md);
        if (emitted) max_depth = md;
    }
    if (!emitted) emitted = v22_emit_loop(&env, start, end, &cg, &max_depth);
    free(fv);
    if (!emitted) { x64_free(&buf); return 0; }
    x64_bind(&buf, l_exit_dispatch);
    x64_mov_ri32(&buf, X64_RAX, 0);
    x64_jmp(&buf, l_epilogue);
    x64_bind(&buf, l_deopt_dispatch);
    x64_mov_ri32(&buf, X64_RAX, 1);
    x64_jmp(&buf, l_epilogue);
    x64_bind(&buf, l_guard_fail);
    x64_mov_ri32(&buf, X64_RAX, 2);
    x64_bind(&buf, l_epilogue);
    x64_pop(&buf, X64_R13);
    x64_pop(&buf, X64_R12);
    x64_pop(&buf, X64_RBX);
    x64_ret(&buf);
    if (x64_resolve(&buf) != 0) { x64_free(&buf); return 0; }
    const char *dump_path = getenv("COSMIC_JIT_DUMP");
    if (dump_path && *dump_path) {
        FILE *dump = fopen(dump_path, "wb");
        if (dump) { fwrite(buf.code, 1, buf.len, dump); fclose(dump); }
    }
    void *handle = NULL;
    void *memory = exec_alloc(buf.len ? buf.len : 1, &handle);
    if (!memory) { x64_free(&buf); return 0; }
    memcpy(memory, buf.code, buf.len);
    exec_protect_read(memory, buf.len);
    region->code = memory;
    region->code_size = buf.len;
    region->max_depth = max_depth;
    region->uses_locals = 1;
    region->deopt_count = 0;
    region->numloop = NULL;
    x64_free(&buf);
    return 1;
}

/* v17: try to compile the region as a pure register-machine numeric loop.
 * Returns 0 when compiled (region->numloop set), -1 to fall back to the
 * generic tagged-value JIT. */
static int jit_compile_numeric(Vm *vm, JitRegion *region) {
    if (jit_compile_v22_numeric(vm, region)) return 0;
    uint32_t start = region->start_pc, end = region->end_pc;
    if (end <= start || end > vm->code_len) return -1;
    if (vm->math_mode != MATH_FLOAT64 && vm->math_mode != MATH_FLOAT32 && vm->math_mode != MATH_INT64) return -1;
    if (vm->strict) return -1;
    if (vm->tolerant) return -1;

    int func_locals = 0;
    {
        int found = -1;
        uint32_t best_entry = 0;
        for (int i = 0; i < vm->nfuncs; ++i) {
            if (vm->funcs[i].entry <= start && vm->funcs[i].entry >= best_entry) {
                best_entry = vm->funcs[i].entry;
                found = i;
            }
        }
        if (found >= 0) func_locals = (int)vm->funcs[found].locals;
    }

    uint32_t nconst = vm->const_count;
    uint64_t *f64bits = nconst ? (uint64_t *)xcalloc(nconst, sizeof(uint64_t)) : NULL;
    for (uint32_t i = 0; i < nconst; ++i) {
        uint32_t off = vm->const_off[i];
        if (off < vm->data_len && vm->data[off] == CONST_F64 && off + 9 <= vm->data_len) {
            uint64_t bits = 0;
            for (int k = 0; k < 8; ++k) bits |= ((uint64_t)vm->data[off + 1 + k]) << (8 * k);
            f64bits[i] = bits;
        }
    }
    NumLoopInfo *nl = (NumLoopInfo *)xcalloc(1, sizeof(NumLoopInfo));
    int ok = numloop_analyze(vm->code, vm->code_len, start, end, vm->math_mode, vm->strict,
                             func_locals, f64bits, nconst, nl);
    free(f64bits);
    if (!ok) {
        free(nl);
        return -1;
    }

    X64Buf buf;
    x64_init(&buf);
    int jit_tier = vm->cpu_tier >= COSMIC_CPU_V1 ? vm->cpu_tier : cosmic_cpu_host_tier();
    if (jit_tier > COSMIC_CPU_V2B) jit_tier = COSMIC_CPU_V2B;
    if (jit_tier < COSMIC_CPU_V1) jit_tier = COSMIC_CPU_V1;
    buf.cpu_tier = jit_tier;
    buf.allow_fma = vm->fma_allowed;
    x64_push(&buf, X64_RBX);
    x64_push(&buf, X64_R12);
    x64_push(&buf, X64_R13);
    x64_mov_rr(&buf, X64_RBX, JIT_ABI_ARG0);
    int l_guard_fail = x64_new_label(&buf);
    int l_exit_dispatch = x64_new_label(&buf);
    int l_deopt_dispatch = x64_new_label(&buf);
    int l_epilogue = x64_new_label(&buf);

    NumLoopCodegen cg;
    memset(&cg, 0, sizeof(cg));
    cg.b = &buf;
    cg.loop = nl;
    cg.reg_vm = X64_RBX;
    cg.reg_locals = X64_R12;
    cg.reg_stack = X64_R13;
    cg.label_guard_fail = l_guard_fail;
    cg.label_exit_dispatch = l_exit_dispatch;
    cg.label_deopt_dispatch = l_deopt_dispatch;
    cg.cpu_tier = jit_tier;
    cg.allow_fma = vm->fma_allowed;
    cg.allow_reassoc = vm->reassoc_allowed;
    if (!nir_emit_loop(&cg)) numloop_codegen_emit(&cg);

    x64_bind(&buf, l_exit_dispatch);
    x64_mov_ri32(&buf, X64_RAX, 0);
    x64_jmp(&buf, l_epilogue);
    x64_bind(&buf, l_deopt_dispatch);
    x64_mov_ri32(&buf, X64_RAX, 1);
    x64_jmp(&buf, l_epilogue);
    x64_bind(&buf, l_guard_fail);
    x64_mov_ri32(&buf, X64_RAX, 2);
    x64_bind(&buf, l_epilogue);
    x64_pop(&buf, X64_R13);
    x64_pop(&buf, X64_R12);
    x64_pop(&buf, X64_RBX);
    x64_ret(&buf);

    if (x64_resolve(&buf) != 0) {
        if (getenv("COSMIC_NIR_DEBUG")) {
            fprintf(stderr, "[jit] numeric resolve failed nlabels=%zu\n", buf.nlabels);
            for (size_t li = 0; li < buf.nlabels; li++)
                if (buf.labels[li] == SIZE_MAX) fprintf(stderr, "  unbound label %zu\n", li);
            for (size_t fi = 0; fi < buf.nfixups; fi++)
                if (buf.fixups[fi].label < 0 || (size_t)buf.fixups[fi].label >= buf.nlabels)
                    fprintf(stderr, "  bad fixup %zu label=%d\n", fi, buf.fixups[fi].label);
        }
        x64_free(&buf);
        numloop_free(nl);
        free(nl);
        return -1;
    }
    const char *dump_path = getenv("COSMIC_JIT_DUMP");
    if (dump_path && *dump_path) {
        FILE *dump = fopen(dump_path, "wb");
        if (dump) { fwrite(buf.code, 1, buf.len, dump); fclose(dump); }
    }
    void *handle = NULL;
    void *memory = exec_alloc(buf.len ? buf.len : 1, &handle);
    if (!memory) {
        x64_free(&buf);
        numloop_free(nl);
        free(nl);
        return -1;
    }
    memcpy(memory, buf.code, buf.len);
    exec_protect_read(memory, buf.len);

    region->code = memory;
    region->code_size = buf.len;
    region->max_depth = nl->max_depth;
    region->uses_locals = 1;
    region->deopt_count = 0;
    region->numloop = nl;
    x64_free(&buf);
    return 0;
}

/* 编译失败时返回 -1（该循环永久放弃）。 */
static int jit_compile(Vm *vm, JitRegion *region) {
    int dbg = jit_debug_enabled();
    if (dbg) fprintf(stderr, "[jit] compile attempt [%u,%u)\n", region->start_pc, region->end_pc);
    if (jit_compile_numeric(vm, region) == 0) {
        if (dbg) fprintf(stderr, "[jit] numeric loop compiled [%u,%u)\n", region->start_pc, region->end_pc);
        return 0;
    }
    uint32_t start = region->start_pc, end = region->end_pc;
    if (end <= start || end > vm->code_len) {
        if (dbg) fprintf(stderr, "[jit] bad region bounds\n");
        return -1;
    }
    if (vm->math_mode != MATH_FLOAT64) { if (dbg) fprintf(stderr, "[jit] not float64 mode\n"); return -1; }
    /* strict mode rejects V_NONE at runtime; keep regions interpreted so every
     * empty-value check runs through the VM helpers with identical semantics. */
    if (vm->strict) { if (dbg) fprintf(stderr, "[jit] strict mode: region stays interpreted\n"); return -1; }

    JitInsn *insns = (JitInsn *)xcalloc(JIT_MAX_INSNS, sizeof(JitInsn));
    int ninsns = 0;
    uint32_t pc = start;
    while (pc < end) {
        if (ninsns >= JIT_MAX_INSNS) { free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
        jit_decode(vm, pc, &insns[ninsns]);
        if (insns[ninsns].next > end || insns[ninsns].next <= pc) { if (dbg) fprintf(stderr, "[jit] insn crosses region end at %u\n", insns[ninsns].pc); free(insns); return -1; }
        if (!jit_op_ok(insns[ninsns].op)) { if (dbg) fprintf(stderr, "[jit] unsupported op %s at %u\n", cbc_opcode_name(insns[ninsns].op), insns[ninsns].pc); free(insns); return -1; }
        if (insns[ninsns].op == OP_MATH_MODE && insns[ninsns].a != MATH_FLOAT64) { free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
        ninsns++;
        pc = insns[ninsns - 1].next;
    }
    if (ninsns == 0) { free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }

    /* 栈深度分析与可达性 */
    for (int i = 0; i < ninsns; ++i) insns[i].depth = -1;
    int *work = (int *)xmalloc(sizeof(int) * (size_t)(ninsns * 4 + 8));
    int *work_depth = (int *)xmalloc(sizeof(int) * (size_t)(ninsns * 4 + 8));
    int sp = 0;
    work[sp] = 0;
    work_depth[sp++] = 0;
    int max_depth = 0;
    int uses_locals = 0;
    while (sp > 0) {
        --sp;
        int index = work[sp];
        int depth = work_depth[sp];
        if (index < 0 || index >= ninsns) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
        if (insns[index].depth != -1) {
            if (insns[index].depth != depth) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
            continue;
        }
        insns[index].depth = depth;
        if (depth > max_depth) max_depth = depth;
        JitInsn *in = &insns[index];
        int delta = 0;
        int terminal = 0;
        switch (in->op) {
            case OP_NOP: case OP_MATH_MODE: case OP_SET_LAST_NONE: case OP_SET_LAST_STATUS:
            case OP_SWAP: case OP_NEG: case OP_NOT:
                delta = 0; break;
            case OP_PUSH_I64: case OP_PUSH_F64: case OP_LOAD_LOCAL: case OP_LOAD_GLOBAL:
            case OP_LOAD_LAST: case OP_MATCH_STATUS: case OP_DUP:
                delta = 1; break;
            case OP_POP: case OP_STORE_LOCAL: case OP_STORE_GLOBAL: case OP_SET_LAST:
                delta = -1; break;
            case OP_STORE_INDEX:
                delta = -3; break;
            case OP_LOAD_INDEX:
                delta = -1; break;
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_EQ: case OP_NE:
            case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_AND: case OP_OR:
                delta = -1; break;
            case OP_CALL:
                delta = 1 - (int)in->b; break;
            case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE:
                delta = in->op == OP_JMP ? 0 : -1; terminal = 1; break;
            default: delta = 0; break;
        }
        if (in->op == OP_LOAD_LOCAL || in->op == OP_STORE_LOCAL) uses_locals = 1;
        int after = depth + delta;
        if (after < 0) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
        if (in->op == OP_JMP || in->op == OP_JMP_IF_FALSE || in->op == OP_JMP_IF_TRUE) {
            uint32_t target = in->a;
            if (target == end) {
                if (after != 0) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
            } else {
                int target_index = -1;
                for (int k = 0; k < ninsns; ++k) if (insns[k].pc == target) { target_index = k; break; }
                if (target_index < 0) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                if (sp + 2 >= ninsns * 4 + 8) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                work[sp] = target_index;
                work_depth[sp++] = after;
            }
            if (in->op != OP_JMP) {
                if (index + 1 >= ninsns) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                if (sp + 2 >= ninsns * 4 + 8) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                work[sp] = index + 1;
                work_depth[sp++] = after;
            }
        } else {
            if (index + 1 >= ninsns) {
                if (after != 0) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
            } else {
                if (sp + 2 >= ninsns * 4 + 8) { free(work); free(work_depth); free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                work[sp] = index + 1;
                work_depth[sp++] = after;
            }
        }
    }
    free(work);
    free(work_depth);

    /* 局部变量槽位必须落在当前函数范围内 */
    int func_locals = 0;
    if (uses_locals) {
        int func_index = -1;
        uint32_t best_entry = 0;
        for (int i = 0; i < vm->nfuncs; ++i) {
            if (vm->funcs[i].entry <= start && vm->funcs[i].entry >= best_entry) {
                best_entry = vm->funcs[i].entry;
                func_index = i;
            }
        }
        if (func_index < 0) { free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
        func_locals = (int)vm->funcs[func_index].locals;
        for (int i = 0; i < ninsns; ++i) {
            if (insns[i].depth < 0) continue;
            if ((insns[i].op == OP_LOAD_LOCAL || insns[i].op == OP_STORE_LOCAL) &&
                (int)insns[i].a >= func_locals) {
                free(insns);
                if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1;
            }
        }
    }

    /* 全局变量表 */
    region->nglobals = 0;
    for (int i = 0; i < ninsns; ++i) {
        if (insns[i].depth < 0) continue;
        if (insns[i].op != OP_LOAD_GLOBAL && insns[i].op != OP_STORE_GLOBAL) continue;
        int found = 0;
        for (int k = 0; k < region->nglobals; ++k) if (region->global_const[k] == insns[i].a) { found = 1; break; }
        if (found) continue;
        if (region->nglobals >= JIT_MAX_GLOBALS) { free(insns); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
        region->global_const[region->nglobals++] = insns[i].a;
    }

    X64Buf buf;
    x64_init(&buf);
    JitCompile jc;
    memset(&jc, 0, sizeof(jc));
    jc.vm = vm;
    jc.region = region;
    jc.b = &buf;
    jc.insns = insns;
    jc.ninsns = ninsns;
    jc.func_locals = func_locals;
    jc.label_exit = x64_new_label(&buf);
    jc.label_deopt = x64_new_label(&buf);
    jc.label_epilogue = x64_new_label(&buf);
    for (int i = 0; i < ninsns; ++i) insns[i].label = insns[i].depth >= 0 ? x64_new_label(&buf) : -1;

    X64Buf *b = &buf;
    /* 序言：保存 callee-saved、取 vm、同步栈指针、取局部变量基址 */
    x64_push(b, X64_RBX);
    x64_push(b, X64_R12);
    x64_push(b, X64_R13);
    x64_push(b, X64_R14);
    x64_sub_ri(b, X64_RSP, 40); /* 32 字节 shadow + 8 字节对齐；此后 rsp 16 字节对齐 */
    x64_mov_rr(b, X64_RBX, JIT_ABI_ARG0);
    x64_mov_rm(b, X64_RAX, X64_RBX, (int32_t)offsetof(Vm, stack));
    x64_mov_rm32(b, X64_RDX, X64_RBX, (int32_t)offsetof(Vm, sp));
    x64_mov_rr(b, X64_R8, X64_RDX);
    x64_add_rr(b, X64_R8, X64_RDX);
    x64_add_rr(b, X64_R8, X64_RDX); /* r8 = 3 * sp */
    x64_shl_ri(b, X64_R8, 3);       /* r8 = sp * sizeof(Value) = 24 * sp */
    x64_mov_rr(b, X64_R12, X64_RAX);
    x64_add_rr(b, X64_R12, X64_R8);
    if (uses_locals) {
        int ok = x64_new_label(b);
        x64_mov_rr(b, JIT_ABI_ARG0, X64_RBX);
        x64_mov_abs(b, X64_RAX, (uint64_t)(uintptr_t)&jit_current_locals);
        x64_call_reg(b, X64_RAX);
        x64_test_rr(b, X64_RAX, X64_RAX);
        x64_jcc(b, X64_CC_NE, ok);
        emit_deopt_at(&jc, start);
        x64_bind(b, ok);
        x64_mov_rr(b, X64_R13, X64_RAX);
    }

    for (int i = 0; i < ninsns; ++i) {
        JitInsn *in = &insns[i];
        if (in->depth < 0) continue;
        x64_bind(b, in->label);
        int d = in->depth;
        uint32_t ipc = in->pc;
        switch (in->op) {
            case OP_NOP:
            case OP_MATH_MODE:
                break;
            case OP_PUSH_I64: {
                uint64_t bits = 0;
                memcpy(&bits, &in->imm, 8);
                /* V_INT 的数据是 int64 本身，不是 double 位模式 */
                emit_push_imm(&jc, V_INT, bits);
                break;
            }
            case OP_PUSH_F64: {
                uint64_t bits = 0;
                uint32_t off = vm->const_off[in->a];
                for (int k = 0; k < 8; ++k) bits |= ((uint64_t)vm->data[off + 1 + k]) << (8 * k);
                emit_push_imm(&jc, V_FLOAT, bits);
                break;
            }
            case OP_LOAD_LOCAL:
                emit_copy_value(b, X64_R12, 0, X64_R13, (int32_t)(in->a * VS));
                x64_add_ri(b, X64_R12, VS);
                break;
            case OP_STORE_LOCAL:
                x64_sub_ri(b, X64_R12, VS);
                emit_copy_value(b, X64_R13, (int32_t)(in->a * VS), X64_R12, 0);
                break;
            case OP_DUP:
                emit_copy_value(b, X64_R12, 0, X64_R12, -VS);
                x64_add_ri(b, X64_R12, VS);
                break;
            case OP_POP:
                x64_sub_ri(b, X64_R12, VS);
                break;
            case OP_SWAP: {
                /* a at -2*VS, b at -VS → 交换两者的全部字节 */
                for (int offset = 0; offset < VS; offset += 8) {
                    x64_mov_rm(b, X64_RAX, X64_R12, -2 * VS + offset);
                    x64_mov_rm(b, X64_RCX, X64_R12, -VS + offset);
                    x64_mov_mr(b, X64_R12, -2 * VS + offset, X64_RCX);
                    x64_mov_mr(b, X64_R12, -VS + offset, X64_RAX);
                }
                break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: {
                int float_path = x64_new_label(b);
                int done = x64_new_label(b);
                if (in->op != OP_DIV) {
                    /* 两个 V_INT：整数路径（结果仍是 V_INT；溢出则 deopt 交给解释器生成 bigint） */
                    x64_mov_rm32(b, X64_RAX, X64_R12, -2 * VS + VTAG_OFF);
                    x64_cmp_ri(b, X64_RAX, V_INT);
                    x64_jcc(b, X64_CC_NE, float_path);
                    x64_mov_rm32(b, X64_RAX, X64_R12, -VS + VTAG_OFF);
                    x64_cmp_ri(b, X64_RAX, V_INT);
                    x64_jcc(b, X64_CC_NE, float_path);
                    x64_mov_rm(b, X64_RAX, X64_R12, -2 * VS + VDATA_OFF);
                    x64_mov_rm(b, X64_RCX, X64_R12, -VS + VDATA_OFF);
                    if (in->op == OP_ADD) x64_add_rr(b, X64_RAX, X64_RCX);
                    else if (in->op == OP_SUB) x64_sub_rr(b, X64_RAX, X64_RCX);
                    else x64_imul_rr(b, X64_RAX, X64_RCX);
                    int no_overflow = x64_new_label(b);
                    x64_jcc(b, X64_CC_NO, no_overflow);
                    emit_deopt_at(&jc, ipc);
                    x64_bind(b, no_overflow);
                    x64_sub_ri(b, X64_R12, VS);
                    x64_mov_mi64(b, X64_R12, -VS + VTAG_OFF, V_INT);
                    x64_mov_mr(b, X64_R12, -VS + VDATA_OFF, X64_RAX);
                    x64_jmp(b, done);
                }
                x64_bind(b, float_path);
                emit_load_number(&jc, X64_XMM0, X64_R12, -2 * VS, 0, ipc);
                emit_load_number(&jc, X64_XMM1, X64_R12, -VS, 0, ipc);
                if (in->op == OP_DIV) {
                    int nonzero = x64_new_label(b);
                    x64_xorpd(b, X64_XMM2, X64_XMM2);
                    x64_ucomisd(b, X64_XMM1, X64_XMM2);
                    x64_jcc(b, X64_CC_P, nonzero);
                    x64_jcc(b, X64_CC_NE, nonzero);
                    emit_deopt_at(&jc, ipc);
                    x64_bind(b, nonzero);
                }
                if (in->op == OP_ADD) x64_addsd(b, X64_XMM0, X64_XMM1);
                else if (in->op == OP_SUB) x64_subsd(b, X64_XMM0, X64_XMM1);
                else if (in->op == OP_MUL) x64_mulsd(b, X64_XMM0, X64_XMM1);
                else x64_divsd(b, X64_XMM0, X64_XMM1);
                x64_sub_ri(b, X64_R12, VS);
                x64_mov_mi64(b, X64_R12, -VS + VTAG_OFF, V_FLOAT);
                x64_movsd_mx(b, X64_R12, -VS + VDATA_OFF, X64_XMM0);
                x64_bind(b, done);
                break;
            }
            case OP_NEG: {
                int is_float = x64_new_label(b);
                int is_int = x64_new_label(b);
                int done = x64_new_label(b);
                x64_mov_rm32(b, X64_RAX, X64_R12, -VS + VTAG_OFF);
                x64_cmp_ri(b, X64_RAX, V_FLOAT);
                x64_jcc(b, X64_CC_E, is_float);
                x64_cmp_ri(b, X64_RAX, V_INT);
                x64_jcc(b, X64_CC_E, is_int);
                emit_deopt_at(&jc, ipc);
                x64_bind(b, is_int);
                x64_mov_rm(b, X64_RAX, X64_R12, -VS + VDATA_OFF);
                x64_neg(b, X64_RAX);
                int no_overflow = x64_new_label(b);
                x64_jcc(b, X64_CC_NO, no_overflow);
                emit_deopt_at(&jc, ipc);
                x64_bind(b, no_overflow);
                x64_mov_mr(b, X64_R12, -VS + VDATA_OFF, X64_RAX);
                x64_jmp(b, done);
                x64_bind(b, is_float);
                x64_movsd_xm(b, X64_XMM0, X64_R12, -VS + VDATA_OFF);
                x64_mov_abs(b, X64_RAX, 0x8000000000000000ULL);
                x64_movq_xr(b, X64_XMM1, X64_RAX);
                x64_xorpd(b, X64_XMM0, X64_XMM1);
                x64_movsd_mx(b, X64_R12, -VS + VDATA_OFF, X64_XMM0);
                x64_bind(b, done);
                break;
            }
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                int cc = X64_CC_E;
                if (in->op == OP_EQ) cc = X64_CC_E;
                else if (in->op == OP_NE) cc = X64_CC_NE;
                else if (in->op == OP_LT) cc = X64_CC_B;
                else if (in->op == OP_LE) cc = X64_CC_BE;
                else if (in->op == OP_GT) cc = X64_CC_A;
                else cc = X64_CC_AE;
                emit_load_number(&jc, X64_XMM0, X64_R12, -2 * VS, 0, ipc);
                emit_load_number(&jc, X64_XMM1, X64_R12, -VS, 0, ipc);
                x64_ucomisd(b, X64_XMM0, X64_XMM1);
                x64_setcc_r8(b, cc, X64_RAX);
                x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
                x64_sub_ri(b, X64_R12, VS);
                x64_mov_mi64(b, X64_R12, -VS + VTAG_OFF, V_INT);
                x64_mov_mr(b, X64_R12, -VS + VDATA_OFF, X64_RAX);
                break;
            }
            case OP_AND: case OP_OR: case OP_NOT: {
                if (in->op == OP_NOT) {
                    emit_truthy(&jc, X64_R12, -VS, ipc);
                    x64_mov_ri32(b, X64_RDX, 1);
                    x64_xor_rr(b, X64_RAX, X64_RDX);
                    x64_mov_mi64(b, X64_R12, -VS + VTAG_OFF, V_INT);
                    x64_mov_mr(b, X64_R12, -VS + VDATA_OFF, X64_RAX);
                    x64_bind(b, x64_new_label(b));
                    break;
                }
                emit_truthy(&jc, X64_R12, -2 * VS, ipc);
                x64_mov_rr(b, X64_RDX, X64_RAX);
                emit_truthy(&jc, X64_R12, -VS, ipc);
                if (in->op == OP_AND) x64_and_rr(b, X64_RAX, X64_RDX);
                else x64_or_rr(b, X64_RAX, X64_RDX);
                x64_sub_ri(b, X64_R12, VS);
                x64_mov_mi64(b, X64_R12, -VS + VTAG_OFF, V_INT);
                x64_mov_mr(b, X64_R12, -VS + VDATA_OFF, X64_RAX);
                break;
            }
            case OP_LOAD_GLOBAL: {
                int slot = -1;
                for (int k = 0; k < region->nglobals; ++k) if (region->global_const[k] == in->a) { slot = k; break; }
                if (slot < 0) { free(insns); x64_free(&buf); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                int ok = x64_new_label(b);
                x64_mov_abs(b, X64_RAX, (uint64_t)(uintptr_t)&region->global_ptrs[slot]);
                x64_mov_rm(b, X64_RAX, X64_RAX, 0);
                x64_test_rr(b, X64_RAX, X64_RAX);
                x64_jcc(b, X64_CC_NE, ok);
                emit_deopt_at(&jc, ipc);
                x64_bind(b, ok);
                x64_cmp_mi32(b, X64_RAX, (int32_t)offsetof(VarDef, state), 1);
                int ready = x64_new_label(b);
                x64_jcc(b, X64_CC_E, ready);
                emit_deopt_at(&jc, ipc);
                x64_bind(b, ready);
                /* 复制 VarDef.value 到栈顶 */
                emit_copy_value(b, X64_R12, 0, X64_RAX, (int32_t)offsetof(VarDef, value));
                x64_add_ri(b, X64_R12, VS);
                break;
            }
            case OP_STORE_GLOBAL: {
                int slot = -1;
                for (int k = 0; k < region->nglobals; ++k) if (region->global_const[k] == in->a) { slot = k; break; }
                if (slot < 0) { free(insns); x64_free(&buf); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                emit_sync_sp(&jc);
                x64_mov_abs(b, JIT_ABI_ARG0, (uint64_t)(uintptr_t)region);
                x64_mov_rr(b, JIT_ABI_ARG1, X64_RBX);
                x64_mov_ri32(b, JIT_ABI_ARG2, (int32_t)slot);
                x64_lea(b, JIT_ABI_ARG3, X64_R12, -VS);
                x64_mov_abs(b, X64_RAX, (uint64_t)(uintptr_t)&jit_store_global);
                x64_call_reg(b, X64_RAX);
                emit_reload_sp(&jc);
                x64_sub_ri(b, X64_R12, VS);
                break;
            }
            case OP_LOAD_LAST: {
                int ok = x64_new_label(b);
                x64_cmp_mi32(b, X64_RBX, (int32_t)offsetof(Vm, last_has), 0);
                x64_jcc(b, X64_CC_NE, ok);
                emit_deopt_at(&jc, ipc);
                x64_bind(b, ok);
                emit_copy_value(b, X64_R12, 0, X64_RBX, (int32_t)offsetof(Vm, last_value));
                x64_add_ri(b, X64_R12, VS);
                break;
            }
            case OP_SET_LAST: {
                emit_sync_sp(&jc);
                x64_mov_rr(b, JIT_ABI_ARG0, X64_RBX);
                x64_mov_abs(b, X64_RAX, (uint64_t)(uintptr_t)&jit_set_last);
                x64_call_reg(b, X64_RAX);
                x64_test_rr(b, X64_RAX, X64_RAX);
                int ok = x64_new_label(b);
                x64_jcc(b, X64_CC_E, ok);
                emit_deopt_at(&jc, ipc);
                x64_bind(b, ok);
                emit_reload_sp(&jc);
                break;
            }
            case OP_SET_LAST_NONE:
                x64_mov_mi32(b, X64_RBX, (int32_t)offsetof(Vm, last_status), LAST_OK);
                x64_mov_mi32(b, X64_RBX, (int32_t)offsetof(Vm, last_has), 0);
                break;
            case OP_SET_LAST_STATUS:
                x64_mov_mi32(b, X64_RBX, (int32_t)offsetof(Vm, last_status), (int32_t)in->a);
                x64_mov_mi32(b, X64_RBX, (int32_t)offsetof(Vm, last_has), 0);
                break;
            case OP_MATCH_STATUS: {
                const char *expected = jit_text(vm, in->a);
                if (!expected) expected = "";
                int status = str_ieq(expected, "ok") ? LAST_OK
                             : str_ieq(expected, "stop") ? LAST_STOP
                             : str_ieq(expected, "error") ? LAST_ERROR : -1;
                x64_mov_rm32(b, X64_RAX, X64_RBX, (int32_t)offsetof(Vm, last_status));
                if (status == LAST_OK || status == LAST_STOP) {
                    x64_cmp_ri(b, X64_RAX, status);
                    x64_setcc_r8(b, X64_CC_E, X64_RAX);
                    x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
                } else if (status == LAST_ERROR) {
                    int skip_one = x64_new_label(b);
                    int skip_two = x64_new_label(b);
                    int done = x64_new_label(b);
                    x64_cmp_ri(b, X64_RAX, LAST_OK);
                    x64_jcc(b, X64_CC_E, skip_one);
                    x64_cmp_ri(b, X64_RAX, LAST_STOP);
                    x64_jcc(b, X64_CC_E, skip_two);
                    x64_mov_ri32(b, X64_RAX, 1);
                    x64_jmp(b, done);
                    x64_bind(b, skip_one);
                    x64_mov_ri32(b, X64_RAX, 0);
                    x64_jmp(b, done);
                    x64_bind(b, skip_two);
                    x64_mov_ri32(b, X64_RAX, 0);
                    x64_bind(b, done);
                } else {
                    x64_mov_ri32(b, X64_RAX, 0);
                }
                x64_mov_mi64(b, X64_R12, VTAG_OFF, V_INT);
                x64_mov_mr(b, X64_R12, VDATA_OFF, X64_RAX);
                x64_add_ri(b, X64_R12, VS);
                break;
            }
            case OP_CALL: {
                if (!jit_builtin_ok(vm, in->a, in->b)) {
                    free(insns); x64_free(&buf);
                    if (dbg) fprintf(stderr, "[jit] non-builtin call at %u\n", ipc);
                    return -1;
                }
                x64_mov_mi64(b, X64_RBX, (int32_t)offsetof(Vm, pc), (int64_t)ipc);
                emit_sync_sp(&jc);
                x64_mov_rr(b, JIT_ABI_ARG0, X64_RBX);
                x64_mov_ri32(b, JIT_ABI_ARG1, (int32_t)in->a);
                x64_mov_ri32(b, JIT_ABI_ARG2, (int32_t)in->b);
                x64_mov_abs(b, X64_RAX, (uint64_t)(uintptr_t)&jit_call_builtin);
                x64_call_reg(b, X64_RAX);
                x64_test_rr(b, X64_RAX, X64_RAX);
                int ok = x64_new_label(b);
                x64_jcc(b, X64_CC_E, ok);
                emit_deopt_at(&jc, ipc);
                x64_bind(b, ok);
                emit_reload_sp(&jc);
                break;
            }
            case OP_JMP: {
                int ok = 0;
                int label = jit_target_label(&jc, in->a, &ok);
                if (!ok) { free(insns); x64_free(&buf); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                x64_jmp(b, label);
                break;
            }
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
                int ok = 0;
                int label = jit_target_label(&jc, in->a, &ok);
                if (!ok) { free(insns); x64_free(&buf); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
                emit_truthy(&jc, X64_R12, -VS, ipc);
                x64_sub_ri(b, X64_R12, VS);
                x64_test_rr(b, X64_RAX, X64_RAX);
                x64_jcc(b, in->op == OP_JMP_IF_FALSE ? X64_CC_E : X64_CC_NE, label);
                break;
            }
            default:
                free(insns);
                x64_free(&buf);
                if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1;
        }
        (void)d;
    }

    /* 出口：正常结束 / deopt 共用尾声 */
    x64_bind(b, jc.label_exit);
    x64_mov_mi64(b, X64_RBX, (int32_t)offsetof(Vm, pc), (int64_t)region->end_pc);
    x64_mov_ri32(b, X64_R14, 0);
    x64_jmp(b, jc.label_epilogue);
    x64_bind(b, jc.label_deopt);
    x64_mov_ri32(b, X64_R14, 1);
    x64_bind(b, jc.label_epilogue);
    x64_mov_rm(b, X64_RCX, X64_RBX, (int32_t)offsetof(Vm, stack));
    x64_mov_rr(b, X64_RAX, X64_R12);
    x64_sub_rr(b, X64_RAX, X64_RCX);
    x64_xor_rr(b, X64_RDX, X64_RDX);
    x64_mov_ri32(b, X64_RCX, VS ? VS : 1);
    x64_div_r64(b, X64_RCX);
    x64_mov_mr32(b, X64_RBX, (int32_t)offsetof(Vm, sp), X64_RAX);
    x64_mov_rr32(b, X64_RAX, X64_R14);
    x64_add_ri(b, X64_RSP, 40);
    x64_pop(b, X64_R14);
    x64_pop(b, X64_R13);
    x64_pop(b, X64_R12);
    x64_pop(b, X64_RBX);
    x64_ret(b);

    if (x64_resolve(&buf) != 0) { free(insns); x64_free(&buf); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }

    const char *dump_path = getenv("COSMIC_JIT_DUMP");
    if (dump_path && *dump_path) {
        FILE *dump = fopen(dump_path, "wb");
        if (dump) { fwrite(buf.code, 1, buf.len, dump); fclose(dump); }
    }

    void *handle = NULL;
    void *memory = exec_alloc(buf.len ? buf.len : 1, &handle);
    if (!memory) { free(insns); x64_free(&buf); if (dbg) fprintf(stderr, "[jit] compile failed at line %d\n", __LINE__); return -1; }
    memcpy(memory, buf.code, buf.len);
    exec_protect_read(memory, buf.len);

    region->code = memory;
    region->code_size = buf.len;
    region->max_depth = max_depth;
    region->uses_locals = uses_locals;
    region->deopt_count = 0;
    free(insns);
    x64_free(&buf);
    return 0;
}

/* ---------- 运行期 ---------- */

static uint32_t jit_nearest_locals(Vm *vm, uint32_t start) {
    int found = -1;
    uint32_t best_entry = 0;
    for (int i = 0; i < vm->nfuncs; ++i) {
        if (vm->funcs[i].entry <= start && vm->funcs[i].entry >= best_entry) {
            best_entry = vm->funcs[i].entry;
            found = i;
        }
    }
    return found >= 0 ? vm->funcs[found].locals : 0;
}

/* A nested backedge means this region is an outer loop wrapping a hot inner
 * loop.  Keep it in the interpreter (the inner loop still gets its own JIT
 * region) instead of paying for a doomed whole-region compile attempt. */
static int jit_region_has_nested_backedge(Vm *vm, uint32_t start, uint32_t end) {
    uint32_t pc = start;
    int guard = 0;
    while (pc < end && guard++ < 100000) {
        if (pc >= vm->code_len) return 0;
        JitInsn in;
        jit_decode(vm, pc, &in);
        if (in.next <= pc) return 0;
        if ((in.op == OP_JMP || in.op == OP_JMP_IF_FALSE || in.op == OP_JMP_IF_TRUE) &&
            in.a > start && in.a < pc)
            return 1;
        pc = in.next;
    }
    return 0;
}

JitRegion *vm_jit_backedge(Vm *vm, uint32_t target, uint32_t latch_pc_after) {
    JitState *state = (JitState *)vm->jit;
    if (!state || !state->enabled) return NULL;
    if (target >= state->region_slots || latch_pc_after <= target || latch_pc_after > vm->code_len) return NULL;
    if (!state->regions) {
        state->regions = (JitRegion **)xcalloc(state->region_slots, sizeof(JitRegion *));
    }
    JitRegion *region = state->regions[target];
    if (!region) {
        region = (JitRegion *)xcalloc(1, sizeof(JitRegion));
        region->start_pc = target;
        region->end_pc = latch_pc_after;
        state->regions[target] = region;
    }
    if (region->compiled == 0 &&
        jit_region_has_nested_backedge(vm, region->start_pc, region->end_pc)) {
        /* with reassociation the outer loop itself can be compiled as one
         * collapsed blob, so let it take the normal hot path */
        if (!vm->fold_allowed) region->compiled = -1;
    }
    if (region->compiled == 0) {
        region->hot_count++;
        int warm = state->threshold >= 2 ? state->threshold / 2 : 1;
        if (region->hot_count == warm) {
            if (!vm->feedback) vm->feedback = feedback_new();
            VmFeedbackRegion *fr = feedback_region((VmFeedback *)vm->feedback, target,
                                                   latch_pc_after, jit_nearest_locals(vm, target));
            if (fr) {
                fr->recording = 1;
                vm->feedback_active = fr;
                region->feedback = fr;
            }
        }
        if (region->hot_count >= state->threshold &&
            (region->compile_attempts == 0 || region->hot_count >= region->retry_at)) {
            region->compile_attempts++;
            if (jit_compile(vm, region) == 0) {
                region->compiled = 1;
                state->compiled_count++;
            } else if (region->compile_attempts >= 3) {
                region->compiled = -1; /* 3 次失败后放弃：该循环留在解释器 */
            } else {
                region->retry_at = region->hot_count * 2 + 32;
            }
        }
    }
    if (jit_debug_enabled()) {
        fprintf(stderr, "[jit] backedge target=%u latch=%u hot=%d compiled=%d code=%p size=%zu\n",
                target, latch_pc_after, region->hot_count, region->compiled, region->code,
                region->code_size);
    }
    return region->compiled == 1 ? region : NULL;
}

int vm_jit_run(Vm *vm, JitRegion *region) {
    JitState *state = (JitState *)vm->jit;
    jit_ensure_stack(vm, vm->sp + region->max_depth + 4);
    if (!region->numloop) jit_bind_globals(region, vm);
    vm->pc = region->start_pc;
    int (*fn)(Vm *) = (int (*)(Vm *))region->code;
    int dbg = jit_debug_enabled();
    if (dbg) fprintf(stderr, "[jit] enter sp=%d\n", vm->sp);
    int rc = fn(vm);
    VmFeedbackRegion *fb = (VmFeedbackRegion *)region->feedback;
    if (dbg) fprintf(stderr, "[jit] leave rc=%d sp=%d pc=%zu\n", rc, vm->sp, vm->pc);
    if (rc == 2) {
        /* v17 numeric loop entry guard failed: the caller's frame/locals are in a
         * state the register machine cannot represent (e.g. a parameter is text).
         * Disable the region and let the interpreter continue at the header. */
        if (fb) feedback_record_deopt(fb, FB_DEOPT_GUARD, 0);
        region->compiled = -1;
        region->deopt_count = JIT_DEOPT_LIMIT;
        vm->pc = region->start_pc;
        return 2;
    }
    state->exec_count++;
    if (rc != 0) {
        state->deopt_count++;
        region->deopt_count++;
        if (fb) feedback_note_exec(fb, 1);
        if (jit_debug_enabled()) {
            fprintf(stderr, "[jit] deopt at pc=%zu sp=%d stack=[", vm->pc, vm->sp);
            for (int i = 0; i < vm->sp && i < 6; ++i) {
                fprintf(stderr, "%d:%lld ", (int)vm->stack[i].tag,
                        vm->stack[i].tag == V_INT ? (long long)vm->stack[i].u.i : 0LL);
            }
            fprintf(stderr, "] (region [%u,%u))\n", region->start_pc, region->end_pc);
            for (int k = 0; k < region->nglobals; ++k) {
                VarDef *vd = region->global_ptrs[k];
                if (!vd) { fprintf(stderr, "   g[%d] null\n", k); continue; }
                fprintf(stderr, "   g[%d] name=%s tag=%d int=%lld state=%d\n", k, vd->name,
                        (int)vd->value.tag, (long long)vd->value.u.i, vd->state);
            }
        }
        if (region->deopt_count >= JIT_DEOPT_LIMIT) region->compiled = -1; /* 反复 deopt：不再尝试 */
    } else if (fb) {
        feedback_note_exec(fb, 0);
    }
    return rc;
}
