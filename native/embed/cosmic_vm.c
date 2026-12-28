/* v12.1: implementation of the embeddable Cosmic ASM VM (see include/cosmic/vm.h).
 *
 * Everything here is a thin, value-level layer over the interpreter in vm/vm.c:
 * no operand stack leaks to the host, host functions are plain C callbacks and
 * errors come back as status codes plus `cosmic_vm_last_error()`.
 */
#include "cosmic/vm.h"
#include "vm.h"
#include "jit.h"
#include "isa.h"
#include "cb.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- internal value representation ---------- */

struct CosmicValue {
    CosmicTag tag;
    union {
        int64_t i;
        double f;
        struct { double re, im; } c;
        struct { char *ptr; size_t len; } text; /* TEXT and BIGINT (decimal) */
        struct { double *data; size_t len, rows, cols; int is_matrix; } arr;
        struct { unsigned char *data; size_t len; } bytes;
        struct { struct CosmicValue **fields; size_t count; } rec;
    } u;
};

typedef struct HostFn {
    char *name;
    CosmicHostFunction fn;
    void *userdata;
} HostFn;

struct CosmicVm {
    Vm *vm;
    unsigned char *bytecode; /* copy of the loaded program, for cosmic_vm_reset */
    size_t bytecode_len;
    char error[1200];        /* "line N: msg" or a plain message; empty = none */
    int error_line;
    int exit_code;
    int running;             /* inside cosmic_vm_run (rejects nested runs) */
    int allow_external;      /* COSMIC_OPT_ALLOW_EXTERNAL, default 0 */
    int no_input;            /* -1 = auto (depends on the read_line hook) */
    long max_loop;           /* COSMIC_OPT_MAX_LOOP_ITERATIONS */
    int jit;                 /* COSMIC_OPT_JIT, default 0 */
    int jit_threshold;       /* COSMIC_OPT_JIT_THRESHOLD */
    int precision;           /* COSMIC_OPT_PRECISION, 0 = bytecode header value */
    int strict_override;     /* COSMIC_OPT_STRICT: -1 = header flag, 0/1 override */
    int tolerant_override;   /* COSMIC_OPT_TOLERANT: -1 = header flag, 0/1 override */
    int no_warnings;         /* COSMIC_OPT_NO_WARNINGS */
    volatile int stop_requested; /* set by cosmic_vm_request_stop (cross-thread) */
    int prog_argc;               /* cosmic_vm_set_args: args_count() / args_at(i) */
    char **prog_argv;
    CosmicHooks hooks;
    HostFn *hostfns;
    size_t nhostfns, hostfns_cap;
};

/* ---------- small helpers ---------- */

static CosmicValue *cv_new(CosmicTag tag) {
    CosmicValue *v = (CosmicValue *)xcalloc(1, sizeof(CosmicValue));
    v->tag = tag;
    return v;
}

static void cv_set_error(CosmicVm *cvm, int line, const char *message) {
    if (!cvm) return;
    cvm->error_line = line;
    if (line > 0) snprintf(cvm->error, sizeof(cvm->error), "line %d: %s", line, message ? message : "error");
    else snprintf(cvm->error, sizeof(cvm->error), "%s", message ? message : "error");
}

static void cv_clear_error(CosmicVm *cvm) {
    cvm->error[0] = 0;
    cvm->error_line = 0;
}

static int cv_find_func_vm(const Vm *vm, const char *name) {
    if (!vm || !name) return -1;
    for (int i = 0; i < vm->nfuncs; i++) {
        if (vm->funcs[i].flags & FUNC_FLAG_BLOCK) continue; /* blocks are not callable by name */
        if (str_ieq(vm->funcs[i].name, name)) return i;
    }
    return -1;
}

/* ---------- Value <-> CosmicValue ---------- */

static CosmicValue *cv_from_value(const Value *src);

static int cv_to_value(const CosmicValue *src, Value *out);

/* v23.4: host->VM copies must stay untracked (never owned by any VM heap) */
static int cv_to_value_inner(const CosmicValue *src, Value *out) {
    if (!src || !out) return -1;
    switch (src->tag) {
        case COSMIC_NONE: *out = v_none(); return 0;
        case COSMIC_INT: *out = v_int(src->u.i); return 0;
        case COSMIC_FLOAT: *out = v_float(src->u.f); return 0;
        case COSMIC_TEXT: *out = v_text(src->u.text.ptr ? src->u.text.ptr : ""); return 0;
        case COSMIC_COMPLEX: *out = v_complex(src->u.c.re, src->u.c.im); return 0;
        case COSMIC_BIGINT: {
            BigInt *b = bi_from_text(src->u.text.ptr ? src->u.text.ptr : "0");
            if (!b) return -1;
            *out = v_bigint(b);
            return 0;
        }
        case COSMIC_ARRAY: {
            ArrayVal *a = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
            a->len = src->u.arr.len;
            a->rows = src->u.arr.rows;
            a->cols = src->u.arr.cols;
            a->is_matrix = src->u.arr.is_matrix;
            a->data = (double *)gc_data_alloc((a->len ? a->len : 1) * sizeof(double), 1);
            if (a->len && src->u.arr.data) memcpy(a->data, src->u.arr.data, a->len * sizeof(double));
            *out = v_array(a);
            return 0;
        }
        case COSMIC_BYTES: {
            BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
            b->len = src->u.bytes.len;
            b->data = (unsigned char *)gc_data_alloc(b->len ? b->len : 1, 1);
            b->cap = b->len;
            if (b->len && src->u.bytes.data) memcpy(b->data, src->u.bytes.data, b->len);
            *out = v_bytes(b);
            return 0;
        }
        case COSMIC_RECORD: {
            RecordVal *r = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
            r->nfields = (int)src->u.rec.count;
            r->fields = (Value *)gc_data_alloc((src->u.rec.count ? src->u.rec.count : 1) * sizeof(Value), 1);
            for (size_t i = 0; i < src->u.rec.count; i++) {
                if (cv_to_value(src->u.rec.fields[i], &r->fields[i]) != 0) {
                    return -1;
                }
            }
            *out = v_record(r);
            return 0;
        }
    }
    return -1;
}

static int cv_to_value(const CosmicValue *src, Value *out) {
    GcHeap *prev = gc_set_current_heap(NULL);
    int rc = cv_to_value_inner(src, out);
    gc_set_current_heap(prev);
    return rc;
}

static CosmicValue *cv_from_value(const Value *src) {
    if (!src) return cv_new(COSMIC_NONE);
    switch (src->tag) {
        case V_NONE: return cv_new(COSMIC_NONE);
        case V_INT: return cosmic_value_int(src->u.i);
        case V_FLOAT: return cosmic_value_float(src->u.f);
        case V_TEXT: return cosmic_value_text(src->u.s ? src->u.s : "");
        case V_COMPLEX: return cosmic_value_complex(src->u.c.re, src->u.c.im);
        case V_BIGINT: {
            char *t = bi_to_text(src->u.big);
            CosmicValue *v = cosmic_value_bigint(t ? t : "0");
            free(t);
            return v;
        }
        case V_ARRAY: {
            const ArrayVal *a = src->u.arr;
            if (!a) return cv_new(COSMIC_NONE);
            CosmicValue *v = cv_new(COSMIC_ARRAY);
            v->u.arr.len = a->len;
            v->u.arr.rows = a->rows;
            v->u.arr.cols = a->cols;
            v->u.arr.is_matrix = a->is_matrix;
            v->u.arr.data = (double *)xcalloc(a->len ? a->len : 1, sizeof(double));
            if (a->len && a->data) memcpy(v->u.arr.data, a->data, a->len * sizeof(double));
            return v;
        }
        case V_BYTES: {
            const BytesVal *b = src->u.bytes;
            if (!b) return cv_new(COSMIC_NONE);
            return cosmic_value_bytes(b->data, b->len);
        }
        case V_RECORD: {
            const RecordVal *r = src->u.rec;
            if (!r) return cv_new(COSMIC_NONE);
            CosmicValue *v = cosmic_value_record((size_t)r->nfields);
            for (int i = 0; i < r->nfields; i++) {
                cosmic_value_free(v->u.rec.fields[i]);
                v->u.rec.fields[i] = cv_from_value(&r->fields[i]);
            }
            return v;
        }
    }
    return cv_new(COSMIC_NONE);
}

/* ---------- hooks ---------- */

static void hook_write(void *ud, const char *bytes, size_t len) {
    CosmicVm *cvm = (CosmicVm *)ud;
    if (cvm->hooks.write) cvm->hooks.write(cvm->hooks.userdata, bytes, len);
}

static int hook_read_line(void *ud, char *buf, size_t cap) {
    CosmicVm *cvm = (CosmicVm *)ud;
    if (!cvm->hooks.read_line) return 0;
    buf[0] = 0;
    return cvm->hooks.read_line(cvm->hooks.userdata, buf, cap);
}

static int hook_exec(void *ud, const char *cmd, char *out, size_t cap, size_t *out_len) {
    CosmicVm *cvm = (CosmicVm *)ud;
    if (!cvm->hooks.exec) return -1;
    *out_len = 0;
    return cvm->hooks.exec(cvm->hooks.userdata, cmd, out, cap, out_len);
}

static void hook_warning(void *ud, int line, const char *message) {
    CosmicVm *cvm = (CosmicVm *)ud;
    if (cvm->hooks.warning) cvm->hooks.warning(cvm->hooks.userdata, line, message);
}

static HostFn *cv_find_hostfn(CosmicVm *cvm, const char *name) {
    for (size_t i = 0; i < cvm->nhostfns; i++) {
        if (str_ieq(cvm->hostfns[i].name, name)) return &cvm->hostfns[i];
    }
    return NULL;
}

static int hook_call(void *ud, const char *name, const Value *args, int argc, Value *result) {
    CosmicVm *cvm = (CosmicVm *)ud;
    HostFn *hf = cv_find_hostfn(cvm, name);
    if (!hf) return 1; /* unknown function: let the VM report it */
    CosmicValue **cargs = argc > 0
        ? (CosmicValue **)xcalloc((size_t)argc, sizeof(CosmicValue *))
        : NULL;
    for (int i = 0; i < argc; i++) cargs[i] = cv_from_value(&args[i]);
    CosmicValue *out = NULL;
    int rc = hf->fn(cvm, hf->userdata, (const CosmicValue *const *)cargs, (size_t)argc, &out);
    for (int i = 0; i < argc; i++) cosmic_value_free(cargs[i]);
    free(cargs);
    if (rc != 0) {
        if (cvm->error[0] == 0) cv_set_error(cvm, 0, "host function failed");
        /* report through the VM so the message and line behave like any other error */
        vm_fail(cvm->vm, "%s", cvm->error);
        return 1; /* not reached */
    }
    *result = v_none();
    if (out) {
        if (cv_to_value(out, result) != 0) {
            cosmic_value_free(out);
            vm_fail(cvm->vm, "host function '%s' returned an unsupported value", name);
        }
        cosmic_value_free(out);
    }
    return 0;
}

static void cv_apply_vm_settings(CosmicVm *cvm) {
    Vm *vm = cvm->vm;
    if (!vm) return;
    vm->allow_external_commands = cvm->allow_external;
    vm->no_input = cvm->no_input < 0 ? (cvm->hooks.read_line ? 0 : 1) : cvm->no_input;
    vm->max_loop_iterations = cvm->max_loop;
    if (cvm->precision > 0) vm->precision = cvm->precision;
    if (cvm->strict_override >= 0) vm->strict = cvm->strict_override ? 1 : 0;
    if (cvm->tolerant_override >= 0) vm->tolerant = cvm->tolerant_override ? 1 : 0;
    vm_set_no_warnings(vm, cvm->no_warnings);
    vm_jit_configure(vm, cvm->jit, cvm->jit_threshold, 0);
    vm->prog_argc = cvm->prog_argc;
    vm->prog_argv = (const char *const *)cvm->prog_argv;
    vm->host.userdata = cvm;
    vm->host.write = cvm->hooks.write ? hook_write : NULL;
    vm->host.read_line = cvm->hooks.read_line ? hook_read_line : NULL;
    vm->host.exec = cvm->hooks.exec ? hook_exec : NULL;
    vm->host.call = hook_call;
    vm->host.warning = cvm->hooks.warning ? hook_warning : NULL;
}

/* ---------- version / misc ---------- */

int cosmic_vm_abi_version(void) { return COSMIC_VM_ABI_VERSION; }

const char *cosmic_vm_version_string(void) { return "cosmic 6.0.0 (Nyx)"; }

const char *cosmic_status_string(int status) {
    switch (status) {
        case COSMIC_OK: return "ok";
        case COSMIC_ERR_INVALID_ARG: return "invalid argument";
        case COSMIC_ERR_IO: return "i/o error";
        case COSMIC_ERR_BAD_BYTECODE: return "invalid bytecode";
        case COSMIC_ERR_RUNTIME: return "runtime error";
        case COSMIC_ERR_UNKNOWN_FUNCTION: return "unknown function";
        case COSMIC_ERR_NOT_LOADED: return "no bytecode loaded";
        case COSMIC_ERR_BUSY: return "vm is busy";
        case COSMIC_ERR_OUT_OF_MEMORY: return "out of memory";
        case COSMIC_ERR_UNSUPPORTED: return "unsupported";
        case COSMIC_ERR_STOPPED: return "execution stopped";
    }
    return "unknown status";
}

void cosmic_free(void *ptr) { free(ptr); }

/* ---------- lifetime ---------- */

CosmicVm *cosmic_vm_new(void) {
    CosmicVm *cvm = (CosmicVm *)xcalloc(1, sizeof(CosmicVm));
    cvm->no_input = -1;
    cvm->jit_threshold = 200;
    cvm->strict_override = -1;
    cvm->tolerant_override = -1;
    return cvm;
}

void cosmic_vm_free(CosmicVm *cvm) {
    if (!cvm) return;
    if (cvm->vm) vm_free(cvm->vm);
    free(cvm->bytecode);
    for (int i = 0; i < cvm->prog_argc; i++) free(cvm->prog_argv[i]);
    free(cvm->prog_argv);
    for (size_t i = 0; i < cvm->nhostfns; i++) free(cvm->hostfns[i].name);
    free(cvm->hostfns);
    free(cvm);
}

int cosmic_vm_load(CosmicVm *cvm, const void *bytecode, size_t len) {
    if (!cvm || !bytecode || len == 0) return COSMIC_ERR_INVALID_ARG;
    char *err = NULL;
    Vm *vm = vm_load((const unsigned char *)bytecode, len, &err);
    if (!vm) {
        cv_set_error(cvm, 0, err ? err : "invalid bytecode");
        free(err);
        return COSMIC_ERR_BAD_BYTECODE;
    }
    if (cvm->vm) vm_free(cvm->vm);
    cvm->vm = vm;
    free(cvm->bytecode);
    cvm->bytecode = (unsigned char *)xmalloc(len);
    memcpy(cvm->bytecode, bytecode, len);
    cvm->bytecode_len = len;
    cvm->exit_code = 0;
    cvm->stop_requested = 0;
    cvm->vm->stop_requested = 0;
    cvm->vm->stopped = 0;
    cv_clear_error(cvm);
    cv_apply_vm_settings(cvm);
    return COSMIC_OK;
}

int cosmic_vm_load_file(CosmicVm *cvm, const char *path) {
    if (!cvm || !path) return COSMIC_ERR_INVALID_ARG;
    size_t len = 0;
    char *data = read_file_text(path, &len);
    if (!data) {
        cv_set_error(cvm, 0, "cannot read file");
        return COSMIC_ERR_IO;
    }
    int rc = cosmic_vm_load(cvm, data, len);
    free(data);
    return rc;
}

int cosmic_vm_reset(CosmicVm *cvm) {
    if (!cvm) return COSMIC_ERR_INVALID_ARG;
    if (!cvm->bytecode) return COSMIC_ERR_NOT_LOADED;
    unsigned char *copy = (unsigned char *)xmalloc(cvm->bytecode_len);
    memcpy(copy, cvm->bytecode, cvm->bytecode_len);
    size_t len = cvm->bytecode_len;
    int rc = cosmic_vm_load(cvm, copy, len);
    free(copy);
    return rc;
}

int cosmic_vm_run(CosmicVm *cvm, int *exit_code) {
    if (!cvm) return COSMIC_ERR_INVALID_ARG;
    if (!cvm->vm) return COSMIC_ERR_NOT_LOADED;
    if (cvm->running) return COSMIC_ERR_BUSY;
    cvm->running = 1;
    cvm->stop_requested = 0;
    cvm->vm->stop_requested = 0;
    cvm->vm->stopped = 0;
    cv_clear_error(cvm);
    cv_apply_vm_settings(cvm);
    if (cvm->vm->strict && cvm->vm->tolerant) {
        cvm->running = 0;
        cv_set_error(cvm, 0, "strict and tolerant are mutually exclusive");
        return COSMIC_ERR_RUNTIME;
    }
    char *err = NULL;
    int ec = 0;
    int rc = vm_run(cvm->vm, &ec, &err);
    cvm->running = 0;
    if (cvm->vm->stopped || cvm->stop_requested) {
        free(err);
        cv_set_error(cvm, 0, "execution stopped");
        return COSMIC_ERR_STOPPED;
    }
    if (rc != 0) {
        if (err) {
            cv_set_error(cvm, 0, err);
            /* vm_run already prefixed "line N: ", keep the line number accessible */
            const char *p = strstr(err, "line ");
            if (p == err) cvm->error_line = atoi(p + 5);
        } else {
            cv_set_error(cvm, cvm->vm->error_line, cvm->vm->error_message);
        }
        free(err);
        return COSMIC_ERR_RUNTIME;
    }
    cvm->exit_code = ec;
    if (exit_code) *exit_code = ec;
    return COSMIC_OK;
}

int cosmic_vm_set_args(CosmicVm *cvm, int argc, const char *const *argv) {
    if (!cvm || argc < 0) return COSMIC_ERR_INVALID_ARG;
    for (int i = 0; i < cvm->prog_argc; i++) free(cvm->prog_argv[i]);
    free(cvm->prog_argv);
    cvm->prog_argc = 0;
    cvm->prog_argv = NULL;
    if (argc > 0) {
        cvm->prog_argv = (char **)xcalloc((size_t)argc, sizeof(char *));
        for (int i = 0; i < argc; i++)
            cvm->prog_argv[i] = xstrdup(argv && argv[i] ? argv[i] : "");
        cvm->prog_argc = argc;
    }
    cv_apply_vm_settings(cvm);
    return COSMIC_OK;
}

int cosmic_vm_request_stop(CosmicVm *cvm) {
    if (!cvm) return COSMIC_ERR_INVALID_ARG;
    cvm->stop_requested = 1;
    if (cvm->vm) cvm->vm->stop_requested = 1;
    return COSMIC_OK;
}

/* ---------- calling into .cos ---------- */

int cosmic_vm_has_function(const CosmicVm *cvm, const char *name) {
    if (!cvm || !cvm->vm || !name) return 0;
    return cv_find_func_vm(cvm->vm, name) >= 0;
}

int cosmic_vm_function_arity(const CosmicVm *cvm, const char *name) {
    if (!cvm || !cvm->vm || !name) return -1;
    int fi = cv_find_func_vm(cvm->vm, name);
    if (fi < 0) return -1;
    return (int)cvm->vm->funcs[fi].argc;
}

int cosmic_vm_call(CosmicVm *cvm, const char *name, const CosmicValue *const *args, size_t argc,
                   CosmicValue **result) {
    if (!cvm || !name) return COSMIC_ERR_INVALID_ARG;
    if (!cvm->vm) return COSMIC_ERR_NOT_LOADED;
    if (result) *result = NULL;
    int fi = cv_find_func_vm(cvm->vm, name);
    if (fi < 0) {
        cv_set_error(cvm, 0, "unknown function");
        return COSMIC_ERR_UNKNOWN_FUNCTION;
    }
    if ((size_t)cvm->vm->funcs[fi].argc != argc) {
        cv_set_error(cvm, 0, "wrong argument count");
        return COSMIC_ERR_INVALID_ARG;
    }
    cv_clear_error(cvm);
    cvm->stop_requested = 0;
    cvm->vm->stop_requested = 0;
    cvm->vm->stopped = 0;
    cv_apply_vm_settings(cvm);

    Value *vargs = argc ? (Value *)xcalloc(argc, sizeof(Value)) : NULL;
    for (size_t i = 0; i < argc; i++) {
        if (!args || !args[i] || cv_to_value(args[i], &vargs[i]) != 0) {
            free(vargs);
            cv_set_error(cvm, 0, "invalid argument");
            return COSMIC_ERR_INVALID_ARG;
        }
    }

    Vm *vm = cvm->vm;
    jmp_buf jb;
    jmp_buf *prev = vm->err_jmp;
    volatile int raised = 0;
    int found = 0;
    Value out = v_none();
    if (setjmp(jb) == 0) {
        vm->err_jmp = &jb;
        found = vm_call_function(vm, name, vargs, (int)argc, &out);
        vm->err_jmp = prev;
    } else {
        vm->err_jmp = prev;
        raised = 1;
    }
    free(vargs);
    if (vm->stopped) {
        cv_set_error(cvm, 0, "execution stopped");
        return COSMIC_ERR_STOPPED;
    }
    if (raised) {
        cv_set_error(cvm, vm->error_line, vm->error_message);
        return COSMIC_ERR_RUNTIME;
    }
    if (!found) {
        cv_set_error(cvm, 0, "unknown function");
        return COSMIC_ERR_UNKNOWN_FUNCTION;
    }
    if (result) *result = cv_from_value(&out);
    return COSMIC_OK;
}

/* ---------- globals ---------- */

int cosmic_vm_set_global(CosmicVm *cvm, const char *name, const CosmicValue *value) {
    if (!cvm || !cvm->vm || !name || !value) return COSMIC_ERR_INVALID_ARG;
    Value v;
    if (cv_to_value(value, &v) != 0) return COSMIC_ERR_INVALID_ARG;
    VarDef *existing = vm_find_var(cvm->vm->ctx, name);
    vm_set_var(cvm->vm->ctx, name, v, existing ? existing->encoding : NULL);
    return COSMIC_OK;
}

int cosmic_vm_get_global(CosmicVm *cvm, const char *name, CosmicValue **out) {
    if (!cvm || !cvm->vm || !name) return COSMIC_ERR_INVALID_ARG;
    if (out) *out = NULL;
    VarDef *v = vm_find_var(cvm->vm->ctx, name);
    if (!v || v->state != 1) {
        cv_set_error(cvm, 0, "variable is not available");
        return COSMIC_ERR_INVALID_ARG;
    }
    if (out) *out = cv_from_value(&v->value);
    return COSMIC_OK;
}

int cosmic_vm_has_global(const CosmicVm *cvm, const char *name) {
    if (!cvm || !cvm->vm || !name) return 0;
    VarDef *v = vm_find_var(cvm->vm->ctx, name);
    return v && v->state == 1;
}

/* ---------- host functions ---------- */

int cosmic_vm_register(CosmicVm *cvm, const char *name, CosmicHostFunction fn, void *userdata) {
    if (!cvm || !name || !*name || !fn) return COSMIC_ERR_INVALID_ARG;
    HostFn *existing = cv_find_hostfn(cvm, name);
    if (existing) {
        existing->fn = fn;
        existing->userdata = userdata;
        return COSMIC_OK;
    }
    if (cvm->nhostfns == cvm->hostfns_cap) {
        cvm->hostfns_cap = cvm->hostfns_cap ? cvm->hostfns_cap * 2 : 8;
        cvm->hostfns = (HostFn *)xrealloc(cvm->hostfns, cvm->hostfns_cap * sizeof(HostFn));
    }
    HostFn *hf = &cvm->hostfns[cvm->nhostfns++];
    hf->name = xstrdup(name);
    hf->fn = fn;
    hf->userdata = userdata;
    return COSMIC_OK;
}

int cosmic_vm_unregister(CosmicVm *cvm, const char *name) {
    if (!cvm || !name) return COSMIC_ERR_INVALID_ARG;
    for (size_t i = 0; i < cvm->nhostfns; i++) {
        if (str_ieq(cvm->hostfns[i].name, name)) {
            free(cvm->hostfns[i].name);
            cvm->hostfns[i] = cvm->hostfns[cvm->nhostfns - 1];
            cvm->nhostfns--;
            return COSMIC_OK;
        }
    }
    return COSMIC_ERR_UNKNOWN_FUNCTION;
}

int cosmic_vm_raise(CosmicVm *cvm, const char *message) {
    const char *msg = (message && *message) ? message : "host error";
    if (cvm && cvm->vm) {
        cv_set_error(cvm, 0, msg);
        if (cvm->vm->err_jmp) {
            vm_fail(cvm->vm, "%s", msg); /* longjmp back to vm_run / cosmic_vm_call */
        }
    }
    return COSMIC_ERR_RUNTIME;
}

/* ---------- hooks / options ---------- */

int cosmic_vm_set_hooks(CosmicVm *cvm, const CosmicHooks *hooks) {
    if (!cvm) return COSMIC_ERR_INVALID_ARG;
    if (hooks) cvm->hooks = *hooks;
    else memset(&cvm->hooks, 0, sizeof(cvm->hooks));
    cv_apply_vm_settings(cvm);
    return COSMIC_OK;
}

int cosmic_vm_set_option(CosmicVm *cvm, CosmicOption option, int64_t value) {
    if (!cvm) return COSMIC_ERR_INVALID_ARG;
    switch (option) {
        case COSMIC_OPT_ALLOW_EXTERNAL: cvm->allow_external = value ? 1 : 0; break;
        case COSMIC_OPT_NO_INPUT: cvm->no_input = value < 0 ? -1 : (value ? 1 : 0); break;
        case COSMIC_OPT_MAX_LOOP_ITERATIONS: cvm->max_loop = (long)value; break;
        case COSMIC_OPT_JIT: cvm->jit = value ? 1 : 0; break;
        case COSMIC_OPT_JIT_THRESHOLD:
            if (value < 1) return COSMIC_ERR_INVALID_ARG;
            cvm->jit_threshold = (int)value;
            break;
        case COSMIC_OPT_PRECISION:
            if (value < 1 || value > 17) return COSMIC_ERR_INVALID_ARG;
            cvm->precision = (int)value;
            break;
        case COSMIC_OPT_STRICT:
            if (value < -1 || value > 1) return COSMIC_ERR_INVALID_ARG;
            cvm->strict_override = (int)value;
            break;
        case COSMIC_OPT_TOLERANT:
            if (value < -1 || value > 1) return COSMIC_ERR_INVALID_ARG;
            cvm->tolerant_override = (int)value;
            break;
        case COSMIC_OPT_NO_WARNINGS:
            cvm->no_warnings = value ? 1 : 0;
            break;
        default: return COSMIC_ERR_UNSUPPORTED;
    }
    cv_apply_vm_settings(cvm);
    return COSMIC_OK;
}

int cosmic_vm_get_option(const CosmicVm *cvm, CosmicOption option, int64_t *value) {
    if (!cvm || !value) return COSMIC_ERR_INVALID_ARG;
    switch (option) {
        case COSMIC_OPT_ALLOW_EXTERNAL: *value = cvm->allow_external; break;
        case COSMIC_OPT_NO_INPUT:
            *value = cvm->no_input < 0 ? (cvm->hooks.read_line ? 0 : 1) : cvm->no_input;
            break;
        case COSMIC_OPT_MAX_LOOP_ITERATIONS: *value = cvm->max_loop; break;
        case COSMIC_OPT_JIT: *value = cvm->jit; break;
        case COSMIC_OPT_JIT_THRESHOLD: *value = cvm->jit_threshold; break;
        case COSMIC_OPT_PRECISION: *value = cvm->precision ? cvm->precision : (cvm->vm ? cvm->vm->precision : 15); break;
        case COSMIC_OPT_STRICT: *value = cvm->strict_override >= 0 ? cvm->strict_override : (cvm->vm ? cvm->vm->strict : 0); break;
        case COSMIC_OPT_TOLERANT: *value = cvm->tolerant_override >= 0 ? cvm->tolerant_override : (cvm->vm ? cvm->vm->tolerant : 0); break;
        case COSMIC_OPT_NO_WARNINGS: *value = cvm->no_warnings; break;
        default: return COSMIC_ERR_UNSUPPORTED;
    }
    return COSMIC_OK;
}

/* ---------- diagnostics ---------- */

const char *cosmic_vm_last_error(const CosmicVm *cvm) {
    if (!cvm || cvm->error[0] == 0) return NULL;
    return cvm->error;
}

int cosmic_vm_last_error_line(const CosmicVm *cvm) { return cvm ? cvm->error_line : 0; }

int cosmic_vm_exit_code(const CosmicVm *cvm) { return cvm ? cvm->exit_code : 0; }

/* ---------- value construction ---------- */

CosmicValue *cosmic_value_none(void) { return cv_new(COSMIC_NONE); }

CosmicValue *cosmic_value_int(int64_t value) {
    CosmicValue *v = cv_new(COSMIC_INT);
    v->u.i = value;
    return v;
}

CosmicValue *cosmic_value_float(double value) {
    CosmicValue *v = cv_new(COSMIC_FLOAT);
    v->u.f = value;
    return v;
}

CosmicValue *cosmic_value_bool(int value) { return cosmic_value_int(value ? 1 : 0); }

CosmicValue *cosmic_value_text_len(const char *utf8, size_t len) {
    CosmicValue *v = cv_new(COSMIC_TEXT);
    v->u.text.ptr = (char *)xmalloc(len + 1);
    if (len && utf8) memcpy(v->u.text.ptr, utf8, len);
    v->u.text.ptr[len] = 0;
    v->u.text.len = len;
    return v;
}

CosmicValue *cosmic_value_text(const char *utf8) {
    return cosmic_value_text_len(utf8 ? utf8 : "", utf8 ? strlen(utf8) : 0);
}

CosmicValue *cosmic_value_complex(double re, double im) {
    CosmicValue *v = cv_new(COSMIC_COMPLEX);
    v->u.c.re = re;
    v->u.c.im = im;
    return v;
}

CosmicValue *cosmic_value_bigint(const char *decimal) {
    CosmicValue *v = cv_new(COSMIC_BIGINT);
    const char *s = decimal ? decimal : "0";
    v->u.text.len = strlen(s);
    v->u.text.ptr = (char *)xmalloc(v->u.text.len + 1);
    memcpy(v->u.text.ptr, s, v->u.text.len + 1);
    return v;
}

CosmicValue *cosmic_value_bytes(const void *data, size_t len) {
    CosmicValue *v = cv_new(COSMIC_BYTES);
    v->u.bytes.data = (unsigned char *)xcalloc(len ? len : 1, 1);
    if (len && data) memcpy(v->u.bytes.data, data, len);
    v->u.bytes.len = len;
    return v;
}

CosmicValue *cosmic_value_array(const double *data, size_t len) {
    CosmicValue *v = cv_new(COSMIC_ARRAY);
    v->u.arr.len = len;
    v->u.arr.rows = 0;
    v->u.arr.cols = 0;
    v->u.arr.is_matrix = 0;
    v->u.arr.data = (double *)xcalloc(len ? len : 1, sizeof(double));
    if (len && data) memcpy(v->u.arr.data, data, len * sizeof(double));
    return v;
}

CosmicValue *cosmic_value_matrix(const double *data, size_t rows, size_t cols) {
    if (rows == 0 || cols == 0) return NULL;
    CosmicValue *v = cv_new(COSMIC_ARRAY);
    v->u.arr.rows = rows;
    v->u.arr.cols = cols;
    v->u.arr.len = rows * cols;
    v->u.arr.is_matrix = 1;
    v->u.arr.data = (double *)xcalloc(v->u.arr.len, sizeof(double));
    if (data) memcpy(v->u.arr.data, data, v->u.arr.len * sizeof(double));
    return v;
}

CosmicValue *cosmic_value_record(size_t field_count) {
    CosmicValue *v = cv_new(COSMIC_RECORD);
    v->u.rec.count = field_count;
    v->u.rec.fields = field_count ? (CosmicValue **)xcalloc(field_count, sizeof(CosmicValue *)) : NULL;
    for (size_t i = 0; i < field_count; i++) v->u.rec.fields[i] = cosmic_value_none();
    return v;
}

int cosmic_value_record_set(CosmicValue *record, size_t index, const CosmicValue *value) {
    if (!record || record->tag != COSMIC_RECORD || index >= record->u.rec.count) return COSMIC_ERR_INVALID_ARG;
    CosmicValue *copy = value ? cosmic_value_copy(value) : cosmic_value_none();
    cosmic_value_free(record->u.rec.fields[index]);
    record->u.rec.fields[index] = copy;
    return COSMIC_OK;
}

CosmicValue *cosmic_value_record_get(const CosmicValue *record, size_t index) {
    if (!record || record->tag != COSMIC_RECORD || index >= record->u.rec.count) return NULL;
    return cosmic_value_copy(record->u.rec.fields[index]);
}

CosmicValue *cosmic_value_copy(const CosmicValue *src) {
    if (!src) return NULL;
    switch (src->tag) {
        case COSMIC_NONE: return cosmic_value_none();
        case COSMIC_INT: return cosmic_value_int(src->u.i);
        case COSMIC_FLOAT: return cosmic_value_float(src->u.f);
        case COSMIC_TEXT: return cosmic_value_text_len(src->u.text.ptr, src->u.text.len);
        case COSMIC_COMPLEX: return cosmic_value_complex(src->u.c.re, src->u.c.im);
        case COSMIC_BIGINT: return cosmic_value_bigint(src->u.text.ptr);
        case COSMIC_BYTES: return cosmic_value_bytes(src->u.bytes.data, src->u.bytes.len);
        case COSMIC_ARRAY: {
            CosmicValue *v = cv_new(COSMIC_ARRAY);
            v->u.arr.len = src->u.arr.len;
            v->u.arr.rows = src->u.arr.rows;
            v->u.arr.cols = src->u.arr.cols;
            v->u.arr.is_matrix = src->u.arr.is_matrix;
            v->u.arr.data = (double *)xcalloc(v->u.arr.len ? v->u.arr.len : 1, sizeof(double));
            if (v->u.arr.len && src->u.arr.data) memcpy(v->u.arr.data, src->u.arr.data, v->u.arr.len * sizeof(double));
            return v;
        }
        case COSMIC_RECORD: {
            CosmicValue *v = cosmic_value_record(src->u.rec.count);
            for (size_t i = 0; i < src->u.rec.count; i++) {
                cosmic_value_free(v->u.rec.fields[i]);
                v->u.rec.fields[i] = cosmic_value_copy(src->u.rec.fields[i]);
            }
            return v;
        }
    }
    return cv_new(COSMIC_NONE);
}

void cosmic_value_free(CosmicValue *v) {
    if (!v) return;
    switch (v->tag) {
        case COSMIC_TEXT:
        case COSMIC_BIGINT: free(v->u.text.ptr); break;
        case COSMIC_BYTES: free(v->u.bytes.data); break;
        case COSMIC_ARRAY: free(v->u.arr.data); break;
        case COSMIC_RECORD:
            for (size_t i = 0; i < v->u.rec.count; i++) cosmic_value_free(v->u.rec.fields[i]);
            free(v->u.rec.fields);
            break;
        default: break;
    }
    free(v);
}

/* ---------- value inspection ---------- */

CosmicTag cosmic_value_tag(const CosmicValue *v) { return v ? v->tag : COSMIC_NONE; }

int64_t cosmic_value_as_int(const CosmicValue *v, int *ok) {
    int local_ok = 0;
    int64_t out = 0;
    if (v) {
        if (v->tag == COSMIC_INT) { out = v->u.i; local_ok = 1; }
        else if (v->tag == COSMIC_FLOAT) { out = (int64_t)v->u.f; local_ok = 1; }
        else if (v->tag == COSMIC_BIGINT) {
            BigInt *b = bi_from_text(v->u.text.ptr);
            if (b) {
                double d = bi_to_double(b);
                out = (int64_t)d;
                local_ok = 1;
            }
        }
    }
    if (ok) *ok = local_ok;
    return out;
}

double cosmic_value_as_double(const CosmicValue *v, int *ok) {
    int local_ok = 0;
    double out = 0;
    if (v) {
        if (v->tag == COSMIC_INT) { out = (double)v->u.i; local_ok = 1; }
        else if (v->tag == COSMIC_FLOAT) { out = v->u.f; local_ok = 1; }
        else if (v->tag == COSMIC_BIGINT) {
            BigInt *b = bi_from_text(v->u.text.ptr);
            if (b) { out = bi_to_double(b); local_ok = 1; }
        }
    }
    if (ok) *ok = local_ok;
    return out;
}

int cosmic_value_as_complex(const CosmicValue *v, double *re, double *im, int *ok) {
    int local_ok = 0;
    if (v && v->tag == COSMIC_COMPLEX) {
        if (re) *re = v->u.c.re;
        if (im) *im = v->u.c.im;
        local_ok = 1;
    }
    if (ok) *ok = local_ok;
    return local_ok;
}

const char *cosmic_value_as_text(const CosmicValue *v) {
    if (!v) return NULL;
    if (v->tag == COSMIC_TEXT || v->tag == COSMIC_BIGINT) return v->u.text.ptr;
    return NULL;
}

int cosmic_value_as_bool(const CosmicValue *v) {
    if (!v) return 0;
    switch (v->tag) {
        case COSMIC_INT: return v->u.i != 0;
        case COSMIC_FLOAT: return v->u.f != 0.0;
        case COSMIC_TEXT: return v->u.text.len > 0;
        case COSMIC_COMPLEX: return v->u.c.re != 0.0 || v->u.c.im != 0.0;
        case COSMIC_ARRAY: return v->u.arr.len > 0;
        case COSMIC_RECORD: return v->u.rec.count > 0;
        case COSMIC_BYTES: return v->u.bytes.len > 0;
        default: return 0;
    }
}

size_t cosmic_value_count(const CosmicValue *v) {
    if (!v) return 0;
    switch (v->tag) {
        case COSMIC_ARRAY: return v->u.arr.len;
        case COSMIC_RECORD: return v->u.rec.count;
        case COSMIC_BYTES: return v->u.bytes.len;
        case COSMIC_TEXT:
        case COSMIC_BIGINT: return v->u.text.len;
        default: return 0;
    }
}

double cosmic_value_array_at(const CosmicValue *v, size_t index, int *ok) {
    int local_ok = 0;
    double out = 0;
    if (v && (v->tag == COSMIC_ARRAY) && index < v->u.arr.len && v->u.arr.data) {
        out = v->u.arr.data[index];
        local_ok = 1;
    }
    if (ok) *ok = local_ok;
    return out;
}

int cosmic_value_is_matrix(const CosmicValue *v, size_t *rows, size_t *cols) {
    if (!v || v->tag != COSMIC_ARRAY || !v->u.arr.is_matrix) {
        if (rows) *rows = 0;
        if (cols) *cols = 0;
        return 0;
    }
    if (rows) *rows = v->u.arr.rows;
    if (cols) *cols = v->u.arr.cols;
    return 1;
}

const unsigned char *cosmic_value_bytes_data(const CosmicValue *v, size_t *len) {
    if (!v || v->tag != COSMIC_BYTES) {
        if (len) *len = 0;
        return NULL;
    }
    if (len) *len = v->u.bytes.len;
    return v->u.bytes.data;
}

char *cosmic_value_to_string(const CosmicValue *v) {
    if (!v) return NULL;
    if (v->tag == COSMIC_TEXT) {
        char *out = (char *)xmalloc(v->u.text.len + 1);
        memcpy(out, v->u.text.ptr, v->u.text.len + 1);
        return out;
    }
    Value tmp;
    if (cv_to_value(v, &tmp) != 0) return NULL;
    return v_to_string(&tmp, 15);
}
