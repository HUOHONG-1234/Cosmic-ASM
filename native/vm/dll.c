/* Native shared-library bridge for calldll / cdll (v11).
 * Windows: LoadLibraryA/GetProcAddress. Other platforms: dlopen/dlsym. */
#include "vm.h"
#include <ctype.h>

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
#else
#include <dlfcn.h>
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
    if (d->loaded) return v_text(d->name);
    void *h = dll_open(lib);
    if (!h) vm_fail(vm, "calldll failed: cannot open library '%s'", lib);
    d->handle = h;
    d->loaded = 1;
    d->unloaded = 0;
    return v_text(d->name);
}

Value vm_dll_cdll_status(Vm *vm, const char *lib) {
    DllLib *d = dll_find(vm, lib);
    if (d->loaded) return v_text("loaded");
    if (d->unloaded) return v_text("unloaded");
    return v_text("missing");
}

Value vm_dll_cdll_out(Vm *vm, const char *lib) {
    DllLib *d = dll_find(vm, lib);
    if (!d->loaded) vm_fail(vm, "DLL library '%s' is not loaded", lib);
    /* Keep the module mapped while other handles may exist (same intent as the
     * interpreter dropping its handle); just mark it unloaded. */
    d->loaded = 0;
    d->unloaded = 1;
    return v_text(d->name);
}

static ExternDecl *extern_find(Vm *vm, const char *name) {
    for (int i = 0; i < vm->nexterns; i++) if (str_ieq(vm->externs[i].name, name)) return &vm->externs[i];
    return NULL;
}

static int type_is_float(const char *t) { return str_ieq(t, "FLOAT") || str_ieq(t, "DOUBLE"); }
static int type_is_void(const char *t) { return str_ieq(t, "VOID"); }
static int type_is_str(const char *t) { return str_ieq(t, "STR") || str_ieq(t, "LPCSTR"); }

typedef uint64_t u64;

static u64 call_uu(void *fn, int argc, u64 *a) {
    switch (argc) {
        case 0: return ((u64 (*)(void))fn)();
        case 1: return ((u64 (*)(u64))fn)(a[0]);
        case 2: return ((u64 (*)(u64, u64))fn)(a[0], a[1]);
        case 3: return ((u64 (*)(u64, u64, u64))fn)(a[0], a[1], a[2]);
        case 4: return ((u64 (*)(u64, u64, u64, u64))fn)(a[0], a[1], a[2], a[3]);
        case 5: return ((u64 (*)(u64, u64, u64, u64, u64))fn)(a[0], a[1], a[2], a[3], a[4]);
        case 6: return ((u64 (*)(u64, u64, u64, u64, u64, u64))fn)(a[0], a[1], a[2], a[3], a[4], a[5]);
        default: return 0;
    }
}
static u64 call_ud(void *fn, int argc, u64 *a) {
    double d[8];
    for (int i = 0; i < argc && i < 8; i++) memcpy(&d[i], &a[i], sizeof(double));
    switch (argc) {
        case 0: return ((u64 (*)(void))fn)();
        case 1: return ((u64 (*)(double))fn)(d[0]);
        case 2: return ((u64 (*)(double, double))fn)(d[0], d[1]);
        case 3: return ((u64 (*)(double, double, double))fn)(d[0], d[1], d[2]);
        case 4: return ((u64 (*)(double, double, double, double))fn)(d[0], d[1], d[2], d[3]);
        case 5: return ((u64 (*)(double, double, double, double, double))fn)(d[0], d[1], d[2], d[3], d[4]);
        case 6: return ((u64 (*)(double, double, double, double, double, double))fn)(d[0], d[1], d[2], d[3], d[4], d[5]);
        default: return 0;
    }
}
static double call_du(void *fn, int argc, u64 *a) {
    switch (argc) {
        case 0: return ((double (*)(void))fn)();
        case 1: return ((double (*)(u64))fn)(a[0]);
        case 2: return ((double (*)(u64, u64))fn)(a[0], a[1]);
        case 3: return ((double (*)(u64, u64, u64))fn)(a[0], a[1], a[2]);
        case 4: return ((double (*)(u64, u64, u64, u64))fn)(a[0], a[1], a[2], a[3]);
        case 5: return ((double (*)(u64, u64, u64, u64, u64))fn)(a[0], a[1], a[2], a[3], a[4]);
        case 6: return ((double (*)(u64, u64, u64, u64, u64, u64))fn)(a[0], a[1], a[2], a[3], a[4], a[5]);
        default: return 0.0;
    }
}
static double call_dd(void *fn, int argc, u64 *a) {
    double d[8];
    for (int i = 0; i < argc && i < 8; i++) memcpy(&d[i], &a[i], sizeof(double));
    switch (argc) {
        case 0: return ((double (*)(void))fn)();
        case 1: return ((double (*)(double))fn)(d[0]);
        case 2: return ((double (*)(double, double))fn)(d[0], d[1]);
        case 3: return ((double (*)(double, double, double))fn)(d[0], d[1], d[2]);
        case 4: return ((double (*)(double, double, double, double))fn)(d[0], d[1], d[2], d[3]);
        case 5: return ((double (*)(double, double, double, double, double))fn)(d[0], d[1], d[2], d[3], d[4]);
        case 6: return ((double (*)(double, double, double, double, double, double))fn)(d[0], d[1], d[2], d[3], d[4], d[5]);
        default: return 0.0;
    }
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
    void *fn = dll_sym(d->handle, e->export_name);
    if (!fn) vm_fail(vm, "cdll = come failed: '%s' is not exported by '%s'", func, lib);
    u64 a[8] = {0};
    char *keep[8] = {0};
    int any_float = 0;
    for (int i = 0; i < nparams && i < 8; i++) {
        if (type_is_float(types[i])) any_float = 1;
        a[i] = value_to_u64(vm, &args[i], types[i], func, i + 1, &keep[i]);
    }
    int ret_float = type_is_float(e->ret_type);
    Value result = v_none();
    if (ret_float) {
        double r = any_float ? call_dd(fn, nparams, a) : call_du(fn, nparams, a);
        result = v_float(r);
    } else {
        u64 r = any_float ? call_ud(fn, nparams, a) : call_uu(fn, nparams, a);
        if (type_is_void(e->ret_type)) result = v_text("ok");
        else if (type_is_str(e->ret_type)) result = v_text(r ? (const char *)(uintptr_t)r : "");
        else result = v_int((int64_t)r);
    }
    for (int i = 0; i < 8; i++) free(keep[i]);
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
