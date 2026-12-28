/* Native shared-library bridge for calldll / cdll (v11).
 * Windows: LoadLibraryA/GetProcAddress. Other platforms: dlopen/dlsym.
 * v22.2: calls go through a generated ABI thunk so mixed int/float signatures
 * and up to 12 arguments work on win-x64 and SysV x86-64 alike. */
#include "vm.h"
#include "x64.h"
#include <ctype.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static void *dll_open(const char *name) {
    void *h = (void *)LoadLibraryA(name);
    if (!h && !strchr(name, '.') && !strchr(name, '\\') && !strchr(name, '/')) {
        char buf[256];
        snprintf(buf, sizeof(buf), "%s.dll", name);
        h = (void *)LoadLibraryA(buf);
    }
    return h;
}
static void *dll_sym(void *h, const char *name) { return (void *)GetProcAddress((HMODULE)h, name); }
static void dll_close(void *h) { if (h) FreeLibrary((HMODULE)h); }
static void *dll_code_alloc(size_t size) {
    return VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
}
#else
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
static void *dll_open(const char *name) {
    void *h = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        char buf[256];
        snprintf(buf, sizeof(buf), "lib%s.so", name);
        h = dlopen(buf, RTLD_NOW | RTLD_LOCAL);
    }
    return h;
}
static void *dll_sym(void *h, const char *name) { return dlsym(h, name); }
static void dll_close(void *h) { if (h) dlclose(h); }
static void *dll_code_alloc(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
#endif

void vm_register_extern(Vm *vm, const char *name, const char *params, const char *ret_type, const char *export_name) {
    for (int i = 0; i < vm->nexterns; i++) {
        if (str_ieq(vm->externs[i].name, name)) {
            free(vm->externs[i].params); vm->externs[i].params = xstrdup(params ? params : "");
            free(vm->externs[i].ret_type); vm->externs[i].ret_type = xstrdup(ret_type ? ret_type : "INT");
            free(vm->externs[i].export_name); vm->externs[i].export_name = xstrdup(export_name ? export_name : name);
            return;
        }
    }
    if (vm->nexterns == vm->externs_cap) {
        vm->externs_cap = vm->externs_cap ? vm->externs_cap * 2 : 8;
        vm->externs = xrealloc(vm->externs, (size_t)vm->externs_cap * sizeof(vm->externs[0]));
    }
    ExternDecl *e = &vm->externs[vm->nexterns++];
    memset(e, 0, sizeof(*e));
    e->name = xstrdup(name);
    e->params = xstrdup(params ? params : "");
    e->ret_type = xstrdup(ret_type ? ret_type : "INT");
    e->export_name = xstrdup(export_name ? export_name : name);
}

static DllLib *dll_find(Vm *vm, const char *lib) {
    for (int i = 0; i < vm->ndlls; i++) if (str_ieq(vm->dlls[i].key, lib)) return &vm->dlls[i];
    if (vm->ndlls == vm->dlls_cap) {
        vm->dlls_cap = vm->dlls_cap ? vm->dlls_cap * 2 : 4;
        vm->dlls = xrealloc(vm->dlls, (size_t)vm->dlls_cap * sizeof(vm->dlls[0]));
    }
    DllLib *d = &vm->dlls[vm->ndlls++];
    memset(d, 0, sizeof(*d));
    d->key = xstrdup(lib);
    d->name = xstrdup(lib);
    return d;
}

Value vm_dll_calldll(Vm *vm, const char *lib) {
    DllLib *d = dll_find(vm, lib);
    if (d->loaded) return vm_text(vm, d->name);
    void *h = dll_open(lib);
    if (!h) vm_fail(vm, "calldll failed: cannot open library '%s'", lib);
    d->handle = h;
    d->loaded = 1;
    d->unloaded = 0;
    return vm_text(vm, d->name);
}

Value vm_dll_cdll_status(Vm *vm, const char *lib) {
    DllLib *d = dll_find(vm, lib);
    if (d->loaded) return vm_text(vm, "loaded");
    if (d->unloaded) return vm_text(vm, "unloaded");
    return vm_text(vm, "missing");
}

Value vm_dll_cdll_out(Vm *vm, const char *lib) {
    DllLib *d = dll_find(vm, lib);
    if (!d->loaded) vm_fail(vm, "DLL library '%s' is not loaded", lib);
    /* Keep the module mapped while other handles may exist (same intent as the
     * interpreter dropping its handle); just mark it unloaded. */
    d->loaded = 0;
    d->unloaded = 1;
    return vm_text(vm, d->name);
}

static ExternDecl *extern_find(Vm *vm, const char *name) {
    for (int i = 0; i < vm->nexterns; i++) if (str_ieq(vm->externs[i].name, name)) return &vm->externs[i];
    return NULL;
}

static int type_is_float(const char *t) { return str_ieq(t, "FLOAT") || str_ieq(t, "DOUBLE"); }
static int type_is_void(const char *t) { return str_ieq(t, "VOID"); }
static int type_is_str(const char *t) { return str_ieq(t, "STR") || str_ieq(t, "LPCSTR"); }

typedef uint64_t u64;

/* ---------- v22.2: dynamic ABI thunk ---------- */

enum { DK_INT = 0, DK_F64 = 1, DK_F32 = 2 };

/* One thunk is generated per parameter-type signature and cached for the
 * lifetime of the process; it shuffles the VM's argument arrays into the
 * platform's C ABI registers/stack and calls the target function. */
typedef void (*dll_thunk_fn)(void *fn, const u64 *gpr, const u64 *xmm, u64 *out);

#define DLL_MAX_PARAMS 12
#define DLL_THUNK_CACHE 64

typedef struct {
    u64 key;
    void *code;
} DllThunkEntry;

static DllThunkEntry g_thunks[DLL_THUNK_CACHE];
static int g_nthunks;

static int dll_kind_is_float(int k) { return k == DK_F64 || k == DK_F32; }

static void *dll_build_thunk(const int *kinds, int n) {
    int on_stack[DLL_MAX_PARAMS], slot[DLL_MAX_PARAMS];
    int gix[DLL_MAX_PARAMS], xix[DLL_MAX_PARAMS];
    int ng = 0, nx = 0;
    for (int i = 0; i < n; i++) {
        if (dll_kind_is_float(kinds[i])) { gix[i] = -1; xix[i] = nx++; }
        else { xix[i] = -1; gix[i] = ng++; }
    }
#ifdef _WIN32
    static const int ireg[4] = { X64_RCX, X64_RDX, X64_R8, X64_R9 };
    int nstack = n > 4 ? n - 4 : 0;
    for (int i = 0; i < n; i++) {
        if (i < 4) { on_stack[i] = 0; slot[i] = i; } /* position-based register slot */
        else { on_stack[i] = 1; slot[i] = i - 4; }
    }
    const int base_stack = 32; /* shadow space */
#else
    static const int ireg[6] = { X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9 };
    int nstack = 0, ic = 0, fc = 0;
    for (int i = 0; i < n; i++) {
        if (dll_kind_is_float(kinds[i])) {
            if (fc < 8) { on_stack[i] = 0; slot[i] = fc++; }
            else { on_stack[i] = 1; slot[i] = nstack++; }
        } else {
            if (ic < 6) { on_stack[i] = 0; slot[i] = ic++; }
            else { on_stack[i] = 1; slot[i] = nstack++; }
        }
    }
    const int base_stack = 0;
#endif
    int frame = base_stack + 8 * nstack;
    if ((frame & 15) != 8) frame += 8; /* rsp must be 16-byte aligned before the call */

    X64Buf b;
    x64_init(&b);
    x64_push(&b, X64_R12);
    x64_push(&b, X64_R13);
    x64_push(&b, X64_R14);
    x64_push(&b, X64_R15);
    x64_sub_ri(&b, X64_RSP, frame);
#ifdef _WIN32
    x64_mov_rr(&b, X64_R12, X64_RCX); /* fn */
    x64_mov_rr(&b, X64_R13, X64_RDX); /* gpr args */
    x64_mov_rr(&b, X64_R14, X64_R8);  /* xmm args */
    x64_mov_rr(&b, X64_R15, X64_R9);  /* out */
#else
    x64_mov_rr(&b, X64_R12, X64_RDI);
    x64_mov_rr(&b, X64_R13, X64_RSI);
    x64_mov_rr(&b, X64_R14, X64_RDX);
    x64_mov_rr(&b, X64_R15, X64_RCX);
#endif
    for (int i = 0; i < n; i++) {
        if (!on_stack[i]) continue;
        int32_t off = base_stack + 8 * slot[i];
        if (kinds[i] == DK_F64) {
            x64_movsd_xm(&b, X64_XMM15, X64_R14, 8 * xix[i]);
            x64_movsd_mx(&b, X64_RSP, off, X64_XMM15);
        } else if (kinds[i] == DK_F32) {
            x64_movss_xm(&b, X64_XMM15, X64_R14, 8 * xix[i]);
            x64_movss_mx(&b, X64_RSP, off, X64_XMM15);
        } else {
            x64_mov_rm(&b, X64_RAX, X64_R13, 8 * gix[i]);
            x64_mov_mr(&b, X64_RSP, off, X64_RAX);
        }
    }
    for (int i = 0; i < n; i++) {
        if (on_stack[i]) continue;
        if (kinds[i] == DK_F64) x64_movsd_xm(&b, slot[i], X64_R14, 8 * xix[i]);
        else if (kinds[i] == DK_F32) x64_movss_xm(&b, slot[i], X64_R14, 8 * xix[i]);
        else x64_mov_rm(&b, ireg[slot[i]], X64_R13, 8 * gix[i]);
    }
    x64_call_reg(&b, X64_R12);
    x64_mov_mr(&b, X64_R15, 0, X64_RAX);
    x64_movsd_mx(&b, X64_R15, 8, X64_XMM0);
    x64_add_ri(&b, X64_RSP, frame);
    x64_pop(&b, X64_R15);
    x64_pop(&b, X64_R14);
    x64_pop(&b, X64_R13);
    x64_pop(&b, X64_R12);
    x64_ret(&b);
    if (x64_resolve(&b) != 0) { x64_free(&b); return NULL; }
    void *mem = dll_code_alloc(b.len);
    if (!mem) { x64_free(&b); return NULL; }
    memcpy(mem, b.code, b.len);
    x64_free(&b);
    return mem;
}

static dll_thunk_fn dll_thunk_for(const int *kinds, int n) {
    u64 key = (u64)n;
    for (int i = 0; i < n; i++) key = key * 3u + (u64)kinds[i];
    for (int i = 0; i < g_nthunks; i++)
        if (g_thunks[i].key == key) return (dll_thunk_fn)g_thunks[i].code;
    void *code = dll_build_thunk(kinds, n);
    if (!code) return NULL;
    if (g_nthunks < DLL_THUNK_CACHE) {
        g_thunks[g_nthunks].key = key;
        g_thunks[g_nthunks].code = code;
        g_nthunks++;
    }
    return (dll_thunk_fn)code;
}

static int dll_param_kind(const char *t) {
    if (str_ieq(t, "FLOAT") || str_ieq(t, "DOUBLE") || str_ieq(t, "F64")) return DK_F64;
    if (str_ieq(t, "FLOAT32") || str_ieq(t, "F32")) return DK_F32;
    if (str_ieq(t, "INT") || str_ieq(t, "INT64") || str_ieq(t, "I64") ||
        str_ieq(t, "UINT") || str_ieq(t, "UINT64") || str_ieq(t, "U64") ||
        str_ieq(t, "INT32") || str_ieq(t, "I32") || str_ieq(t, "UINT32") ||
        str_ieq(t, "U32") || str_ieq(t, "BOOL") || str_ieq(t, "PTR") ||
        str_ieq(t, "PTR64") || type_is_str(t))
        return DK_INT;
    return -1;
}

static double value_to_double(Vm *vm, const Value *v, const char *func, int pos) {
    if (v->tag == V_INT) return (double)v->u.i;
    if (v->tag == V_FLOAT) return v->u.f;
    if (v->tag == V_BIGINT) return bi_to_double(v->u.big);
    if (v->tag == V_TEXT) return strtod(v->u.s, NULL);
    vm_fail(vm, "cdll = come failed: argument %d of '%s' must be numeric", pos, func);
    return 0.0;
}


static u64 value_to_u64(Vm *vm, const Value *v, const char *type, const char *func, int pos, char **keep) {
    if (type_is_str(type)) {
        char *s = NULL;
        if (v->tag == V_TEXT) s = xstrdup(v->u.s);
        else if (v->tag == V_INT) { char b[32]; snprintf(b, sizeof(b), "%lld", (long long)v->u.i); s = xstrdup(b); }
        else if (v->tag == V_FLOAT) s = v_format(v, vm->precision);
        else vm_fail(vm, "cdll = come failed: argument %d of '%s' must be text", pos, func);
        *keep = s;
        return (u64)(uintptr_t)s;
    }
    if (type_is_float(type)) {
        double d = 0;
        if (v->tag == V_INT) d = (double)v->u.i;
        else if (v->tag == V_FLOAT) d = v->u.f;
        else if (v->tag == V_BIGINT) d = bi_to_double(v->u.big);
        else if (v->tag == V_TEXT) d = strtod(v->u.s, NULL);
        else vm_fail(vm, "cdll = come failed: argument %d of '%s' must be numeric", pos, func);
        u64 bits;
        memcpy(&bits, &d, sizeof(bits));
        return bits;
    }
    if (v->tag == V_INT) return (u64)v->u.i;
    if (v->tag == V_FLOAT) return (u64)(int64_t)v->u.f;
    if (v->tag == V_BIGINT) {
        char *s = bi_to_text(v->u.big);
        u64 r = (u64)strtoll(s, NULL, 10);
        free(s);
        return r;
    }
    if (v->tag == V_TEXT) {
        const char *s = v->u.s;
        char *end = NULL;
        long long n = strtoll(s, &end, 10);
        if (end && end != s && *end == 0) return (u64)n;
        double d = strtod(s, &end);
        if (end && end != s && *end == 0) return (u64)(int64_t)d;
        vm_fail(vm, "cdll = come failed: argument %d of '%s' must be numeric", pos, func);
    }
    vm_fail(vm, "cdll = come failed: argument %d of '%s' has an unsupported type", pos, func);
    return 0;
}

Value vm_dll_come(Vm *vm, const char *lib, const char *func, Value *args, int argc) {
    DllLib *d = dll_find(vm, lib);
    if (!d->loaded) vm_fail(vm, "DLL library '%s' is not loaded", lib);
    ExternDecl *e = extern_find(vm, func);
    if (!e) vm_fail(vm, "DLL function '%s' has no #extern declaration", func);
    /* split parameter types */
    char *params = xstrdup(e->params);
    char *types[16];
    int nparams = 0;
    char *p = params;
    while (*p && nparams < 16) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        types[nparams++] = p;
        while (*p && *p != ',') p++;
        if (*p == ',') { *p = 0; p++; }
    }
    for (int i = 0; i < nparams; i++) {
        char *t = types[i];
        while (*t == ' ') t++;
        types[i] = t;
        size_t n = strlen(t);
        while (n > 0 && isspace((unsigned char)t[n - 1])) t[--n] = 0;
    }
    if (argc != nparams) {
        vm_fail(vm, "cdll = come failed: '%s' expects %d argument(s), got %d", func, nparams, argc);
    }
    if (nparams > DLL_MAX_PARAMS) {
        free(params);
        vm_fail(vm, "cdll = come failed: '%s' has more than %d parameters", func, DLL_MAX_PARAMS);
    }
    int kinds[DLL_MAX_PARAMS];
    for (int i = 0; i < nparams; i++) {
        int k = dll_param_kind(types[i]);
        if (k < 0) {
            free(params);
            vm_fail(vm, "cdll = come failed: parameter %d of '%s' has unsupported type '%s'", i + 1, func, types[i]);
        }
        kinds[i] = k;
    }
    void *fn = dll_sym(d->handle, e->export_name);
    if (!fn) { free(params); vm_fail(vm, "cdll = come failed: '%s' is not exported by '%s'", func, lib); }
    dll_thunk_fn th = dll_thunk_for(kinds, nparams);
    if (!th) { free(params); vm_fail(vm, "cdll = come failed: cannot build an ABI thunk for '%s'", func); }
    u64 gpr[DLL_MAX_PARAMS] = {0}, xmm[DLL_MAX_PARAMS] = {0}, out[2] = {0, 0};
    char *keep[DLL_MAX_PARAMS] = {0};
    int ng = 0, nx = 0;
    for (int i = 0; i < nparams; i++) {
        if (kinds[i] == DK_F64) {
            double d = value_to_double(vm, &args[i], func, i + 1);
            memcpy(&xmm[nx++], &d, 8);
        } else if (kinds[i] == DK_F32) {
            float f = (float)value_to_double(vm, &args[i], func, i + 1);
            uint32_t bits = 0;
            memcpy(&bits, &f, 4);
            xmm[nx++] = (u64)bits;
        } else {
            gpr[ng++] = value_to_u64(vm, &args[i], types[i], func, i + 1, &keep[i]);
        }
    }
    th(fn, gpr, xmm, out);
    Value result = v_none();
    const char *rt = e->ret_type;
    if (type_is_void(rt)) {
        result = vm_text(vm, "ok");
    } else if (type_is_float(rt)) {
        double d = 0;
        memcpy(&d, &out[1], 8);
        result = v_float(d);
    } else if (str_ieq(rt, "FLOAT32") || str_ieq(rt, "F32")) {
        uint32_t bits = (uint32_t)out[1];
        float f = 0;
        memcpy(&f, &bits, 4);
        result = v_float((double)f);
    } else if (type_is_str(rt)) {
        result = vm_text(vm, out[0] ? (const char *)(uintptr_t)out[0] : "");
    } else if (str_ieq(rt, "INT32") || str_ieq(rt, "I32")) {
        result = v_int((int64_t)(int32_t)(uint32_t)out[0]);
    } else if (str_ieq(rt, "UINT32") || str_ieq(rt, "U32") || str_ieq(rt, "BOOL")) {
        result = v_int((int64_t)(uint32_t)out[0]);
    } else {
        result = v_int((int64_t)out[0]);
    }
    for (int i = 0; i < DLL_MAX_PARAMS; i++) free(keep[i]);
    free(params);
    return result;
}

void vm_dll_free(Vm *vm) {
    for (int i = 0; i < vm->nexterns; i++) {
        free(vm->externs[i].name);
        free(vm->externs[i].params);
        free(vm->externs[i].ret_type);
        free(vm->externs[i].export_name);
    }
    free(vm->externs);
    for (int i = 0; i < vm->ndlls; i++) {
        free(vm->dlls[i].key);
        free(vm->dlls[i].name);
        dll_close(vm->dlls[i].handle);
    }
    free(vm->dlls);
    vm->externs = NULL; vm->nexterns = vm->externs_cap = 0;
    vm->dlls = NULL; vm->ndlls = vm->dlls_cap = 0;
}
