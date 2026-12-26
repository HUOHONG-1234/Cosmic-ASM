/* v12 Tabby Cat: CBC2 字节码（兼容 CBC1 ESU）-> x86-64 机器码 -> 自带 PE 写入器 + 内嵌运行时镜像。
 *
 * 覆盖全部 CBC 操作码：栈/数值/变量/比较走内联快路径或 vm_do_* 辅助，其余
 * （文本/数组/记录/tape/try/dog/block/DLL/打印/…）由运行时里的单步解释器
 * vm_exec_one 兜底——语义与 cosmicvm 完全一致。全部状态都在 Vm 结构里，
 * cosmic_entry(vm) 按内嵌的 pc→本机偏移表（pc_map）跳到对应指令，因此
 * 出错/try 恢复时只需重新调用 cosmic_entry 即可在任意指令处继续。 */
#include "x64_codegen.h"
#include "x64.h"
#include "cpu.h"
#include "x64_pe.h"
#include "x64_elf.h"
#include "rt_image.h"
#include "rt_payload.h"
#include "cb.h"
#include "isa.h"
#include "disasm.h"
#include "vm.h"
#include "numloop.h"
#include "numloop_codegen.h"
#include "nir.h"
#include "cbc.h"
#include "typeinfo.h"
#include "v22loop.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#ifdef COSMIC_HAS_RT_BLOB
#include "rt_abi.inc"
#endif

/* v22.2: the AOT backend emits a PE on Windows and an ELF on Linux. Both use
 * the same instruction emitter; only the runtime-call register assignment, the
 * image base arithmetic and the final image writer differ. */
#ifdef _WIN32
#define AOT_IMG_BASE PE_IMAGE_BASE
#define AOT_ARG0 X64_RCX /* runtime call argument registers (int/pointer class) */
#define AOT_ARG1 X64_RDX
#define AOT_ARG2 X64_R8
#define AOT_ARG3 X64_R9
#else
#define AOT_IMG_BASE 0ULL
#define AOT_ARG0 X64_RDI
#define AOT_ARG1 X64_RSI
#define AOT_ARG2 X64_RDX
#define AOT_ARG3 X64_RCX
#endif

static int fail(AotError *error, int line, const char *fmt, ...) {
    char buffer[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    if (error) {
        free(error->message);
        error->message = xstrdup(buffer);
        error->line = line;
    }
    return -1;
}

void aot_error_free(AotError *error) {
    if (!error) return;
    free(error->message);
    error->message = NULL;
    error->line = 0;
}

#ifndef COSMIC_HAS_RT_BLOB
int x64_aot_compile(const unsigned char *bytecode, size_t len, const char *output_path, AotError *error) {
    (void)bytecode;
    (void)len;
    (void)output_path;
    if (error) { error->message = NULL; error->line = 0; }
    return fail(error, 0, "the x64 AOT backend is only available on win-x64");
}
int x64_aot_compile_ex(const unsigned char *bytecode, size_t len, const char *output_path,
                       const AotExport *exports, size_t export_count, AotError *error) {
    (void)bytecode; (void)len; (void)output_path; (void)exports; (void)export_count;
    if (error) { error->message = NULL; error->line = 0; }
    return fail(error, 0, "DLL output is only available on win-x64");
}
#else

/* ---------- CBC1 读取 ---------- */

typedef struct {
    uint32_t name_off;
    uint32_t entry, argc, locals, flags;
} BcFunc;

typedef struct {
    const unsigned char *data;
    size_t len;
    uint32_t entry_pc, code_len;
    uint32_t *const_off;
    uint32_t const_count;
    const unsigned char *code;
    BcFunc *funcs;
    int nfuncs;
    uint8_t math_mode, precision;
    uint16_t flags;
    uint8_t cpu_tier; /* v18.1 header byte 15 hint */
    struct { uint32_t pc, line; } *lines;
    int nlines;
    char **texts;
    TypeInfo *types; /* v22: TYPES metadata (parsed or derived) */
    int has_types;
} Bc;

static uint32_t rd_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const char *const_text(const Bc *bc, uint32_t index) {
    if (index >= bc->const_count) return NULL;
    Bc *mutable_bc = (Bc *)bc;
    if (mutable_bc->texts == NULL) {
        mutable_bc->texts = (char **)xcalloc(bc->const_count ? bc->const_count : 1, sizeof(char *));
    }
    if (mutable_bc->texts[index] != NULL) return mutable_bc->texts[index];
    uint32_t off = bc->const_off[index];
    if (off + 5 > bc->len) return NULL;
    unsigned char tag = bc->data[off];
    if (tag != CONST_TEXT && tag != CONST_BIGINT) return NULL;
    uint32_t n = rd_u32(bc->data + off + 1);
    if (off + 5 + n > bc->len) return NULL;
    char *copy = (char *)xmalloc(n + 1);
    memcpy(copy, bc->data + off + 5, n);
    copy[n] = '\0';
    mutable_bc->texts[index] = copy;
    return copy;
}

static int const_f64_bits(const Bc *bc, uint32_t index, uint64_t *out) {
    if (index >= bc->const_count) return -1;
    uint32_t off = bc->const_off[index];
    if (off + 9 > bc->len) return -1;
    if (bc->data[off] != CONST_F64) return -1;
    *out = (uint64_t)rd_u32(bc->data + off + 1) | ((uint64_t)rd_u32(bc->data + off + 5) << 32);
    return 0;
}

static int bc_open(Bc *bc, const unsigned char *data, size_t len, AotError *error) {
    memset(bc, 0, sizeof(*bc));
    CbcImage img;
    char *ierr = NULL;
    if (!cbc_open(data, len, &img, &ierr)) {
        fail(error, 0, "%s", ierr ? ierr : "invalid bytecode");
        free(ierr);
        return -1;
    }
    bc->data = data;
    bc->len = len;
    bc->math_mode = img.math_mode;
    bc->precision = img.precision ? img.precision : 15;
    bc->flags = img.flags;
    bc->cpu_tier = img.cpu_tier;
    bc->entry_pc = img.entry_pc;
    bc->const_count = img.const_count;
    bc->code_len = img.code_count;
    uint32_t func_count = img.func_count;
    uint32_t line_off = img.line_table_off;
    uint32_t line_count = img.line_count;
    uint32_t const_off = img.const_off;
    uint32_t code_off = img.code_off;
    uint32_t func_off = img.func_off;
    bc->code = data + code_off;
    bc->const_off = (uint32_t *)xcalloc(bc->const_count ? bc->const_count : 1, sizeof(uint32_t));
    {
        size_t pos = const_off;
        for (uint32_t i = 0; i < bc->const_count; ++i) {
            if (pos >= len) return fail(error, 0, "corrupt constant pool");
            bc->const_off[i] = (uint32_t)pos;
            unsigned char tag = data[pos++];
            if (tag == CONST_I64 || tag == CONST_F64) pos += 8;
            else {
                if (pos + 4 > len) return fail(error, 0, "corrupt constant pool");
                pos += 4 + rd_u32(data + pos);
            }
        }
    }
    bc->nlines = (int)line_count;
    bc->lines = xcalloc(line_count ? line_count : 1, sizeof(*bc->lines));
    for (uint32_t i = 0; i < line_count; ++i) {
        size_t off = (size_t)line_off + (size_t)i * 8;
        if (off + 8 > len) break;
        bc->lines[i].pc = rd_u32(data + off);
        bc->lines[i].line = rd_u32(data + off + 4);
    }
    bc->nfuncs = (int)func_count;
    bc->funcs = (BcFunc *)xcalloc(func_count ? func_count : 1, sizeof(BcFunc));
    for (uint32_t i = 0; i < func_count; ++i) {
        size_t off = (size_t)func_off + (size_t)i * 24;
        if (off + 24 > len) break;
        bc->funcs[i].name_off = rd_u32(data + off);
        bc->funcs[i].entry = rd_u32(data + off + 4);
        bc->funcs[i].argc = rd_u32(data + off + 8);
        bc->funcs[i].locals = rd_u32(data + off + 12);
        bc->funcs[i].flags = rd_u32(data + off + 16);
    }
    /* v22: load CBC2 TYPES metadata for the AOT backend (derive when absent). */
    if (img.version == 2) {
        TypeInfo *ti = (TypeInfo *)xcalloc(1, sizeof(TypeInfo));
        char *terr = NULL;
        int ok;
        if (img.has_types)
            ok = typeinfo_parse_blob(data + img.types_off, img.types_size, &img, ti, &terr);
        else
            ok = typeinfo_analyze_image(&img, ti, &terr);
        free(terr);
        if (ok) {
            bc->types = ti;
            bc->has_types = img.has_types;
        } else {
            typeinfo_free(ti);
            free(ti);
        }
    }
    return 0;
}

/* ---------- 指令解码 ---------- */

typedef struct {
    uint32_t pc;
    unsigned char op;
    uint32_t a, b, c;
    int64_t imm;
    uint32_t next;
} Insn;

static int aot_try_v22_loop(NumLoopCodegen *cg, const Bc *bc,
                            uint32_t start, uint32_t end,
                            int allow_fma, int allow_reassoc, int allow_fold) {
    int func_locals = 0;
    int found = -1;
    uint32_t best = 0;
    for (int f = 0; f < bc->nfuncs; ++f) {
        if (bc->funcs[f].entry <= start && bc->funcs[f].entry >= best) {
            best = bc->funcs[f].entry;
            found = f;
        }
    }
    if (found >= 0) func_locals = (int)bc->funcs[found].locals;
    if (func_locals <= 0) return 0;
    V22FuncView *fv = (V22FuncView *)xcalloc((size_t)(bc->nfuncs ? bc->nfuncs : 1), sizeof(V22FuncView));
    for (int i = 0; i < bc->nfuncs; i++) {
        fv[i].entry = bc->funcs[i].entry;
        fv[i].argc = bc->funcs[i].argc;
        fv[i].locals = bc->funcs[i].locals;
        fv[i].flags = bc->funcs[i].flags;
        fv[i].name = const_text(bc, bc->funcs[i].name_off);
    }
    V22LoopEnv env;
    memset(&env, 0, sizeof(env));
    env.data = bc->data;
    env.data_len = bc->len;
    env.code = bc->code;
    env.code_len = bc->code_len;
    env.const_off = bc->const_off;
    env.const_count = bc->const_count;
    env.math_mode = bc->math_mode;
    env.strict = (bc->flags & CBC_FLAG_STRICT) ? 1 : 0;
    env.tolerant = (bc->flags & CBC_FLAG_TOLERANT) ? 1 : 0;
    env.cpu_tier = cg->cpu_tier;
    env.allow_fma = allow_fma;
    env.allow_reassoc = allow_reassoc;
    env.allow_fold = allow_fold;
    env.max_slot = (uint32_t)func_locals;
    env.nfuncs = bc->nfuncs;
    env.funcs = fv;
    env.types = bc->has_types ? bc->types : NULL;
    int max_depth = 0;
    size_t old_len = cg->b->len;
    size_t old_nlabels = cg->b->nlabels;
    size_t old_nfixups = cg->b->nfixups;
    int emitted = 0;
    if (allow_fold) {
        int md = 0;
        /* a nested loop region is entered at its header, so the collapsed
         * whole-loop form sees the same clean state as the interpreter */
        emitted = v22_emit_nested_collapse(&env, start, end, cg, &md);
        if (emitted) max_depth = md;
    }
    if (!emitted) emitted = v22_emit_loop(&env, start, end, cg, &max_depth);
    if (getenv("COSMIC_V22_DEBUG")) fprintf(stderr, "[v22] region %u..%u emitted=%d\n", start, end, emitted);
    if (!emitted) {
        cg->b->len = old_len;
        cg->b->nlabels = old_nlabels;
        cg->b->nfixups = old_nfixups;
    }
    free(fv);
    return emitted;
}

static void decode_insn(const Bc *bc, uint32_t pc, Insn *out) {
    memset(out, 0, sizeof(*out));
    out->pc = pc;
    out->op = bc->code[pc];
    uint32_t bytes = cbc_operand_bytes(out->op);
    out->next = pc + 1 + bytes;
    const unsigned char *body = bc->code + pc + 1;
    switch (out->op) {
        case OP_PUSH_I64: {
            uint64_t raw = (uint64_t)rd_u32(body) | ((uint64_t)rd_u32(body + 4) << 32);
            out->imm = (int64_t)raw;
            break;
        }
        case OP_PUSH_F64: case OP_PUSH_TEXT: case OP_PUSH_BIGINT:
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL:
        case OP_DELETE_GLOBAL: case OP_LOAD_UPVAL: case OP_STORE_UPVAL: case OP_LOAD_TAPE:
        case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: case OP_ARRAY: case OP_MATRIX:
        case OP_RECORD_NEW: case OP_FIELD_GET: case OP_SET_FIELD: case OP_START_BLOCK:
        case OP_EXIT: case OP_JUMP: case OP_REQUIRE_OK: case OP_TAPE_CREATE:
        case OP_TAPE_WRITE: case OP_TAPE_READ: case OP_GC_PIN: case OP_GC_UNPIN:
        case OP_CALLDLL: case OP_LOAD_GLOBAL_SOFT: case OP_CONCAT: case OP_MATCH_STATUS:
        case OP_MATCH_LAST_VALUE:
            if (bytes >= 4) out->a = rd_u32(body);
            break;
        case OP_CALL: case OP_PRINT: case OP_BASH: case OP_LOCK_BEGIN: case OP_PROTON:
        case OP_NUCLEAR_REACTOR: case OP_NEUTRON: case OP_SET_ENCODING:
        case OP_MATCH_GLOBAL: case OP_TRY_ENTER:
            if (bytes >= 8) { out->a = rd_u32(body); out->b = rd_u32(body + 4); }
            break;
        case OP_DOG:
            out->a = rd_u32(body); out->b = rd_u32(body + 4); out->c = rd_u32(body + 8);
            break;
        case OP_SET_LAST_STATUS: case OP_THE_WORLD: case OP_MATH_MODE:
            out->a = body[0];
            break;
        default:
            break;
    }
}

/* ---------- ABI 符号表 ---------- */

enum {
    ABI_vm_exec_one = 0,
    ABI_vm_do_binary,
    ABI_vm_do_logic,
    ABI_vm_do_load_local,
    ABI_vm_do_store_local,
    ABI_vm_do_load_upval,
    ABI_vm_do_store_upval,
    ABI_vm_do_load_global,
    ABI_vm_do_load_global_soft,
    ABI_vm_do_store_global,
    ABI_vm_do_delete_global,
    ABI_vm_do_load_last,
    ABI_vm_do_load_tape,
    ABI_vm_do_set_last,
    ABI_vm_do_set_last_status,
    ABI_vm_do_set_last_none,
    ABI_vm_do_match_status,
    ABI_vm_do_call_begin,
    ABI_vm_do_call_direct,
    ABI_vm_do_ret,
    ABI_cosmic_rt_vm_new,
    ABI_cosmic_rt_run,
    ABI_cosmic_rt_bad_pc,
    ABI_cosmic_rt_boot_begin,
    ABI_cosmic_rt_boot_first,
    ABI_cosmic_rt_boot_end,
    ABI_cosmic_rt_dll_vm_new,
    ABI_cosmic_rt_dll_push_int,
    ABI_cosmic_rt_dll_push_u32,
    ABI_cosmic_rt_dll_push_f64,
    ABI_cosmic_rt_dll_push_f32,
    ABI_cosmic_rt_dll_push_str,
    ABI_cosmic_rt_dll_call_begin,
    ABI_cosmic_rt_dll_pop_int,
    ABI_cosmic_rt_dll_pop_u32,
    ABI_cosmic_rt_dll_pop_f64,
    ABI_cosmic_rt_dll_pop_f32,
    ABI_cosmic_rt_dll_pop_str,
    ABI_cosmic_rt_dll_last_error,
    ABI_cosmic_rt_dll_clear_error,
    ABI_cosmic_rt_dll_release,
    ABI_COUNT
};

static const uint32_t ABI_RVA[ABI_COUNT] = {
    (uint32_t)(RT_ADDR_vm_exec_one - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_binary - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_logic - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_load_local - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_store_local - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_load_upval - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_store_upval - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_load_global - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_load_global_soft - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_store_global - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_delete_global - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_load_last - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_load_tape - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_set_last - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_set_last_status - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_set_last_none - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_match_status - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_call_begin - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_call_direct - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_vm_do_ret - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_vm_new - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_run - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_bad_pc - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_boot_begin - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_boot_first - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_boot_end - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_vm_new - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_push_int - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_push_u32 - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_push_f64 - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_push_f32 - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_push_str - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_call_begin - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_pop_int - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_pop_u32 - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_pop_f64 - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_pop_f32 - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_pop_str - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_last_error - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_clear_error - AOT_IMG_BASE),
    (uint32_t)(RT_ADDR_cosmic_rt_dll_release - AOT_IMG_BASE),
};

/* ---------- 生成状态 ---------- */

enum { FIX_RDATA = 0, FIX_ABI = 1, FIX_TEXT = 2, FIX_ENTRY = 3, FIX_IAT = 4 };

typedef struct { size_t imm_offset; int kind; uint32_t index; } AbsFix;

typedef struct {
    const Bc *bc;
    X64Buf code;
    StrBuf rdata;
    AbsFix *fixes;
    size_t nfixes, fixes_cap;
    PeImport *imports;
    size_t nimports, imports_cap;
    uint32_t *pc_map;          /* pc -> offset relative to code_origin */
    size_t code_origin_off;    /* entry offset inside `code` */
    int label_dispatch, label_epilogue, label_badpc;
    uint32_t rdata_cbc_off, rdata_pcmap_off;
    AotError *error;
} Gen;

#define VAL_SIZE ((int32_t)sizeof(Value))
_Static_assert(sizeof(Value) == 24, "emit_sync_sp assumes a 24-byte Value (see the magic division by 3)");
#define VAL_TAG_OFF ((int32_t)offsetof(Value, tag))
#define VAL_DATA_OFF ((int32_t)offsetof(Value, u))
#define OFF_VM_STACK ((int32_t)offsetof(Vm, stack))
#define OFF_VM_SP ((int32_t)offsetof(Vm, sp))
#define OFF_VM_PC ((int32_t)offsetof(Vm, pc))
#define OFF_VM_EXITING ((int32_t)offsetof(Vm, exiting))
#define OFF_VM_EXIT_CODE ((int32_t)offsetof(Vm, exit_code))
#define OFF_VM_CPU_TIER ((int32_t)offsetof(Vm, cpu_tier))
#define AOT_ARR_DATA_OFF ((int32_t)offsetof(ArrayVal, data))
#define AOT_ARR_LEN_OFF  ((int32_t)offsetof(ArrayVal, len))

static void push_fix(Gen *g, size_t imm_offset, int kind, uint32_t index) {
    if (g->nfixes == g->fixes_cap) {
        g->fixes_cap = g->fixes_cap ? g->fixes_cap * 2 : 64;
        g->fixes = (AbsFix *)xrealloc(g->fixes, g->fixes_cap * sizeof(AbsFix));
    }
    g->fixes[g->nfixes].imm_offset = imm_offset;
    g->fixes[g->nfixes].kind = kind;
    g->fixes[g->nfixes].index = index;
    g->nfixes++;
}

static void emit_abs(Gen *g, int reg, int kind, uint32_t index) {
    x64_mov_abs(&g->code, reg, 0);
    push_fix(g, g->code.len - 8, kind, index);
}

static void emit_abi_ref(Gen *g, int reg, int abi_index) {
    emit_abs(g, reg, FIX_ABI, (uint32_t)abi_index);
}

static void emit_abi_call(Gen *g, int abi_index) {
    emit_abi_ref(g, X64_RAX, abi_index);
    x64_call_reg(&g->code, X64_RAX);
}

static size_t import_add(Gen *g, const char *dll, const char *symbol) {
    for (size_t i = 0; i < g->nimports; ++i) {
        if (str_ieq(g->imports[i].dll, dll) && strcmp(g->imports[i].symbol, symbol) == 0) return i;
    }
    if (g->nimports == g->imports_cap) {
        g->imports_cap = g->imports_cap ? g->imports_cap * 2 : 16;
        g->imports = (PeImport *)xrealloc(g->imports, g->imports_cap * sizeof(PeImport));
    }
    g->imports[g->nimports].dll = dll;
    g->imports[g->nimports].symbol = symbol;
    return g->nimports++;
}

/* ---------- 状态同步 ---------- */

static void emit_sync_sp(Gen *g) {
    X64Buf *b = &g->code;
    /* vm->sp = (r12 - r15) / VAL_SIZE。VAL_SIZE = 24 = 3 * 8：先右移 3 位（整除），
     * 再用 32 位魔数 0xAAAAAAAB 乘高位除 3 —— 比 `div r64`（几十个周期）便宜得多，
     * 因为每条指令调运行时时都要同步一次。 */
    x64_mov_rr(b, X64_RAX, X64_R12);
    x64_sub_rr(b, X64_RAX, X64_R15);
    x64_shr_ri(b, X64_RAX, 3);
    x64_mov_ri32(b, X64_RDX, 0xAAAAAAAB);
    x64_imul_rr(b, X64_RAX, X64_RDX);
    x64_shr_ri(b, X64_RAX, 33);
    x64_mov_mr32(b, X64_RBX, OFF_VM_SP, X64_RAX);
}

static void emit_reload_sp(Gen *g) {
    X64Buf *b = &g->code;
    x64_mov_rm(b, X64_R15, X64_RBX, OFF_VM_STACK);
    x64_mov_rm32(b, X64_RAX, X64_RBX, OFF_VM_SP);
    x64_mov_rr(b, X64_RDX, X64_RAX);
    x64_add_rr(b, X64_RAX, X64_RDX);
    x64_add_rr(b, X64_RAX, X64_RDX);
    x64_shl_ri(b, X64_RAX, 3);
    x64_lea(b, X64_R12, X64_R15, 0);
    x64_add_rr(b, X64_R12, X64_RAX);
}

static void emit_copy_value(X64Buf *b, int dst_base, int32_t dst_disp, int src_base, int32_t src_disp) {
    /* RCX as scratch; callers only pass R12/RAX/RBX as bases */
    for (int offset = 0; offset < VAL_SIZE; offset += 8) {
        x64_mov_rm(b, X64_RCX, src_base, src_disp + offset);
        x64_mov_mr(b, dst_base, dst_disp + offset, X64_RCX);
    }
}

static void emit_push_int(X64Buf *b, int64_t value) {
    x64_mov_mi32(b, X64_R12, VAL_TAG_OFF, V_INT);
    x64_mov_mi32(b, X64_R12, VAL_TAG_OFF + 4, 0);
    if (value >= -2147483648LL && value <= 2147483647LL) {
        x64_mov_mi64(b, X64_R12, VAL_DATA_OFF, value);
    } else {
        x64_mov_abs(b, X64_RAX, (uint64_t)value);
        x64_mov_mr(b, X64_R12, VAL_DATA_OFF, X64_RAX);
    }
    x64_mov_mi32(b, X64_R12, VAL_DATA_OFF + 8, 0);
    x64_mov_mi32(b, X64_R12, VAL_DATA_OFF + 12, 0);
    x64_add_ri(b, X64_R12, VAL_SIZE);
}

static void emit_push_float_bits(X64Buf *b, uint64_t bits) {
    x64_mov_mi32(b, X64_R12, VAL_TAG_OFF, V_FLOAT);
    x64_mov_mi32(b, X64_R12, VAL_TAG_OFF + 4, 0);
    x64_mov_abs(b, X64_RAX, bits);
    x64_mov_mr(b, X64_R12, VAL_DATA_OFF, X64_RAX);
    x64_mov_mi32(b, X64_R12, VAL_DATA_OFF + 8, 0);
    x64_mov_mi32(b, X64_R12, VAL_DATA_OFF + 12, 0);
    x64_add_ri(b, X64_R12, VAL_SIZE);
}

/* 准备一次运行时调用：vm->pc = pc，同步 vm->sp，rcx = vm。 */
static void prepare_call(Gen *g, uint32_t pc) {
    X64Buf *b = &g->code;
    x64_mov_mi64(b, X64_RBX, OFF_VM_PC, (int64_t)pc);
    emit_sync_sp(g);
    x64_mov_rr(b, AOT_ARG0, X64_RBX);
}

static void finish_call(Gen *g) {
    emit_reload_sp(g);
}

/* vm_exec_one 兜底：pc 可能改变（jump/ret/trap）或置 exiting。 */
static void emit_exec_one(Gen *g, uint32_t pc, uint32_t next_pc) {
    X64Buf *b = &g->code;
    prepare_call(g, pc);
    emit_abi_call(g, ABI_vm_exec_one);
    finish_call(g);
    x64_cmp_mi32(b, X64_RBX, OFF_VM_EXITING, 0);
    x64_jcc(b, X64_CC_NE, g->label_epilogue);
    x64_mov_rm32(b, X64_RAX, X64_RBX, OFF_VM_PC);
    x64_cmp_ri(b, X64_RAX, (int32_t)next_pc);
    x64_jcc(b, X64_CC_NE, g->label_dispatch);
}

/* 真值测试：把 [r12 - VAL_SIZE] 的真假值算到 RAX（0/1）；非 V_INT/V_FLOAT 跳 fallback。 */
static void emit_truthy_reg(Gen *g, int label_fallback) {
    X64Buf *b = &g->code;
    int is_int = x64_new_label(b);
    int is_float = x64_new_label(b);
    int done = x64_new_label(b);
    x64_mov_rm32(b, X64_RAX, X64_R12, -VAL_SIZE + VAL_TAG_OFF);
    x64_cmp_ri(b, X64_RAX, V_INT);
    x64_jcc(b, X64_CC_E, is_int);
    x64_cmp_ri(b, X64_RAX, V_FLOAT);
    x64_jcc(b, X64_CC_E, is_float);
    x64_jmp(b, label_fallback);
    x64_bind(b, is_int);
    x64_mov_rm(b, X64_RAX, X64_R12, -VAL_SIZE + VAL_DATA_OFF);
    x64_test_rr(b, X64_RAX, X64_RAX);
    x64_setcc_r8(b, X64_CC_NE, X64_RAX);
    x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
    x64_jmp(b, done);
    x64_bind(b, is_float);
    x64_movsd_xm(b, X64_XMM0, X64_R12, -VAL_SIZE + VAL_DATA_OFF);
    x64_xorpd(b, X64_XMM1, X64_XMM1);
    x64_ucomisd(b, X64_XMM0, X64_XMM1);
    x64_setcc_r8(b, X64_CC_NE, X64_RAX);
    x64_movzx_r64_r8(b, X64_RAX, X64_RAX);
    x64_setcc_r8(b, X64_CC_P, X64_RCX);
    x64_movzx_r64_r8(b, X64_RCX, X64_RCX);
    x64_or_rr(b, X64_RAX, X64_RCX);
    x64_bind(b, done);
}

/* ---------- 每条指令的代码生成 ---------- */

static void emit_instruction(Gen *g, const Insn *in, uint32_t pc, const int *labels, uint32_t next_pc) {
    X64Buf *b = &g->code;
    uint32_t target_label = (in->a < g->bc->code_len) ? (uint32_t)labels[in->a] : (uint32_t)g->label_epilogue;
    (void)target_label;
    switch (in->op) {
        case OP_NOP:
            break;
        case OP_PUSH_I64:
            emit_push_int(b, in->imm);
            break;
        case OP_PUSH_F64: {
            uint64_t bits = 0;
            if (const_f64_bits(g->bc, in->a, &bits) != 0) { emit_exec_one(g, pc, next_pc); break; }
            emit_push_float_bits(b, bits);
            break;
        }
        case OP_POP:
            x64_sub_ri(b, X64_R12, VAL_SIZE);
            break;
        case OP_DUP:
            emit_copy_value(b, X64_R12, 0, X64_R12, -VAL_SIZE);
            x64_add_ri(b, X64_R12, VAL_SIZE);
            break;
        case OP_SWAP: {
            for (int offset = 0; offset < VAL_SIZE; offset += 8) {
                x64_mov_rm(b, X64_RAX, X64_R12, -2 * VAL_SIZE + offset);
                x64_mov_rm(b, X64_RCX, X64_R12, -VAL_SIZE + offset);
                x64_mov_mr(b, X64_R12, -2 * VAL_SIZE + offset, X64_RCX);
                x64_mov_mr(b, X64_R12, -VAL_SIZE + offset, X64_RAX);
            }
            break;
        }
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV:
        case OP_MOD: case OP_POW: case OP_NEG: case OP_BITAND: case OP_BITOR:
        case OP_BITXOR: case OP_SHL: case OP_SHR: case OP_BITNOT:
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
            prepare_call(g, pc);
            x64_mov_ri32(b, AOT_ARG1, (int32_t)in->op);
            emit_abi_call(g, ABI_vm_do_binary);
            finish_call(g);
            break;
        }
        case OP_AND: case OP_OR: case OP_NOT: {
            prepare_call(g, pc);
            x64_mov_ri32(b, AOT_ARG1, (int32_t)in->op);
            emit_abi_call(g, ABI_vm_do_logic);
            finish_call(g);
            break;
        }
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_UPVAL: case OP_STORE_UPVAL:
        case OP_LOAD_GLOBAL: case OP_LOAD_GLOBAL_SOFT: case OP_STORE_GLOBAL: case OP_DELETE_GLOBAL:
        case OP_LOAD_TAPE: case OP_MATCH_STATUS: {
            int abi = ABI_vm_do_load_local;
            if (in->op == OP_STORE_LOCAL) abi = ABI_vm_do_store_local;
            else if (in->op == OP_LOAD_UPVAL) abi = ABI_vm_do_load_upval;
            else if (in->op == OP_STORE_UPVAL) abi = ABI_vm_do_store_upval;
            else if (in->op == OP_LOAD_GLOBAL) abi = ABI_vm_do_load_global;
            else if (in->op == OP_LOAD_GLOBAL_SOFT) abi = ABI_vm_do_load_global_soft;
            else if (in->op == OP_STORE_GLOBAL) abi = ABI_vm_do_store_global;
            else if (in->op == OP_DELETE_GLOBAL) abi = ABI_vm_do_delete_global;
            else if (in->op == OP_LOAD_TAPE) abi = ABI_vm_do_load_tape;
            else if (in->op == OP_MATCH_STATUS) abi = ABI_vm_do_match_status;
            prepare_call(g, pc);
            x64_mov_ri32(b, AOT_ARG1, (int32_t)in->a);
            emit_abi_call(g, abi);
            finish_call(g);
            break;
        }
        case OP_LOAD_LAST:
            prepare_call(g, pc);
            emit_abi_call(g, ABI_vm_do_load_last);
            finish_call(g);
            break;
        case OP_SET_LAST:
            prepare_call(g, pc);
            emit_abi_call(g, ABI_vm_do_set_last);
            finish_call(g);
            break;
        case OP_SET_LAST_STATUS:
            prepare_call(g, pc);
            x64_mov_ri32(b, AOT_ARG1, (int32_t)in->a);
            emit_abi_call(g, ABI_vm_do_set_last_status);
            finish_call(g);
            break;
        case OP_SET_LAST_NONE:
            prepare_call(g, pc);
            emit_abi_call(g, ABI_vm_do_set_last_none);
            finish_call(g);
            break;
        case OP_CALL: {
            int fallback = x64_new_label(b);
            int done = x64_new_label(b);
            int direct_fi = -1;
            if (in->a < g->bc->const_count) {
                const char *cname = const_text(g->bc, in->a);
                if (cname) {
                    for (int fi = 0; fi < g->bc->nfuncs; fi++) {
                        uint32_t noff = g->bc->funcs[fi].name_off;
                        const char *fname = const_text(g->bc, noff);
                        if (fname && str_ieq(fname, cname)) { direct_fi = fi; break; }
                    }
                }
            }
            if (direct_fi >= 0) {
                /* v18: AOT direct call - the callee index is known at compile
                 * time; a tiny runtime helper builds the frame and jumps to the
                 * callee's compiled entry through the dispatch table. */
                prepare_call(g, next_pc);
                x64_mov_ri32(b, AOT_ARG1, (int32_t)direct_fi);
                x64_mov_ri32(b, AOT_ARG2, (int32_t)in->b);
                emit_abi_call(g, ABI_vm_do_call_direct);
                x64_test_rr32(b, X64_RAX, X64_RAX);
                x64_jcc(b, X64_CC_S, fallback);
                finish_call(g);
                x64_jmp(b, g->label_dispatch);
            } else {
                prepare_call(g, next_pc);
                x64_mov_ri32(b, AOT_ARG1, (int32_t)in->a);
                x64_mov_ri32(b, AOT_ARG2, (int32_t)in->b);
                emit_abi_call(g, ABI_vm_do_call_begin);
                x64_test_rr32(b, X64_RAX, X64_RAX);
                x64_jcc(b, X64_CC_S, fallback);
                finish_call(g);
                x64_jmp(b, g->label_dispatch);
            }
            x64_bind(b, fallback);
            finish_call(g);
            emit_exec_one(g, pc, next_pc);
            x64_bind(b, done);
            break;
        }
        case OP_JMP:
            x64_jmp(b, (int)target_label);
            break;
        case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
            int fallback = x64_new_label(b);
            int next_label = (next_pc < g->bc->code_len) ? labels[next_pc] : g->label_epilogue;
            emit_truthy_reg(g, fallback);
            x64_sub_ri(b, X64_R12, VAL_SIZE);
            x64_test_rr(b, X64_RAX, X64_RAX);
            x64_jcc(b, in->op == OP_JMP_IF_FALSE ? X64_CC_E : X64_CC_NE, (int)target_label);
            x64_jmp(b, next_label);
            x64_bind(b, fallback);
            emit_exec_one(g, pc, next_pc);
            x64_bind(b, next_label);
            break;
        }
        case OP_RET: case OP_RET_NONE: {
            prepare_call(g, next_pc);
            x64_mov_ri32(b, AOT_ARG1, in->op == OP_RET ? 1 : 0);
            emit_abi_call(g, ABI_vm_do_ret);
            finish_call(g);
            x64_jmp(b, g->label_dispatch);
            break;
        }
        case OP_LOAD_INDEX: {
            /* v18 fast path: [.. array, index] -> [.. value]; guards fall back to
             * the interpreter so every error message stays identical. */
            int fallback = x64_new_label(b);
            int done = x64_new_label(b);
            x64_mov_rm32(b, X64_RAX, X64_R12, -2 * VAL_SIZE + VAL_TAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_ARRAY);
            x64_jcc(b, X64_CC_NE, fallback);
            x64_mov_rm32(b, X64_RAX, X64_R12, -VAL_SIZE + VAL_TAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_INT);
            x64_jcc(b, X64_CC_NE, fallback);
            x64_mov_rm(b, X64_RAX, X64_R12, -2 * VAL_SIZE + VAL_DATA_OFF);
            x64_mov_rm(b, X64_RDX, X64_R12, -VAL_SIZE + VAL_DATA_OFF);
            x64_cmp_rm(b, X64_RDX, X64_RAX, AOT_ARR_LEN_OFF);
            x64_jcc(b, X64_CC_AE, fallback);
            x64_mov_rm(b, X64_RAX, X64_RAX, AOT_ARR_DATA_OFF);
            x64_movsd_xmi(b, X64_XMM0, X64_RAX, X64_RDX, 3, 0);
            x64_sub_ri(b, X64_R12, 2 * VAL_SIZE);
            x64_mov_mi32(b, X64_R12, VAL_TAG_OFF, V_FLOAT);
            x64_mov_mi32(b, X64_R12, VAL_TAG_OFF + 4, 0);
            x64_movsd_mx(b, X64_R12, VAL_DATA_OFF, X64_XMM0);
            x64_mov_mi32(b, X64_R12, VAL_DATA_OFF + 8, 0);
            x64_mov_mi32(b, X64_R12, VAL_DATA_OFF + 12, 0);
            x64_add_ri(b, X64_R12, VAL_SIZE);
            x64_jmp(b, done);
            x64_bind(b, fallback);
            emit_exec_one(g, pc, next_pc);
            x64_bind(b, done);
            break;
        }
        case OP_STORE_INDEX: {
            int fallback = x64_new_label(b);
            int done = x64_new_label(b);
            x64_mov_rm32(b, X64_RAX, X64_R12, -3 * VAL_SIZE + VAL_TAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_ARRAY);
            x64_jcc(b, X64_CC_NE, fallback);
            x64_mov_rm32(b, X64_RAX, X64_R12, -2 * VAL_SIZE + VAL_TAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_INT);
            x64_jcc(b, X64_CC_NE, fallback);
            x64_mov_rm32(b, X64_RAX, X64_R12, -VAL_SIZE + VAL_TAG_OFF);
            x64_cmp_ri(b, X64_RAX, V_FLOAT);
            x64_jcc(b, X64_CC_NE, fallback);
            x64_mov_rm(b, X64_RAX, X64_R12, -3 * VAL_SIZE + VAL_DATA_OFF);
            x64_mov_rm(b, X64_RDX, X64_R12, -2 * VAL_SIZE + VAL_DATA_OFF);
            x64_cmp_rm(b, X64_RDX, X64_RAX, AOT_ARR_LEN_OFF);
            x64_jcc(b, X64_CC_AE, fallback);
            x64_mov_rm(b, X64_RAX, X64_RAX, AOT_ARR_DATA_OFF);
            x64_movsd_xm(b, X64_XMM0, X64_R12, -VAL_SIZE + VAL_DATA_OFF);
            x64_movsd_mxi(b, X64_RAX, X64_RDX, 3, 0, X64_XMM0);
            x64_sub_ri(b, X64_R12, 3 * VAL_SIZE);
            x64_jmp(b, done);
            x64_bind(b, fallback);
            emit_exec_one(g, pc, next_pc);
            x64_bind(b, done);
            break;
        }
        case OP_EXIT:
            x64_mov_mi32(b, X64_RBX, OFF_VM_EXITING, 1);
            x64_mov_mi32(b, X64_RBX, OFF_VM_EXIT_CODE, (int32_t)in->a);
            x64_mov_mi64(b, X64_RBX, OFF_VM_PC, (int64_t)next_pc);
            x64_jmp(b, g->label_epilogue);
            break;
        default:
            emit_exec_one(g, pc, next_pc);
            break;
    }
}

/* ---------- v22.2: DLL export wrappers ---------- */

enum { EXP_VOID = 0, EXP_INT, EXP_I32, EXP_U32, EXP_F64, EXP_F32, EXP_STR };

static int aot_export_kind(const char *t) {
    if (!t) return -1;
    if (str_ieq(t, "VOID")) return EXP_VOID;
    if (str_ieq(t, "DOUBLE") || str_ieq(t, "FLOAT")) return EXP_F64;
    if (str_ieq(t, "FLOAT32") || str_ieq(t, "F32")) return EXP_F32;
    if (str_ieq(t, "INT32") || str_ieq(t, "I32")) return EXP_I32;
    if (str_ieq(t, "UINT32") || str_ieq(t, "U32") || str_ieq(t, "BOOL")) return EXP_U32;
    if (str_ieq(t, "INT") || str_ieq(t, "INT64") || str_ieq(t, "I64") ||
        str_ieq(t, "UINT") || str_ieq(t, "UINT64") || str_ieq(t, "U64") ||
        str_ieq(t, "PTR") || str_ieq(t, "PTR64")) return EXP_INT;
    if (str_ieq(t, "STR") || str_ieq(t, "LPCSTR")) return EXP_STR;
    return -1;
}

static int aot_parse_params(const char *params, int *kinds, int max) {
    int n = 0;
    const char *p = params ? params : "";
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != ',') p++;
        const char *e = p;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        if (e > s) {
            char tm[32];
            size_t len = (size_t)(e - s);
            if (len >= sizeof(tm) || n >= max) return -1;
            memcpy(tm, s, len);
            tm[len] = 0;
            int k = aot_export_kind(tm);
            if (k < 0 || k == EXP_VOID) return -1;
            kinds[n++] = k;
        }
        if (*p == ',') p++;
    }
    return n;
}

/* Emit one Windows x64 C ABI wrapper for an exported Cosmic function.
 *
 * Frame (rsp-relative, 296 bytes after pushing 8 non-volatile GPRs):
 *   0..63    outgoing args / shadow space + 5th argument slot
 *   64..223  saved XMM6..XMM15
 *   224..287 spilled incoming arguments (up to 8, canonical 64-bit / double)
 *   288..295 exit_code storage */
static int emit_dll_wrapper(Gen *g, const Bc *bc, const AotExport *e, uint32_t vm_slot_off,
                            AotError *error) {
    int fi = -1;
    for (int i = 0; i < bc->nfuncs; i++) {
        const char *fn = const_text(bc, bc->funcs[i].name_off);
        if (fn && str_ieq(fn, e->name)) { fi = i; break; }
    }
    if (fi < 0) return fail(error, e->line, "dll export: unknown function '%s'", e->name);
    int pkind[8];
    int argc = aot_parse_params(e->params, pkind, 8);
    if (argc < 0) return fail(error, e->line, "dll export: bad parameter list for '%s'", e->name);
    if (argc > 8) return fail(error, e->line, "dll export: '%s' has more than 8 parameters", e->name);
    if ((int)bc->funcs[fi].argc != argc)
        return fail(error, e->line, "dll export: '%s' takes %u argument(s), signature has %d",
                    e->name, bc->funcs[fi].argc, argc);
    int rkind = aot_export_kind(e->ret);
    if (rkind < 0) return fail(error, e->line, "dll export: unknown return type '%s'", e->ret);

    X64Buf *b = &g->code;
    static const int ireg[4] = { X64_RCX, X64_RDX, X64_R8, X64_R9 };
    x64_push(b, X64_RBP);
    x64_push(b, X64_RBX);
    x64_push(b, X64_RSI);
    x64_push(b, X64_RDI);
    x64_push(b, X64_R12);
    x64_push(b, X64_R13);
    x64_push(b, X64_R14);
    x64_push(b, X64_R15);
    x64_sub_ri(b, X64_RSP, 296);
    for (int r = 6; r <= 15; r++) x64_movdqu_store(b, X64_RSP, 64 + (r - 6) * 16, r);

    for (int i = 0; i < argc; i++) {
        uint32_t spill = (uint32_t)(224 + i * 8);
        int isflt = (pkind[i] == EXP_F64 || pkind[i] == EXP_F32);
        if (i < 4) {
            if (isflt) {
                int xr = X64_XMM0 + i;
                if (pkind[i] == EXP_F32) x64_cvtss2sd(b, xr, xr);
                x64_movsd_mx(b, X64_RSP, (int32_t)spill, xr);
            } else {
                x64_mov_mr(b, X64_RSP, (int32_t)spill, ireg[i]);
            }
        } else {
            int32_t stack_off = (int32_t)(400 + (i - 4) * 8);
            if (isflt) {
                if (pkind[i] == EXP_F64) {
                    x64_movsd_xm(b, X64_XMM7, X64_RSP, stack_off);
                } else {
                    x64_movss_xm(b, X64_XMM7, X64_RSP, stack_off);
                    x64_cvtss2sd(b, X64_XMM7, X64_XMM7);
                }
                x64_movsd_mx(b, X64_RSP, (int32_t)spill, X64_XMM7);
            } else {
                x64_mov_rm(b, X64_RAX, X64_RSP, stack_off);
                x64_mov_mr(b, X64_RSP, (int32_t)spill, X64_RAX);
            }
        }
    }

    emit_abi_call(g, ABI_cosmic_rt_dll_clear_error);

    /* vm = *(rdata + vm_slot); lazily created on the first call */
    int fail_lbl = x64_new_label(b);
    int have_vm = x64_new_label(b);
    emit_abs(g, X64_RAX, FIX_RDATA, vm_slot_off);
    x64_mov_rm(b, X64_RAX, X64_RAX, 0);
    x64_test_rr(b, X64_RAX, X64_RAX);
    x64_jcc(b, X64_CC_NE, have_vm);
    emit_abs(g, X64_RCX, FIX_RDATA, g->rdata_cbc_off);
    x64_mov_ri32(b, X64_RDX, (int32_t)bc->len);
    emit_abi_call(g, ABI_cosmic_rt_dll_vm_new);
    x64_test_rr(b, X64_RAX, X64_RAX);
    x64_jcc(b, X64_CC_E, fail_lbl);
    emit_abs(g, X64_RCX, FIX_RDATA, vm_slot_off);
    x64_mov_mr(b, X64_RCX, 0, X64_RAX);
    x64_bind(b, have_vm);
    x64_mov_rr(b, X64_R12, X64_RAX);

    for (int i = 0; i < argc; i++) {
        x64_mov_rr(b, X64_RCX, X64_R12);
        int32_t spill = (int32_t)(224 + i * 8);
        if (pkind[i] == EXP_F64 || pkind[i] == EXP_F32) {
            x64_movsd_xm(b, X64_XMM1, X64_RSP, spill);
            emit_abi_call(g, pkind[i] == EXP_F64 ? ABI_cosmic_rt_dll_push_f64
                                                 : ABI_cosmic_rt_dll_push_f32);
        } else if (pkind[i] == EXP_U32) {
            x64_mov_rm32(b, X64_RDX, X64_RSP, spill);
            emit_abi_call(g, ABI_cosmic_rt_dll_push_u32);
        } else if (pkind[i] == EXP_STR) {
            x64_mov_rm(b, X64_RDX, X64_RSP, spill);
            emit_abi_call(g, ABI_cosmic_rt_dll_push_str);
        } else if (pkind[i] == EXP_I32) {
            x64_mov_rm32(b, X64_RDX, X64_RSP, spill);
            x64_movsxd_rr(b, X64_RDX, X64_RDX);
            emit_abi_call(g, ABI_cosmic_rt_dll_push_int);
        } else {
            x64_mov_rm(b, X64_RDX, X64_RSP, spill);
            emit_abi_call(g, ABI_cosmic_rt_dll_push_int);
        }
    }

    x64_mov_rr(b, X64_RCX, X64_R12);
    x64_mov_ri32(b, X64_RDX, fi);
    x64_mov_ri32(b, X64_R8, argc);
    emit_abi_call(g, ABI_cosmic_rt_dll_call_begin);
    x64_test_rr(b, X64_RAX, X64_RAX);
    x64_jcc(b, X64_CC_NE, fail_lbl);

    x64_mov_rr(b, X64_RCX, X64_R12);
    emit_abs(g, X64_RDX, FIX_ENTRY, 0);
    emit_abs(g, X64_R8, FIX_RDATA, g->rdata_pcmap_off);
    emit_abs(g, X64_R9, FIX_ENTRY, 0);
    x64_lea(b, X64_RAX, X64_RSP, 288);
    x64_mov_mr(b, X64_RSP, 32, X64_RAX);
    emit_abi_call(g, ABI_cosmic_rt_run);
    x64_test_rr(b, X64_RAX, X64_RAX);
    x64_jcc(b, X64_CC_NE, fail_lbl);

    if (rkind == EXP_VOID) {
        x64_mov_ri32(b, X64_RAX, 0);
    } else if (rkind == EXP_F64 || rkind == EXP_F32) {
        x64_mov_rr(b, X64_RCX, X64_R12);
        x64_mov_ri32(b, X64_RDX, 0);
        emit_abi_call(g, ABI_cosmic_rt_dll_pop_f64);
        if (rkind == EXP_F32) x64_cvtsd2ss(b, X64_XMM0, X64_XMM0);
    } else if (rkind == EXP_STR) {
        x64_mov_rr(b, X64_RCX, X64_R12);
        x64_mov_ri32(b, X64_RDX, 0);
        emit_abi_call(g, ABI_cosmic_rt_dll_pop_str);
    } else if (rkind == EXP_U32) {
        x64_mov_rr(b, X64_RCX, X64_R12);
        x64_mov_ri32(b, X64_RDX, 0);
        emit_abi_call(g, ABI_cosmic_rt_dll_pop_u32);
    } else {
        x64_mov_rr(b, X64_RCX, X64_R12);
        x64_mov_ri32(b, X64_RDX, 0);
        emit_abi_call(g, ABI_cosmic_rt_dll_pop_int);
    }
    int done_lbl = x64_new_label(b);
    x64_jmp(b, done_lbl);
    x64_bind(b, fail_lbl);
    x64_mov_ri32(b, X64_RAX, 0);
    x64_vxorps(b, X64_XMM0, X64_XMM0, X64_XMM0);
    x64_bind(b, done_lbl);
    for (int r = 6; r <= 15; r++) x64_movdqu_load(b, r, X64_RSP, 64 + (r - 6) * 16);
    x64_add_ri(b, X64_RSP, 296);
    x64_pop(b, X64_R15);
    x64_pop(b, X64_R14);
    x64_pop(b, X64_R13);
    x64_pop(b, X64_R12);
    x64_pop(b, X64_RDI);
    x64_pop(b, X64_RSI);
    x64_pop(b, X64_RBX);
    x64_pop(b, X64_RBP);
    x64_ret(b);
    return 0;
}

/* ---------- 入口 ---------- */

static int x64_aot_compile_impl(const unsigned char *bytecode, size_t len, const char *output_path,
                                const AotExport *exports, size_t export_count, AotError *error) {
    if (error) { error->message = NULL; error->line = 0; }
    size_t rt_size = 0;
    const unsigned char *rt_blob = cosmic_rt_image(&rt_size);
    if (!rt_blob || rt_size == 0) return fail(error, 0, "internal: runtime image is missing");
    RtImage rt;
    char *rt_err = NULL;
    if (rt_image_parse(rt_blob, rt_size, &rt, &rt_err) != 0) {
        int rc = fail(error, 0, "internal: %s", rt_err ? rt_err : "bad runtime image");
        free(rt_err);
        return rc;
    }
#ifdef _WIN32
    if (rt.is_elf) return fail(error, 0, "internal: runtime image is not a PE32+ image");
    if (rt.image_base < PE_IMAGE_BASE) return fail(error, 0, "internal: runtime image base is too low");
    uint32_t shift = (uint32_t)(rt.image_base - PE_IMAGE_BASE);
    if (shift < 0x400000u || (shift % 0x200000u) != 0)
        return fail(error, 0, "internal: runtime image base must be at least 4 MB above 0x140000000");
#else
    if (!rt.is_elf) return fail(error, 0, "internal: runtime image is not a Linux ELF image");
    if (export_count > 0) return fail(error, 0, "DLL output is only available on win-x64");
    uint32_t shift = 0;
#endif

    /* 运行时镜像在输出里的 section 会整体平移 shift 字节（绝对地址不变，因为它们
     * 是按 0x140400000 基址烘焙的）；但导入描述符 / ILT / IAT 里存的是 RVA，需要 +shift。 */
    unsigned char *rt_fixed = (unsigned char *)xmalloc(rt_size);
    memcpy(rt_fixed, rt_blob, rt_size);
#ifdef _WIN32
    {
        size_t avail = 0;
        const unsigned char *rows0 = rt_image_rva_bytes(&rt, rt.import_rva, &avail);
        if (rows0 && rt.import_size >= 20) {
            uint32_t desc_count = rt.import_size / 20;
            for (uint32_t i = 0; i < desc_count; ++i) {
                unsigned char *row = rt_image_patch_ptr(&rt, rt_fixed, rt.import_rva + i * 20);
                if (!row) break;
                int all_zero = 1;
                for (int k = 0; k < 20; ++k) if (row[k] != 0) { all_zero = 0; break; }
                if (all_zero) break;
                uint32_t ilt = rd_u32(row + 0);
                uint32_t name_rva = rd_u32(row + 12);
                uint32_t iat = rd_u32(row + 16);
                if (name_rva) cbc_put_u32(row + 12, name_rva + shift);
                /* 修补 ILT/IAT 链上的 hint/name RVA（用平移前的坐标定位） */
                uint32_t chain[2] = { ilt ? ilt : iat, iat };
                for (int c = 0; c < 2; ++c) {
                    if (!chain[c]) continue;
                    for (uint32_t k = 0; k < 259; ++k) { /* 稳健上限 */
                        unsigned char *slot = rt_image_patch_ptr(&rt, rt_fixed, chain[c] + k * 8);
                        if (!slot) break;
                        uint64_t value = (uint64_t)rd_u32(slot) | ((uint64_t)rd_u32(slot + 4) << 32);
                        if (value == 0) break;
                        if ((value & 0x8000000000000000ULL) == 0) {
                            value += shift;
                            cbc_put_u32(slot, (uint32_t)(value & 0xFFFFFFFFu));
                            cbc_put_u32(slot + 4, (uint32_t)(value >> 32));
                        }
                    }
                }
                if (ilt) cbc_put_u32(row + 0, ilt + shift);
                if (iat) cbc_put_u32(row + 16, iat + shift);
            }
        }
    }
#endif
    rt.image = rt_fixed;

    Bc bc;
    if (bc_open(&bc, bytecode, len, error) != 0) return -1;
    if (bc.code_len == 0) return fail(error, 0, "empty bytecode");

    /* 线性解码并给每条指令分配标签 */
    Gen g;
    memset(&g, 0, sizeof(g));
    g.bc = &bc;
    g.error = error;
    x64_init(&g.code);
    sb_init(&g.rdata);
    g.pc_map = (uint32_t *)xcalloc(bc.code_len ? bc.code_len : 1, sizeof(uint32_t));
    int *labels = (int *)xmalloc(sizeof(int) * (size_t)(bc.code_len + 1));
    for (uint32_t i = 0; i <= bc.code_len; ++i) labels[i] = -1;
    {
        uint32_t pc = 0;
        while (pc < bc.code_len) {
            Insn tmp;
            decode_insn(&bc, pc, &tmp);
            if (tmp.next <= pc || tmp.next > bc.code_len) {
                return fail(error, 0, "corrupt bytecode: instruction at %u has a bad length", pc);
            }
            labels[pc] = x64_new_label(&g.code);
            pc = tmp.next;
        }
    }
    g.label_dispatch = x64_new_label(&g.code);
    g.label_epilogue = x64_new_label(&g.code);
    g.label_badpc = x64_new_label(&g.code);
#ifdef _WIN32
    size_t iat_exit = import_add(&g, "kernel32.dll", "ExitProcess");
#endif

    /* rdata 布局先定：cbc 字节码紧跟在开头，pc_map 紧随其后（4 字节对齐） */
    g.rdata_cbc_off = 0;
    sb_add(&g.rdata, (const char *)bytecode, len);
    while (g.rdata.len % 4 != 0) sb_addc(&g.rdata, 0);
    g.rdata_pcmap_off = (uint32_t)g.rdata.len;

    X64Buf *b = &g.code;

#ifdef _WIN32
    /* ---- 入口桩（RVA 0x1000）：建 Vm、跑 cosmic_entry、ExitProcess ---- */
    x64_sub_ri(b, X64_RSP, 56);
    emit_abi_call(&g, ABI_cosmic_rt_boot_begin);
    emit_abs(&g, X64_RCX, FIX_RDATA, g.rdata_cbc_off);
    x64_mov_ri32(b, X64_RDX, (int32_t)len);
    x64_mov_ri32(b, X64_R8, 0);
    emit_abi_call(&g, ABI_cosmic_rt_vm_new);
    x64_test_rr(b, X64_RAX, X64_RAX);
    int have_vm = x64_new_label(b);
    x64_jcc(b, X64_CC_NE, have_vm);
    x64_mov_ri32(b, X64_RCX, 1);
    emit_abs(&g, X64_RAX, FIX_IAT, (uint32_t)iat_exit);
    x64_mov_rm(b, X64_RAX, X64_RAX, 0);
    x64_call_reg(b, X64_RAX);
    x64_int3(b);
    x64_bind(b, have_vm);
    x64_mov_rr(b, X64_RCX, X64_RAX);              /* rcx = vm */
    emit_abs(&g, X64_RDX, FIX_ENTRY, 0);          /* rdx = cosmic_entry */
    emit_abs(&g, X64_R8, FIX_RDATA, g.rdata_pcmap_off); /* r8 = pc_map */
    emit_abs(&g, X64_R9, FIX_ENTRY, 0);           /* r9 = code_base */
    x64_lea(b, X64_RAX, X64_RSP, 40);
    x64_mov_mr(b, X64_RSP, 32, X64_RAX);          /* 5th arg = &exit_code */
    emit_abi_call(&g, ABI_cosmic_rt_run);
    emit_abi_call(&g, ABI_cosmic_rt_boot_end);
    x64_mov_rm32(b, X64_RCX, X64_RSP, 40);        /* exit code */
    emit_abs(&g, X64_RAX, FIX_IAT, (uint32_t)iat_exit);
    x64_mov_rm(b, X64_RAX, X64_RAX, 0);
    x64_call_reg(b, X64_RAX);
    x64_int3(b);
#endif
    /* On Linux the runtime's own crt main() calls cosmic_rt_run, so
     * cosmic_entry is the first thing in .text and needs no PE entry stub. */

    /* ---- cosmic_entry 序言 ---- */
    g.code_origin_off = g.code.len;
    x64_push(b, X64_RBX);
    x64_push(b, X64_R12);
    x64_push(b, X64_R13);
    x64_push(b, X64_R14);
    x64_push(b, X64_R15);
    x64_sub_ri(b, X64_RSP, 48);
    x64_mov_rr(b, X64_RBX, AOT_ARG0);
    emit_abi_call(&g, ABI_cosmic_rt_boot_first);

    /* ---- dispatch ---- */
    x64_bind(b, g.label_dispatch);
    emit_reload_sp(&g);
    x64_mov_rm32(b, X64_RAX, X64_RBX, OFF_VM_PC);
    x64_cmp_ri(b, X64_RAX, (int32_t)bc.code_len);
    x64_jcc(b, X64_CC_AE, g.label_epilogue);
    x64_shl_ri(b, X64_RAX, 2);
    emit_abs(&g, X64_RCX, FIX_RDATA, g.rdata_pcmap_off);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_mov_rm32(b, X64_RAX, X64_RAX, 0);
    x64_test_rr(b, X64_RAX, X64_RAX);
    x64_jcc(b, X64_CC_E, g.label_badpc);
    emit_abs(&g, X64_RCX, FIX_ENTRY, 0);
    x64_add_rr(b, X64_RAX, X64_RCX);
    x64_jmp_reg(b, X64_RAX);

    x64_bind(b, g.label_badpc);
    x64_mov_rr(b, AOT_ARG0, X64_RBX);
    x64_mov_rm32(b, AOT_ARG1, X64_RBX, OFF_VM_PC);
    emit_abi_call(&g, ABI_cosmic_rt_bad_pc);
    x64_jmp(b, g.label_epilogue);

    x64_bind(b, g.label_epilogue);
    x64_add_ri(b, X64_RSP, 48);
    x64_pop(b, X64_R15);
    x64_pop(b, X64_R14);
    x64_pop(b, X64_R13);
    x64_pop(b, X64_R12);
    x64_pop(b, X64_RBX);
    x64_ret(b);

    /* v17: find natural numeric loops for register-machine specialisation. */
    int *loop_of_pc = (int *)xmalloc(sizeof(int) * (size_t)(bc.code_len + 1));
    for (uint32_t i = 0; i <= bc.code_len; ++i) loop_of_pc[i] = -1;
    NumLoopInfo *loops = NULL;
    int nloops = 0;
    uint64_t *f64pool = NULL;
    uint32_t f64pool_n = bc.const_count;
    if (f64pool_n) {
        f64pool = (uint64_t *)xcalloc(f64pool_n, sizeof(uint64_t));
        for (uint32_t i = 0; i < f64pool_n; ++i) const_f64_bits(&bc, i, &f64pool[i]);
    }
    if (!(bc.flags & CBC_FLAG_STRICT) && !(bc.flags & CBC_FLAG_TOLERANT) &&
        (bc.math_mode == MATH_FLOAT64 || bc.math_mode == MATH_FLOAT32 || bc.math_mode == MATH_INT64)) {
        /* candidate loops: backward jumps; end is the instruction after the jump,
         * target is the loop header (first instruction with pc >= target that
         * the natural loop starts at).  We accept any backward JMP/JMP_IF_*. */
        uint32_t pc = 0;
        while (pc < bc.code_len) {
            Insn in;
            decode_insn(&bc, pc, &in);
            if ((in.op == OP_JMP || in.op == OP_JMP_IF_FALSE || in.op == OP_JMP_IF_TRUE) &&
                in.a < pc) {
                uint32_t start = in.a, end = in.next;
                int already = 0;
                for (int k = 0; k < nloops; ++k)
                    if (loops[k].start_pc == start) { already = 1; break; }
                if (!already) {
                    int func_locals = 0;
                    {
                        int found = -1;
                        uint32_t best = 0;
                        for (int f = 0; f < bc.nfuncs; ++f)
                            if (bc.funcs[f].entry <= start && bc.funcs[f].entry >= best) {
                                best = bc.funcs[f].entry; found = f;
                            }
                        if (found >= 0) func_locals = (int)bc.funcs[found].locals;
                    }
                    NumLoopInfo nl;
                    int add_loop = numloop_analyze(bc.code, bc.code_len, start, end, bc.math_mode, 0,
                                                   func_locals, f64pool, f64pool_n, &nl);
                    if (!add_loop) {
                        int nested = 0;
                        for (int k = 0; k < nloops; ++k)
                            if (loops[k].start_pc >= start && loops[k].end_pc <= end) nested = 1;
                        /* with reassociation the outer loop can still be compiled as
                         * one collapsed blob (repeated inner map / reduction) */
                        if (!nested || (bc.flags & CBC_FLAG_FOLD)) {
                            memset(&nl, 0, sizeof(nl));
                            nl.start_pc = start;
                            nl.end_pc = end;
                            nl.nlocals = func_locals;
                            add_loop = 1;
                        }
                    }
                    if (add_loop) {
                        loops = (NumLoopInfo *)xrealloc(loops, sizeof(NumLoopInfo) * (size_t)(nloops + 1));
                        loops[nloops] = nl;
                        for (uint32_t p = start; p < end; ) {
                            if (p < bc.code_len && loop_of_pc[p] < 0) loop_of_pc[p] = nloops;
                            Insn t;
                            decode_insn(&bc, p, &t);
                            if (t.next <= p) break;
                            p = t.next;
                        }
                        nloops++;
                    }
                }
            }
            if (in.next <= pc) break;
            pc = in.next;
        }
    }
    int *loop_entry_lbl = nloops ? (int *)xmalloc(sizeof(int) * (size_t)nloops) : NULL;
    int *loop_fallback_lbl = nloops ? (int *)xmalloc(sizeof(int) * (size_t)nloops) : NULL;
    for (int k = 0; k < nloops; ++k) {
        loop_entry_lbl[k] = x64_new_label(b);
        loop_fallback_lbl[k] = -1;
    }
    if (getenv("COSMIC_AOT_DEBUG")) {
        fprintf(stderr, "[aot] numeric loops candidate scan done: nloops=%d flags=0x%x mode=%d\n", nloops, bc.flags, bc.math_mode);
        for (int k = 0; k < nloops; ++k)
            fprintf(stderr, "[aot] numeric loop %d [%u,%u) nlocals=%d depth=%d\n",
                    k, loops[k].start_pc, loops[k].end_pc, loops[k].nlocals, loops[k].max_depth);
    }

    /* ---- 指令线性展开 ---- */
    {
        uint32_t pc = 0;
        while (pc < bc.code_len) {
            Insn in;
            decode_insn(&bc, pc, &in);
            x64_bind(b, labels[pc]);
            g.pc_map[pc] = (uint32_t)(g.code.len - g.code_origin_off);
            if (loop_of_pc[pc] >= 0 && loops[loop_of_pc[pc]].start_pc == pc) {
                /* guard-fail fallback label sits right after the entry jump, so a
                 * failed guard falls through to the generic instruction stream */
                loop_fallback_lbl[loop_of_pc[pc]] = x64_new_label(b);
                x64_jmp(b, loop_entry_lbl[loop_of_pc[pc]]);
                x64_bind(b, loop_fallback_lbl[loop_of_pc[pc]]);
            }
            emit_instruction(&g, &in, pc, labels, in.next);
            pc = in.next;
        }
        x64_jmp(b, g.label_epilogue);
    }

    /* ---- specialised numeric loops (out of line, after the instruction stream) ---- */
    int aot_tier = cosmic_cpu_host_tier();
    if (aot_tier > COSMIC_CPU_V2A) aot_tier = COSMIC_CPU_V2A;
    if (aot_tier < COSMIC_CPU_V1) aot_tier = COSMIC_CPU_V1;
    /* the CBC header hint (--cpu) caps the AOT target: auto (0) = host;
     * a hint at or below v1 keeps only the v1 baseline loop */
    if (bc.cpu_tier >= CPU_HDR_V1 && bc.cpu_tier <= CPU_HDR_V2A && bc.cpu_tier < aot_tier)
        aot_tier = bc.cpu_tier;
    int aot_fma = (bc.flags & CBC_FLAG_FMA) ? 1 : 0;
    int aot_reassoc = (bc.flags & CBC_FLAG_REASSOC) ? 1 : 0;
    int aot_fold = (bc.flags & CBC_FLAG_FOLD) ? 1 : 0;
    for (int k = 0; k < nloops; ++k) {
        NumLoopInfo *nl = &loops[k];
        x64_bind(b, loop_entry_lbl[k]);
        int l_fail = x64_new_label(b);
        int l_exit = x64_new_label(b);
        int l_deopt = x64_new_label(b);
        /* v18.1: the baseline loop always targets v1 (SSE2).  When the host
         * and build target are above v1, also emit the tier-specialised loop
         * and dispatch on vm->cpu_tier at loop entry. */
        x64_mov_rm32(b, X64_RAX, X64_RBX, OFF_VM_CPU_TIER);
        if (aot_tier > COSMIC_CPU_V1) {
            int l_baseline = x64_new_label(b);
            x64_cmp_ri(b, X64_RAX, aot_tier);
            x64_jcc(b, X64_CC_L, l_baseline);
            /* tier-specialised loop */
            {
                NumLoopCodegen cg;
                memset(&cg, 0, sizeof(cg));
                cg.b = b;
                cg.loop = nl;
                cg.reg_vm = X64_RBX;
                cg.reg_locals = X64_R13;
                cg.reg_stack = X64_R14;
                cg.label_guard_fail = l_fail;
                cg.label_exit_dispatch = l_exit;
                cg.label_deopt_dispatch = l_deopt;
                cg.cpu_tier = aot_tier;
                cg.allow_fma = aot_fma;
                cg.allow_reassoc = aot_reassoc;
                b->cpu_tier = aot_tier;
                b->allow_fma = aot_fma;
                if (!aot_try_v22_loop(&cg, &bc, nl->start_pc, nl->end_pc, cg.allow_fma, cg.allow_reassoc, cg.allow_reassoc && aot_fold) && nl->ninsns > 0 && !nir_emit_loop(&cg)) numloop_codegen_emit(&cg);
            }
            int l_done = x64_new_label(b);
            x64_jmp(b, l_done);
            x64_bind(b, l_baseline);
            {
                NumLoopCodegen cg;
                memset(&cg, 0, sizeof(cg));
                cg.b = b;
                cg.loop = nl;
                cg.reg_vm = X64_RBX;
                cg.reg_locals = X64_R13;
                cg.reg_stack = X64_R14;
                cg.label_guard_fail = l_fail;
                cg.label_exit_dispatch = l_exit;
                cg.label_deopt_dispatch = l_deopt;
                cg.cpu_tier = COSMIC_CPU_V1;
                cg.allow_fma = 0;
                b->cpu_tier = COSMIC_CPU_V1;
                b->allow_fma = 0;
                if (!aot_try_v22_loop(&cg, &bc, nl->start_pc, nl->end_pc, cg.allow_fma, cg.allow_reassoc, cg.allow_reassoc && aot_fold) && nl->ninsns > 0 && !nir_emit_loop(&cg)) numloop_codegen_emit(&cg);
            }
            x64_bind(b, l_done);
        } else {
            NumLoopCodegen cg;
            memset(&cg, 0, sizeof(cg));
            cg.b = b;
            cg.loop = nl;
            cg.reg_vm = X64_RBX;
            cg.reg_locals = X64_R13;
            cg.reg_stack = X64_R14;
            cg.label_guard_fail = l_fail;
            cg.label_exit_dispatch = l_exit;
            cg.label_deopt_dispatch = l_deopt;
            cg.cpu_tier = COSMIC_CPU_V1;
            cg.allow_fma = 0;
            b->cpu_tier = COSMIC_CPU_V1;
            b->allow_fma = 0;
            if (!aot_try_v22_loop(&cg, &bc, nl->start_pc, nl->end_pc, cg.allow_fma, cg.allow_reassoc, cg.allow_reassoc && aot_fold) && nl->ninsns > 0 && !nir_emit_loop(&cg)) numloop_codegen_emit(&cg);
        }

        x64_bind(b, l_fail);
        if (loop_fallback_lbl[k] >= 0) x64_jmp(b, loop_fallback_lbl[k]);
        else x64_jmp(b, labels[nl->start_pc]);

        x64_bind(b, l_exit);
        /* vm->pc was written by the loop codegen (exit target); route it back
         * through the AOT dispatch */
        x64_jmp(b, g.label_dispatch);

        x64_bind(b, l_deopt);
        /* the loop codegen materialised locals + the failing instruction's
         * operands and set vm->pc; sync sp from R14 so the interpreter state
         * matches the generic path, then dispatch. */
        x64_mov_rr(b, X64_RAX, X64_R14);
        x64_sub_rr(b, X64_RAX, X64_R15);
        x64_shr_ri(b, X64_RAX, 3);
        x64_mov_ri32(b, X64_RDX, 0xAAAAAAAB);
        x64_imul_rr(b, X64_RAX, X64_RDX);
        x64_shr_ri(b, X64_RAX, 33);
        x64_mov_mr32(b, X64_RBX, OFF_VM_SP, X64_RAX);
        x64_jmp(b, g.label_dispatch);
    }

    /* ---- v22.2: DLL wrappers + export table ---- */
    uint32_t vm_slot_off = 0;
    uint32_t *wrapper_offs = NULL;
    uint32_t dll_entry_off = 0;
    if (export_count > 0) {
        if (export_count > 4096) return fail(error, 0, "too many DLL exports");
        /* vm slot sits right after the pc_map, aligned to 8 (see rdata assembly below) */
        vm_slot_off = (g.rdata_pcmap_off + bc.code_len * 4u + 7u) & ~7u;
        wrapper_offs = (uint32_t *)xcalloc(export_count, sizeof(uint32_t));
        for (size_t i = 0; i < export_count; i++) {
            wrapper_offs[i] = (uint32_t)g.code.len;
            if (emit_dll_wrapper(&g, &bc, &exports[i], vm_slot_off, error) != 0) {
                free(wrapper_offs);
                return -1;
            }
        }
        /* DllMain stub: return TRUE for every reason (runtime init is lazy). */
        dll_entry_off = (uint32_t)g.code.len;
        x64_mov_ri32(&g.code, X64_RAX, 1);
        x64_ret(&g.code);
    }

    if (x64_resolve(&g.code) != 0) {
        free(wrapper_offs);
        return fail(error, 0, "internal: unresolved machine code labels");
    }

    /* ---- 组装 rdata：pc_map + 导入表 + 运行时镜像的导入描述符 ---- */
    for (uint32_t i = 0; i < bc.code_len; ++i) {
        unsigned char raw[4];
        cbc_put_u32(raw, g.pc_map[i]);
        sb_add(&g.rdata, (const char *)raw, 4);
    }
    while (g.rdata.len % 8 != 0) sb_addc(&g.rdata, 0);
    if (export_count > 0) {
        /* 8-byte vm pointer slot patched at run time by the export wrappers */
        for (int k = 0; k < 8; ++k) sb_addc(&g.rdata, 0);
    }

#ifdef _WIN32
    /* 运行时镜像的导入描述符行（去掉结尾的全零行） */
    const unsigned char *extra_rows = NULL;
    size_t extra_row_count = 0;
    if (rt.import_rva && rt.import_size >= 20) {
        size_t avail = 0;
        const unsigned char *rows = rt_image_rva_bytes(&rt, rt.import_rva, &avail);
        if (!rows || avail < 20) return fail(error, 0, "internal: runtime image has no import table bytes");
        size_t count = rt.import_size / 20;
        if (count > avail / 20) count = avail / 20;
        while (count > 0) {
            const unsigned char *last = rows + (count - 1) * 20;
            int all_zero = 1;
            for (int k = 0; k < 20; ++k) if (last[k] != 0) { all_zero = 0; break; }
            if (!all_zero) break;
            count--;
        }
        extra_rows = rows;
        extra_row_count = count;
    }
#endif

    /* ---- 确定固定 RVA 布局 ----
     * Windows 加载器要求 section 链在 2 MB 粒度上连续。运行时镜像以 0x140400000 为基址
     * 链接（比真实基址高 4 MB），所以它的 section 在输出镜像里整体平移 4 MB，正好给我们
     * 的 .text / .rdata 各留出一个 2 MB 槽位：
     *   0x200000 = 我们的 .text，0x400000 = 我们的 .rdata，0x600000 起是运行时镜像。 */
#ifdef _WIN32
    uint32_t blob_first = rt_image_first_rva(&rt) + shift;
    if (blob_first < 0x600000u) return fail(error, 0, "internal: runtime image leaves no room for generated code");
    uint32_t text_rva = blob_first - 0x400000u;
    uint32_t rdata_rva = blob_first - 0x200000u;
#else
    uint32_t text_rva = 0x400000u;
    uint32_t rdata_rva = 0x600000u;
    if (rt_image_first_rva(&rt) < 0x800000u)
        return fail(error, 0, "internal: runtime image leaves no room for generated code");
#endif
    if (g.code.len >= 0x200000u)
        return fail(error, 0, "generated machine code is too large (%zu bytes; the fixed layout allows under 2 MB)",
                    g.code.len);
    if (g.rdata.len >= 0x200000u)
        return fail(error, 0, "generated data is too large (%zu bytes; the fixed layout allows under 2 MB)",
                    g.rdata.len);

    uint32_t *iat_rvas = NULL;
#ifdef _WIN32
    uint32_t import_rva = 0, import_size = 0;
    iat_rvas = (uint32_t *)xcalloc(g.nimports ? g.nimports : 1, sizeof(uint32_t));
    uint32_t imports_start_rva = rdata_rva + (uint32_t)g.rdata.len;
    /* 注意：即使我们自己的导入只有 ExitProcess，也必须和 blob 的描述符一起做成一张表 */
    if (pe_build_imports(g.imports, g.nimports, extra_rows, extra_row_count,
                         imports_start_rva, &g.rdata, iat_rvas,
                         &import_rva, &import_size) != 0) {
        return fail(error, 0, "internal: import table layout failed");
    }
    if (g.rdata.len >= 0x200000u)
        return fail(error, 0, "generated data plus import tables is too large for the fixed layout");
#endif

    uint32_t export_rva = 0, export_size = 0;
    if (export_count > 0) {
        const char *base = output_path;
        for (const char *p = output_path; *p; ++p) {
            if (*p == '\\' || *p == '/') base = p + 1;
        }
        PeExport *pex = (PeExport *)xcalloc(export_count + 1, sizeof(PeExport));
        for (size_t i = 0; i < export_count; ++i) {
            if (strcmp(exports[i].export_name, "cosmic_dll_last_error") == 0) {
                free(pex);
                return fail(error, exports[i].line, "dll export: 'cosmic_dll_last_error' is a reserved symbol");
            }
            pex[i].name = exports[i].export_name;
            pex[i].rva = text_rva + wrapper_offs[i];
        }
        /* built-in helper so hosts can read the last call's error message */
        pex[export_count].name = "cosmic_dll_last_error";
        pex[export_count].rva = ABI_RVA[ABI_cosmic_rt_dll_last_error];
        if (pe_build_exports(pex, export_count + 1, base, rdata_rva,
                             &g.rdata, &export_rva, &export_size) != 0) {
            free(pex);
            return fail(error, 0, "internal: export table layout failed");
        }
        free(pex);
        if (g.rdata.len >= 0x200000u)
            return fail(error, 0, "generated data plus export table is too large for the fixed layout");
    }

    /* ---- 回填绝对地址 ---- */
    uint64_t entry_address = AOT_IMG_BASE + text_rva + (uint64_t)g.code_origin_off;
    for (size_t i = 0; i < g.nfixes; ++i) {
        AbsFix *fix = &g.fixes[i];
        uint64_t address = 0;
        if (fix->kind == FIX_RDATA) address = AOT_IMG_BASE + rdata_rva + fix->index;
        else if (fix->kind == FIX_ABI) address = AOT_IMG_BASE + ABI_RVA[fix->index];
        else if (fix->kind == FIX_TEXT) address = AOT_IMG_BASE + text_rva + fix->index;
        else if (fix->kind == FIX_ENTRY) address = entry_address;
        else if (fix->kind == FIX_IAT) address = AOT_IMG_BASE + (iat_rvas ? iat_rvas[fix->index] : 0);
        unsigned char *slot = g.code.code + fix->imm_offset;
        for (int k = 0; k < 8; ++k) slot[k] = (unsigned char)((address >> (8 * k)) & 0xFF);
    }

    /* ---- DLL 基址重定位表：生成代码里的绝对地址 + 运行时镜像 .reloc 条目 ---- */
    StrBuf reloc = {0};
    if (export_count > 0) {
        size_t cap = g.nfixes + 256, nrvas = 0;
        uint32_t *rvas = (uint32_t *)xcalloc(cap ? cap : 1, sizeof(uint32_t));
        for (size_t i = 0; i < g.nfixes; ++i) {
            rvas[nrvas++] = text_rva + g.fixes[i].imm_offset;
        }
        for (int si = 0; si < rt.nsections; ++si) {
            const RtSection *s = &rt.sections[si];
            if (strncmp(s->name, ".reloc", 6) != 0) continue;
            const unsigned char *raw = rt_image_section_raw(&rt, si);
            if (!raw) continue;
            size_t off = 0;
            while (off + 8 <= s->raw_size) {
                uint32_t page = rd_u32(raw + off);
                uint32_t block = rd_u32(raw + off + 4);
                if (block < 8 || off + block > s->raw_size) break;
                for (uint32_t e = off + 8; e + 2 <= off + block; e += 2) {
                    uint16_t ent = (uint16_t)(raw[e] | (raw[e + 1] << 8));
                    if ((ent >> 12) != 10) continue; /* IMAGE_REL_BASED_DIR64 */
                    if (nrvas == cap) {
                        cap *= 2;
                        uint32_t *nr = (uint32_t *)realloc(rvas, cap * sizeof(uint32_t));
                        if (!nr) { free(rvas); return fail(error, 0, "out of memory building relocations"); }
                        rvas = nr;
                    }
                    rvas[nrvas++] = page + (uint32_t)(ent & 0xFFF) + shift;
                }
                off += block;
            }
        }
        if (nrvas > 0) {
            if (pe_build_reloc(rvas, nrvas, &reloc) != 0) {
                free(rvas);
                sb_free(&reloc);
                return fail(error, 0, "internal: relocation table layout failed");
            }
        }
        free(rvas);
    }

#ifdef _WIN32
    /* ---- 把运行时镜像的 section 搬进输出 PE（整体平移 shift，基址相同 ⇒ 无需重定位） ---- */
    PeSection *extra = (PeSection *)xcalloc((size_t)(rt.nsections ? rt.nsections : 1), sizeof(PeSection));
    size_t nextra = 0;
    for (int i = 0; i < rt.nsections; ++i) {
        const RtSection *s = &rt.sections[i];
        if (strncmp(s->name, ".reloc", 6) == 0) continue; /* 基址固定，不需要重定位表 */
        memcpy(extra[nextra].name, s->name, 8);
        extra[nextra].rva = s->rva + shift;
        extra[nextra].vsize = s->vsize;
        extra[nextra].raw_size = s->raw_size;
        extra[nextra].raw = rt_image_section_raw(&rt, i);
        extra[nextra].chars = s->chars;
        nextra++;
    }

    PeImage image;
    memset(&image, 0, sizeof(image));
    image.text = g.code.code;
    image.text_size = g.code.len;
    image.rdata = (const unsigned char *)g.rdata.data;
    image.rdata_size = g.rdata.len;
    image.text_rva = text_rva;
    image.rdata_rva = rdata_rva;
    image.entry_rva = export_count > 0 ? text_rva + dll_entry_off : text_rva;
    image.import_rva = import_rva;
    image.import_size = import_size;
    image.stack_reserve = 32u * 1024u * 1024u;
    image.extra_sections = extra;
    image.nextra_sections = nextra;
    if (export_count > 0) {
        image.is_dll = 1;
        image.export_rva = export_rva;
        image.export_size = export_size;
        if (reloc.len > 0) {
            image.reloc = (const unsigned char *)reloc.data;
            image.reloc_size = reloc.len;
        }
    }

    char *pe_err = NULL;
    int rc = pe_write(output_path, &image, &pe_err);
    if (rc != 0) {
        rc = fail(error, 0, "%s", pe_err ? pe_err : "cannot write the executable");
        free(pe_err);
    }
    free(extra);
#else
    /* ---- Linux: patch the runtime image's config slot, then emit an ELF64 ----
     * The runtime is a static non-PIE executable whose main() reads the config
     * slot below and calls cosmic_rt_run with the generated entry points. */
    int rc = 0;
    {
        uint64_t cfg_addr = (uint64_t)RT_ADDR_cosmic_rt_elf_config;
        unsigned char *slot = rt_image_patch_ptr(&rt, rt_fixed, (uint32_t)cfg_addr);
        if (!slot) {
            rc = fail(error, 0, "internal: runtime image has no ELF config slot");
        } else {
            uint64_t words[8];
            words[0] = 0x434F534D49434C46ULL; /* "COSMICLF" */
            words[1] = (uint64_t)text_rva + (uint64_t)g.code_origin_off;
            words[2] = (uint64_t)rdata_rva + (uint64_t)g.rdata_cbc_off;
            words[3] = (uint64_t)len;
            words[4] = (uint64_t)rdata_rva + (uint64_t)g.rdata_pcmap_off;
            words[5] = (uint64_t)text_rva;
            words[6] = (uint64_t)rdata_rva;
            words[7] = 0;
            for (int k = 0; k < 8; ++k) {
                uint64_t v = words[k];
                for (int b = 0; b < 8; ++b) slot[k * 8 + b] = (unsigned char)((v >> (8 * b)) & 0xFF);
            }
            ElfSegment *segs = (ElfSegment *)xcalloc((size_t)(rt.nsections ? rt.nsections : 1),
                                                     sizeof(ElfSegment));
            for (int i = 0; i < rt.nsections; ++i) {
                const RtSection *s = &rt.sections[i];
                segs[i].va = s->rva;
                segs[i].memsz = s->vsize;
                segs[i].file_off = s->raw_off;
                segs[i].filesz = s->raw_size;
                segs[i].flags = s->chars;
            }
            ElfImage elf;
            memset(&elf, 0, sizeof(elf));
            elf.text = g.code.code;
            elf.text_size = g.code.len;
            elf.rdata = (const unsigned char *)g.rdata.data;
            elf.rdata_size = g.rdata.len;
            elf.text_va = text_rva;
            elf.rdata_va = rdata_rva;
            elf.entry = rt.entry;
            elf.rt_image = rt_fixed;
            elf.rt_segments = segs;
            elf.rt_nsegments = rt.nsections;
            char *elf_err = NULL;
            if (elf_write(output_path, &elf, &elf_err) != 0) {
                rc = fail(error, 0, "%s", elf_err ? elf_err : "cannot write the executable");
                free(elf_err);
            }
            free(segs);
        }
    }
#endif

    free(iat_rvas);
    free(rt_fixed);
    free(wrapper_offs);
    sb_free(&reloc);
    if (loops) {
        for (int k = 0; k < nloops; ++k) numloop_free(&loops[k]);
        free(loops);
    }
    free(loop_of_pc);
    free(loop_entry_lbl);
    free(f64pool);
    free(labels);
    free(g.pc_map);
    x64_free(&g.code);
    sb_free(&g.rdata);
    free(g.imports);
    free(g.fixes);
    free(bc.const_off);
    free(bc.lines);
    free(bc.funcs);
    if (bc.texts) {
        for (uint32_t i = 0; i < bc.const_count; ++i) free(bc.texts[i]);
        free(bc.texts);
    }
    return rc;
}

int x64_aot_compile(const unsigned char *bytecode, size_t len, const char *output_path, AotError *error) {
    return x64_aot_compile_impl(bytecode, len, output_path, NULL, 0, error);
}

int x64_aot_compile_ex(const unsigned char *bytecode, size_t len, const char *output_path,
                       const AotExport *exports, size_t export_count, AotError *error) {
    if (!exports || export_count == 0)
        return fail(error, 0, "DLL output requires at least one #export declaration");
    return x64_aot_compile_impl(bytecode, len, output_path, exports, export_count, error);
}
#endif

