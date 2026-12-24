/* cosmic/runtime.h — v15 full-stack host session ABI (C99).
 *
 * The host declares only tables and options; the native session owns
 * preprocessing, compilation, bytecode, line maps, diagnostics, VM execution,
 * host-function registration, working directory and all allocations.
 *
 * Forgiving-by-design (unlike raw Lua C API):
 *   - CosmicSession is an opaque generation handle, not a raw pointer.
 *     Stale handles, double free and out-of-range indices return errors/no-ops.
 *   - Every table/option is read according to `struct_size`; missing fields use
 *     safe defaults. `cosmic_session_new()` copies all table entries, strings,
 *     argv and working_dir before returning, so the host may discard them.
 *   - All API calls are total: no exceptions/longjmp cross the C ABI. A host
 *     callback failure becomes a normal Cosmic runtime error.
 *   - Diagnostic/result/preprocessed/bytecode/map views live in a session-owned
 *     arena and remain valid until `cosmic_session_free()` (old snapshots are
 *     not invalidated by later compile/check/run/reset calls).
 *   - Host function values use borrowed CosmicValueSpec arguments and a stack
 *     result struct; the VM deep-copies before the callback returns. The host
 *     does not allocate or free values.
 */
#ifndef COSMIC_RUNTIME_H
#define COSMIC_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "cosmic/vm.h"

#if defined(_WIN32) && defined(COSMIC_RUNTIME_BUILD)
#  define COSMIC_RUNTIME_API __declspec(dllexport)
#elif defined(__GNUC__) && defined(COSMIC_RUNTIME_BUILD)
#  define COSMIC_RUNTIME_API __attribute__((visibility("default")))
#else
#  define COSMIC_RUNTIME_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define COSMIC_RUNTIME_ABI_VERSION 1

/* Opaque generation handle; 0 is never valid. */
typedef uint64_t CosmicSession;

typedef enum CosmicSessionError {
    COSMIC_SESSION_OK = 0,
    COSMIC_SESSION_ERR_INVALID_HANDLE = -1,
    COSMIC_SESSION_ERR_INVALID_ARG = -2,
    COSMIC_SESSION_ERR_BUSY = -3,
    COSMIC_SESSION_ERR_IO = -4,
    COSMIC_SESSION_ERR_UNSUPPORTED = -5
} CosmicSessionError;

typedef enum CosmicRunStatus {
    COSMIC_RUN_OK = 0,
    COSMIC_RUN_STOPPED = 1,
    COSMIC_RUN_COMPILE_ERROR = 2,
    COSMIC_RUN_RUNTIME_ERROR = 3,
    COSMIC_RUN_LOAD_ERROR = 4,
    COSMIC_RUN_INVALID = 5,
    COSMIC_RUN_BUSY = 6
} CosmicRunStatus;

typedef enum CosmicValueKind {
    COSMIC_VK_NONE = 0,
    COSMIC_VK_INT = 1,
    COSMIC_VK_FLOAT = 2,
    COSMIC_VK_TEXT = 3,
    COSMIC_VK_COMPLEX = 4,
    COSMIC_VK_BIGINT = 5,
    COSMIC_VK_ARRAY = 6,
    COSMIC_VK_RECORD = 7,
    COSMIC_VK_BYTES = 8
} CosmicValueKind;

/* Borrowed value declaration for host functions and session_call. */
typedef struct CosmicValueSpec {
    int32_t kind;       /* CosmicValueKind */
    int32_t reserved;
    int64_t i;
    double f;
    double re;
    double im;
    const char *text;   /* TEXT / BIGINT decimal; borrowed during callback */
    size_t text_len;    /* if 0 and text != NULL, strlen(text) is used */
    const unsigned char *bytes; /* borrowed during callback */
    size_t bytes_len;
    const double *array; /* 1-D numeric array; borrowed */
    size_t array_len;
    const struct CosmicValueSpec *fields; /* record fields; borrowed */
    size_t field_count;
} CosmicValueSpec;

/* Return 0 on success; write the result into *result (stack struct). Any
 * non-zero return becomes a catchable Cosmic runtime error. */
typedef int (*CosmicHostFn)(void *userdata,
                            const CosmicValueSpec *args, size_t argc,
                            CosmicValueSpec *result);

typedef struct CosmicHostFnDecl {
    const char *name;   /* NULL/empty declarations are skipped */
    CosmicHostFn fn;    /* NULL declarations are skipped */
    void *userdata;
} CosmicHostFnDecl;

typedef struct CosmicHostTable {
    uint32_t struct_size;   /* = sizeof(CosmicHostTable) */
    uint32_t abi_version;
    void *userdata;
    CosmicWriteFn write;       /* NULL = discard output */
    CosmicReadLineFn read_line;/* NULL = EOF */
    CosmicExecFn exec;         /* NULL = external commands disabled */
    const CosmicHostFnDecl *functions;
    uint32_t function_count;
    uint32_t reserved;
} CosmicHostTable;

typedef struct CosmicRunOptions {
    uint32_t struct_size;   /* = sizeof(CosmicRunOptions) */
    uint32_t abi_version;
    int32_t opt_level;       /* 0..2; clamped */
    int32_t strict;          /* -1 follow source, 0 off, 1 force; other -> -1 */
    int32_t host_target;     /* 0 portable, 1 host */
    int32_t jit;             /* default 0 */
    int32_t allow_external;  /* default 0 */
    int32_t no_input;        /* -1 auto, 0 input allowed, 1 no input */
    int32_t reserved;
    int64_t max_loop;        /* 0 = unlimited; negative -> 0 */
    const char *working_dir; /* copied; NULL = process cwd */
    int32_t argc;
    int32_t reserved2;
    const char *const *argv; /* copied; NULL/negative argc -> empty */
    int32_t no_warnings;     /* v21: 1 = suppress tolerant warning output */
    int32_t reserved3;
} CosmicRunOptions;

typedef struct CosmicDiagnostic CosmicDiagnostic; /* opaque; accessors below */
typedef struct CosmicRunResult CosmicRunResult;   /* opaque; accessors below */

typedef struct CosmicRunSummary {
    uint32_t struct_size;      /* = sizeof(CosmicRunSummary) */
    int32_t status;            /* CosmicRunStatus */
    int32_t exit_code;
    int32_t error_line;
    int32_t error_column;
    int32_t diagnostic_count;
    int32_t reserved;
    char error_file[260];
    char error_message[512];
} CosmicRunSummary;

typedef struct CosmicLineMapEntry {
    const char *file; /* borrowed from session arena */
    int32_t gen_line;
    int32_t line;
} CosmicLineMapEntry;

/* ---------- version / misc ---------- */
COSMIC_RUNTIME_API int cosmic_runtime_abi_version(void);
COSMIC_RUNTIME_API const char *cosmic_runtime_version_string(void);

/* ---------- session lifecycle ---------- */
/* Both pointers may be NULL. The session copies all table/options fields. */
COSMIC_RUNTIME_API CosmicSession cosmic_session_new(const CosmicRunOptions *options,
                                                    const CosmicHostTable *host);
/* Idempotent/safe for invalid or already-freed handles. If a run is active the
 * session is invalidated immediately and resources are released when the run
 * returns. Returns 0 when the handle was valid, negative otherwise. */
COSMIC_RUNTIME_API int cosmic_session_free(CosmicSession s);

/* ---------- compile / check / preprocess / AOT ---------- */
/* Return 0 on success, 1 when diagnostics were produced, negative for an
 * invalid handle/argument. Diagnostics can always be read via the accessors. */
COSMIC_RUNTIME_API int cosmic_session_compile(CosmicSession s, const char *path);
COSMIC_RUNTIME_API int cosmic_session_compile_source(CosmicSession s,
                                                     const char *path_for_includes,
                                                     const char *source, size_t len);
COSMIC_RUNTIME_API int cosmic_session_check(CosmicSession s, const char *path);
COSMIC_RUNTIME_API int cosmic_session_preprocess(CosmicSession s, const char *path);
COSMIC_RUNTIME_API int cosmic_session_build_exe(CosmicSession s, const char *path,
                                                const char *out_path);

/* ---------- execution / stop ---------- */
/* Returns CosmicRunStatus. `run` uses the last successful compile. A failed
 * run leaves the session ready for another compile/run; stop flags reset at
 * the start of every run. */
COSMIC_RUNTIME_API int cosmic_session_run(CosmicSession s);
COSMIC_RUNTIME_API int cosmic_session_compile_and_run(CosmicSession s, const char *path);
COSMIC_RUNTIME_API int cosmic_session_reset(CosmicSession s);
COSMIC_RUNTIME_API int cosmic_session_request_stop(CosmicSession s); /* any thread */

/* ---------- borrowed views (valid until cosmic_session_free) ---------- */
COSMIC_RUNTIME_API const char *cosmic_session_last_error(CosmicSession s);
COSMIC_RUNTIME_API size_t cosmic_session_diagnostic_count(CosmicSession s);
COSMIC_RUNTIME_API const CosmicDiagnostic *cosmic_session_diagnostic(CosmicSession s, size_t i);
COSMIC_RUNTIME_API const char *cosmic_diagnostic_file(const CosmicDiagnostic *d);
COSMIC_RUNTIME_API int cosmic_diagnostic_line(const CosmicDiagnostic *d);
COSMIC_RUNTIME_API int cosmic_diagnostic_column(const CosmicDiagnostic *d);
COSMIC_RUNTIME_API const char *cosmic_diagnostic_severity(const CosmicDiagnostic *d);
COSMIC_RUNTIME_API const char *cosmic_diagnostic_message(const CosmicDiagnostic *d);

COSMIC_RUNTIME_API const CosmicRunResult *cosmic_session_result(CosmicSession s);
COSMIC_RUNTIME_API int cosmic_result_status(const CosmicRunResult *r);
COSMIC_RUNTIME_API int cosmic_result_exit_code(const CosmicRunResult *r);
COSMIC_RUNTIME_API const char *cosmic_result_error_file(const CosmicRunResult *r);
COSMIC_RUNTIME_API int cosmic_result_error_line(const CosmicRunResult *r);
COSMIC_RUNTIME_API int cosmic_result_error_column(const CosmicRunResult *r);
COSMIC_RUNTIME_API const char *cosmic_result_error_message(const CosmicRunResult *r);

COSMIC_RUNTIME_API const char *cosmic_session_preprocessed_text(CosmicSession s);
COSMIC_RUNTIME_API const unsigned char *cosmic_session_bytecode(CosmicSession s, size_t *out_len);
COSMIC_RUNTIME_API size_t cosmic_session_line_map_count(CosmicSession s);
COSMIC_RUNTIME_API int cosmic_session_map_line(CosmicSession s, int generated_line,
                                               const char **file_out, int *line_out);

/* ---------- optional host-side call into `.cos` ---------- */
COSMIC_RUNTIME_API int cosmic_session_call(CosmicSession s, const char *name,
                                           const CosmicValueSpec *args, size_t argc,
                                           CosmicValueSpec *out);

/* One-shot convenience: create a temporary session, compile+run, copy the
 * summary into host-provided fixed buffers, and free everything internally. */
COSMIC_RUNTIME_API int cosmic_run_once(const char *path,
                                       const CosmicHostTable *host,
                                       const CosmicRunOptions *options,
                                       CosmicRunSummary *out);

#ifdef __cplusplus
}
#endif

#endif /* COSMIC_RUNTIME_H */
