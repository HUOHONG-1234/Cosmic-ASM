#ifndef COSMIC_VM_H
#define COSMIC_VM_H

#include "cb.h"
#include "isa.h"
#include <setjmp.h>

/* ---------- values ---------- */
typedef enum {
    V_NONE = 0,
    V_INT,
    V_FLOAT,
    V_TEXT,
    V_COMPLEX,
    V_BIGINT,
    V_ARRAY,
    V_RECORD,
    V_BYTES
} VTag;

typedef struct Value Value;
typedef struct BigInt BigInt;
typedef struct ArrayVal ArrayVal;
typedef struct RecordVal RecordVal;
typedef struct BytesVal BytesVal;
/* v22: CBC2 TYPES runtime metadata (see isa/typeinfo.h for the full structs) */
struct TypeInfo;
struct TypeFuncInfo;
struct TypeSite;
struct TypeGlobalInfo;
struct VmFeedback;
struct VmFeedbackRegion;

struct ArrayVal {
    double *data;
    size_t len;
    size_t rows, cols; /* rows==0 or (rows==1 && cols==0) means plain array */
    int is_matrix;
};

struct RecordVal {
    int nfields;
    Value *fields;
};

struct BytesVal {
    unsigned char *data;
    size_t len;
    size_t cap; /* allocated capacity, always >= len (amortised bytes_append) */
};

struct Value {
    VTag tag;
    union {
        int64_t i;
        double f;
        char *s;
        struct { double re, im; } c;
        BigInt *big;
        ArrayVal *arr;
        RecordVal *rec;
        BytesVal *bytes;
    } u;
};

/* ---------- bigint ---------- */
/* v23.4: base 2^64 limbs, stored inline right after the struct (d = b + 1). */
struct BigInt {
    int sign;    /* -1, 0, 1 */
    int len;     /* number of 64-bit limbs in use (>= 1) */
    int cap;     /* allocated limbs (fixed at allocation) */
    uint64_t *d; /* little-endian 2^64 limbs, points just past the struct */
};
void bi_free_raw(BigInt *b);
Value v_text_borrowed(const char *s);

BigInt *bi_from_i64(int64_t v);
BigInt *bi_from_text(const char *text);
char *bi_to_text(const BigInt *b);
int bi_cmp(const BigInt *a, const BigInt *b);
BigInt *bi_add(const BigInt *a, const BigInt *b);
BigInt *bi_sub(const BigInt *a, const BigInt *b);
BigInt *bi_mul(const BigInt *a, const BigInt *b);
BigInt *bi_divmod(const BigInt *a, const BigInt *b, BigInt **rem, int floor_div);
BigInt *bi_pow(const BigInt *a, int64_t exp, int *ok);
BigInt *bi_mul_small(const BigInt *a, uint32_t m);
BigInt *bi_div_small(const BigInt *a, uint32_t m, uint32_t *rem_out);
BigInt *bi_add_small(const BigInt *a, uint32_t v);
char *bi_to_hex(const BigInt *b);
BigInt *bi_from_hex(const char *hex, int *ok);
double bi_to_double(const BigInt *a);
int bi_is_zero(const BigInt *a);
/* v21: arbitrary-precision bitwise/shift (two's-complement infinite sign) */
BigInt *bi_bitand(const BigInt *a, const BigInt *b);
BigInt *bi_bitor(const BigInt *a, const BigInt *b);
BigInt *bi_bitxor(const BigInt *a, const BigInt *b);
BigInt *bi_bitnot(const BigInt *a);
BigInt *bi_shl(const BigInt *a, uint64_t shift); /* NULL when result exceeds the digit cap */
BigInt *bi_shr(const BigInt *a, uint64_t shift);
int bi_fits_i64(const BigInt *a, int64_t *out);

/* ---------- value helpers ---------- */
Value v_none(void);
Value v_int(int64_t i);
Value v_float(double f);
Value v_text(const char *s);
Value v_complex(double re, double im);
Value v_bigint(BigInt *b);
Value v_array(ArrayVal *a);
Value v_record(RecordVal *r);
Value v_bytes(BytesVal *b);

Value v_copy(Value v);
double v_as_double(const Value *v, int *ok);
int v_is_number(const Value *v);
int v_truthy(const Value *v);
char *v_format(const Value *v, int precision);
char *v_format_double(double d, int precision);
char *v_to_string(const Value *v, int precision);
int v_equals_text(const Value *v, const char *text, int precision);
int v_equal(const Value *a, const Value *b, int precision);
int v_compare(const Value *a, const Value *b, int *ok);

/* ---------- VM ---------- */
typedef struct { char *name; Value value; int state; char *encoding; } VarDef;
typedef struct TapeCell { int symbol; struct TapeCell *left, *right; } TapeCell;
typedef struct { char *name; TapeCell *cur; } TapeDef;
typedef struct Ctx {
    VarDef *vars;
    int nvars, cap;
    int *var_index; /* open-addressing hash: name -> vars index + 1 (0 = empty) */
    int var_index_cap;
    TapeDef *tapes;
    int ntapes, tapes_cap;
} Ctx;

typedef struct FuncInfo {
    char *name;
    uint32_t entry, argc, locals, flags, parent_func;
} FuncInfo;

typedef struct Frame {
    Value *locals;
    int nlocals;
    struct Frame *parent;
    int func_index;
    size_t ret_pc;
    size_t locals_base; /* offset into the VM locals pool */
} Frame;

typedef struct {
    int status;
    Value value;
    int has;
} LastResult;

/* v21: PHP-style tolerant runtime warning record. */
typedef struct VmWarning {
    int line;
    char *message;
} VmWarning;

typedef struct Trap {
    size_t catch_pc;
    size_t finally_pc;
    int sp;
    int nframes;
    Ctx *ctx;
    size_t pc;
} Trap;

typedef struct Chain {
    char *name;
    char *blocks; /* comma separated */
} Chain;

typedef struct {
    char *name;        /* lowercase function symbol used by cdll = come */
    char *params;      /* comma separated parameter type names, upper case */
    char *ret_type;    /* return type name, upper case */
    char *export_name; /* symbol resolved inside the library */
} ExternDecl;

typedef struct VmCallCacheEntry {
    int kind; /* 0 unresolved, 1 user function, 2 builtin, 3 unknown */
    int fi;
    void *fn;
} VmCallCacheEntry;

typedef struct {
    char *key;         /* lowercase library name */
    char *name;        /* original spelling */
    void *handle;
    int loaded;
    int unloaded;
} DllLib;

/* v12.1: host hooks for the embeddable VM (see native/embed/cosmic_vm.c).
 * Everything is optional; when a callback is NULL the VM keeps its default
 * behaviour (write to vm->out, read from stdin, popen, no host functions). */
typedef struct VmHostHooks {
    void *userdata;
    void (*write)(void *userdata, const char *bytes, size_t len);
    int  (*read_line)(void *userdata, char *buf, size_t cap); /* 1 = got a line, 0 = EOF */
    int  (*exec)(void *userdata, const char *cmd, char *out, size_t cap, size_t *out_len); /* 0 = ok */
    int  (*call)(void *userdata, const char *name, const Value *args, int argc, Value *result);
    /* `call` returns 0 when it handled the call (fills *result), nonzero to let the
     * VM report "unknown function". To fail from a host function, raise instead. */
    /* v21: tolerant runtime warning callback (line + message, message not NUL-owned). */
    void (*warning)(void *userdata, int line, const char *message);
} VmHostHooks;

typedef struct Vm {
    /* bytecode */
    unsigned char *data;
    size_t data_len;
    CbcHeader hdr;
    uint32_t *const_off;
    uint32_t const_count;
    char **const_text_cache; /* lazily filled NUL-terminated text/bigint constants */
    VmCallCacheEntry *call_cache; /* lazily filled OP_CALL resolution cache by const index */
    const unsigned char *code;
    uint32_t code_len;
    FuncInfo *funcs;
    int nfuncs;
    struct { uint32_t pc, line; } *lines;
    int nlines;
    /* execution state */
    size_t pc;
    Value *stack;
    int sp, stack_cap;
    Frame *frames;
    int nframes, frames_cap;
    Value *locals_pool; /* stack-like pool reused by call frames */
    size_t locals_pool_cap, locals_pool_used;
    Ctx *ctx;
    Ctx *main_ctx;
    int last_status;
    Value last_value;
    int last_has;
    int math_mode;
    int precision;
    int err_count;
    int exit_code;
    int exiting;
    /* v15/IDE: cooperative stop requested by an embedding host (thread-safe flag) */
    volatile int stop_requested;
    int stopped;
    int caps;
    /* blocks, chains, atom statuses */
    char **block_status; /* indexed by func table index, "idle"/"ok"/"stop"/"error"/"stopped" */
    char last_block_status[16];
    int last_block_status_set;
    int soft_error_kind;
    int call_depth;
    Chain *chains;
    int nchains, chains_cap;
    struct { char *name; char *parent; } *neutrons;
    int nneutrons, nneutrons_cap;
    /* gc state */
    int world_depth;
    /* traps */
    Trap traps[64];
    int ntrap;
    /* output / options */
    FILE *out;
    FILE *errout;
    int allow_external_commands;
    long max_loop_iterations;
    int no_input;
    /* v12.2: program arguments for args_count() / args_at(i) (set by the CLI / host) */
    int prog_argc;
    const char *const *prog_argv;
    /* error jump */
    jmp_buf *err_jmp;
    /* v21: tolerant builtin argument-error abort target (NULL outside builtin calls) */
    jmp_buf *bi_jmp;
    int error_flag;
    char error_message[1024];
    int error_line;
    /* pending runtime state for start/block */
    size_t block_return_pc;
    int block_mode_loop;
    char *block_name;
    int in_block;
    /* misc */
    int builtin_depth;
    char *self_path;
    void *jit; /* JitState*（v12 混合 JIT），见 jit.h */
    void *funcjit; /* v23.8 数值函数原生编译状态，见 funcjit.h */
    /* atomic locks (simple depth counter per block) */
    int lock_depth;
    /* native DLL state (calldll / cdll) */
    ExternDecl *externs;
    int nexterns, externs_cap;
    DllLib *dlls;
    int ndlls, dlls_cap;
    /* v12.1: embed host hooks (all NULL by default) */
    VmHostHooks host;
    int strict; /* v14 strict mode flag from the CBC header (CBC_FLAG_STRICT) */
    /* v21: PHP-style tolerance (#%tolerant = on/php, CBC_FLAG_TOLERANT) */
    int tolerant;
    int no_warnings;
    VmWarning *warnings;
    int nwarnings, warnings_cap, warnings_dropped;
    /* v16: isolated task runtime (NULL until first task/sync builtin) */
    void *task_rt;
    /* v23.4: precise mark-sweep GC (gc.c); NULL only before vm_load finishes */
    void *gc;
    int gc_due;
    Ctx **ctx_roots;
    int nctx_roots, ctx_roots_cap;
    /* v16: lazy GC policy and pin bookkeeping */
    int gc_lazy;
    int ngc_pins;
    int gc_pins_cap;
    struct GcPin { char *name; int count; } *gc_pins;
    int is_task_worker; /* v16: worker VMs must stay off the UI/audio thread */
    /* v17: PC of the stack value that triggered the most recent JIT loop entry.
     * The region prologue uses it to materialise the loop predicate's inputs
     * (already popped by the interpreter before the back edge is taken). */
    int jit_entry_pred_pc;
    int jit_entry_pred_valid;
    /* v18.1 CosmicCPU tiers: runtime CPU tier for AOT dispatch / JIT codegen
     * (1..4 = v1..v2a; 0 = unknown -> treated as v1) and CBC_FLAG_FMA hint. */
    int cpu_tier;
    int fma_allowed;
    int reassoc_allowed; /* v18: CBC_FLAG_REASSOC (#%reassoc = on) */
    int fold_allowed;    /* v22.4: CBC_FLAG_FOLD (#%fold = on; closed-form folds) */
    int threads_req;     /* v22.3: #%threads = N hint (0 = auto), header flags2 */
    /* v18: per-VM string intern table (see vm_intern_text).  Keys are stable
     * pointers until vm_free(); const_text_cache entries point into it. */
    char **intern_slots;
    uint32_t *intern_hash;
    uint32_t *intern_len;
    size_t intern_cap;
    size_t intern_count;
    /* v22: CBC2 TYPES metadata (lazily parsed from the TYP1 blob, or derived
     * from bytecode when the file has no TYPES section). */
    uint32_t types_off;
    uint32_t types_size;
    int has_types;
    struct TypeInfo *typeinfo;
    int typeinfo_state; /* 0 = unloaded, 1 = TYPES, 2 = derived, -1 = failed */
    /* v22: runtime type feedback (NULL until a loop becomes hot). */
    struct VmFeedback *feedback;
    struct VmFeedbackRegion *feedback_active;
} Vm;

Vm *vm_load(const unsigned char *data, size_t len, char **err);
void vm_free(Vm *vm);
int vm_run(Vm *vm, int *exit_code, char **err);
/* v22: cached runtime type metadata (NULL for legacy CBC1 or on failure). */
struct TypeInfo *vm_get_typeinfo(Vm *vm);
const struct TypeFuncInfo *vm_typeinfo_func(Vm *vm, uint32_t func_index);
const struct TypeSite *vm_typeinfo_site(Vm *vm, uint32_t func_index, uint32_t pc);
const struct TypeGlobalInfo *vm_typeinfo_global(Vm *vm, uint32_t name_const);
void vm_set_strict(Vm *vm, int on);
int vm_is_strict(const Vm *vm);
/* v21: tolerant mode + warning channel */
void vm_set_tolerant(Vm *vm, int on);
int vm_is_tolerant(const Vm *vm);
void vm_set_no_warnings(Vm *vm, int on);
void vm_warn(Vm *vm, const char *fmt, ...);
/* Returns 1 when tolerant (warning recorded); otherwise raises a hard error. */
int vm_fail_or_warn(Vm *vm, const char *fmt, ...);
/* v18.1: CPU tier limit applied when the JIT compiles a loop (0 = host tier). */
void vm_set_cpu_tier(Vm *vm, int tier);
int vm_get_cpu_tier(const Vm *vm);
void vm_request_stop(Vm *vm);
int vm_was_stopped(const Vm *vm);
/* v16: lazy GC policy / pin / The_world bookkeeping */
void vm_gc_pin(Vm *vm, const char *name);
void vm_gc_unpin(Vm *vm, const char *name);
void vm_gc_world(Vm *vm, int op);
int vm_gc_pinned_total(const Vm *vm);
/* v23.4: precise mark-sweep GC + pooled data buffers (gc.c) */
enum { GC_KIND_TEXT = 1, GC_KIND_BIGINT = 2, GC_KIND_ARRAY = 3, GC_KIND_RECORD = 4, GC_KIND_BYTES = 5 };
typedef struct GcHeap GcHeap;
void *gc_alloc(int kind, size_t payload);
void *gc_untracked_alloc_sized(size_t payload);
void gc_free_raw(void *payload);
void *gc_data_alloc(size_t bytes, int zero);
void *gc_data_realloc(void *p, size_t oldbytes, size_t newbytes, int zero_new);
void gc_data_free(void *p);
GcHeap *gc_heap_new(Vm *owner);
void gc_heap_free(GcHeap *h);
GcHeap *gc_current_heap(void);
GcHeap *gc_set_current_heap(GcHeap *h);
GcHeap *vm_gc_heap(Vm *vm);
void vm_gc_collect(Vm *vm);
void vm_gc_maybe(Vm *vm);
int vm_gc_ready(Vm *vm);
size_t vm_gc_live_bytes(Vm *vm);
size_t vm_gc_collections(Vm *vm);
size_t vm_gc_freed_bytes(Vm *vm);
size_t vm_gc_pool_bytes(Vm *vm);
size_t vm_gc_pool_hits(Vm *vm);
/* v16: task runtime cleanup (defined in task.c; called from vm_free) */
void vm_tasks_shutdown(Vm *vm);

/* helpers exported to builtins */
Value *vm_pop(Vm *vm);
void vm_push(Vm *vm, Value v);
Value vm_peek(Vm *vm);
void vm_fail(Vm *vm, const char *fmt, ...);
VarDef *vm_find_var(Ctx *ctx, const char *name);
VarDef *vm_set_var(Ctx *ctx, const char *name, Value value, const char *encoding);
TapeDef *vm_find_tape(Ctx *ctx, const char *name);
void vm_set_last(Vm *vm, int status, Value value, int has);
Value vm_call_builtin(Vm *vm, const char *name, Value *args, int argc, int *found);
int vm_call_function(Vm *vm, const char *name, Value *args, int argc, Value *out);
Value vm_call_user_sync(Vm *vm, const FuncInfo *fn, Value *args, int argc);

/* native DLL support (dll.c) */
void vm_register_extern(Vm *vm, const char *name, const char *params, const char *ret_type, const char *export_name);
Value vm_dll_calldll(Vm *vm, const char *lib);
Value vm_dll_cdll_status(Vm *vm, const char *lib);
Value vm_dll_cdll_out(Vm *vm, const char *lib);
Value vm_dll_come(Vm *vm, const char *lib, const char *func, Value *args, int argc);
void vm_dll_free(Vm *vm);

/* v12 Tabby Cat: AOT 后端用的运行时辅助（语义与 exec_loop 完全一致，可能 vm_fail 长跳） */
int vm_exec_one(Vm *vm);
Value vm_op_binary(Vm *vm, int op, Value a, Value b);
void vm_do_binary(Vm *vm, int op);
void vm_do_logic(Vm *vm, int op);
void vm_do_load_local(Vm *vm, uint32_t slot);
void vm_do_store_local(Vm *vm, uint32_t slot);
void vm_do_load_upval(Vm *vm, uint32_t slot);
void vm_do_store_upval(Vm *vm, uint32_t slot);
void vm_do_load_global(Vm *vm, uint32_t name_idx);
void vm_do_load_global_soft(Vm *vm, uint32_t name_idx);
void vm_do_store_global(Vm *vm, uint32_t name_idx);
void vm_do_delete_global(Vm *vm, uint32_t name_idx);
void vm_do_load_last(Vm *vm);
void vm_do_load_tape(Vm *vm, uint32_t name_idx);
void vm_do_set_last(Vm *vm);
void vm_do_set_last_status(Vm *vm, uint32_t status);
void vm_do_set_last_none(Vm *vm);
void vm_do_match_status(Vm *vm, uint32_t expected_idx);
int vm_do_call_begin(Vm *vm, uint32_t name_idx, uint32_t argc);
int vm_do_call_direct(Vm *vm, uint32_t fi, uint32_t argc);
uint32_t vm_do_ret(Vm *vm, int has_value);

/* builtins */
typedef Value (*BuiltinFn)(Vm *vm, Value *args, int argc);typedef struct { const char *name; BuiltinFn fn; } Builtin;
BuiltinFn find_builtin(const char *name);
/* v21: invoke a builtin; in tolerant mode argument errors become warnings + V_NONE. */
Value vm_builtin_call(Vm *vm, BuiltinFn fn, Value *args, int argc);
int builtin_arity(Vm *vm, const char *name, int argc, int *ok);
const char *vm_const_text(Vm *vm, uint32_t index);
/* v18: interned text (open-addressing table owned by the VM; pointers are
 * stable until vm_free).  Two equal contents return the same pointer. */
const char *vm_intern_text(Vm *vm, const char *s);
const char *vm_intern_text_len(Vm *vm, const char *s, size_t len);
Value vm_text(Vm *vm, const char *s);
/* Resolves OP_CALL names through the per-VM cache: 1 = user function (user_fi),
 * 2 = builtin (bf), 0 = neither (host hook or unknown-function error). */
int vm_resolve_call(Vm *vm, uint32_t name_idx, int *user_fi, BuiltinFn *bf);

#endif
