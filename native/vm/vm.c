#include "vm.h"
#include "typeinfo.h"
#include "feedback.h"
#include "jit.h"
#include "funcjit.h"
#include "boot.h"
#include "cpu.h"
#include "crypto.h"
#include "audio.h"
#include "cbc.h"
#include <errno.h>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
#define sleep_ms(ms) Sleep((DWORD)(ms))
#else
#include <unistd.h>
#include <sys/wait.h>
#define sleep_ms(ms) usleep((useconds_t)((ms) * 1000))
#endif

/* v13: `kill x -force` wipes the variable's backing storage before releasing it.
 * Values are reference-counted-free (shared), so aliases of the same object are
 * wiped as well — pass secrets by value or avoid aliasing before killing. */
static void vm_wipe_value(Value v) {
    switch (v.tag) {
        case V_TEXT:
            if (v.u.s) cosmic_secure_zero(v.u.s, strlen(v.u.s));
            break;
        case V_BYTES:
            if (v.u.bytes) {
                size_t n = v.u.bytes->cap > v.u.bytes->len ? v.u.bytes->cap : v.u.bytes->len;
                cosmic_secure_zero(v.u.bytes->data, n);
            }
            break;
        case V_ARRAY:
            if (v.u.arr && v.u.arr->data) cosmic_secure_zero(v.u.arr->data, v.u.arr->len * sizeof(double));
            break;
        case V_RECORD:
            if (v.u.rec && v.u.rec->fields) {
                for (int i = 0; i < v.u.rec->nfields; i++) vm_wipe_value(v.u.rec->fields[i]);
            }
            break;
        default:
            break;
    }
}

/* ============================================================
 * VM failure (longjmp to the trap handler)
 * ============================================================ */
void vm_fail(Vm *vm, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(vm->error_message, sizeof(vm->error_message), fmt, ap);
    va_end(ap);
    /* find the source line for the current pc */
    int line = 0;
    for (int i = 0; i < vm->nlines; i++) {
        if (vm->lines[i].pc <= (uint32_t)vm->pc) line = (int)vm->lines[i].line;
    }
    vm->error_line = line;
    vm->error_flag = 1;
    vm->bi_jmp = NULL;
    if (vm->err_jmp) longjmp(*vm->err_jmp, 1);
    fprintf(stderr, "line %d: %s\n", line, vm->error_message);
    exit(1);
}

static void vm_strict_check_value(Vm *vm, Value v, const char *msg) {
    if (vm->strict && v.tag == V_NONE) vm_fail(vm, "strict mode: %s", msg);
}

/* ============================================================
 * v21: PHP-style tolerant warnings
 * ============================================================ */
void vm_set_tolerant(Vm *vm, int on) { if (vm) vm->tolerant = on ? 1 : 0; }
int vm_is_tolerant(const Vm *vm) { return vm ? vm->tolerant : 0; }
void vm_set_no_warnings(Vm *vm, int on) { if (vm) vm->no_warnings = on ? 1 : 0; }

static int vm_current_line(const Vm *vm) {
    int line = 0;
    for (int i = 0; i < vm->nlines; i++) {
        if (vm->lines[i].pc <= (uint32_t)vm->pc) line = (int)vm->lines[i].line;
    }
    return line;
}

void vm_warn(Vm *vm, const char *fmt, ...) {
    if (!vm || !vm->tolerant) return;
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    int line = vm_current_line(vm);
    if (!vm->no_warnings) {
        FILE *out = vm->errout ? vm->errout : stderr;
        if (line > 0) fprintf(out, "line %d: warning: %s\n", line, msg);
        else fprintf(out, "warning: %s\n", msg);
    }
    if (vm->host.warning) vm->host.warning(vm->host.userdata, line, msg);
    if (vm->nwarnings < 1024) {
        if (vm->nwarnings == vm->warnings_cap) {
            int nc = vm->warnings_cap ? vm->warnings_cap * 2 : 16;
            if (nc > 1024) nc = 1024;
            vm->warnings = (VmWarning *)xrealloc(vm->warnings, (size_t)nc * sizeof(VmWarning));
            vm->warnings_cap = nc;
        }
        vm->warnings[vm->nwarnings].line = line;
        vm->warnings[vm->nwarnings].message = xstrdup(msg);
        vm->nwarnings++;
    } else {
        vm->warnings_dropped++;
    }
}

int vm_fail_or_warn(Vm *vm, const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (vm->tolerant) {
        vm_warn(vm, "%s", msg);
        if (vm->bi_jmp) longjmp(*vm->bi_jmp, 1);
        return 1;
    }
    vm_fail(vm, "%s", msg);
    return 0;
}

Value vm_builtin_call(Vm *vm, BuiltinFn fn, Value *args, int argc) {
    if (!vm || !fn) return v_none();
    GcHeap *prev = gc_set_current_heap((GcHeap *)vm->gc);
    if (!vm->tolerant) {
        Value r = fn(vm, args, argc);
        gc_set_current_heap(prev);
        return r;
    }
    jmp_buf jb;
    jmp_buf *saved = vm->bi_jmp;
    vm->bi_jmp = &jb;
    if (setjmp(jb) == 0) {
        Value r = fn(vm, args, argc);
        vm->bi_jmp = saved;
        gc_set_current_heap(prev);
        return r;
    }
    vm->bi_jmp = saved;
    gc_set_current_heap(prev);
    return v_none();
}

void vm_set_strict(Vm *vm, int on) { if (vm) vm->strict = on ? 1 : 0; }
int vm_is_strict(const Vm *vm) { return vm ? vm->strict : 0; }
void vm_set_cpu_tier(Vm *vm, int tier) {
    if (!vm) return;
    if (tier <= 0) { vm->cpu_tier = cosmic_cpu_host_tier(); return; }
    int host = cosmic_cpu_host_tier();
    if (tier > host) tier = host;
    vm->cpu_tier = tier;
}
int vm_get_cpu_tier(const Vm *vm) { return vm ? vm->cpu_tier : 0; }
void vm_request_stop(Vm *vm) { if (vm) vm->stop_requested = 1; }
int vm_was_stopped(const Vm *vm) { return vm ? vm->stopped : 0; }

void vm_gc_pin(Vm *vm, const char *name) {
    if (!vm || !name) return;
    for (int i = 0; i < vm->ngc_pins; i++) {
        if (strcmp(vm->gc_pins[i].name, name) == 0) {
            vm->gc_pins[i].count++;
            return;
        }
    }
    if (vm->ngc_pins == vm->gc_pins_cap) {
        vm->gc_pins_cap = vm->gc_pins_cap ? vm->gc_pins_cap * 2 : 8;
        vm->gc_pins = xrealloc(vm->gc_pins, (size_t)vm->gc_pins_cap * sizeof(vm->gc_pins[0]));
    }
    vm->gc_pins[vm->ngc_pins].name = xstrdup(name);
    vm->gc_pins[vm->ngc_pins].count = 1;
    vm->ngc_pins++;
}

void vm_gc_unpin(Vm *vm, const char *name) {
    if (!vm || !name) return;
    for (int i = 0; i < vm->ngc_pins; i++) {
        if (strcmp(vm->gc_pins[i].name, name) == 0) {
            if (--vm->gc_pins[i].count <= 0) {
                free(vm->gc_pins[i].name);
                vm->gc_pins[i] = vm->gc_pins[--vm->ngc_pins];
            }
            return;
        }
    }
}

void vm_gc_world(Vm *vm, int op) {
    if (!vm) return;
    if (op == 0) vm->world_depth++;
    else if (op == 2) { if (vm->world_depth > 0) vm->world_depth--; }
    else if (op == 1) vm_gc_collect(vm); /* v23.4: The_world(force) really collects */
}

int vm_gc_pinned_total(const Vm *vm) {
    if (!vm) return 0;
    int n = 0;
    for (int i = 0; i < vm->ngc_pins; i++) n += vm->gc_pins[i].count;
    return n;
}

/* ============================================================
 * Stack helpers
 * ============================================================ */
void vm_push(Vm *vm, Value v) {
    if (vm->sp == vm->stack_cap) {
        vm->stack_cap = vm->stack_cap ? vm->stack_cap * 2 : 256;
        vm->stack = xrealloc(vm->stack, (size_t)vm->stack_cap * sizeof(Value));
    }
    vm->stack[vm->sp++] = v;
}
Value *vm_pop(Vm *vm) {
    if (vm->sp <= 0) vm_fail(vm, "stack underflow");
    return &vm->stack[--vm->sp];
}
Value vm_peek(Vm *vm) {
    if (vm->sp <= 0) vm_fail(vm, "stack underflow");
    return vm->stack[vm->sp - 1];
}
void vm_set_last(Vm *vm, int status, Value value, int has) {
    vm->last_status = status;
    vm->last_value = value;
    vm->last_has = has;
}

/* ============================================================
 * Context / variables
 * ============================================================ */
static uint64_t var_hash_name(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ULL; }
    return h;
}
static void ctx_var_rebuild(Ctx *ctx, int cap) {
    int *tab = (int *)xcalloc((size_t)(cap > 0 ? cap : 1), sizeof(int));
    unsigned mask = (unsigned)cap - 1u;
    for (int i = 0; i < ctx->nvars; i++) {
        unsigned h = (unsigned)var_hash_name(ctx->vars[i].name) & mask;
        while (tab[h] != 0) h = (h + 1u) & mask;
        tab[h] = i + 1;
    }
    free(ctx->var_index);
    ctx->var_index = tab;
    ctx->var_index_cap = cap;
}
static void ctx_var_index_add(Ctx *ctx) {
    if (!ctx->var_index || ctx->var_index_cap <= 0 || ctx->nvars * 10 >= ctx->var_index_cap * 7) {
        int nc = ctx->var_index_cap > 0 ? ctx->var_index_cap * 2 : 64;
        ctx_var_rebuild(ctx, nc);
        return;
    }
    unsigned mask = (unsigned)ctx->var_index_cap - 1u;
    unsigned h = (unsigned)var_hash_name(ctx->vars[ctx->nvars - 1].name) & mask;
    while (ctx->var_index[h] != 0) h = (h + 1u) & mask;
    ctx->var_index[h] = ctx->nvars;
}
VarDef *vm_find_var(Ctx *ctx, const char *name) {
    if (!ctx) return NULL;
    if (ctx->var_index && ctx->var_index_cap > 0) {
        unsigned mask = (unsigned)ctx->var_index_cap - 1u;
        unsigned h = (unsigned)var_hash_name(name) & mask;
        for (int probes = 0; probes < ctx->var_index_cap; probes++) {
            int e = ctx->var_index[h];
            if (e == 0) return NULL;
            if (e <= ctx->nvars) {
                VarDef *v = &ctx->vars[e - 1];
                if (strcmp(v->name, name) == 0) return v;
            }
            h = (h + 1u) & mask;
        }
        return NULL;
    }
    for (int i = 0; i < ctx->nvars; i++) {
        if (strcmp(ctx->vars[i].name, name) == 0) return &ctx->vars[i];
    }
    return NULL;
}
VarDef *vm_set_var(Ctx *ctx, const char *name, Value value, const char *encoding) {
    VarDef *v = vm_find_var(ctx, name);
    if (v) {
        v->value = value;
        v->state = 1;
        if (encoding) { free(v->encoding); v->encoding = xstrdup(encoding); }
        return v;
    }
    if (ctx->nvars == ctx->cap) {
        ctx->cap = ctx->cap ? ctx->cap * 2 : 32;
        ctx->vars = xrealloc(ctx->vars, (size_t)ctx->cap * sizeof(VarDef));
    }
    VarDef *nv = &ctx->vars[ctx->nvars++];
    memset(nv, 0, sizeof(*nv));
    nv->name = xstrdup(name);
    nv->value = value;
    nv->state = 1;
    nv->encoding = encoding ? xstrdup(encoding) : NULL;
    ctx_var_index_add(ctx);
    return nv;
}
TapeDef *vm_find_tape(Ctx *ctx, const char *name) {
    if (!ctx) return NULL;
    for (int i = 0; i < ctx->ntapes; i++) if (strcmp(ctx->tapes[i].name, name) == 0) return &ctx->tapes[i];
    return NULL;
}
static Ctx *ctx_new(void) { return xcalloc(1, sizeof(Ctx)); }
static Ctx *ctx_clone(Ctx *src) {
    Ctx *c = ctx_new();
    if (!src) return c;
    for (int i = 0; i < src->nvars; i++) {
        VarDef *v = &src->vars[i];
        vm_set_var(c, v->name, v->value, v->encoding);
        VarDef *nv = &c->vars[c->nvars - 1];
        nv->state = v->state;
    }
    for (int i = 0; i < src->ntapes; i++) {
        if (c->ntapes == c->tapes_cap) { c->tapes_cap = c->tapes_cap ? c->tapes_cap * 2 : 8; c->tapes = xrealloc(c->tapes, (size_t)c->tapes_cap * sizeof(TapeDef)); }
        TapeDef *t = &c->tapes[c->ntapes++];
        t->name = xstrdup(src->tapes[i].name);
        /* clone tape cells */
        TapeCell *sc = src->tapes[i].cur;
        /* find root */
        TapeCell *root_src = sc; while (root_src->left) root_src = root_src->left;
        TapeCell *root_new = xcalloc(1, sizeof(TapeCell));
        root_new->symbol = root_src->symbol;
        TapeCell *prev = root_new;
        TapeCell *cell_src = root_src;
        TapeCell *cur_new = NULL;
        if (sc == root_src) cur_new = root_new;
        while (cell_src->right) {
            cell_src = cell_src->right;
            TapeCell *n = xcalloc(1, sizeof(TapeCell));
            n->symbol = cell_src->symbol;
            n->left = prev;
            prev->right = n;
            prev = n;
            if (cell_src == sc) cur_new = n;
        }
        if (!cur_new) cur_new = root_new;
        t->cur = cur_new;
    }
    return c;
}

/* ============================================================
 * Builtin access helpers (used by builtins.c)
 * ============================================================ */
static void need_number(Vm *vm, const Value *v, double *out, const char *who) {
    int ok = 1;
    double d = 0;
    if (v->tag == V_INT) d = (double)v->u.i;
    else if (v->tag == V_FLOAT) d = v->u.f;
    else if (v->tag == V_BIGINT) d = bi_to_double(v->u.big);
    else if (v->tag == V_TEXT) {
        char *end = NULL;
        d = strtod(v->u.s, &end);
        if (end == v->u.s || *end) ok = 0;
    } else ok = 0;
    if (!ok) {
        if (vm_fail_or_warn(vm, "%s expects numeric arguments", who)) { *out = 0; return; }
    }
    *out = d;
}

/* ============================================================
 * Number coercion helpers for operations
 * ============================================================ */
static int is_int_tag(VTag t) { return t == V_INT || t == V_BIGINT; }

static Value coerce_number(Vm *vm, Value v) {
    if (v.tag == V_INT || v.tag == V_FLOAT || v.tag == V_BIGINT || v.tag == V_COMPLEX) return v;
    if (v.tag == V_TEXT) {
        const char *s = v.u.s;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) {
            if (vm_fail_or_warn(vm, "invalid math expression: variable is empty")) return v_int(0);
        }
        /* try integer */
        char *end = NULL;
        errno = 0;
        long long iv = strtoll(s, &end, 10);
        if (end && *end == 0 && end != s && errno != ERANGE) return v_int((int64_t)iv);
        if (end && *end == 0 && end != s && errno == ERANGE) return v_bigint(bi_from_text(s));
        double dv = strtod(s, &end);
        if (end && *end == 0 && end != s) return v_float(dv);
        if (vm_fail_or_warn(vm, "invalid math expression: cannot use text '%s' as a number", v.u.s))
            return v_int(0);
    }
    if (v.tag == V_NONE) {
        if (vm->tolerant) return v_int(0);
        vm_fail(vm, "invalid math expression: value is not available");
    }
    if (v.tag == V_ARRAY) {
        if (vm_fail_or_warn(vm, "array values must be passed to an array function")) return v_int(0);
    }
    if (vm_fail_or_warn(vm, "invalid math expression: unsupported value type")) return v_int(0);
    return v_none();
}

static int64_t want_int(Vm *vm, Value v) {
    v = coerce_number(vm, v);
    if (v.tag == V_INT) return v.u.i;
    if (v.tag == V_FLOAT) {
        if (!isfinite(v.u.f) || v.u.f < -9.2233720368547758e18 || v.u.f >= 9.2233720368547758e18) {
            if (vm_fail_or_warn(vm, "invalid math expression: integer out of range")) return 0;
        }
        if (v.u.f != floor(v.u.f)) {
            if (vm_fail_or_warn(vm, "invalid math expression: integer required")) return (int64_t)v.u.f;
        }
        return (int64_t)v.u.f;
    }
    if (v.tag == V_BIGINT) {
        int64_t r = 0;
        if (!bi_fits_i64(v.u.big, &r)) {
            if (vm_fail_or_warn(vm, "invalid math expression: integer out of range")) return 0;
        }
        return r;
    }
    if (vm_fail_or_warn(vm, "invalid math expression: integer required")) return 0;
    return 0;
}

static BigInt *want_big(Vm *vm, Value v) {
    v = coerce_number(vm, v);
    if (v.tag == V_BIGINT) return v.u.big;
    if (v.tag == V_INT) return bi_from_i64(v.u.i);
    if (v.tag == V_FLOAT && v.u.f == floor(v.u.f)) return bi_from_i64((int64_t)v.u.f);
    if (vm_fail_or_warn(vm, "bigint mode requires integer-only expressions")) return bi_from_i64(0);
    return NULL;
}

static double want_double(Vm *vm, Value v) {
    v = coerce_number(vm, v);
    if (v.tag == V_INT) return (double)v.u.i;
    if (v.tag == V_FLOAT) return v.u.f;
    if (v.tag == V_BIGINT) return bi_to_double(v.u.big);
    if (v.tag == V_COMPLEX) return v.u.c.re;
    if (vm_fail_or_warn(vm, "invalid math expression: number required")) return 0;
    return 0;
}

static int is_complex_mode(Vm *vm) { return vm->math_mode == MATH_COMPLEX; }

static Value to_complex_value(Value v) {
    if (v.tag == V_COMPLEX) return v;
    if (v.tag == V_INT) return v_complex((double)v.u.i, 0);
    if (v.tag == V_FLOAT) return v_complex(v.u.f, 0);
    if (v.tag == V_BIGINT) return v_complex(bi_to_double(v.u.big), 0);
    return v_complex(0, 0);
}

/* ============================================================
 * Binary ops
 * ============================================================ */
static Value op_binary_core(Vm *vm, int op, Value a, Value b);

/* uint32 mode: every integer arithmetic/bitwise result is wrapped at 32 bits,
 * matching the interpreter (it masks after each binary operator). */
static Value op_binary(Vm *vm, int op, Value a, Value b) {
    Value r = op_binary_core(vm, op, a, b);
    if (vm->math_mode == MATH_UINT32 && r.tag == V_INT &&
        (op != OP_EQ && op != OP_NE && op != OP_LT && op != OP_LE && op != OP_GT && op != OP_GE))
        r = v_int((int64_t)((uint64_t)r.u.i & 0xFFFFFFFFULL));
    return r;
}

static Value pyint_value(BigInt *b) {
    int64_t i = 0;
    if (bi_fits_i64(b, &i)) return v_int(i);
    return v_bigint(b);
}

static Value op_binary_core(Vm *vm, int op, Value a, Value b) {
    int bitwise = (op == OP_BITAND || op == OP_BITOR || op == OP_BITXOR || op == OP_SHL || op == OP_SHR);
    if (bitwise && !(vm->math_mode == MATH_INT32 || vm->math_mode == MATH_INT64 ||
                     vm->math_mode == MATH_UINT32 || vm->math_mode == MATH_BIGINT ||
                     vm->math_mode == MATH_PYINT)) {
        if (vm_fail_or_warn(vm, "bitwise operators require an integer math mode")) return v_int(0);
    }

    if (op == OP_EQ || op == OP_NE || op == OP_LT || op == OP_LE || op == OP_GT || op == OP_GE) {
        /* v17: comparisons are exact for int/int and double for mixed operands in
         * every math mode; float32 mode already rounded its V_FLOAT values. */
        int ok = 1;
        if (op == OP_EQ) return v_int(v_equal(&a, &b, vm->precision) ? 1 : 0);
        if (op == OP_NE) return v_int(v_equal(&a, &b, vm->precision) ? 0 : 1);
        int c = v_compare(&a, &b, &ok);
        if (!ok) {
            /* try numeric coercion */
            a = coerce_number(vm, a);
            b = coerce_number(vm, b);
            c = v_compare(&a, &b, &ok);
        }
        if (!ok) {
            if (vm_fail_or_warn(vm, "invalid math expression: values are not comparable")) return v_int(0);
        }
        switch (op) {
            case OP_LT: return v_int(c < 0 ? 1 : 0);
            case OP_LE: return v_int(c <= 0 ? 1 : 0);
            case OP_GT: return v_int(c > 0 ? 1 : 0);
            default: return v_int(c >= 0 ? 1 : 0);
        }
    }

    a = coerce_number(vm, a);
    b = coerce_number(vm, b);

    if (op == OP_NEG) {
        if (a.tag == V_COMPLEX) return v_complex(-a.u.c.re, -a.u.c.im);
        if (a.tag == V_INT) {
            if (a.u.i == INT64_MIN) return v_bigint(bi_from_text("9223372036854775808"));
            return v_int(-a.u.i);
        }
        if (a.tag == V_BIGINT) return v_bigint(bi_sub(bi_from_i64(0), a.u.big));
        return v_float(-want_double(vm, a));
    }

    if (a.tag == V_COMPLEX || b.tag == V_COMPLEX) {
        if (op == OP_EQ || op == OP_NE) { /* handled above */ }
        Value ca = to_complex_value(coerce_number(vm, a));
        Value cb = to_complex_value(coerce_number(vm, b));
        double ar = ca.u.c.re, ai = ca.u.c.im, br = cb.u.c.re, bi = cb.u.c.im;
        switch (op) {
            case OP_ADD: return v_complex(ar + br, ai + bi);
            case OP_SUB: return v_complex(ar - br, ai - bi);
            case OP_MUL: return v_complex(ar * br - ai * bi, ar * bi + ai * br);
            case OP_DIV: {
                double den = br * br + bi * bi;
                if (den == 0) {
                    if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                }
                return v_complex((ar * br + ai * bi) / den, (ai * br - ar * bi) / den);
            }
            case OP_POW: {
                double lr = log(sqrt(ar * ar + ai * ai)), li = atan2(ai, ar);
                double mr = pow(sqrt(ar * ar + ai * ai), br) * exp(-li * bi);
                double ang = li * br + lr * bi;
                return v_complex(mr * cos(ang), mr * sin(ang));
            }
            case OP_NEG: return v_complex(-ar, -ai);
            default:
                if (vm_fail_or_warn(vm, "invalid math expression: operator not supported for complex values")) return v_none();
        }
    }

    if (op == OP_ADD || op == OP_SUB || op == OP_MUL || op == OP_IDIV || op == OP_MOD || op == OP_POW) {
        int both_int = is_int_tag(a.tag) && is_int_tag(b.tag);
        int pyint = vm->math_mode == MATH_PYINT;
        int want_big = vm->math_mode == MATH_BIGINT || a.tag == V_BIGINT || b.tag == V_BIGINT;
        if (both_int && want_big) {
            BigInt *x = want_big ? (a.tag == V_BIGINT ? a.u.big : bi_from_i64(a.u.i)) : NULL;
            BigInt *y = b.tag == V_BIGINT ? b.u.big : bi_from_i64(b.u.i);
            switch (op) {
                case OP_ADD: { BigInt *r = bi_add(x, y); return pyint ? pyint_value(r) : v_bigint(r); }
                case OP_SUB: { BigInt *r = bi_sub(x, y); return pyint ? pyint_value(r) : v_bigint(r); }
                case OP_MUL: { BigInt *r = bi_mul(x, y); return pyint ? pyint_value(r) : v_bigint(r); }
                case OP_IDIV: {
                    if (bi_is_zero(y)) {
                        if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                    }
                    BigInt *rem = NULL;
                    BigInt *q = bi_divmod(x, y, &rem, 1);
                    return pyint ? pyint_value(q) : v_bigint(q);
                }
                case OP_MOD: {
                    if (bi_is_zero(y)) {
                        if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                    }
                    BigInt *rem = NULL;
                    (void)bi_divmod(x, y, &rem, 1);
                    return pyint ? pyint_value(rem) : v_bigint(rem);
                }
                case OP_POW: {
                    if (pyint && y->sign < 0) {
                        int base_zero = a.tag == V_INT ? a.u.i == 0 : bi_is_zero(a.u.big);
                        if (base_zero) {
                            if (vm_fail_or_warn(vm, "invalid math expression: division by zero"))
                                return v_float(INFINITY);
                        }
                        return v_float(pow(want_double(vm, a), want_double(vm, b)));
                    }
                    if (y->sign < 0) {
                        if (vm_fail_or_warn(vm, "invalid math expression: invalid bigint exponent")) return v_int(0);
                    }
                    if (y->len > 1 || y->d[0] > (uint64_t)INT64_MAX) {
                        if (vm_fail_or_warn(vm, "invalid math expression: integer result is too large")) return v_int(0);
                    }
                    int64_t e = (int64_t)y->d[0];
                    int ok = 0;
                    BigInt *r = bi_pow(x, e, &ok);
                    if (!ok) {
                        if (vm_fail_or_warn(vm, "invalid math expression: integer result is too large")) return v_int(0);
                    }
                    return pyint ? pyint_value(r) : v_bigint(r);
                }
            }
        }
        if (both_int) {
            int64_t x = a.u.i, y = b.u.i;
            switch (op) {
                case OP_ADD: {
                    int64_t r;
                    if (!__builtin_add_overflow(x, y, &r)) return v_int(r);
                    return v_bigint(bi_add(bi_from_i64(x), bi_from_i64(y)));
                }
                case OP_SUB: {
                    int64_t r;
                    if (!__builtin_sub_overflow(x, y, &r)) return v_int(r);
                    return v_bigint(bi_sub(bi_from_i64(x), bi_from_i64(y)));
                }
                case OP_MUL: {
                    int64_t r;
                    if (!__builtin_mul_overflow(x, y, &r)) return v_int(r);
                    return v_bigint(bi_mul(bi_from_i64(x), bi_from_i64(y)));
                }
                case OP_IDIV: {
                    if (y == 0) {
                        if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                    }
                    int64_t q = x / y, r = x % y;
                    if (r != 0 && ((r < 0) != (y < 0))) q -= 1;
                    return v_int(q);
                }
                case OP_MOD: {
                    if (y == 0) {
                        if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                    }
                    int64_t r = x % y;
                    if (r != 0 && ((r < 0) != (y < 0))) r += y;
                    return v_int(r);
                }
                case OP_POW: {
                    if (pyint) {
                        if (y < 0) {
                            if (x == 0) {
                                if (vm_fail_or_warn(vm, "invalid math expression: division by zero"))
                                    return v_float(INFINITY);
                            }
                            return v_float(pow((double)x, (double)y));
                        }
                        int ok = 0;
                        BigInt *rr = bi_pow(bi_from_i64(x), y, &ok);
                        if (!ok) {
                            if (vm_fail_or_warn(vm, "invalid math expression: integer result is too large")) return v_int(0);
                        }
                        return pyint_value(rr);
                    }
                    if (y < 0 || y > 100000) {
                        return v_float(pow((double)x, (double)y));
                    }
                    BigInt *r = bi_pow(bi_from_i64(x), y, NULL);
                    /* bi_pow with ok=NULL may return NULL on overflow limit; recompute with ok */
                    int ok = 0;
                    BigInt *rr = bi_pow(bi_from_i64(x), y, &ok);
                    (void)r;
                    if (!ok) {
                        if (vm_fail_or_warn(vm, "invalid math expression: integer result is too large"))
                            return v_bigint(bi_from_i64(0));
                    }
                    int64_t iv = 0;
                    if (bi_fits_i64(rr, &iv)) return v_int(iv);
                    return v_bigint(rr);
                }
            }
        }
        /* double arithmetic */
        double x = want_double(vm, a), y = want_double(vm, b);
        if (vm->math_mode == MATH_FLOAT32) {
            /* v17: every float32 result is rounded to binary32 directly (no double rounding). */
            float fx = (float)x, fy = (float)y;
            switch (op) {
                case OP_ADD: return v_float((double)(fx + fy));
                case OP_SUB: return v_float((double)(fx - fy));
                case OP_MUL: return v_float((double)(fx * fy));
                case OP_IDIV: {
                    if (fy == 0.0f) {
                        if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                    }
                    return v_float((double)(float)floorf(fx / fy));
                }
                case OP_MOD: {
                    if (fy == 0.0f) {
                        if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                    }
                    float r = fmodf(fx, fy);
                    if (r != 0.0f && ((r < 0) != (fy < 0))) r += fy;
                    return v_float((double)r);
                }
                case OP_POW: return v_float((double)(float)powf(fx, fy));
            }
        }
        switch (op) {
            case OP_ADD: return v_float(x + y);
            case OP_SUB: return v_float(x - y);
            case OP_MUL: return v_float(x * y);
            case OP_IDIV: {
                if (y == 0) {
                    if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                }
                return v_float(floor(x / y));
            }
            case OP_MOD: {
                if (y == 0) {
                    if (vm_fail_or_warn(vm, "invalid math expression: division by zero")) return v_none();
                }
                double r = fmod(x, y);
                if (r != 0 && ((r < 0) != (y < 0))) r += y;
                return v_float(r);
            }
            case OP_POW: return v_float(pow(x, y));
        }
    }

    if (op == OP_DIV) {
        if (is_int_tag(a.tag) && is_int_tag(b.tag)) {
            double x = want_double(vm, a), y = want_double(vm, b);
            if (vm->math_mode == MATH_FLOAT32) {
                float fx = (float)x, fy = (float)y;
                if (fy == 0.0f) {
                    if (vm_fail_or_warn(vm, "invalid math expression: division by zero"))
                        return v_float((double)(fx / fy));
                }
                return v_float((double)(fx / fy));
            }
            if (y == 0) {
                if (vm_fail_or_warn(vm, "invalid math expression: division by zero"))
                    return v_float(x / y);
            }
            if (vm->math_mode == MATH_BIGINT) {
                if (vm_fail_or_warn(vm, "bigint mode requires integer-only expressions")) return v_none();
            }
            return v_float(x / y);
        }
        double x = want_double(vm, a), y = want_double(vm, b);
        if (vm->math_mode == MATH_FLOAT32) {
            float fx = (float)x, fy = (float)y;
            if (fy == 0.0f) {
                if (vm_fail_or_warn(vm, "invalid math expression: division by zero"))
                    return v_float((double)(fx / fy));
            }
            return v_float((double)(fx / fy));
        }
        if (y == 0) {
            if (vm_fail_or_warn(vm, "invalid math expression: division by zero"))
                return v_float(x / y);
        }
        return v_float(x / y);
    }

    if (op == OP_NEG) {
        if (a.tag == V_INT) {
            if (a.u.i == INT64_MIN) return v_bigint(bi_from_text("9223372036854775808"));
            return v_int(-a.u.i);
        }
        if (a.tag == V_BIGINT) { BigInt *r = bi_sub(bi_from_i64(0), a.u.big); return v_bigint(r); }
        if (vm->math_mode == MATH_FLOAT32) {
            float fx = (float)want_double(vm, a);
            return v_float((double)(-fx));
        }
        return v_float(-want_double(vm, a));
    }

    if (bitwise) {
        int pyint = vm->math_mode == MATH_PYINT;
        int bigint_op = vm->math_mode == MATH_BIGINT || pyint || a.tag == V_BIGINT || b.tag == V_BIGINT;
        if (bigint_op) {
            if (!is_int_tag(a.tag) || !is_int_tag(b.tag)) {
                if (vm->math_mode == MATH_BIGINT) {
                    if (vm_fail_or_warn(vm, "bigint mode requires integer-only expressions")) return v_int(0);
                }
                if (vm_fail_or_warn(vm, "invalid math expression: integer required")) return v_int(0);
            }
            if (op == OP_SHL || op == OP_SHR) {
                uint64_t sh = 0;
                int huge = 0;
                if (b.tag == V_INT) {
                    if (b.u.i < 0) {
                        if (vm_fail_or_warn(vm, "invalid math expression: shift count out of range")) return v_int(0);
                    }
                    sh = (uint64_t)b.u.i;
                } else {
                    if (b.u.big->sign < 0) {
                        if (vm_fail_or_warn(vm, "invalid math expression: shift count out of range")) return v_int(0);
                    }
                    int64_t tmp = 0;
                    if (bi_fits_i64(b.u.big, &tmp) && tmp >= 0) sh = (uint64_t)tmp;
                    else huge = 1;
                }
                int neg = a.tag == V_INT ? a.u.i < 0 : a.u.big->sign < 0;
                int zerov = a.tag == V_INT ? a.u.i == 0 : a.u.big->sign == 0;
                if (op == OP_SHR) {
                    if (pyint && a.tag == V_INT) {
                        if (huge || sh > 63) return v_int(neg ? -1 : 0);
                        return v_int(a.u.i >> (int)sh);
                    }
                    if (zerov || huge) {
                        BigInt *r = bi_from_i64(neg && !zerov ? -1 : 0);
                        if (pyint) { int64_t iv = 0; bi_fits_i64(r, &iv); return v_int(iv); }
                        return v_bigint(r);
                    }
                    BigInt *src = a.tag == V_BIGINT ? a.u.big : bi_from_i64(a.u.i);
                    BigInt *r = bi_shr(src, sh);
                    return pyint ? pyint_value(r) : v_bigint(r);
                }
                /* OP_SHL */
                if (zerov) return pyint ? v_int(0) : v_bigint(bi_from_i64(0));
                if (huge || sh > 1000000ull) {
                    if (vm_fail_or_warn(vm, "invalid math expression: integer result is too large")) return v_int(0);
                }
                if (pyint && a.tag == V_INT && sh <= 63) {
                    __int128 rv = (__int128)a.u.i * (((__int128)1) << (int)sh);
                    if (rv >= (__int128)INT64_MIN && rv <= (__int128)INT64_MAX)
                        return v_int((int64_t)rv);
                }
                BigInt *src = a.tag == V_BIGINT ? a.u.big : bi_from_i64(a.u.i);
                BigInt *r = bi_shl(src, sh);
                if (!r) {
                    if (vm_fail_or_warn(vm, "invalid math expression: integer result is too large")) return v_int(0);
                }
                return pyint ? pyint_value(r) : v_bigint(r);
            }
            /* & | ^ */
            if (a.tag == V_INT && b.tag == V_INT) {
                int64_t x = a.u.i, y = b.u.i;
                int64_t r = op == OP_BITAND ? (x & y) : (op == OP_BITOR ? (x | y) : (x ^ y));
                if (pyint || vm->math_mode != MATH_BIGINT) return v_int(r);
                return v_bigint(bi_from_i64(r));
            }
            BigInt *x = a.tag == V_BIGINT ? a.u.big : bi_from_i64(a.u.i);
            BigInt *y = b.tag == V_BIGINT ? b.u.big : bi_from_i64(b.u.i);
            BigInt *r = op == OP_BITAND ? bi_bitand(x, y) : (op == OP_BITOR ? bi_bitor(x, y) : bi_bitxor(x, y));
            return pyint ? pyint_value(r) : v_bigint(r);
        }
        int64_t x = want_int(vm, a), y = want_int(vm, b);
        int uint32m = vm->math_mode == MATH_UINT32;
        switch (op) {
            case OP_BITAND: return v_int(x & y);
            case OP_BITOR: return v_int(x | y);
            case OP_BITXOR: return v_int(x ^ y);
            case OP_SHL: {
                if (y < 0 || y > 63) {
                    if (vm_fail_or_warn(vm, "invalid math expression: shift count out of range")) return v_int(0);
                }
                return v_int((int64_t)((uint64_t)x << y));
            }
            case OP_SHR: {
                if (y < 0 || y > 63) {
                    if (vm_fail_or_warn(vm, "invalid math expression: shift count out of range")) return v_int(0);
                }
                if (uint32m) return v_int((int64_t)((uint64_t)(x & 0xFFFFFFFFLL) >> y));
                return v_int(x >> y);
            }
        }
    }
    if (vm_fail_or_warn(vm, "invalid math expression: unsupported operation")) return v_none();
    return v_none();
}

static Value op_bitnot(Vm *vm, Value a) {
    if (!(vm->math_mode == MATH_INT32 || vm->math_mode == MATH_INT64 || vm->math_mode == MATH_UINT32 ||
          vm->math_mode == MATH_BIGINT || vm->math_mode == MATH_PYINT)) {
        if (vm_fail_or_warn(vm, "bitwise operators require an integer math mode")) return v_int(0);
    }
    if (vm->math_mode == MATH_PYINT) {
        if (a.tag == V_INT) return v_int(~a.u.i);
        if (a.tag == V_BIGINT) return pyint_value(bi_bitnot(a.u.big));
        if (vm_fail_or_warn(vm, "invalid math expression: integer required")) return v_int(0);
    }
    if (vm->math_mode == MATH_BIGINT) {
        if (a.tag == V_INT) return v_bigint(bi_from_i64(~a.u.i));
        if (a.tag == V_BIGINT) return v_bigint(bi_bitnot(a.u.big));
        if (vm_fail_or_warn(vm, "bigint mode requires integer-only expressions")) return v_int(0);
    }
    int64_t x = want_int(vm, a);
    if (vm->math_mode == MATH_UINT32) return v_int((int64_t)((uint64_t)(uint32_t)~(uint32_t)x));
    return v_int(~x);
}

/* ============================================================
 * Mode validation at math_run end
 * ============================================================ */
/* Python stores each math_run result as text formatted with #%precision and
 * re-parses it in the next expression, so floats/complex components lose the
 * low digits at every step. Mirror that so both backends print the same. */
static double round_to_precision(Vm *vm, double d) {
    if (!isfinite(d)) return d;
    int p = vm->precision;
    if (p < 1) p = 1;
    if (p > 1100) p = 1100;
    if (p >= 17) return d; /* "%.17g" 起任何 double 都能原样往返 */
    /* 快路径：整数值且有效位数不超过 precision 时，格式化往返不会改变它 */
    if (d == floor(d) && d > -1e17 && d < 1e17) {
        double limit = 1.0;
        for (int i = 0; i < p; ++i) limit *= 10.0;
        if (d > -limit && d < limit) return d;
    }
    char buf[1200];
    snprintf(buf, sizeof(buf), "%.*g", p, d);
    return strtod(buf, NULL);
}
static Value validate_result(Vm *vm, Value v) {
    if (v.tag == V_ARRAY) {
        if (vm_fail_or_warn(vm, "invalid math expression: array values must be passed to an array function")) return v_none();
    }
    if (v.tag == V_RECORD) {
        if (vm_fail_or_warn(vm, "invalid math expression: record values cannot be used as scalars")) return v_none();
    }
    if (v.tag == V_TEXT) return v;
    if (v.tag == V_NONE) {
        if (vm->tolerant) return v_none();
        vm_fail(vm, "invalid math expression: value is not available");
    }
    if (vm->math_mode == MATH_COMPLEX) {
        if (v.tag != V_COMPLEX) v = to_complex_value(v);
        if (!isfinite(v.u.c.re) || !isfinite(v.u.c.im)) {
            if (vm_fail_or_warn(vm, "invalid math expression: numeric result is not finite")) return v;
        }
        v.u.c.re = round_to_precision(vm, v.u.c.re);
        v.u.c.im = round_to_precision(vm, v.u.c.im);
        return v;
    }
    if (vm->math_mode == MATH_BIGINT) {
        if (v.tag == V_INT) return v_bigint(bi_from_i64(v.u.i));
        if (v.tag == V_BIGINT) return v;
        if (vm_fail_or_warn(vm, "invalid math expression: bigint mode requires integer-only expressions")) return v;
    }
    if (vm->math_mode == MATH_PYINT) {
        if (v.tag == V_INT || v.tag == V_BIGINT) return v;
        if (v.tag == V_FLOAT) {
            if (!isfinite(v.u.f)) {
                if (vm_fail_or_warn(vm, "invalid math expression: numeric result is not finite")) return v;
            }
            v.u.f = round_to_precision(vm, v.u.f);
            return v;
        }
        if (vm_fail_or_warn(vm, "invalid math expression: int mode requires a numeric result")) return v;
    }
    if (v.tag == V_INT) {
        if (vm->math_mode == MATH_INT32) {
            if (v.u.i < -2147483648LL || v.u.i > 2147483647LL) {
                if (vm_fail_or_warn(vm, "invalid math expression: result overflows int32")) return v;
            }
        } else if (vm->math_mode == MATH_UINT32) {
            return v_int((int64_t)((uint64_t)v.u.i & 0xFFFFFFFFULL));
        }
        return v;
    }
    if (v.tag == V_BIGINT) {
        if (vm->math_mode == MATH_INT32 || vm->math_mode == MATH_INT64) {
            char *s = bi_to_text(v.u.big);
            errno = 0;
            long long n = strtoll(s, NULL, 10);
            int bad = (errno == ERANGE);
            free(s);
            if (bad) {
                if (vm_fail_or_warn(vm, "invalid math expression: result overflows %s",
                                    vm->math_mode == MATH_INT32 ? "int32" : "int64"))
                    return v;
            }
            return validate_result(vm, v_int((int64_t)n));
        }
        if (vm->math_mode == MATH_UINT32) {
            if (vm_fail_or_warn(vm, "invalid math expression: uint32 mode requires an integer result")) return v;
        }
        return v;
    }
    if (v.tag == V_FLOAT) {
        if (vm->math_mode == MATH_INT32 || vm->math_mode == MATH_INT64) {
            if (!isfinite(v.u.f)) {
                if (vm_fail_or_warn(vm, "invalid math expression: numeric result is not finite")) return v;
            }
            if (v.u.f != floor(v.u.f)) {
                if (vm_fail_or_warn(vm, "invalid math expression: %s mode requires an integer result",
                                    vm->math_mode == MATH_INT32 ? "int32" : "int64"))
                    return v;
            }
            if (vm->math_mode == MATH_INT32 && (v.u.f < -2147483648.0 || v.u.f > 2147483647.0)) {
                if (vm_fail_or_warn(vm, "invalid math expression: result overflows int32")) return v;
            }
            return v_int((int64_t)v.u.f);
        }
        if (vm->math_mode == MATH_UINT32) {
            if (v.u.f != floor(v.u.f)) {
                if (vm_fail_or_warn(vm, "invalid math expression: uint32 mode requires an integer result")) return v;
            }
            return v_int((int64_t)((uint64_t)(int64_t)v.u.f & 0xFFFFFFFFULL));
        }
        if (!isfinite(v.u.f)) {
            if (vm_fail_or_warn(vm, "invalid math expression: numeric result is not finite")) return v;
        }
        if (vm->math_mode == MATH_FLOAT32) {
            float f32 = (float)v.u.f;
            if (!isfinite(f32)) {
                if (vm_fail_or_warn(vm, "invalid math expression: numeric result is not finite")) {
                    v.u.f = (double)f32;
                    return v;
                }
            }
            v.u.f = (double)f32;
        }
        v.u.f = round_to_precision(vm, v.u.f);
        return v;
    }
    return v;
}

/* ============================================================
 * Code reading
 * ============================================================ */
static uint32_t rd_u32(Vm *vm, size_t *pc) {
    const unsigned char *c = vm->code;
    uint32_t v = (uint32_t)c[*pc] | ((uint32_t)c[*pc + 1] << 8) | ((uint32_t)c[*pc + 2] << 16) | ((uint32_t)c[*pc + 3] << 24);
    *pc += 4;
    return v;
}
static int64_t rd_i64(Vm *vm, size_t *pc) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= ((uint64_t)vm->code[*pc + i]) << (8 * i);
    *pc += 8;
    return (int64_t)v;
}
static const unsigned char *const_ptr(Vm *vm, uint32_t index) {
    if (index >= vm->const_count) vm_fail(vm, "invalid constant index");
    return vm->data + vm->const_off[index];
}
const char *vm_const_text(Vm *vm, uint32_t index) {
    const unsigned char *p = const_ptr(vm, index);
    if (*p != CONST_TEXT && *p != CONST_BIGINT) vm_fail(vm, "constant is not text");
    if (!vm->const_text_cache)
        vm->const_text_cache = (char **)xcalloc((size_t)(vm->const_count ? vm->const_count : 1), sizeof(char *));
    if (vm->const_text_cache[index]) return vm->const_text_cache[index];
    uint32_t n = cbc_get_u32(p + 1);
    const char *s = vm_intern_text_len(vm, (const char *)(p + 5), (size_t)n);
    vm->const_text_cache[index] = (char *)s;
    return s;
}

/* ============================================================
 * v18: string interning (open addressing, FNV-1a)
 * ============================================================ */
static uint32_t intern_fnv(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h ? h : 1;
}

static void intern_rehash(Vm *vm, size_t new_cap) {
    char **slots = (char **)xcalloc(new_cap, sizeof(char *));
    uint32_t *hashes = (uint32_t *)xcalloc(new_cap, sizeof(uint32_t));
    uint32_t *lens = (uint32_t *)xcalloc(new_cap, sizeof(uint32_t));
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < vm->intern_cap; i++) {
        if (!vm->intern_slots[i]) continue;
        size_t pos = vm->intern_hash[i] & mask;
        while (slots[pos]) pos = (pos + 1) & mask;
        slots[pos] = vm->intern_slots[i];
        hashes[pos] = vm->intern_hash[i];
        lens[pos] = vm->intern_len[i];
    }
    free(vm->intern_slots);
    free(vm->intern_hash);
    free(vm->intern_len);
    vm->intern_slots = slots;
    vm->intern_hash = hashes;
    vm->intern_len = lens;
    vm->intern_cap = new_cap;
}

const char *vm_intern_text_len(Vm *vm, const char *s, size_t len) {
    if (!vm) return s;
    if (vm->intern_cap == 0 || (vm->intern_count + 1) * 10 >= vm->intern_cap * 7)
        intern_rehash(vm, vm->intern_cap ? vm->intern_cap * 2 : 64);
    uint32_t h = intern_fnv(s ? s : "", len);
    size_t mask = vm->intern_cap - 1;
    size_t pos = h & mask;
    for (;;) {
        char *slot = vm->intern_slots[pos];
        if (!slot) break;
        if (vm->intern_hash[pos] == h && vm->intern_len[pos] == len &&
            memcmp(slot, s ? s : "", len) == 0)
            return slot;
        pos = (pos + 1) & mask;
    }
    char *copy = (char *)xmalloc(len + 1);
    if (len) memcpy(copy, s, len);
    copy[len] = 0;
    vm->intern_slots[pos] = copy;
    vm->intern_hash[pos] = h;
    vm->intern_len[pos] = (uint32_t)len;
    vm->intern_count++;
    return copy;
}

const char *vm_intern_text(Vm *vm, const char *s) {
    const char *t = s ? s : "";
    return vm_intern_text_len(vm, t, strlen(t));
}

Value vm_text(Vm *vm, const char *s) {
    Value v;
    memset(&v, 0, sizeof(v));
    v.tag = V_TEXT;
    const char *t = s ? s : "";
    if (!vm) {
        v.u.s = xstrdup(t);
        return v;
    }
    size_t len = strlen(t);
    char *p = (char *)gc_alloc(GC_KIND_TEXT, len + 1);
    if (len) memcpy(p, t, len);
    p[len] = 0;
    v.u.s = p;
    return v;
}
static const char *const_text(Vm *vm, uint32_t index) {
    return vm_const_text(vm, index);
}
static double const_f64(Vm *vm, uint32_t index) {
    const unsigned char *p = const_ptr(vm, index);
    if (*p != CONST_F64) vm_fail(vm, "constant is not float");
    uint64_t bits = 0;
    for (int i = 0; i < 8; i++) bits |= ((uint64_t)p[1 + i]) << (8 * i);
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

/* ============================================================
 * Function invocation (C recursion via nested exec loop)
 * ============================================================ */
static int exec_loop(Vm *vm, int until_ret, Value *ret_out, int one_step);
static Value vm_call_func(Vm *vm, int func_index, Value *args, int argc);

static void frame_set_parent(Vm *vm, int idx) {
    Frame *f = &vm->frames[idx];
    f->parent = NULL;
    FuncInfo *fn = &vm->funcs[f->func_index];
    if (!(fn->flags & FUNC_FLAG_NESTED)) return;
    for (int i = idx - 1; i >= 0; i--) {
        if ((uint32_t)vm->frames[i].func_index == fn->parent_func) { f->parent = &vm->frames[i]; return; }
    }
    if (idx > 0) f->parent = &vm->frames[idx - 1];
}

static void frame_refresh_parents(Vm *vm) {
    for (int i = 0; i < vm->nframes; i++) frame_set_parent(vm, i);
}

static void frame_locals_alloc(Vm *vm, Frame *f, int nlocals) {
    int need = nlocals > 0 ? nlocals : 1;
    f->locals_base = vm->locals_pool_used;
    if (f->locals_base + (size_t)need > vm->locals_pool_cap) {
        size_t cap = vm->locals_pool_cap ? vm->locals_pool_cap * 2 : 1024;
        while (cap < f->locals_base + (size_t)need) cap *= 2;
        vm->locals_pool = xrealloc(vm->locals_pool, cap * sizeof(Value));
        vm->locals_pool_cap = cap;
        for (int i = 0; i < vm->nframes; i++)
            vm->frames[i].locals = vm->locals_pool + vm->frames[i].locals_base;
    } else {
        f->locals = vm->locals_pool + f->locals_base;
    }
    vm->locals_pool_used += (size_t)need;
    for (int i = 0; i < need; i++) f->locals[i] = v_none();
}

/* v23.7: frame push/pop split out of vm_call_func so exec_loop can run a user
 * function call without recursing back into exec_loop (interpreter fast path). */
static void vm_frame_push(Vm *vm, int func_index, const Value *args, int argc) {
    FuncInfo *fn = &vm->funcs[func_index];
    int grew_frames = 0;
    if (vm->nframes == vm->frames_cap) {
        vm->frames_cap = vm->frames_cap ? vm->frames_cap * 2 : 64;
        vm->frames = xrealloc(vm->frames, (size_t)vm->frames_cap * sizeof(Frame));
        grew_frames = 1;
    }
    int frame_idx = vm->nframes;
    Frame *f = &vm->frames[vm->nframes++];
    memset(f, 0, sizeof(*f));
    f->nlocals = (int)fn->locals;
    f->func_index = func_index;
    f->ret_pc = vm->pc;
    frame_locals_alloc(vm, f, (int)fn->locals);
    if (grew_frames) frame_refresh_parents(vm);
    else frame_set_parent(vm, frame_idx);
    for (int i = 0; i < argc && i < (int)fn->argc; i++) f->locals[i] = args[i];
}

static size_t vm_frame_pop(Vm *vm) {
    int frame_idx = vm->nframes - 1;
    size_t ret_pc = vm->frames[frame_idx].ret_pc;
    vm->locals_pool_used = vm->frames[frame_idx].locals_base;
    vm->nframes--;
    return ret_pc;
}

static Value vm_call_func(Vm *vm, int func_index, Value *args, int argc) {
    if (vm->stop_requested) { vm->stopped = 1; return v_none(); }
    if (vm->call_depth >= 1024) vm_fail(vm, "function recursion depth exceeded");
    FuncInfo *fn = &vm->funcs[func_index];
    vm_frame_push(vm, func_index, args, argc);
    size_t save_pc = vm->pc;
    vm->pc = fn->entry;
    vm->call_depth++;
    Value ret = v_none();
    GcHeap *gc_prev = vm->gc ? gc_set_current_heap((GcHeap *)vm->gc) : gc_current_heap();
    exec_loop(vm, 1, &ret, 0);
    gc_set_current_heap(gc_prev);
    vm->call_depth--;
    vm_frame_pop(vm);
    vm->pc = save_pc;
    return ret;
}

static int find_func(Vm *vm, const char *name, int want_block);

int vm_call_function(Vm *vm, const char *name, Value *args, int argc, Value *out) {
    int fi = find_func(vm, name, 0);
    if (fi < 0) return 0;
    size_t save_pc = vm->pc;
    Value r = vm_call_func(vm, fi, args, argc);
    vm->pc = save_pc;
    if (out) *out = r;
    return 1;
}

/* find function index by lowercase name; skip blocks unless want_block */
static int find_func(Vm *vm, const char *name, int want_block) {
    for (int i = 0; i < vm->nfuncs; i++) {
        if (str_ieq(vm->funcs[i].name, name)) {
            int is_block = (vm->funcs[i].flags & FUNC_FLAG_BLOCK) != 0;
            if (is_block == want_block) return i;
        }
    }
    return -1;
}

int vm_resolve_call(Vm *vm, uint32_t name_idx, int *user_fi, BuiltinFn *bf) {
    if (user_fi) *user_fi = -1;
    if (bf) *bf = NULL;
    if (!vm || name_idx >= vm->const_count) return 0;
    const unsigned char *p = vm->data + vm->const_off[name_idx];
    if (*p != CONST_TEXT && *p != CONST_BIGINT) return 0;
    if (!vm->call_cache)
        vm->call_cache = (VmCallCacheEntry *)xcalloc((size_t)(vm->const_count ? vm->const_count : 1), sizeof(VmCallCacheEntry));
    VmCallCacheEntry *ce = &vm->call_cache[name_idx];
    if (ce->kind == 0) {
        const char *name = vm_const_text(vm, name_idx);
        int fi = find_func(vm, name, 0);
        if (fi >= 0) {
            ce->kind = 1;
            ce->fi = fi;
        } else {
            BuiltinFn f = find_builtin(name);
            if (f) { ce->kind = 2; ce->fn = (void *)f; }
            else ce->kind = 3;
        }
    }
    if (ce->kind == 1) { if (user_fi) *user_fi = ce->fi; return 1; }
    if (ce->kind == 2) { if (bf) *bf = (BuiltinFn)ce->fn; return 2; }
    return 0;
}

static void ctx_roots_push(Vm *vm, Ctx *c) {
    if (vm->nctx_roots == vm->ctx_roots_cap) {
        vm->ctx_roots_cap = vm->ctx_roots_cap ? vm->ctx_roots_cap * 2 : 8;
        vm->ctx_roots = xrealloc(vm->ctx_roots, (size_t)vm->ctx_roots_cap * sizeof(Ctx *));
    }
    vm->ctx_roots[vm->nctx_roots++] = c;
}

static void run_block(Vm *vm, int func_index, Ctx *ctx, int loop) {
    FuncInfo *fn = &vm->funcs[func_index];
    size_t save_pc = vm->pc;
    Ctx *prev_ctx = vm->ctx;
    ctx_roots_push(vm, prev_ctx);
    vm->ctx = ctx;
    int iterations = 0;
    for (;;) {
        if (vm->stop_requested) { vm->stopped = 1; break; }
        if (loop && vm->max_loop_iterations > 0 && iterations >= vm->max_loop_iterations)
            vm_fail(vm, "Loop_Deadlock: block '%s' exceeded iteration limit", fn->name);
        vm->pc = fn->entry;
        Value ret = v_none();
        vm->nframes++; /* dummy frame? no - blocks use the same frame mechanics via call */
        vm->nframes--;
        vm_call_func(vm, func_index, NULL, 0);
        if (vm->stopped) break;
        if (vm->last_status == LAST_STOP) break;
        if (!loop) break;
        iterations++;
    }
    vm->ctx = prev_ctx;
    if (vm->nctx_roots > 0) vm->nctx_roots--;
    vm->pc = save_pc;
}

/* ============================================================
 * Execution loop
 * ============================================================ */
static int exec_loop(Vm *vm, int until_ret, Value *ret_out, int one_step) {
    {
        static int first_marked;
        if (!first_marked) {
            first_marked = 1;
            boot_trace_mark("first_insn");
        }
    }
    size_t pc = vm->pc;
    int base_frames = vm->nframes; /* v23.7: frames at/above this are this loop's own */
    for (;;) {
        if (vm->exiting) { vm->pc = pc; return 0; }
        if (vm->stop_requested) { vm->stopped = 1; vm->pc = pc; return 0; }
        if (pc >= vm->code_len) { vm->pc = pc; if (until_ret) return 0; return 0; }
        vm->pc = pc;
        if (vm->gc_due) vm_gc_maybe(vm);
        int op = vm->code[pc++];
        switch (op) {
            case OP_NOP: break;
            case OP_PUSH_I64: { int64_t v = rd_i64(vm, &pc); vm_push(vm, v_int(v)); break; }
            case OP_PUSH_F64: { uint32_t idx = rd_u32(vm, &pc); double fd = const_f64(vm, idx); if (vm->math_mode == MATH_FLOAT32) fd = (double)(float)fd; vm_push(vm, v_float(fd)); break; }
            case OP_PUSH_TEXT: { uint32_t idx = rd_u32(vm, &pc); vm_push(vm, v_text_borrowed(const_text(vm, idx))); break; }
            case OP_PUSH_BIGINT: { uint32_t idx = rd_u32(vm, &pc); vm_push(vm, v_bigint(bi_from_text(const_text(vm, idx)))); break; }
            case OP_PUSH_NONE: vm_push(vm, v_none()); break;
            case OP_POP: vm_pop(vm); break;
            case OP_DUP: { Value v = vm_peek(vm); vm_push(vm, v); break; }
            case OP_SWAP: { Value a = *vm_pop(vm); Value b = *vm_pop(vm); vm_push(vm, a); vm_push(vm, b); break; }
            case OP_LOAD_LOCAL: {
                uint32_t insn_pc = (uint32_t)(pc - 1);
                uint32_t slot = rd_u32(vm, &pc);
                if (vm->nframes <= 0) vm_fail(vm, "local slot outside function");
                Frame *f = &vm->frames[vm->nframes - 1];
                if ((int)slot >= f->nlocals) vm_fail(vm, "local slot out of range");
                Value lv = f->locals[slot];
                vm_strict_check_value(vm, lv, "local variable is empty");
                vm_push(vm, lv);
                if (vm->feedback_active)
                    feedback_record_local((VmFeedbackRegion *)vm->feedback_active, insn_pc, slot, (int)lv.tag, 0);
                break;
            }
            case OP_STORE_LOCAL: {
                uint32_t insn_pc = (uint32_t)(pc - 1);
                uint32_t slot = rd_u32(vm, &pc);
                if (vm->nframes <= 0) vm_fail(vm, "local slot outside function");
                Frame *f = &vm->frames[vm->nframes - 1];
                if ((int)slot >= f->nlocals) vm_fail(vm, "local slot out of range");
                Value lv = *vm_pop(vm);
                vm_strict_check_value(vm, lv, "cannot store an empty value");
                f->locals[slot] = lv;
                if (vm->feedback_active)
                    feedback_record_local((VmFeedbackRegion *)vm->feedback_active, insn_pc, slot, (int)lv.tag, 1);
                break;
            }
            case OP_LOAD_UPVAL: {
                uint32_t slot = rd_u32(vm, &pc);
                if (vm->nframes < 2) vm_fail(vm, "no parent frame");
                Frame *f = &vm->frames[vm->nframes - 1];
                if (!f->parent) vm_fail(vm, "nested function has no parent frame");
                if ((int)slot >= f->parent->nlocals) vm_fail(vm, "upvalue slot out of range");
                Value uv = f->parent->locals[slot];
                vm_strict_check_value(vm, uv, "local variable is empty");
                vm_push(vm, uv);
                break;
            }
            case OP_STORE_UPVAL: {
                uint32_t slot = rd_u32(vm, &pc);
                Frame *f = &vm->frames[vm->nframes - 1];
                if (!f->parent || (int)slot >= f->parent->nlocals) vm_fail(vm, "upvalue slot out of range");
                Value uv = *vm_pop(vm);
                vm_strict_check_value(vm, uv, "cannot store an empty value");
                f->parent->locals[slot] = uv;
                break;
            }
            case OP_LOAD_GLOBAL: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                VarDef *v = vm_find_var(vm->ctx, name);
                if (!v || v->state != 1) {
                    if (vm_fail_or_warn(vm, "invalid math expression: variable '%s' is not available", name)) {
                        vm_push(vm, v_none());
                        break;
                    }
                }
                vm_strict_check_value(vm, v->value, "global variable is empty");
                vm_push(vm, v->value);
                break;
            }
            case OP_LOAD_GLOBAL_SOFT: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                VarDef *v = vm_find_var(vm->ctx, name);
                if (vm->strict) {
                    if (!v || v->state != 1) vm_fail(vm, "strict mode: global variable '%s' is not available", name);
                    vm_strict_check_value(vm, v->value, "global variable is empty");
                    vm_push(vm, v->value);
                    break;
                }
                if (!v) {
                    if (vm->tolerant) vm_warn(vm, "invalid math expression: variable '%s' is not available", name);
                    vm->soft_error_kind = 1; vm_push(vm, v_none());
                } else if (v->state == 2) {
                    if (vm->tolerant) vm_warn(vm, "invalid math expression: variable '%s' is not available", name);
                    vm->soft_error_kind = 2; vm_push(vm, v_none());
                } else if (v->state != 1) {
                    if (vm->tolerant) vm_warn(vm, "invalid math expression: variable '%s' is not available", name);
                    vm->soft_error_kind = 1; vm_push(vm, v_none());
                } else vm_push(vm, v->value);
                break;
            }
            case OP_STORE_GLOBAL: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                Value v = *vm_pop(vm);
                vm_strict_check_value(vm, v, "cannot store an empty value");
                VarDef *existing = vm_find_var(vm->ctx, name);
                vm_set_var(vm->ctx, name, v, existing ? existing->encoding : NULL);
                vm_set_last(vm, LAST_OK, v, 1);
                break;
            }
            case OP_DELETE_GLOBAL: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                VarDef *v = vm_find_var(vm->ctx, name);
                if (v) v->state = 2;
                vm_set_last(vm, LAST_OK, v_none(), 0);
                break;
            }
            case OP_LOAD_LAST: {
                if (!vm->last_has) {
                    if (vm_fail_or_warn(vm, "up has no value on the previous line")) {
                        vm_push(vm, v_none());
                        break;
                    }
                }
                vm_push(vm, vm->last_value);
                break;
            }
            case OP_LOAD_TAPE: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                TapeDef *t = vm_find_tape(vm->ctx, name);
                if (!t) vm_fail(vm, "tape '%s' is not declared", name);
                vm_push(vm, v_int(t->cur ? t->cur->symbol : 0));
                break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD: case OP_POW: {
                Value b = *vm_pop(vm); Value a = *vm_pop(vm);
                vm_push(vm, op_binary(vm, op, a, b));
                break;
            }
            case OP_NEG: { Value a = *vm_pop(vm); vm_push(vm, op_binary(vm, OP_NEG, a, a)); break; }
            case OP_BITAND: case OP_BITOR: case OP_BITXOR: case OP_SHL: case OP_SHR: {
                Value b = *vm_pop(vm); Value a = *vm_pop(vm);
                vm_push(vm, op_binary(vm, op, a, b));
                break;
            }
            case OP_BITNOT: { Value a = *vm_pop(vm); vm_push(vm, op_bitnot(vm, a)); break; }
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                Value b = *vm_pop(vm); Value a = *vm_pop(vm);
                vm_push(vm, op_binary(vm, op, a, b));
                break;
            }
            case OP_AND: {
                Value b = *vm_pop(vm); Value a = *vm_pop(vm);
                vm_push(vm, v_int(v_truthy(&a) && v_truthy(&b)));
                break;
            }
            case OP_OR: {
                Value b = *vm_pop(vm); Value a = *vm_pop(vm);
                vm_push(vm, v_int(v_truthy(&a) || v_truthy(&b)));
                break;
            }
            case OP_NOT: { Value a = *vm_pop(vm); vm_push(vm, v_int(!v_truthy(&a))); break; }
            case OP_CALL: {
                uint32_t insn_pc = (uint32_t)(pc - 1);
                uint32_t name_idx = rd_u32(vm, &pc);
                uint32_t argc = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                Value stack_args[16];
                Value *args = argc <= 16 ? stack_args : (Value *)xcalloc((size_t)argc, sizeof(Value));
                for (int i = (int)argc - 1; i >= 0; i--) args[i] = *vm_pop(vm);
                if (vm->strict) {
                    for (int i = 0; i < (int)argc; i++) {
                        if (args[i].tag == V_NONE) {
                            if (args != stack_args) free(args);
                            vm_fail(vm, "strict mode: call argument is empty");
                        }
                    }
                }
                /* user function first (cached per constant index) */
                int ufi = -1;
                BuiltinFn bf = NULL;
                int rk = vm_resolve_call(vm, name_idx, &ufi, &bf);
                if (vm->feedback_active) {
                    int32_t tgt = (rk == 1) ? (int32_t)ufi : (rk == 2 ? -2 : -1);
                    feedback_record_call((VmFeedbackRegion *)vm->feedback_active, insn_pc, rk, tgt, argc);
                }
                Value result = v_none();
                if (rk == 1) {
                    int need = (int)vm->funcs[ufi].argc;
                    if ((int)argc > need || (vm->strict && (int)argc != need)) {
                        if (args != stack_args) free(args);
                        vm_fail(vm, "function '%s' expects %u argument(s), got %u", name, vm->funcs[ufi].argc, argc);
                    }
                    /* v23.7: push the frame in place and stay in this dispatch
                     * loop (no nested exec_loop); OP_RET pops the frame and
                     * pushes the return value.  vm_call_func stays for host
                     * callers (run_block / vm_call_function / builtin callbacks). */
                    if (vm->stop_requested) {
                        if (args != stack_args) free(args);
                        vm->stopped = 1;
                        vm_push(vm, v_none());
                        break;
                    }
                    if (vm->call_depth >= 1024) {
                        if (args != stack_args) free(args);
                        vm_fail(vm, "function recursion depth exceeded");
                    }
                    if (!vm->stop_requested && (int)argc == need &&
                        funcjit_call_value(vm, (uint32_t)ufi, args, (int)argc, &result)) {
                        if (args != stack_args) free(args);
                        vm_push(vm, result);
                        break;
                    }
                    Value *call_args = args;
                    Value *padded = NULL;
                    int call_argc = (int)argc;
                    if ((int)argc < need) {
                        if (need <= 16) {
                            for (int i = (int)argc; i < need; i++) stack_args[i] = v_none();
                            call_args = stack_args;
                        } else {
                            padded = (Value *)xcalloc((size_t)need, sizeof(Value));
                            for (int i = 0; i < (int)argc; i++) padded[i] = args[i];
                            for (int i = (int)argc; i < need; i++) padded[i] = v_none();
                            call_args = padded;
                        }
                        call_argc = need;
                    }
                    vm->pc = pc;
                    vm_frame_push(vm, ufi, call_args, call_argc);
                    if (padded) free(padded);
                    if (args != stack_args) free(args);
                    vm->call_depth++;
                    pc = vm->funcs[ufi].entry;
                    break;
                } else if (rk == 2) {
                    result = vm_builtin_call(vm, bf, args, (int)argc);
                } else if (vm->host.call &&
                           vm->host.call(vm->host.userdata, name, args, (int)argc, &result) == 0) {
                    /* v12.1: host-provided function */
                } else {
                    vm_fail(vm, "unknown function '%s'", name);
                }
                if (args != stack_args) free(args);
                vm_push(vm, result);
                break;
            }
            case OP_JMP: {
                uint32_t t = rd_u32(vm, &pc);
                if (vm->jit && t < pc) {
                    vm->jit_entry_pred_valid = 0;
                    JitRegion *region = vm_jit_backedge(vm, t, (uint32_t)pc);
                    if (region) {
                        int rc = vm_jit_run(vm, region);
                        if (rc == 2) {
                            region = vm_jit_backedge(vm, t, (uint32_t)pc);
                            if (region) vm_jit_run(vm, region);
                        }
                        pc = vm->pc;
                        break;
                    }
                }
                pc = t;
                break;
            }
            case OP_JMP_IF_FALSE: {
                uint32_t insn_pc = (uint32_t)(pc - 1);
                uint32_t t = rd_u32(vm, &pc);
                Value v = *vm_pop(vm);
                int taken = !v_truthy(&v);
                if (vm->feedback_active)
                    feedback_record_branch((VmFeedbackRegion *)vm->feedback_active, insn_pc, taken);
                if (taken) {
                    if (vm->jit && t < pc) {
                        vm->jit_entry_pred_valid = 0;
                        JitRegion *region = vm_jit_backedge(vm, t, (uint32_t)pc);
                        if (region) {
                            int rc = vm_jit_run(vm, region);
                            if (rc == 2) {
                                region = vm_jit_backedge(vm, t, (uint32_t)pc);
                                if (region) vm_jit_run(vm, region);
                            }
                            pc = vm->pc;
                            break;
                        }
                    }
                    pc = t;
                }
                break;
            }
            case OP_JMP_IF_TRUE: {
                uint32_t insn_pc = (uint32_t)(pc - 1);
                uint32_t t = rd_u32(vm, &pc);
                Value v = *vm_pop(vm);
                int taken = v_truthy(&v);
                if (vm->feedback_active)
                    feedback_record_branch((VmFeedbackRegion *)vm->feedback_active, insn_pc, taken);
                if (taken) {
                    if (vm->jit && t < pc) {
                        vm->jit_entry_pred_valid = 0;
                        JitRegion *region = vm_jit_backedge(vm, t, (uint32_t)pc);
                        if (region) {
                            int rc = vm_jit_run(vm, region);
                            if (rc == 2) {
                                region = vm_jit_backedge(vm, t, (uint32_t)pc);
                                if (region) vm_jit_run(vm, region);
                            }
                            pc = vm->pc;
                            break;
                        }
                    }
                    pc = t;
                }
                break;
            }
            case OP_RET: {
                Value r = *vm_pop(vm);
                vm->pc = pc;
                if (vm->nframes > base_frames) { /* return from an inline call */
                    pc = vm_frame_pop(vm);
                    vm->call_depth--;
                    vm_push(vm, r);
                    break;
                }
                if (until_ret) { *ret_out = r; return 0; }
                break;
            }
            case OP_RET_NONE: {
                vm->pc = pc;
                if (vm->nframes > base_frames) {
                    pc = vm_frame_pop(vm);
                    vm->call_depth--;
                    vm_push(vm, v_none());
                    break;
                }
                if (until_ret) { *ret_out = v_none(); return 0; }
                break;
            }
            case OP_SET_LAST: {
                Value v = *vm_pop(vm);
                v = validate_result(vm, v);
                vm_set_last(vm, LAST_OK, v, 1);
                break;
            }
            case OP_SET_LAST_STATUS: {
                uint8_t st = vm->code[pc++];
                vm_set_last(vm, st, v_none(), 0);
                break;
            }
            case OP_SET_LAST_NONE: vm_set_last(vm, LAST_OK, v_none(), 0); break;
            case OP_PRINT: {
                uint32_t enc_idx = rd_u32(vm, &pc);
                uint32_t nparts = rd_u32(vm, &pc);
                Value *parts = xcalloc((size_t)(nparts ? nparts : 1), sizeof(Value));
                for (int i = (int)nparts - 1; i >= 0; i--) parts[i] = *vm_pop(vm);
                int bad = -1;
                for (int i = 0; i < (int)nparts; i++) if (parts[i].tag == V_NONE) { bad = i; break; }
                if (bad >= 0) {
                    if (vm->strict) {
                        free(parts);
                        vm_fail(vm, "strict mode: cannot print an empty value");
                    }
                    vm->err_count++;
                    vm_set_last(vm, LAST_ERROR, vm_text(vm, vm->soft_error_kind == 2 ? "killer" : "error"), 1);
                    free(parts);
                    break;
                }
                StrBuf sb; sb_init(&sb);
                for (int i = 0; i < (int)nparts; i++) {
                    if (parts[i].tag == V_ARRAY && !parts[i].u.arr->is_matrix) { sb_adds(&sb, "<array>"); continue; }
                    if (parts[i].tag == V_ARRAY || parts[i].tag == V_RECORD || parts[i].tag == V_NONE) {
                        vm_fail(vm, "print cannot show this value");
                    }
                    char *s = v_format(&parts[i], vm->precision);
                    sb_adds(&sb, s);
                    free(s);
                }
                const char *enc = enc_idx == 0xFFFFFFFFu ? NULL : const_text(vm, enc_idx);
                (void)enc;
                if (vm->host.write) {
                    vm->host.write(vm->host.userdata, sb.data ? sb.data : "", sb.len);
                    vm->host.write(vm->host.userdata, "\n", 1);
                } else {
                    fputs(sb.data ? sb.data : "", vm->out);
                    fputc('\n', vm->out);
                    fflush(vm->out);
                }
                Value txt = vm_text(vm, sb.data ? sb.data : "");
                sb_free(&sb);
                free(parts);
                vm_set_last(vm, LAST_OK, txt, 1);
                break;
            }
            case OP_ARRAY: {
                uint32_t n = rd_u32(vm, &pc);
                ArrayVal *a = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
                a->len = n;
                a->data = (double *)gc_data_alloc((size_t)(n ? n : 1) * sizeof(double), 1);
                Value *vals = xcalloc((size_t)(n ? n : 1), sizeof(Value));
                for (int i = (int)n - 1; i >= 0; i--) vals[i] = *vm_pop(vm);
                for (int i = 0; i < (int)n; i++) {
                    int ok = 1;
                    if (vm->strict && vals[i].tag == V_NONE) {
                        free(vals);
                        vm_fail(vm, "strict mode: array element is empty");
                    }
                    double d = v_as_double(&vals[i], &ok);
                    if (!ok) vm_fail(vm, "array elements must be numeric");
                    a->data[i] = d;
                }
                free(vals);
                vm_push(vm, v_array(a));
                break;
            }
            case OP_MATRIX: {
                uint32_t rows = rd_u32(vm, &pc);
                Value *rv = xcalloc((size_t)(rows ? rows : 1), sizeof(Value));
                for (int i = (int)rows - 1; i >= 0; i--) rv[i] = *vm_pop(vm);
                size_t cols = 0;
                for (int i = 0; i < (int)rows; i++) {
                    if (rv[i].tag != V_ARRAY) vm_fail(vm, "matrix rows must be arrays");
                    if (i == 0) cols = rv[i].u.arr->len;
                    else if (rv[i].u.arr->len != cols) vm_fail(vm, "matrix rows must have equal length");
                }
                ArrayVal *m = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
                m->rows = rows; m->cols = cols; m->is_matrix = 1;
                m->len = rows * cols;
                m->data = (double *)gc_data_alloc((size_t)(m->len ? m->len : 1) * sizeof(double), 1);
                for (int i = 0; i < (int)rows; i++)
                    for (size_t j = 0; j < cols; j++) m->data[i * cols + j] = rv[i].u.arr->data[j];
                free(rv);
                vm_push(vm, v_array(m));
                break;
            }
            case OP_RECORD_NEW: {
                uint32_t n = rd_u32(vm, &pc);
                RecordVal *r = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
                r->nfields = (int)n;
                r->fields = (Value *)gc_data_alloc((size_t)(n ? n : 1) * sizeof(Value), 1);
                for (int i = (int)n - 1; i >= 0; i--) r->fields[i] = *vm_pop(vm);
                if (vm->strict) {
                    for (int i = 0; i < (int)n; i++) {
                        if (r->fields[i].tag == V_NONE)
                            vm_fail(vm, "strict mode: record field is empty");
                    }
                }
                vm_push(vm, v_record(r));
                break;
            }
            case OP_FIELD_GET: {
                uint32_t idx = rd_u32(vm, &pc);
                Value rec = *vm_pop(vm);
                if (rec.tag != V_RECORD) {
                    if (vm_fail_or_warn(vm, "field access on a non-record value")) {
                        vm_push(vm, v_none());
                        break;
                    }
                }
                if ((int)idx >= rec.u.rec->nfields) {
                    if (vm_fail_or_warn(vm, "record field index out of range")) {
                        vm_push(vm, v_none());
                        break;
                    }
                }
                vm_push(vm, rec.u.rec->fields[idx]);
                break;
            }
            case OP_SET_FIELD: {
                uint32_t idx = rd_u32(vm, &pc);
                Value val = *vm_pop(vm);
                Value rec = *vm_pop(vm);
                vm_strict_check_value(vm, val, "cannot store an empty value");
                if (rec.tag != V_RECORD) {
                    if (vm_fail_or_warn(vm, "field assignment on a non-record value")) {
                        vm_push(vm, v_none());
                        break;
                    }
                }
                if ((int)idx >= rec.u.rec->nfields) {
                    if (vm_fail_or_warn(vm, "record field index out of range")) {
                        vm_push(vm, v_none());
                        break;
                    }
                }
                RecordVal *nr = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
                nr->nfields = rec.u.rec->nfields;
                nr->fields = (Value *)gc_data_alloc((size_t)(nr->nfields ? nr->nfields : 1) * sizeof(Value), 1);
                memcpy(nr->fields, rec.u.rec->fields, (size_t)nr->nfields * sizeof(Value));
                nr->fields[idx] = val;
                vm_push(vm, v_record(nr));
                break;
            }
            case OP_START_BLOCK: {
                uint32_t bidx = rd_u32(vm, &pc);
                if ((int)bidx >= vm->nfuncs) vm_fail(vm, "invalid block index");
                FuncInfo *fn = &vm->funcs[bidx];
                Ctx *bctx = (fn->flags & FUNC_FLAG_INHERIT) ? ctx_clone(vm->ctx) : ctx_new();
                vm->pc = pc;
                run_block(vm, (int)bidx, bctx, (fn->flags & FUNC_FLAG_LOOP) != 0);
                pc = vm->pc;
                const char *status = vm->last_status == LAST_STOP ? "stop" : "ok";
                free(vm->block_status[bidx]);
                vm->block_status[bidx] = xstrdup(status);
                snprintf(vm->last_block_status, sizeof(vm->last_block_status), "%s", status);
                vm->last_block_status_set = 1;
                vm_set_last(vm, vm->last_status == LAST_STOP ? LAST_STOP : LAST_OK, vm_text(vm, fn->name), 1);
                break;
            }
            case OP_DOG: {
                uint32_t name_idx = rd_u32(vm, &pc);
                uint32_t map_idx = rd_u32(vm, &pc);
                uint32_t cond_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                const char *status = NULL;
                if (strcmp(name, "status") == 0) {
                    status = vm->last_block_status_set ? vm->last_block_status : NULL;
                } else {
                    int fi = find_func(vm, name, 1);
                    if (fi < 0) vm_fail(vm, "dog refers to unknown execution block '%s'", name);
                    status = vm->block_status[fi] ? vm->block_status[fi] : "idle";
                }
                if (!status) status = "error";
                if (map_idx != 0xFFFFFFFFu) {
                    const char *map = const_text(vm, map_idx);
                    /* "a:b,c:d" */
                    char *copy = xstrdup(map);
                    char *accepted = NULL, *outcome = NULL;
                    for (char *tok = strtok(copy, ","); tok; tok = strtok(NULL, ",")) {
                        char *colon = strchr(tok, ':');
                        if (!colon) continue;
                        *colon = 0;
                        char *acc = str_trim(tok);
                        char *outc = str_trim(colon + 1);
                        if (str_ieq(acc, "pass")) { free(acc); acc = xstrdup("ok"); }
                        if (str_ieq(status, acc)) { accepted = acc; outcome = outc; break; }
                        free(acc); free(outc);
                    }
                    if (!accepted) {
                        vm_fail(vm, "Loop_Deadlock: dog(%s) status '%s' is not in whitelist", name, status);
                    }
                    int out_status = LAST_OK;
                    if (str_ieq(outcome, "error")) out_status = LAST_ERROR;
                    else if (str_ieq(outcome, "stop")) out_status = LAST_STOP;
                    vm_set_last(vm, out_status, vm_text(vm, status), 1);
                } else {
                    const char *cond = const_text(vm, cond_idx);
                    if (!str_ieq(status, cond))
                        vm_fail(vm, "Loop_Deadlock: dog(%s) expected '%s', last block status was '%s'", name, cond, status);
                    vm_set_last(vm, LAST_OK, vm_text(vm, status), 1);
                }
                break;
            }
            case OP_KILL: {
                uint32_t name_idx = rd_u32(vm, &pc);
                int force = vm->code[pc++];
                const char *name = const_text(vm, name_idx);
                VarDef *v = vm_find_var(vm->ctx, name);
                if (v) {
                    if (force) vm_wipe_value(v->value);
                    v->state = 2;
                }
                vm_set_last(vm, LAST_OK, v_none(), 0);
                break;
            }
            case OP_SLEEP: {
                int64_t bits = rd_i64(vm, &pc);
                double seconds;
                memcpy(&seconds, &bits, 8);
                if (seconds > 0) {
                    long remaining = (long)(seconds * 1000.0);
                    while (remaining > 0 && !vm->stop_requested) {
                        long step = remaining > 50 ? 50 : remaining;
                        sleep_ms(step);
                        remaining -= step;
                    }
                    if (vm->stop_requested) { vm->stopped = 1; vm->pc = pc; return 0; }
                }
                vm_set_last(vm, LAST_OK, v_none(), 0);
                break;
            }
            case OP_EXIT: {
                uint32_t code = rd_u32(vm, &pc);
                vm->exiting = 1;
                vm->exit_code = (int)code;
                vm->pc = pc;
                return 0;
            }
            case OP_BASH: {
                uint32_t name_idx = rd_u32(vm, &pc);
                uint32_t cmd_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                const char *cmd = const_text(vm, cmd_idx);
                if (!vm->allow_external_commands) vm_fail(vm, "external command execution is disabled");
                if (vm->host.exec) {
                    char hbuf[4096];
                    size_t hlen = 0;
                    int hrc = vm->host.exec(vm->host.userdata, cmd, hbuf, sizeof(hbuf), &hlen);
                    if (hlen >= sizeof(hbuf)) hlen = sizeof(hbuf) - 1;
                    hbuf[hlen] = 0;
                    while (hlen > 0 && (hbuf[hlen - 1] == '\n' || hbuf[hlen - 1] == '\r')) hbuf[--hlen] = 0;
                    vm_set_var(vm->ctx, name, vm_text(vm, hbuf), NULL);
                    vm_set_last(vm, hrc == 0 ? LAST_OK : LAST_ERROR, vm_text(vm, hbuf), 1);
                    break;
                }
                FILE *p = popen(cmd, "r");
                if (!p) { vm_set_last(vm, LAST_ERROR, vm_text(vm, "external command failed"), 1); break; }
                StrBuf sb; sb_init(&sb);
                char buf[512];
                while (fgets(buf, sizeof(buf), p)) sb_adds(&sb, buf);
                int rc = pclose(p);
                while (sb.len > 0 && (sb.data[sb.len - 1] == '\n' || sb.data[sb.len - 1] == '\r')) sb.data[--sb.len] = 0;
                vm_set_var(vm->ctx, name, vm_text(vm, sb.data ? sb.data : ""), NULL);
                vm_set_last(vm, rc == 0 ? LAST_OK : LAST_ERROR, vm_text(vm, sb.data ? sb.data : ""), 1);
                sb_free(&sb);
                break;
            }
            case OP_ASK: {
                uint32_t name_idx = rd_u32(vm, &pc);
                uint32_t prompt_idx = rd_u32(vm, &pc);
                vm->code[pc++]; /* secret */
                const char *name = const_text(vm, name_idx);
                (void)prompt_idx;
                if (vm->no_input) vm_fail(vm, "ask requires input but --no-input was given");
                char buf[1024];
                int got_line;
                if (vm->host.read_line) {
                    buf[0] = 0;
                    got_line = vm->host.read_line(vm->host.userdata, buf, sizeof(buf));
                    buf[sizeof(buf) - 1] = 0;
                } else {
                    got_line = fgets(buf, sizeof(buf), stdin) != NULL;
                }
                if (got_line) {
                    size_t n = strlen(buf);
                    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
                    vm_set_var(vm->ctx, name, vm_text(vm, buf), NULL);
                }
                vm_set_last(vm, LAST_OK, v_none(), 0);
                break;
            }
            case OP_JUMP: {
                uint32_t line = rd_u32(vm, &pc);
                size_t target = (size_t)-1;
                for (int i = 0; i < vm->nlines; i++) {
                    if (vm->lines[i].line == line && vm->lines[i].pc < vm->code_len) { target = vm->lines[i].pc; break; }
                }
                if (target == (size_t)-1) vm_fail(vm, "jump target line %u is not a direct statement in this execution block", line);
                pc = target;
                break;
            }
            case OP_REQUIRE_OK: {
                uint32_t step = rd_u32(vm, &pc);
                if (vm->last_status == LAST_ERROR) {
                    char label[128];
                    if (step) snprintf(label, sizeof(label), "HOP step %u failed", step);
                    else snprintf(label, sizeof(label), "previous step failed");
                    vm_fail(vm, "%s: previous step reported error", label);
                }
                break;
            }
            case OP_TAPE_CREATE: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                Ctx *ctx = vm->ctx;
                if (vm_find_tape(ctx, name)) break;
                if (ctx->ntapes == ctx->tapes_cap) { ctx->tapes_cap = ctx->tapes_cap ? ctx->tapes_cap * 2 : 8; ctx->tapes = xrealloc(ctx->tapes, (size_t)ctx->tapes_cap * sizeof(TapeDef)); }
                TapeDef *t = &ctx->tapes[ctx->ntapes++];
                t->name = xstrdup(name);
                t->cur = xcalloc(1, sizeof(TapeCell));
                vm_set_last(vm, LAST_OK, v_none(), 0);
                break;
            }
            case OP_TAPE_WRITE: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                Value v = *vm_pop(vm);
                int64_t sym = want_int(vm, v);
                if (sym < 0 || sym > 255) vm_fail(vm, "tape symbol must be 0..255");
                TapeDef *t = vm_find_tape(vm->ctx, name);
                if (!t) vm_fail(vm, "tape '%s' is not declared", name);
                t->cur->symbol = (int)sym;
                vm_set_last(vm, LAST_OK, v_none(), 0);
                break;
            }
            case OP_TAPE_READ: {
                uint32_t name_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                TapeDef *t = vm_find_tape(vm->ctx, name);
                if (!t) vm_fail(vm, "tape '%s' is not declared", name);
                vm_push(vm, v_int(t->cur->symbol));
                break;
            }
            case OP_TAPE_MOVE: {
                uint32_t name_idx = rd_u32(vm, &pc);
                uint8_t dir = vm->code[pc++];
                const char *tname = const_text(vm, name_idx);
                TapeDef *t = vm_find_tape(vm->ctx, tname);
                if (!t) vm_fail(vm, "tape '%s' is not declared", tname);
                if (dir == 0) {
                    if (!t->cur->left) { t->cur->left = xcalloc(1, sizeof(TapeCell)); t->cur->left->right = t->cur; }
                    t->cur = t->cur->left;
                } else {
                    if (!t->cur->right) { t->cur->right = xcalloc(1, sizeof(TapeCell)); t->cur->right->left = t->cur; }
                    t->cur = t->cur->right;
                }
                vm_set_last(vm, LAST_OK, v_none(), 0);
                break;
            }
            case OP_GC_PIN: { uint32_t idx = rd_u32(vm, &pc); vm_gc_pin(vm, const_text(vm, idx)); break; }
            case OP_GC_UNPIN: { uint32_t idx = rd_u32(vm, &pc); vm_gc_unpin(vm, const_text(vm, idx)); break; }
            case OP_THE_WORLD: { uint8_t wop = vm->code[pc++]; vm_gc_world(vm, (int)wop); break; }
            case OP_LOCK_BEGIN: { rd_u32(vm, &pc); rd_u32(vm, &pc); vm->lock_depth++; break; }
            case OP_LOCK_END: { if (vm->lock_depth > 0) vm->lock_depth--; break; }
            case OP_PROTON: {
                uint32_t chain_idx = rd_u32(vm, &pc);
                uint32_t blocks_idx = rd_u32(vm, &pc);
                const char *chain = const_text(vm, chain_idx);
                const char *blocks = const_text(vm, blocks_idx);
                if (vm->nchains == vm->chains_cap) { vm->chains_cap = vm->chains_cap ? vm->chains_cap * 2 : 8; vm->chains = xrealloc(vm->chains, (size_t)vm->chains_cap * sizeof(Chain)); }
                vm->chains[vm->nchains].name = xstrdup(chain);
                vm->chains[vm->nchains].blocks = xstrdup(blocks);
                vm->nchains++;
                vm_set_last(vm, LAST_OK, vm_text(vm, chain), 1);
                break;
            }
            case OP_NUCLEAR_REACTOR: {
                uint32_t parent_idx = rd_u32(vm, &pc);
                uint32_t chain_idx = rd_u32(vm, &pc);
                const char *parent = const_text(vm, parent_idx);
                const char *chain = const_text(vm, chain_idx);
                (void)parent;
                Chain *ch = NULL;
                for (int i = 0; i < vm->nchains; i++) if (strcmp(vm->chains[i].name, chain) == 0) { ch = &vm->chains[i]; break; }
                if (!ch) vm_fail(vm, "unknown execution chain '%s'", chain);
                vm->pc = pc;
                char *copy = xstrdup(ch->blocks);
                int first = 1;
                for (char *tok = strtok(copy, ","); tok; tok = strtok(NULL, ",")) {
                    char *bname = str_trim(tok);
                    int fi = find_func(vm, bname, 1);
                    if (fi < 0) { free(bname); break; }
                    FuncInfo *fn = &vm->funcs[fi];
                    Ctx *bctx;
                    if (fn->flags & FUNC_FLAG_INHERIT) bctx = vm->ctx; /* shared parent context */
                    else bctx = ctx_new();
                    run_block(vm, fi, bctx, (fn->flags & FUNC_FLAG_LOOP) != 0);
                    const char *status = vm->last_status == LAST_STOP ? "stop" : "ok";
                    free(vm->block_status[fi]);
                    vm->block_status[fi] = xstrdup(status);
                    snprintf(vm->last_block_status, sizeof(vm->last_block_status), "%s", status);
                    vm->last_block_status_set = 1;
                    vm_set_last(vm, vm->last_status == LAST_STOP ? LAST_STOP : LAST_OK, vm_text(vm, fn->name), 1);
                    if (first) first = 0;
                    free(bname);
                }
                free(copy);
                break;
            }
            case OP_NEUTRON: { rd_u32(vm, &pc); rd_u32(vm, &pc); break; }
            case OP_NBOMB: {
                uint32_t tgt_idx = rd_u32(vm, &pc);
                uint8_t all = vm->code[pc++];
                const char *target = const_text(vm, tgt_idx);
                if (all) {
                    for (int i = 0; i < vm->nfuncs; i++) {
                        if (vm->funcs[i].flags & FUNC_FLAG_BLOCK) {
                            free(vm->block_status[i]);
                            vm->block_status[i] = xstrdup("stopped");
                        }
                    }
                } else {
                    int fi = find_func(vm, target, 1);
                    if (fi >= 0) { free(vm->block_status[fi]); vm->block_status[fi] = xstrdup("stopped"); }
                }
                break;
            }
            case OP_CALLDLL: {
                uint32_t lib_idx = rd_u32(vm, &pc);
                const char *lib = const_text(vm, lib_idx);
                vm_set_last(vm, LAST_OK, vm_dll_calldll(vm, lib), 1);
                break;
            }
            case OP_CDLL: {
                uint8_t dll_op = vm->code[pc++];
                uint32_t lib_idx = rd_u32(vm, &pc);
                uint32_t func_idx = rd_u32(vm, &pc);
                uint32_t dll_argc = rd_u32(vm, &pc);
                const char *lib = const_text(vm, lib_idx);
                const char *func = const_text(vm, func_idx);
                Value *dargs = dll_argc ? xcalloc(dll_argc, sizeof(Value)) : NULL;
                for (int i = (int)dll_argc - 1; i >= 0; i--) dargs[i] = *vm_pop(vm);
                Value dres;
                if (dll_op == 0) dres = vm_dll_cdll_status(vm, lib);
                else if (dll_op == 2) dres = vm_dll_cdll_out(vm, lib);
                else dres = vm_dll_come(vm, lib, func, dargs, (int)dll_argc);
                free(dargs);
                vm_set_last(vm, LAST_OK, dres, 1);
                break;
            }
            case OP_EXTERN: {
                uint32_t name_idx = rd_u32(vm, &pc);
                uint32_t params_idx = rd_u32(vm, &pc);
                uint32_t ret_idx = rd_u32(vm, &pc);
                uint32_t sym_idx = rd_u32(vm, &pc);
                vm_register_extern(vm, const_text(vm, name_idx), const_text(vm, params_idx),
                                   const_text(vm, ret_idx), const_text(vm, sym_idx));
                break;
            }
            case OP_BLOCK_END: {
                vm->pc = pc;
                if (until_ret) { *ret_out = v_none(); return 0; }
                return 0;
            }
            case OP_CONCAT: {
                uint32_t n = rd_u32(vm, &pc);
                Value *vals = xcalloc((size_t)(n ? n : 1), sizeof(Value));
                for (int i = (int)n - 1; i >= 0; i--) vals[i] = *vm_pop(vm);
                if (vm->strict) {
                    for (int i = 0; i < (int)n; i++) {
                        if (vals[i].tag == V_NONE) {
                            free(vals);
                            vm_fail(vm, "strict mode: cannot concatenate an empty value");
                        }
                    }
                }
                StrBuf sb; sb_init(&sb);
                for (int i = 0; i < (int)n; i++) {
                    char *s = v_to_string(&vals[i], vm->precision);
                    sb_adds(&sb, s);
                    free(s);
                }
                free(vals);
                vm_push(vm, vm_text(vm, sb.data ? sb.data : ""));
                sb_free(&sb);
                break;
            }
            case OP_MATH_MODE: { vm->math_mode = vm->code[pc++]; break; }
            case OP_SET_ENCODING: {
                uint32_t name_idx = rd_u32(vm, &pc);
                uint32_t enc_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                const char *enc = const_text(vm, enc_idx);
                VarDef *v = vm_find_var(vm->ctx, name);
                if (!v) {
                    v = vm_set_var(vm->ctx, name, v_none(), enc);
                    v->state = 0;
                } else {
                    free(v->encoding);
                    v->encoding = xstrdup(enc);
                }
                break;
            }
            case OP_MATCH_STATUS: {
                uint32_t exp_idx = rd_u32(vm, &pc);
                const char *expected = const_text(vm, exp_idx);
                const char *actual = vm->last_status == LAST_OK ? "ok" : vm->last_status == LAST_STOP ? "stop" : "error";
                vm_push(vm, v_int(str_ieq(actual, expected) ? 1 : 0));
                break;
            }
            case OP_MATCH_LAST_VALUE: {
                uint32_t exp_idx = rd_u32(vm, &pc);
                const char *expected = const_text(vm, exp_idx);
                int match = 0;
                if (vm->last_has) match = v_equals_text(&vm->last_value, expected, vm->precision);
                vm_push(vm, v_int(match));
                break;
            }
            case OP_MATCH_GLOBAL: {
                uint32_t name_idx = rd_u32(vm, &pc);
                uint32_t exp_idx = rd_u32(vm, &pc);
                const char *name = const_text(vm, name_idx);
                const char *expected = const_text(vm, exp_idx);
                VarDef *v = vm_find_var(vm->ctx, name);
                int match = 0;
                if (v && v->state == 2) match = str_ieq("killer", expected);
                else if (v && v->state == 1) match = v_equals_text(&v->value, expected, vm->precision);
                vm_push(vm, v_int(match));
                break;
            }
            case OP_TRY_ENTER: {
                uint32_t catch_pc = rd_u32(vm, &pc);
                uint32_t finally_pc = rd_u32(vm, &pc);
                if (vm->ntrap < 64) {
                    Trap *t = &vm->traps[vm->ntrap++];
                    t->catch_pc = catch_pc; t->finally_pc = finally_pc;
                    t->sp = vm->sp; t->nframes = vm->nframes; t->ctx = vm->ctx; t->pc = pc;
                }
                break;
            }
            case OP_TRY_LEAVE: { if (vm->ntrap > 0) vm->ntrap--; break; }
            case OP_LOAD_INDEX: {
                Value iv = *vm_pop(vm);
                Value av = *vm_pop(vm);
                if (av.tag != V_ARRAY) {
                    if (vm_fail_or_warn(vm, "array index requires an array value")) { vm_push(vm, v_none()); break; }
                }
                int64_t idx = 0;
                if (iv.tag == V_INT) idx = iv.u.i;
                else {
                    int ok = 1;
                    double d = v_as_double(&iv, &ok);
                    if (!ok) {
                        if (vm_fail_or_warn(vm, "array index expects a numeric value")) { vm_push(vm, v_none()); break; }
                    }
                    if (!isfinite(d) || d != floor(d)) {
                        if (vm_fail_or_warn(vm, "array index expects an integer")) { vm_push(vm, v_none()); break; }
                    }
                    if (d < -9.2233720368547758e18 || d >= 9.2233720368547758e18) {
                        if (vm_fail_or_warn(vm, "array index out of range")) { vm_push(vm, v_none()); break; }
                    }
                    idx = (int64_t)d;
                }
                ArrayVal *a = av.u.arr;
                if (idx < 0 || (size_t)idx >= a->len) {
                    if (vm_fail_or_warn(vm, "array index out of range")) { vm_push(vm, v_none()); break; }
                }
                vm_push(vm, v_float(a->data[idx]));
                break;
            }
            case OP_STORE_INDEX: {
                Value vv = *vm_pop(vm);
                Value iv = *vm_pop(vm);
                Value av = *vm_pop(vm);
                if (av.tag != V_ARRAY) {
                    if (vm_fail_or_warn(vm, "array index requires an array value")) break;
                }
                int64_t idx = 0;
                if (iv.tag == V_INT) idx = iv.u.i;
                else {
                    int ok = 1;
                    double d = v_as_double(&iv, &ok);
                    if (!ok) {
                        if (vm_fail_or_warn(vm, "array index expects a numeric value")) break;
                    }
                    if (!isfinite(d) || d != floor(d)) {
                        if (vm_fail_or_warn(vm, "array index expects an integer")) break;
                    }
                    if (d < -9.2233720368547758e18 || d >= 9.2233720368547758e18) {
                        if (vm_fail_or_warn(vm, "array index out of range")) break;
                    }
                    idx = (int64_t)d;
                }
                vm_strict_check_value(vm, vv, "array element is empty");
                int ok = 1;
                double v = v_as_double(&vv, &ok);
                if (!ok) {
                    if (vm_fail_or_warn(vm, "array elements must be numeric")) break;
                }
                ArrayVal *a = av.u.arr;
                if (idx < 0 || (size_t)idx >= a->len) {
                    if (vm_fail_or_warn(vm, "array index out of range")) break;
                }
                a->data[idx] = v;
                break;
            }
            default:
                vm->pc = pc;
                vm_fail(vm, "unknown opcode %d", op);
        }
        if (one_step) {
            vm->pc = pc;
            return 0;
        }
    }
}

/* ============================================================
 * v12 Tabby Cat: AOT 后端运行时辅助
 *
 * 每条辅助的语义与 exec_loop 里同名 case 完全一致（包括 vm_fail 的报错文案），
 * 这样 AOT 生成的机器码可以把「简单操作」直接调辅助、其余走 vm_exec_one 单步解释，
 * 而所有语法（文本/数组/记录/tape/try/dog/block/DLL/…）仍由解释器实现兜底。
 * ============================================================ */

int vm_exec_one(Vm *vm) {
    if (vm->gc_due) vm_gc_maybe(vm);
    exec_loop(vm, 0, NULL, 1);
    return 0;
}

Value vm_op_binary(Vm *vm, int op, Value a, Value b) { return op_binary(vm, op, a, b); }

void vm_do_binary(Vm *vm, int op) {
    if (vm->gc_due) vm_gc_maybe(vm);
    if (op == OP_NEG) {
        Value a = *vm_pop(vm);
        vm_push(vm, op_binary(vm, OP_NEG, a, a));
        return;
    }
    if (op == OP_BITNOT) {
        Value a = *vm_pop(vm);
        vm_push(vm, op_bitnot(vm, a));
        return;
    }
    Value b = *vm_pop(vm);
    Value a = *vm_pop(vm);
    vm_push(vm, op_binary(vm, op, a, b));
}

void vm_do_logic(Vm *vm, int op) {
    if (op == OP_NOT) {
        Value a = *vm_pop(vm);
        vm_push(vm, v_int(!v_truthy(&a)));
        return;
    }
    Value b = *vm_pop(vm);
    Value a = *vm_pop(vm);
    if (op == OP_AND) vm_push(vm, v_int(v_truthy(&a) && v_truthy(&b)));
    else vm_push(vm, v_int(v_truthy(&a) || v_truthy(&b)));
}

void vm_do_load_local(Vm *vm, uint32_t slot) {
    if (vm->nframes <= 0) vm_fail(vm, "local slot outside function");
    Frame *f = &vm->frames[vm->nframes - 1];
    if ((int)slot >= f->nlocals) vm_fail(vm, "local slot out of range");
    Value lv = f->locals[slot];
    vm_strict_check_value(vm, lv, "local variable is empty");
    vm_push(vm, lv);
}

void vm_do_store_local(Vm *vm, uint32_t slot) {
    if (vm->nframes <= 0) vm_fail(vm, "local slot outside function");
    Frame *f = &vm->frames[vm->nframes - 1];
    if ((int)slot >= f->nlocals) vm_fail(vm, "local slot out of range");
    Value lv = *vm_pop(vm);
    vm_strict_check_value(vm, lv, "cannot store an empty value");
    f->locals[slot] = lv;
}

void vm_do_load_upval(Vm *vm, uint32_t slot) {
    if (vm->nframes < 2) vm_fail(vm, "no parent frame");
    Frame *f = &vm->frames[vm->nframes - 1];
    if (!f->parent) vm_fail(vm, "nested function has no parent frame");
    if ((int)slot >= f->parent->nlocals) vm_fail(vm, "upvalue slot out of range");
    Value uv = f->parent->locals[slot];
    vm_strict_check_value(vm, uv, "local variable is empty");
    vm_push(vm, uv);
}

void vm_do_store_upval(Vm *vm, uint32_t slot) {
    Frame *f = &vm->frames[vm->nframes - 1];
    if (!f->parent || (int)slot >= f->parent->nlocals) vm_fail(vm, "upvalue slot out of range");
    Value uv = *vm_pop(vm);
    vm_strict_check_value(vm, uv, "cannot store an empty value");
    f->parent->locals[slot] = uv;
}

void vm_do_load_global(Vm *vm, uint32_t name_idx) {
    const char *name = const_text(vm, name_idx);
    VarDef *v = vm_find_var(vm->ctx, name);
    if (!v || v->state != 1) {
        if (vm_fail_or_warn(vm, "invalid math expression: variable '%s' is not available", name)) {
            vm_push(vm, v_none());
            return;
        }
    }
    vm_strict_check_value(vm, v->value, "global variable is empty");
    vm_push(vm, v->value);
}

void vm_do_load_global_soft(Vm *vm, uint32_t name_idx) {
    const char *name = const_text(vm, name_idx);
    VarDef *v = vm_find_var(vm->ctx, name);
    if (vm->strict) {
        if (!v || v->state != 1) vm_fail(vm, "strict mode: global variable '%s' is not available", name);
        vm_strict_check_value(vm, v->value, "global variable is empty");
        vm_push(vm, v->value);
        return;
    }
    if (!v) {
        if (vm->tolerant) vm_warn(vm, "invalid math expression: variable '%s' is not available", name);
        vm->soft_error_kind = 1; vm_push(vm, v_none());
    } else if (v->state == 2) {
        if (vm->tolerant) vm_warn(vm, "invalid math expression: variable '%s' is not available", name);
        vm->soft_error_kind = 2; vm_push(vm, v_none());
    } else if (v->state != 1) {
        if (vm->tolerant) vm_warn(vm, "invalid math expression: variable '%s' is not available", name);
        vm->soft_error_kind = 1; vm_push(vm, v_none());
    } else vm_push(vm, v->value);
}

void vm_do_store_global(Vm *vm, uint32_t name_idx) {
    const char *name = const_text(vm, name_idx);
    Value v = *vm_pop(vm);
    vm_strict_check_value(vm, v, "cannot store an empty value");
    VarDef *existing = vm_find_var(vm->ctx, name);
    vm_set_var(vm->ctx, name, v, existing ? existing->encoding : NULL);
    vm_set_last(vm, LAST_OK, v, 1);
}

void vm_do_delete_global(Vm *vm, uint32_t name_idx) {
    const char *name = const_text(vm, name_idx);
    VarDef *v = vm_find_var(vm->ctx, name);
    if (v) v->state = 2;
    vm_set_last(vm, LAST_OK, v_none(), 0);
}

void vm_do_load_last(Vm *vm) {
    if (!vm->last_has) {
        if (vm_fail_or_warn(vm, "up has no value on the previous line")) {
            vm_push(vm, v_none());
            return;
        }
    }
    vm_push(vm, vm->last_value);
}

void vm_do_load_tape(Vm *vm, uint32_t name_idx) {
    const char *name = const_text(vm, name_idx);
    TapeDef *t = vm_find_tape(vm->ctx, name);
    if (!t) vm_fail(vm, "tape '%s' is not declared", name);
    vm_push(vm, v_int(t->cur ? t->cur->symbol : 0));
}

void vm_do_set_last(Vm *vm) {
    Value v = *vm_pop(vm);
    v = validate_result(vm, v);
    vm_set_last(vm, LAST_OK, v, 1);
}

void vm_do_set_last_status(Vm *vm, uint32_t status) {
    vm_set_last(vm, (int)status, v_none(), 0);
}

void vm_do_set_last_none(Vm *vm) {
    vm_set_last(vm, LAST_OK, v_none(), 0);
}

void vm_do_match_status(Vm *vm, uint32_t exp_idx) {
    const char *expected = const_text(vm, exp_idx);
    const char *actual = vm->last_status == LAST_OK ? "ok" : vm->last_status == LAST_STOP ? "stop" : "error";
    vm_push(vm, v_int(str_ieq(actual, expected) ? 1 : 0));
}

/* 建调用帧但不执行函数体（AOT 里用 dispatch 进入被调函数，不用 native call）。
 * 返回函数索引；不是用户函数时返回 -1，由调用方回退到 vm_exec_one。
 * 调用前调用方必须已经把 vm->pc 设成 CALL 的下一条指令（帧里记作 ret_pc）。 */
int vm_do_call_begin(Vm *vm, uint32_t name_idx, uint32_t argc) {
    if (vm->gc_due) vm_gc_maybe(vm);
    const char *name = const_text(vm, name_idx);
    int fi = -1;
    BuiltinFn cb = NULL;
    if (vm_resolve_call(vm, name_idx, &fi, &cb) != 1) return -1;
    if ((int)argc > (int)vm->funcs[fi].argc || (vm->strict && (int)vm->funcs[fi].argc != (int)argc))
        vm_fail(vm, "function '%s' expects %u argument(s), got %u", name, vm->funcs[fi].argc, argc);
    if (vm->call_depth >= 1024) vm_fail(vm, "function recursion depth exceeded");
    FuncInfo *fn = &vm->funcs[fi];
    int grew_frames = 0;
    if (vm->nframes == vm->frames_cap) {
        vm->frames_cap = vm->frames_cap ? vm->frames_cap * 2 : 64;
        vm->frames = xrealloc(vm->frames, (size_t)vm->frames_cap * sizeof(Frame));
        grew_frames = 1;
    }
    int frame_idx = vm->nframes;
    Frame *f = &vm->frames[vm->nframes++];
    memset(f, 0, sizeof(*f));
    f->nlocals = (int)fn->locals;
    f->func_index = fi;
    f->ret_pc = vm->pc;
    frame_locals_alloc(vm, f, (int)fn->locals);
    if (grew_frames) frame_refresh_parents(vm);
    else frame_set_parent(vm, frame_idx);
    for (int i = (int)argc - 1; i >= 0; i--) {
        Value a = *vm_pop(vm);
        if (vm->strict && a.tag == V_NONE) vm_fail(vm, "strict mode: call argument is empty");
        if (i < (int)fn->argc) f->locals[i] = a;
    }
    vm->call_depth++;
    vm->pc = fn->entry;
    return fi;
}

/* v18: AOT direct call fast path.  The function index and parameter count are
 * resolved at compile time; only the runtime guards remain (argument count,
 * recursion depth, frame allocation).  Returns 1 and updates vm->pc to the
 * callee entry on success; returns -1 when the call cannot be handled directly
 * (the caller falls back to vm_do_call_begin / the interpreter). */
int vm_do_call_direct(Vm *vm, uint32_t fi, uint32_t argc) {
    if (!vm || fi >= (uint32_t)vm->nfuncs) return -1;
    if (vm->gc_due) vm_gc_maybe(vm);
    FuncInfo *fn = &vm->funcs[fi];
    if ((int)argc > (int)fn->argc || (vm->strict && (int)fn->argc != (int)argc)) return -1;
    if (vm->call_depth >= 1024) return -1;
    if (!vm->stop_requested && (int)argc == (int)fn->argc && argc <= 3) {
        Value r;
        if (funcjit_call_value(vm, fi, &vm->stack[vm->sp - (int)argc], (int)argc, &r)) {
            vm->sp -= (int)argc;
            vm_push(vm, r);
            return 1;
        }
    }
    if (vm->strict) {
        for (uint32_t i = 0; i < argc && i < (uint32_t)vm->sp; i++) {
            if (vm->stack[vm->sp - 1 - (int)i].tag == V_NONE) return -1;
        }
    }
    int grew_frames = 0;
    if (vm->nframes == vm->frames_cap) {
        vm->frames_cap = vm->frames_cap ? vm->frames_cap * 2 : 64;
        vm->frames = xrealloc(vm->frames, (size_t)vm->frames_cap * sizeof(Frame));
        grew_frames = 1;
    }
    int frame_idx = vm->nframes;
    Frame *f = &vm->frames[vm->nframes++];
    memset(f, 0, sizeof(*f));
    f->nlocals = (int)fn->locals;
    f->func_index = (int)fi;
    f->ret_pc = vm->pc;
    frame_locals_alloc(vm, f, (int)fn->locals);
    if (grew_frames) frame_refresh_parents(vm);
    else frame_set_parent(vm, frame_idx);
    for (int i = (int)argc - 1; i >= 0; i--) {
        Value a = *vm_pop(vm);
        if (vm->strict && a.tag == V_NONE) vm_fail(vm, "strict mode: call argument is empty");
        if (i < (int)fn->argc) f->locals[i] = a;
    }
    vm->call_depth++;
    vm->pc = fn->entry;
    return 1;
}

/* OP_RET / OP_RET_NONE：弹帧并把返回值压回调用者栈；返回下一条指令的 pc。
 * 顶层（没有帧）时与解释器 until_ret=0 的行为一致：只弹出值，继续下一条指令。 */
uint32_t vm_do_ret(Vm *vm, int has_value) {
    if (vm->gc_due) vm_gc_maybe(vm);
    Value r = v_none();
    if (has_value) r = *vm_pop(vm);
    if (vm->nframes > 0) {
        Frame *f = &vm->frames[vm->nframes - 1];
        size_t ret_pc = f->ret_pc;
        vm->locals_pool_used = f->locals_base;
        vm->nframes--;
        if (vm->call_depth > 0) vm->call_depth--;
        vm_push(vm, r);
        vm->pc = ret_pc;
        return (uint32_t)ret_pc;
    }
    return (uint32_t)vm->pc;
}

/* ============================================================
 * Loader
 * ============================================================ */
static void free_vm_partial(Vm *vm);

Vm *vm_load(const unsigned char *data, size_t len, char **err) {
    if (err) *err = NULL;
    CbcImage img;
    char *ierr = NULL;
    if (!cbc_open(data, len, &img, &ierr)) {
        if (err) *err = ierr ? ierr : xstrdup("invalid bytecode");
        else free(ierr);
        return NULL;
    }
    Vm *vm = xcalloc(1, sizeof(Vm));
    memcpy(vm->data = xmalloc(len), data, len);
    vm->data_len = len;
    unsigned char *h = vm->data;
    memcpy(vm->hdr.magic, h, 4);
    vm->hdr.version = (uint16_t)img.version;
    vm->hdr.flags = img.flags;
    vm->hdr.caps = img.caps;
    vm->hdr.target = img.target;
    vm->hdr.math_mode = img.math_mode;
    vm->hdr.precision = img.precision;
    vm->hdr.cpu_tier = img.cpu_tier;
    vm->hdr.entry_pc = img.entry_pc;
    vm->hdr.const_count = img.const_count;
    vm->hdr.code_count = img.code_count;
    vm->hdr.local_max = img.local_max;
    vm->hdr.stack_max = img.stack_max;
    vm->hdr.func_count = img.func_count;
    vm->hdr.line_table_off = img.line_table_off;
    vm->hdr.line_count = img.line_count;
    vm->hdr.const_off = img.const_off;
    vm->hdr.code_off = img.code_off;
    vm->hdr.func_off = img.func_off;
    vm->hdr.crc32 = img.crc32;
    vm->types_off = img.types_off;
    vm->types_size = img.types_size;
    vm->has_types = img.has_types;
    vm->threads_req = (int)img.flags2;
    uint8_t host_target =
#ifdef _WIN32
        TARGET_WIN64;
#else
        TARGET_LINUX64;
#endif
    /* v12.1: TARGET_PORTABLE bytecode runs anywhere; a host-stamped one must match. */
    if (vm->hdr.target != TARGET_PORTABLE && vm->hdr.target != host_target) {
        if (err) *err = xstrdup("this bytecode was compiled for a different platform target "
                                "(use a portable build, or rebuild with --target host on this platform)");
        free_vm_partial(vm);
        return NULL;
    }
    if (img.legacy && !getenv("COSMIC_NO_DEPRECATION") && !getenv("COSMIC_QUIET")) {
        static int legacy_warned = 0;
        if (!legacy_warned) {
            legacy_warned = 1;
            fprintf(stderr, "warning: CBC1 bytecode is in ESU legacy mode; rebuild as CBC2\n");
        }
    }
    if ((size_t)vm->hdr.code_off + vm->hdr.code_count > len || vm->hdr.const_off > len || vm->hdr.func_off > len || vm->hdr.line_table_off > len) {
        if (err) *err = xstrdup("corrupt bytecode layout");
        free_vm_partial(vm);
        return NULL;
    }
    vm->const_count = vm->hdr.const_count;
    vm->const_off = xcalloc((size_t)(vm->const_count ? vm->const_count : 1), sizeof(uint32_t));
    {
        size_t pos = vm->hdr.const_off;
        size_t const_end = vm->hdr.func_off < vm->hdr.code_off ? vm->hdr.func_off : vm->hdr.code_off;
        if (vm->hdr.line_table_off > vm->hdr.const_off && vm->hdr.line_table_off < const_end) const_end = vm->hdr.line_table_off;
        for (uint32_t i = 0; i < vm->const_count; i++) {
            if (pos >= len) { if (err) *err = xstrdup("corrupt const pool"); free_vm_partial(vm); return NULL; }
            vm->const_off[i] = (uint32_t)pos;
            unsigned char tag = vm->data[pos++];
            if (tag == CONST_I64) pos += 8;
            else if (tag == CONST_F64) pos += 8;
            else { uint32_t n = cbc_get_u32(vm->data + pos); pos += 4 + n; }
            if (pos > len) { if (err) *err = xstrdup("corrupt const pool"); free_vm_partial(vm); return NULL; }
        }
    }
    vm->nlines = (int)vm->hdr.line_count;
    vm->lines = xcalloc((size_t)(vm->nlines ? vm->nlines : 1), sizeof(vm->lines[0]));
    for (int i = 0; i < vm->nlines; i++) {
        size_t off = vm->hdr.line_table_off + (size_t)i * 8;
        vm->lines[i].pc = cbc_get_u32(vm->data + off);
        vm->lines[i].line = cbc_get_u32(vm->data + off + 4);
    }
    vm->nfuncs = (int)vm->hdr.func_count;
    vm->funcs = xcalloc((size_t)(vm->nfuncs ? vm->nfuncs : 1), sizeof(FuncInfo));
    vm->block_status = xcalloc((size_t)(vm->nfuncs ? vm->nfuncs : 1), sizeof(char *));
    for (int i = 0; i < vm->nfuncs; i++) {
        size_t off = vm->hdr.func_off + (size_t)i * 24;
        vm->funcs[i].name = (char *)const_text(vm, cbc_get_u32(vm->data + off));
        vm->funcs[i].entry = cbc_get_u32(vm->data + off + 4);
        vm->funcs[i].argc = cbc_get_u32(vm->data + off + 8);
        vm->funcs[i].locals = cbc_get_u32(vm->data + off + 12);
        vm->funcs[i].flags = cbc_get_u32(vm->data + off + 16);
        vm->funcs[i].parent_func = cbc_get_u32(vm->data + off + 20);
    }
    vm->code = vm->data + vm->hdr.code_off;
    vm->code_len = vm->hdr.code_count;
    vm->pc = vm->hdr.entry_pc;
    vm->math_mode = vm->hdr.math_mode;
    vm->precision = vm->hdr.precision ? vm->hdr.precision : 15;
    vm->caps = (int)vm->hdr.caps;
    vm->strict = (vm->hdr.flags & CBC_FLAG_STRICT) ? 1 : 0;
    vm->fma_allowed = (vm->hdr.flags & CBC_FLAG_FMA) ? 1 : 0;
    vm->reassoc_allowed = (vm->hdr.flags & CBC_FLAG_REASSOC) ? 1 : 0;
    vm->fold_allowed = (vm->hdr.flags & CBC_FLAG_FOLD) ? 1 : 0;
    vm->tolerant = (vm->hdr.flags & CBC_FLAG_TOLERANT) ? 1 : 0;
    vm->cpu_tier = cosmic_cpu_host_tier();
    vm->allow_external_commands = 1;
    vm->gc = gc_heap_new(vm);
    vm->main_ctx = ctx_new();
    vm->ctx = vm->main_ctx;
    vm->out = stdout;
    vm->errout = stderr;
    vm->last_status = LAST_OK;
    return vm;
}

static void vm_type_view(const Vm *vm, CbcImage *view) {
    memset(view, 0, sizeof(*view));
    view->version = 2;
    view->data = vm->data;
    view->len = vm->data_len;
    view->flags = vm->hdr.flags;
    view->math_mode = vm->hdr.math_mode;
    view->entry_pc = vm->hdr.entry_pc;
    view->const_count = vm->hdr.const_count;
    view->code_count = vm->hdr.code_count;
    view->local_max = vm->hdr.local_max;
    view->stack_max = vm->hdr.stack_max;
    view->func_count = vm->hdr.func_count;
    view->const_off = vm->hdr.const_off;
    view->code_off = vm->hdr.code_off;
    view->func_off = vm->hdr.func_off;
    view->types_off = vm->types_off;
    view->types_size = vm->types_size;
    view->has_types = vm->has_types;
}

TypeInfo *vm_get_typeinfo(Vm *vm) {
    if (!vm) return NULL;
    if (vm->typeinfo_state != 0) return vm->typeinfo_state > 0 ? (TypeInfo *)vm->typeinfo : NULL;
    if (vm->hdr.version != 2) { vm->typeinfo_state = -1; return NULL; }
    CbcImage view;
    vm_type_view(vm, &view);
    TypeInfo *ti = (TypeInfo *)xcalloc(1, sizeof(TypeInfo));
    char *err = NULL;
    int ok;
    if (vm->has_types)
        ok = typeinfo_parse_blob(vm->data + vm->types_off, vm->types_size, &view, ti, &err);
    else
        ok = typeinfo_analyze_image(&view, ti, &err);
    free(err);
    if (!ok) {
        typeinfo_free(ti);
        free(ti);
        vm->typeinfo = NULL;
        vm->typeinfo_state = -1;
        return NULL;
    }
    vm->typeinfo = ti;
    vm->typeinfo_state = vm->has_types ? 1 : 2;
    return ti;
}

const struct TypeFuncInfo *vm_typeinfo_func(Vm *vm, uint32_t func_index) {
    TypeInfo *ti = vm_get_typeinfo(vm);
    return ti ? typeinfo_find_func(ti, func_index) : NULL;
}

const struct TypeSite *vm_typeinfo_site(Vm *vm, uint32_t func_index, uint32_t pc) {
    const TypeFuncInfo *fi = vm_typeinfo_func(vm, func_index);
    return fi ? typeinfo_find_site(fi, pc) : NULL;
}

const struct TypeGlobalInfo *vm_typeinfo_global(Vm *vm, uint32_t name_const) {
    TypeInfo *ti = vm_get_typeinfo(vm);
    return ti ? typeinfo_find_global(ti, name_const) : NULL;
}

static void intern_free(Vm *vm);
static void free_vm_partial(Vm *vm) {
    if (!vm) return;
    funcjit_free(vm);
    if (vm->typeinfo) {
        typeinfo_free((TypeInfo *)vm->typeinfo);
        free(vm->typeinfo);
        vm->typeinfo = NULL;
    }
    free(vm->const_text_cache);
    intern_free(vm);
    free(vm->call_cache);
    free(vm->data);
    free(vm->const_off);
    free(vm->lines);
    free(vm->funcs);
    free(vm);
}

static void intern_free(Vm *vm) {
    if (!vm || !vm->intern_slots) return;
    for (size_t i = 0; i < vm->intern_cap; i++) free(vm->intern_slots[i]);
    free(vm->intern_slots);
    free(vm->intern_hash);
    free(vm->intern_len);
    vm->intern_slots = NULL;
    vm->intern_hash = NULL;
    vm->intern_len = NULL;
    vm->intern_cap = vm->intern_count = 0;
}

void vm_free(Vm *vm) {
    if (!vm) return;
    vm_tasks_shutdown(vm);
    if (!vm->is_task_worker) audio_close();
    vm_jit_free(vm);
    vm_dll_free(vm);
    if (vm->typeinfo) {
        typeinfo_free((TypeInfo *)vm->typeinfo);
        free(vm->typeinfo);
        vm->typeinfo = NULL;
        vm->typeinfo_state = 0;
    }
    if (vm->feedback) {
        feedback_free((VmFeedback *)vm->feedback);
        vm->feedback = NULL;
        vm->feedback_active = NULL;
    }
    if (vm->warnings) {
        for (int i = 0; i < vm->nwarnings; i++) free(vm->warnings[i].message);
        free(vm->warnings);
        vm->warnings = NULL;
        vm->nwarnings = vm->warnings_cap = vm->warnings_dropped = 0;
    }
    if (vm->gc_pins) {
        for (int i = 0; i < vm->ngc_pins; i++) free(vm->gc_pins[i].name);
        free(vm->gc_pins);
        vm->gc_pins = NULL;
        vm->ngc_pins = vm->gc_pins_cap = 0;
    }
    if (vm->const_text_cache) {
        /* v18: entries point into the intern table (owned by the VM below) */
        free(vm->const_text_cache);
        vm->const_text_cache = NULL;
    }
    intern_free(vm);
    free(vm->call_cache);
    vm->call_cache = NULL;
    free(vm->locals_pool);
    vm->locals_pool = NULL;
    vm->locals_pool_cap = vm->locals_pool_used = 0;
    if (vm->ctx_roots) { free(vm->ctx_roots); vm->ctx_roots = NULL; vm->nctx_roots = vm->ctx_roots_cap = 0; }
    gc_heap_free((GcHeap *)vm->gc);
    vm->gc = NULL;
    /* remaining allocations use the process-lifetime convention */
}

int vm_run(Vm *vm, int *exit_code, char **err) {
    if (err) *err = NULL;
    volatile int rc = 0;
    GcHeap *gc_prev = vm->gc ? gc_set_current_heap((GcHeap *)vm->gc) : gc_current_heap();
    for (;;) {
        jmp_buf jb;
        vm->err_jmp = &jb;
        if (setjmp(jb) == 0) {
            Value ret = v_none();
            exec_loop(vm, 0, &ret, 0);
            vm->err_jmp = NULL;
            if (vm->stopped) {
                if (err) *err = xstrdup("execution stopped");
                rc = -1;
                break;
            }
            if (exit_code) *exit_code = vm->exit_code;
            rc = 0;
            break;
        }
        /* an error was raised */
        vm->err_jmp = NULL;
        vm->bi_jmp = NULL;
        if (vm->ntrap > 0) {
            Trap *t = &vm->traps[--vm->ntrap];
            vm->sp = t->sp;
            while (vm->nframes > t->nframes) vm->nframes--;
            if (vm->nframes > 0) {
                Frame *tf = &vm->frames[vm->nframes - 1];
                int need = tf->nlocals > 0 ? tf->nlocals : 1;
                vm->locals_pool_used = tf->locals_base + (size_t)need;
            } else {
                vm->locals_pool_used = 0;
            }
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
        char buf[1200];
        snprintf(buf, sizeof(buf), "line %d: %s", vm->error_line, vm->error_message);
        if (err) *err = xstrdup(buf);
        rc = -1;
        break;
    }
    vm->err_jmp = NULL;
    gc_set_current_heap(gc_prev);
    return rc;
}

