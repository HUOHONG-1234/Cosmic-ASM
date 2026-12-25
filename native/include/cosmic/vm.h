/* cosmic/vm.h — v12.1 embeddable Cosmic ASM virtual machine (C99).
 *
 * The VM executes CBС1 bytecode. It does not contain a front-end: compile
 * `.cos` sources with `cosmic build` / `cosmicc` (bytecode is target-portable
 * since v12.1, so one .cbc runs on win-x64 and linux-x64), then embed it.
 * For a full-stack host that only declares tables/options and lets the native
 * session own compile/VM/diagnostics/lifetimes, see `cosmic/runtime.h`.
 *
 * Design rules:
 *   - Values in, values out. The host never touches the VM operand stack.
 *   - Everything is optional: output, input, external commands and host
 *     functions are callbacks; a NULL callback keeps the CLI behaviour.
 *   - Errors are reported through return codes plus `cosmic_vm_last_error()`.
 *     Host functions fail by calling `cosmic_vm_raise()`, which turns into a
 *     normal Cosmic ASM runtime error (so `.cos` `try` can catch it).
 *   - One `CosmicVm` is one isolated execution context; several may coexist.
 *     Calls are re-entrant: a host function may call back into `.cos`.
 *
 * Ownership:
 *   - `cosmic_value_*` constructors return an owned value; release it with
 *     `cosmic_value_free()`. Getters that return a value (`cosmic_vm_get_global`,
 *     `cosmic_value_record_get`, `cosmic_vm_call` result) also transfer ownership.
 *   - Callbacks receive borrowed `const CosmicValue *` that are only valid for
 *     the duration of the callback. `cosmic_value_as_text()` / `_bytes_data()`
 *     return pointers borrowed from the value.
 *   - A host function that returns 0 transfers ownership of `*result` to the VM.
 *   - `cosmic_value_to_string()` returns memory released with `cosmic_free()`.
 */

#ifndef COSMIC_EMBED_VM_H
#define COSMIC_EMBED_VM_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(COSMIC_VM_SHARED)
#  ifdef COSMIC_VM_BUILD
#    define COSMIC_VM_API __declspec(dllexport)
#  else
#    define COSMIC_VM_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && defined(COSMIC_VM_SHARED)
#  define COSMIC_VM_API __attribute__((visibility("default")))
#else
#  define COSMIC_VM_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define COSMIC_VM_ABI_VERSION 1

/* ---------- status codes ---------- */
typedef enum CosmicStatus {
    COSMIC_OK = 0,
    COSMIC_ERR_INVALID_ARG = -1,
    COSMIC_ERR_IO = -2,
    COSMIC_ERR_BAD_BYTECODE = -3,
    COSMIC_ERR_RUNTIME = -4,
    COSMIC_ERR_UNKNOWN_FUNCTION = -5,
    COSMIC_ERR_NOT_LOADED = -6,
    COSMIC_ERR_BUSY = -7,
    COSMIC_ERR_OUT_OF_MEMORY = -8,
    COSMIC_ERR_UNSUPPORTED = -9,
    COSMIC_ERR_STOPPED = -10
} CosmicStatus;

/* ---------- values ---------- */
typedef enum CosmicTag {
    COSMIC_NONE = 0,
    COSMIC_INT,
    COSMIC_FLOAT,
    COSMIC_TEXT,
    COSMIC_COMPLEX,
    COSMIC_BIGINT,
    COSMIC_ARRAY,
    COSMIC_RECORD,
    COSMIC_BYTES
} CosmicTag;

typedef struct CosmicValue CosmicValue; /* opaque; see cosmic_value_* below */
typedef struct CosmicVm CosmicVm;       /* opaque execution context */

/* ---------- host callbacks ---------- */
/* write: `print` output (bytes are UTF-8, not NUL terminated). */
typedef void (*CosmicWriteFn)(void *userdata, const char *bytes, size_t len);
/* read_line: `ask` input. Fill buf with a NUL-terminated line; return 1 on a line, 0 on EOF. */
typedef int (*CosmicReadLineFn)(void *userdata, char *buf, size_t cap);
/* exec: `bash`-style external command. Write stdout to `out` (NUL-terminated when
 * possible), set *out_len, return 0 on success. NULL disables external commands. */
typedef int (*CosmicExecFn)(void *userdata, const char *cmd, char *out, size_t cap, size_t *out_len);
/* v21: tolerant-mode runtime warning callback (line + NUL-terminated message). */
typedef void (*CosmicWarningFn)(void *userdata, int line, const char *message);

typedef struct CosmicHooks {
    void *userdata;
    CosmicWriteFn write;
    CosmicReadLineFn read_line;
    CosmicExecFn exec;
    CosmicWarningFn warning;
} CosmicHooks;

/* Host function called from `.cos`. Return 0 and set *result (owned by the VM
 * afterwards, may be NULL for none). Return non-zero after calling
 * cosmic_vm_raise() to fail; returning non-zero without raising reports a
 * generic host-function failure. */
typedef int (*CosmicHostFunction)(CosmicVm *vm, void *userdata,
                                  const CosmicValue *const *args, size_t argc,
                                  CosmicValue **result);

/* ---------- options ---------- */
typedef enum CosmicOption {
    COSMIC_OPT_ALLOW_EXTERNAL = 1,       /* default 0: external commands disabled */
    COSMIC_OPT_NO_INPUT = 2,             /* default: auto (no input unless a read_line hook is set) */
    COSMIC_OPT_MAX_LOOP_ITERATIONS = 3,  /* default 0 = unlimited */
    COSMIC_OPT_JIT = 4,                  /* default 0: interpreter only */
    COSMIC_OPT_JIT_THRESHOLD = 5,        /* default 200 */
    COSMIC_OPT_PRECISION = 6,            /* default: from the bytecode header */
    COSMIC_OPT_STRICT = 7,               /* -1 = bytecode header flag, 0/1 = override */
    COSMIC_OPT_TOLERANT = 8,             /* -1 = bytecode header flag, 0/1 = override */
    COSMIC_OPT_NO_WARNINGS = 9           /* 1 = suppress warning output (still recorded) */
} CosmicOption;

/* ---------- version / misc ---------- */
COSMIC_VM_API int cosmic_vm_abi_version(void);
COSMIC_VM_API const char *cosmic_vm_version_string(void);
COSMIC_VM_API const char *cosmic_status_string(int status);
COSMIC_VM_API void cosmic_free(void *ptr);

/* ---------- lifetime ---------- */
COSMIC_VM_API CosmicVm *cosmic_vm_new(void);
COSMIC_VM_API void cosmic_vm_free(CosmicVm *vm);
/* Load (or reload) CBC2 bytecode (CBC1 ESU legacy also accepted). The bytes are copied. */
COSMIC_VM_API int cosmic_vm_load(CosmicVm *vm, const void *bytecode, size_t len);
COSMIC_VM_API int cosmic_vm_load_file(CosmicVm *vm, const char *path);
/* Re-run the loaded bytecode from scratch (state is reset, host functions stay). */
COSMIC_VM_API int cosmic_vm_reset(CosmicVm *vm);
/* Run the loaded program's entry point. *exit_code (optional) gets `exit N`. */
COSMIC_VM_API int cosmic_vm_run(CosmicVm *vm, int *exit_code);
/* v22.1: program arguments seen by `args_count()` / `args_at(i)`. The strings are
 * copied; argc 0 (or NULL argv) clears them. Kept across cosmic_vm_reset(). */
COSMIC_VM_API int cosmic_vm_set_args(CosmicVm *vm, int argc, const char *const *argv);
/* Ask a running interpreter to stop cooperatively from another thread.
 * The next loop/call/sleep check makes cosmic_vm_run return COSMIC_ERR_STOPPED.
 * Stop checks live in the interpreter; embedders that enable the x64 loop JIT
 * should keep COSMIC_OPT_JIT disabled when they need cancellation. */
COSMIC_VM_API int cosmic_vm_request_stop(CosmicVm *vm);

/* ---------- calling into `.cos` ---------- */
/* Call a top-level function by name. Returns COSMIC_ERR_UNKNOWN_FUNCTION when
 * there is no such function. *result (optional) receives an owned value. */
COSMIC_VM_API int cosmic_vm_call(CosmicVm *vm, const char *name,
                                 const CosmicValue *const *args, size_t argc,
                                 CosmicValue **result);
COSMIC_VM_API int cosmic_vm_has_function(const CosmicVm *vm, const char *name);
/* Argument count of a function, or -1 when it does not exist. */
COSMIC_VM_API int cosmic_vm_function_arity(const CosmicVm *vm, const char *name);

/* ---------- global variables ---------- */
COSMIC_VM_API int cosmic_vm_set_global(CosmicVm *vm, const char *name, const CosmicValue *value);
COSMIC_VM_API int cosmic_vm_get_global(CosmicVm *vm, const char *name, CosmicValue **out);
COSMIC_VM_API int cosmic_vm_has_global(const CosmicVm *vm, const char *name);

/* ---------- host functions ---------- */
COSMIC_VM_API int cosmic_vm_register(CosmicVm *vm, const char *name,
                                     CosmicHostFunction fn, void *userdata);
COSMIC_VM_API int cosmic_vm_unregister(CosmicVm *vm, const char *name);
/* Raise a runtime error from inside a host function (never returns). */
COSMIC_VM_API int cosmic_vm_raise(CosmicVm *vm, const char *message);

/* ---------- hooks / options ---------- */
/* Pass NULL to restore the default behaviour (stdout / stdin / popen). */
COSMIC_VM_API int cosmic_vm_set_hooks(CosmicVm *vm, const CosmicHooks *hooks);
COSMIC_VM_API int cosmic_vm_set_option(CosmicVm *vm, CosmicOption option, int64_t value);
COSMIC_VM_API int cosmic_vm_get_option(const CosmicVm *vm, CosmicOption option, int64_t *value);

/* ---------- diagnostics ---------- */
COSMIC_VM_API const char *cosmic_vm_last_error(const CosmicVm *vm); /* NULL when none */
COSMIC_VM_API int cosmic_vm_last_error_line(const CosmicVm *vm);    /* 0 when unknown */
COSMIC_VM_API int cosmic_vm_exit_code(const CosmicVm *vm);

/* ---------- value construction ---------- */
COSMIC_VM_API CosmicValue *cosmic_value_none(void);
COSMIC_VM_API CosmicValue *cosmic_value_int(int64_t value);
COSMIC_VM_API CosmicValue *cosmic_value_float(double value);
COSMIC_VM_API CosmicValue *cosmic_value_bool(int value); /* 0/1 int */
COSMIC_VM_API CosmicValue *cosmic_value_text(const char *utf8);
COSMIC_VM_API CosmicValue *cosmic_value_text_len(const char *utf8, size_t len);
COSMIC_VM_API CosmicValue *cosmic_value_complex(double re, double im);
/* Decimal text, e.g. "123456789012345678901234567890" (sign optional). */
COSMIC_VM_API CosmicValue *cosmic_value_bigint(const char *decimal);
COSMIC_VM_API CosmicValue *cosmic_value_bytes(const void *data, size_t len);
/* 1-D numeric array. */
COSMIC_VM_API CosmicValue *cosmic_value_array(const double *data, size_t len);
/* rows * cols row-major numeric matrix. */
COSMIC_VM_API CosmicValue *cosmic_value_matrix(const double *data, size_t rows, size_t cols);
/* Positional record (field names only exist at compile time in Cosmic ASM). */
COSMIC_VM_API CosmicValue *cosmic_value_record(size_t field_count);
COSMIC_VM_API int cosmic_value_record_set(CosmicValue *record, size_t index, const CosmicValue *value);
COSMIC_VM_API CosmicValue *cosmic_value_record_get(const CosmicValue *record, size_t index);
COSMIC_VM_API CosmicValue *cosmic_value_copy(const CosmicValue *value);
COSMIC_VM_API void cosmic_value_free(CosmicValue *value);

/* ---------- value inspection ---------- */
COSMIC_VM_API CosmicTag cosmic_value_tag(const CosmicValue *value);
COSMIC_VM_API int64_t cosmic_value_as_int(const CosmicValue *value, int *ok);
COSMIC_VM_API double cosmic_value_as_double(const CosmicValue *value, int *ok);
COSMIC_VM_API int cosmic_value_as_complex(const CosmicValue *value, double *re, double *im, int *ok);
/* Borrowed UTF-8 text (also decimal text for bigint); NULL for other tags. */
COSMIC_VM_API const char *cosmic_value_as_text(const CosmicValue *value);
COSMIC_VM_API int cosmic_value_as_bool(const CosmicValue *value);
/* Array/matrix element count, record field count, bytes length or text length. */
COSMIC_VM_API size_t cosmic_value_count(const CosmicValue *value);
COSMIC_VM_API double cosmic_value_array_at(const CosmicValue *value, size_t index, int *ok);
COSMIC_VM_API int cosmic_value_is_matrix(const CosmicValue *value, size_t *rows, size_t *cols);
COSMIC_VM_API const unsigned char *cosmic_value_bytes_data(const CosmicValue *value, size_t *len);
/* Human-readable rendering (like `print`); release with cosmic_free(). */
COSMIC_VM_API char *cosmic_value_to_string(const CosmicValue *value);

#ifdef __cplusplus
}
#endif

#endif /* COSMIC_EMBED_VM_H */
