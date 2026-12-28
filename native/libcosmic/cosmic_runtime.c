/* cosmic_runtime.c — v15 full-stack host session ABI (cosmic/runtime.h).
 *
 * One native session owns preprocessing, compilation, bytecode, line maps,
 * diagnostics, VM execution, host-function declarations, working directory and
 * every allocation. Hosts only fill declaration tables/options; all returned
 * views live in an append-only session arena until cosmic_session_free().
 */
#define COSMIC_RUNTIME_BUILD

#include "cosmic/runtime.h"
#include "front.h"
#include "vm.h"
#include "jit.h"
#include "cb.h"
#include "x64_codegen.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#  include <direct.h>
#else
#  include <pthread.h>
#  include <unistd.h>
#endif

/* ============================================================
 * Platform mutexes (C11 without relying on optional <threads.h>)
 * ============================================================ */
#ifdef _WIN32
typedef SRWLOCK CosmicMutex;
#  define COSMIC_MUTEX_STATIC_INIT SRWLOCK_INIT
static void cosmic_mutex_init(CosmicMutex *m) { InitializeSRWLock(m); }
static void cosmic_mutex_destroy(CosmicMutex *m) { (void)m; }
static void cosmic_mutex_lock(CosmicMutex *m) { AcquireSRWLockExclusive(m); }
static void cosmic_mutex_unlock(CosmicMutex *m) { ReleaseSRWLockExclusive(m); }
static int cosmic_chdir(const char *path) { return _chdir(path); }
#else
typedef pthread_mutex_t CosmicMutex;
#  define COSMIC_MUTEX_STATIC_INIT PTHREAD_MUTEX_INITIALIZER
static void cosmic_mutex_init(CosmicMutex *m) { pthread_mutex_init(m, NULL); }
static void cosmic_mutex_destroy(CosmicMutex *m) { pthread_mutex_destroy(m); }
static void cosmic_mutex_lock(CosmicMutex *m) { pthread_mutex_lock(m); }
static void cosmic_mutex_unlock(CosmicMutex *m) { pthread_mutex_unlock(m); }
static int cosmic_chdir(const char *path) { return chdir(path); }
#endif

static CosmicMutex g_registry_lock = COSMIC_MUTEX_STATIC_INIT;
static CosmicMutex g_compile_lock = COSMIC_MUTEX_STATIC_INIT;
static CosmicMutex g_cwd_lock = COSMIC_MUTEX_STATIC_INIT;

/* ============================================================
 * Session-owned append-only arena
 * ============================================================ */
typedef struct ArenaChunk {
    struct ArenaChunk *next;
    size_t used;
    size_t cap;
    unsigned char data[1];
} ArenaChunk;

typedef struct CosmicSessionImpl CosmicSessionImpl;

static void *arena_alloc(CosmicSessionImpl *s, size_t size);
static const char *arena_strndup(CosmicSessionImpl *s, const char *text, size_t len);
static const char *arena_strdup(CosmicSessionImpl *s, const char *text);
static void arena_destroy(CosmicSessionImpl *s);

/* ============================================================
 * Opaque public views / internal session state
 * ============================================================ */
struct CosmicDiagnostic {
    const char *file;
    const char *message;
    const char *severity;
    int line;
    int column;
};

struct CosmicRunResult {
    int status;
    int exit_code;
    const char *error_file;
    int error_line;
    int error_column;
    const char *error_message;
};

typedef struct SessionMapEntry {
    const char *file;
    int line;
} SessionMapEntry;

typedef struct HostFnRecord {
    const char *name; /* arena copy */
    CosmicHostFn fn;
    void *userdata;
} HostFnRecord;

struct CosmicSessionImpl {
    CosmicMutex state_mutex;
    int refcount; /* protected by g_registry_lock */
    int closing;  /* protected by g_registry_lock */

    CosmicRunOptions opts; /* copied; strings/argv live in arena */
    CosmicHostTable host;  /* callbacks/userdata copied */
    HostFnRecord *host_fns;
    size_t nhost_fns;

    ArenaChunk *arena;

    /* Latest compile state; bytecode/run_map updated under state_mutex. */
    const unsigned char *bytecode;
    size_t bytecode_len;
    const SessionMapEntry *run_map;
    size_t run_map_count;

    /* Latest borrowed views (all arena-owned, never invalidated before free). */
    const char *last_error;
    const char *compile_path;
    const char *pre_text;
    size_t pre_text_len;
    const SessionMapEntry *latest_map;
    size_t latest_map_count;
    const CosmicDiagnostic *latest_diags;
    size_t latest_diag_count;
    const CosmicRunResult *latest_result;

    /* Execution state (protected by state_mutex). */
    int running;
    int stop_requested;
    Vm *vm;
};

typedef struct SessionRunCtx {
    CosmicSessionImpl *s;
    Vm *vm;
} SessionRunCtx;

/* Registry: handles are (generation << 32) | (slot_index + 1). */
typedef struct SessionSlot {
    CosmicSessionImpl *impl;
    uint32_t generation;
} SessionSlot;

static SessionSlot *g_slots = NULL;
static size_t g_slot_count = 0;
static size_t g_slot_cap = 0;
static uint32_t g_next_generation = 1;

static void session_destroy(CosmicSessionImpl *s);

/* ============================================================
 * Arena helpers
 * ============================================================ */
static void *arena_alloc(CosmicSessionImpl *s, size_t size) {
    if (size == 0) size = 1;
    size = (size + 7u) & ~(size_t)7u;
    ArenaChunk *c = s->arena;
    if (!c || c->cap - c->used < size) {
        size_t cap = size > 8192 ? size : 8192;
        c = (ArenaChunk *)xmalloc(sizeof(ArenaChunk) + cap);
        c->next = s->arena;
        c->used = 0;
        c->cap = cap;
        s->arena = c;
    }
    void *p = c->data + c->used;
    c->used += size;
    memset(p, 0, size);
    return p;
}

static const char *arena_strndup(CosmicSessionImpl *s, const char *text, size_t len) {
    char *p = (char *)arena_alloc(s, len + 1);
    if (len && text) memcpy(p, text, len);
    p[len] = 0;
    return p;
}

static const char *arena_strdup(CosmicSessionImpl *s, const char *text) {
    return arena_strndup(s, text ? text : "", text ? strlen(text) : 0);
}

static void arena_destroy(CosmicSessionImpl *s) {
    ArenaChunk *c = s->arena;
    while (c) {
        ArenaChunk *n = c->next;
        free(c);
        c = n;
    }
    s->arena = NULL;
}

/* ============================================================
 * Registry / lifetimes
 * ============================================================ */
static CosmicSessionImpl *session_acquire(CosmicSession h) {
    if (h == 0) return NULL;
    uint32_t low = (uint32_t)(h & 0xffffffffu);
    uint32_t gen = (uint32_t)(h >> 32);
    if (low == 0 || gen == 0) return NULL;
    size_t idx = (size_t)(low - 1);
    cosmic_mutex_lock(&g_registry_lock);
    CosmicSessionImpl *s = NULL;
    if (idx < g_slot_count && g_slots[idx].impl && g_slots[idx].generation == gen) {
        s = g_slots[idx].impl;
        s->refcount++;
    }
    cosmic_mutex_unlock(&g_registry_lock);
    return s;
}

static void session_release(CosmicSessionImpl *s) {
    if (!s) return;
    int destroy = 0;
    cosmic_mutex_lock(&g_registry_lock);
    if (s->refcount > 0) s->refcount--;
    if (s->refcount == 0 && s->closing) destroy = 1;
    cosmic_mutex_unlock(&g_registry_lock);
    if (destroy) session_destroy(s);
}

static void session_destroy(CosmicSessionImpl *s) {
    if (!s) return;
    if (s->vm) vm_free(s->vm);
    arena_destroy(s);
    cosmic_mutex_destroy(&s->state_mutex);
    free(s);
}

/* ============================================================
 * Table copying (forgiving struct_size handling)
 * ============================================================ */
#define COPY_IF_PRESENT(dst, src, size, type, field) \
    do { \
        if ((size) >= offsetof(type, field) + sizeof(((type *)0)->field)) \
            (dst)->field = (src)->field; \
    } while (0)

static void session_set_last_error(CosmicSessionImpl *s, const char *message) {
    s->last_error = arena_strdup(s, message ? message : "");
}

static void session_copy_options(CosmicSessionImpl *s, const CosmicRunOptions *src) {
    CosmicRunOptions *o = &s->opts;
    memset(o, 0, sizeof(*o));
    o->struct_size = sizeof(CosmicRunOptions);
    o->abi_version = COSMIC_RUNTIME_ABI_VERSION;
    o->opt_level = 0;
    o->strict = -1;
    o->host_target = 0;
    o->jit = 0;
    o->allow_external = 0;
    o->no_input = -1;
    o->max_loop = 0;

    const char *working_dir = NULL;
    int argc = 0;
    const char *const *argv = NULL;
    if (src && src->struct_size > 0) {
        uint32_t sz = src->struct_size;
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, abi_version);
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, opt_level);
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, strict);
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, host_target);
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, jit);
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, allow_external);
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, no_input);
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, max_loop);
        if (sz >= offsetof(CosmicRunOptions, working_dir) + sizeof(src->working_dir))
            working_dir = src->working_dir;
        if (sz >= offsetof(CosmicRunOptions, argc) + sizeof(src->argc))
            COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, argc);
        if (sz >= offsetof(CosmicRunOptions, argv) + sizeof(src->argv))
            argv = src->argv;
        COPY_IF_PRESENT(o, src, sz, CosmicRunOptions, no_warnings);
    }

    if (o->opt_level < 0) o->opt_level = 0;
    if (o->opt_level > 2) o->opt_level = 2;
    if (o->strict < -1 || o->strict > 1) o->strict = -1;
    o->host_target = o->host_target ? 1 : 0;
    o->jit = o->jit ? 1 : 0;
    o->allow_external = o->allow_external ? 1 : 0;
    if (o->no_input < -1 || o->no_input > 1) o->no_input = -1;
    if (o->max_loop < 0) o->max_loop = 0;
    o->no_warnings = o->no_warnings ? 1 : 0;

    o->working_dir = working_dir ? arena_strdup(s, working_dir) : NULL;
    argc = o->argc;
    if (argc < 0) argc = 0;
    if (argc > 1024) argc = 1024;
    if (argc > 0 && argv) {
        const char **copy = (const char **)arena_alloc(s, sizeof(char *) * (size_t)(argc + 1));
        for (int i = 0; i < argc; i++)
            copy[i] = arena_strdup(s, argv[i] ? argv[i] : "");
        copy[argc] = NULL;
        o->argc = argc;
        o->argv = copy;
    } else {
        o->argc = 0;
        o->argv = NULL;
    }
}

static void session_copy_host(CosmicSessionImpl *s, const CosmicHostTable *src) {
    CosmicHostTable *h = &s->host;
    memset(h, 0, sizeof(*h));
    h->struct_size = sizeof(CosmicHostTable);
    h->abi_version = COSMIC_RUNTIME_ABI_VERSION;

    const CosmicHostFnDecl *fns = NULL;
    uint32_t count = 0;
    if (src && src->struct_size > 0) {
        uint32_t sz = src->struct_size;
        COPY_IF_PRESENT(h, src, sz, CosmicHostTable, abi_version);
        COPY_IF_PRESENT(h, src, sz, CosmicHostTable, userdata);
        COPY_IF_PRESENT(h, src, sz, CosmicHostTable, write);
        COPY_IF_PRESENT(h, src, sz, CosmicHostTable, read_line);
        COPY_IF_PRESENT(h, src, sz, CosmicHostTable, exec);
        if (sz >= offsetof(CosmicHostTable, functions) + sizeof(src->functions))
            fns = src->functions;
        if (sz >= offsetof(CosmicHostTable, function_count) + sizeof(src->function_count))
            count = src->function_count;
    }
    if (count > 1024) count = 1024; /* forgiving bound on hostile/huge tables */
    if (fns && count > 0) {
        HostFnRecord *records = (HostFnRecord *)arena_alloc(s, sizeof(HostFnRecord) * count);
        size_t used = 0;
        for (uint32_t i = 0; i < count; i++) {
            const char *name = fns[i].name;
            if (!name || !*name || !fns[i].fn) continue;
            size_t nlen = strlen(name);
            if (nlen > 255) nlen = 255;
            char *copy_name = (char *)arena_alloc(s, nlen + 1);
            memcpy(copy_name, name, nlen);
            copy_name[nlen] = 0;
            /* Last declaration with the same name wins; duplicates are ignored. */
            HostFnRecord *existing = NULL;
            for (size_t k = 0; k < used; k++) {
                if (str_ieq(records[k].name, copy_name)) { existing = &records[k]; break; }
            }
            if (existing) {
                existing->fn = fns[i].fn;
                existing->userdata = fns[i].userdata;
            } else {
                records[used].name = copy_name;
                records[used].fn = fns[i].fn;
                records[used].userdata = fns[i].userdata;
                used++;
            }
        }
        s->host_fns = records;
        s->nhost_fns = used;
    }
    h->functions = NULL;
    h->function_count = 0;
}

/* ============================================================
 * Views / diagnostics / results snapshots
 * ============================================================ */
static void session_set_diag_none(CosmicSessionImpl *s) {
    s->latest_diags = NULL;
    s->latest_diag_count = 0;
}

static void session_set_diag_single(CosmicSessionImpl *s, const char *file, int line,
                                    const char *severity, const char *message) {
    CosmicDiagnostic *d = (CosmicDiagnostic *)arena_alloc(s, sizeof(CosmicDiagnostic));
    d->file = arena_strdup(s, file ? file : "");
    d->message = arena_strdup(s, message && *message ? message : "error");
    d->severity = arena_strdup(s, severity && *severity ? severity : "error");
    d->line = line > 0 ? line : 1;
    d->column = 1;
    s->latest_diags = d;
    s->latest_diag_count = 1;
    s->last_error = d->message;
}

static void session_set_diag_from_front(CosmicSessionImpl *s, const FrontDiag *diag,
                                        const char *fallback_file, const FrontLineMap *map) {
    if (!diag || !diag->message) {
        session_set_diag_none(s);
        return;
    }
    const char *file = diag->file;
    int line = diag->line > 0 ? diag->line : 1;
    if (!file && map && line >= 1 && line <= map->n) {
        const char *origin_file = NULL;
        int origin_line = line;
        front_line_map_resolve(map, line, &origin_file, &origin_line);
        if (origin_file) file = origin_file;
        if (origin_line > 0) line = origin_line;
    }
    if (!file) file = fallback_file ? fallback_file : "";
    session_set_diag_single(s, file, line, "error", diag->message);
}

static const SessionMapEntry *session_store_map(CosmicSessionImpl *s, const FrontLineMap *map,
                                                const char *fallback_file, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!map || map->n <= 0) return NULL;
    SessionMapEntry *entries = (SessionMapEntry *)arena_alloc(
        s, sizeof(SessionMapEntry) * (size_t)map->n);
    for (int i = 0; i < map->n; i++) {
        entries[i].file = arena_strdup(s, map->v[i].file ? map->v[i].file
                                                         : (fallback_file ? fallback_file : ""));
        entries[i].line = map->v[i].line > 0 ? map->v[i].line : 1;
    }
    if (out_count) *out_count = (size_t)map->n;
    return entries;
}

static const CosmicRunResult *session_make_result(CosmicSessionImpl *s, int status,
                                                  int exit_code, const char *error_file,
                                                  int error_line, const char *error_message) {
    CosmicRunResult *r = (CosmicRunResult *)arena_alloc(s, sizeof(CosmicRunResult));
    r->status = status;
    r->exit_code = exit_code;
    r->error_file = arena_strdup(s, error_file ? error_file : "");
    r->error_line = error_line > 0 ? error_line : 0;
    r->error_column = 1;
    r->error_message = arena_strdup(s, error_message ? error_message : "");
    s->latest_result = r;
    return r;
}

static void session_make_compile_result(CosmicSessionImpl *s) {
    const char *file = "";
    int line = 1;
    const char *msg = "compile error";
    if (s->latest_diags && s->latest_diag_count > 0) {
        file = s->latest_diags[0].file;
        line = s->latest_diags[0].line;
        msg = s->latest_diags[0].message;
    } else if (s->last_error && *s->last_error) {
        msg = s->last_error;
    }
    session_make_result(s, COSMIC_RUN_COMPILE_ERROR, 0, file, line, msg);
}

/* ============================================================
 * Compile pipeline (preprocess + HOP + strict + optimizer + serialize)
 * ============================================================ */
typedef struct CompileOutcome {
    int ok;
    unsigned char *bytes;
    size_t len;
    FrontLineMap map;
    FrontDiag diag;
    char *expanded;
} CompileOutcome;

static void compile_outcome_free(CompileOutcome *o) {
    if (!o) return;
    free(o->bytes);
    front_line_map_free(&o->map);
    front_diag_free(&o->diag);
    free(o->expanded);
    memset(o, 0, sizeof(*o));
}

static FrontLineMap session_identity_map(const char *path, const char *source, size_t len) {
    FrontLineMap map;
    memset(&map, 0, sizeof(map));
    int lines = 1;
    for (size_t i = 0; i < len; i++)
        if (source[i] == '\n') lines++;
    map.v = (FrontLineOrigin *)xcalloc((size_t)lines, sizeof(FrontLineOrigin));
    map.n = lines;
    map.cap = lines;
    for (int i = 0; i < lines; i++) {
        map.v[i].file = xstrdup(path ? path : "");
        map.v[i].line = i + 1;
    }
    return map;
}

static void session_compile_pipeline(CosmicSessionImpl *s, const char *path,
                                     const char *source, size_t source_len,
                                     int from_source, int want_bytes,
                                     CompileOutcome *out) {
    memset(out, 0, sizeof(*out));
    FrontDiag diag;
    memset(&diag, 0, sizeof(diag));
    FrontLineMap loaded_map;
    FrontLineMap expanded_map;
    memset(&loaded_map, 0, sizeof(loaded_map));
    memset(&expanded_map, 0, sizeof(expanded_map));
    char *loaded = NULL;
    char *expanded = NULL;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int rc = -1;

    cosmic_mutex_lock(&g_compile_lock);
    int prev_opt = cosmic_compile_opt_level();
    int prev_strict = cosmic_compile_strict();
    int prev_host = cosmic_compile_host_target();
    int opt = s->opts.opt_level;
    if (opt < 0) opt = 0;
    if (opt > 2) opt = 2;
    cosmic_compile_set_opt_level(opt);
    cosmic_compile_set_strict(s->opts.strict > 0 ? 1 : 0);
    cosmic_compile_set_host_target(s->opts.host_target ? 1 : 0);

    if (from_source) {
        loaded = (char *)xmalloc(source_len + 1);
        if (source_len && source) memcpy(loaded, source, source_len);
        loaded[source_len] = 0;
        loaded_map = session_identity_map(path, loaded, source_len);
    } else {
        loaded = front_load_source_mapped(path, &diag, &loaded_map);
    }
    if (loaded) {
        expanded = front_expand_hop_mapped(loaded, &diag, &loaded_map, &expanded_map);
        free(loaded);
        loaded = NULL;
    }
    front_line_map_free(&loaded_map);
    if (expanded) rc = cosmic_compile_source(expanded, path, &bytes, &len, &diag);

    cosmic_compile_set_opt_level(prev_opt);
    cosmic_compile_set_strict(prev_strict);
    cosmic_compile_set_host_target(prev_host);
    cosmic_mutex_unlock(&g_compile_lock);

    out->bytes = bytes;
    out->len = len;
    out->map = expanded_map;
    out->diag = diag;
    out->expanded = expanded;
    out->ok = (rc == 0);
    if (rc == 0) {
        if (!want_bytes) {
            free(out->bytes);
            out->bytes = NULL;
            out->len = 0;
        }
        return;
    }
    if (!out->diag.message) front_diag_set(&out->diag, 1, "compile error");
    if (out->expanded) {
        /* compile_source diagnostics use expanded line numbers: map them back. */
        const char *mf = NULL;
        int ml = out->diag.line > 0 ? out->diag.line : 1;
        if (out->map.n > 0) front_line_map_resolve(&out->map, ml, &mf, &ml);
        if (!out->diag.file) out->diag.file = xstrdup(mf ? mf : (path ? path : ""));
        if (ml > 0) out->diag.line = ml;
    } else if (!out->diag.file) {
        out->diag.file = xstrdup(path ? path : "");
    }
    if (out->diag.line <= 0) out->diag.line = 1;
    free(out->bytes);
    out->bytes = NULL;
    out->len = 0;
}

static void session_store_frontend_views(CosmicSessionImpl *s, const char *path,
                                         CompileOutcome *out) {
    s->compile_path = arena_strdup(s, path ? path : "");
    if (out->expanded) {
        s->pre_text = arena_strdup(s, out->expanded);
        s->pre_text_len = strlen(s->pre_text);
    } else {
        s->pre_text = NULL;
        s->pre_text_len = 0;
    }
    size_t n = 0;
    const SessionMapEntry *entries = session_store_map(s, &out->map, path, &n);
    s->latest_map = entries;
    s->latest_map_count = n;
}

static int session_compile_impl(CosmicSessionImpl *s, const char *path) {
    if (!path || !*path) {
        session_set_last_error(s, "invalid source path");
        return COSMIC_SESSION_ERR_INVALID_ARG;
    }
    CompileOutcome out;
    session_compile_pipeline(s, path, NULL, 0, 0, 1, &out);
    session_store_frontend_views(s, path, &out);
    if (!out.ok) {
        session_set_diag_from_front(s, &out.diag, path, &out.map);
        cosmic_mutex_lock(&s->state_mutex);
        s->bytecode = NULL;
        s->bytecode_len = 0;
        s->run_map = NULL;
        s->run_map_count = 0;
        cosmic_mutex_unlock(&s->state_mutex);
        compile_outcome_free(&out);
        return 1;
    }
    unsigned char *copy = (unsigned char *)arena_alloc(s, out.len ? out.len : 1);
    if (out.len) memcpy(copy, out.bytes, out.len);
    cosmic_mutex_lock(&s->state_mutex);
    s->bytecode = copy;
    s->bytecode_len = out.len;
    s->run_map = s->latest_map;
    s->run_map_count = s->latest_map_count;
    cosmic_mutex_unlock(&s->state_mutex);
    session_set_diag_none(s);
    s->last_error = "";
    compile_outcome_free(&out);
    return 0;
}

static int session_compile_source_impl(CosmicSessionImpl *s, const char *path_for_includes,
                                       const char *source, size_t len) {
    if (!source && len > 0) {
        session_set_last_error(s, "invalid source buffer");
        return COSMIC_SESSION_ERR_INVALID_ARG;
    }
    const char *path = (path_for_includes && *path_for_includes) ? path_for_includes : "source.cos";
    CompileOutcome out;
    session_compile_pipeline(s, path, source ? source : "", len, 1, 1, &out);
    session_store_frontend_views(s, path, &out);
    if (!out.ok) {
        session_set_diag_from_front(s, &out.diag, path, &out.map);
        cosmic_mutex_lock(&s->state_mutex);
        s->bytecode = NULL;
        s->bytecode_len = 0;
        s->run_map = NULL;
        s->run_map_count = 0;
        cosmic_mutex_unlock(&s->state_mutex);
        compile_outcome_free(&out);
        return 1;
    }
    unsigned char *copy = (unsigned char *)arena_alloc(s, out.len ? out.len : 1);
    if (out.len) memcpy(copy, out.bytes, out.len);
    cosmic_mutex_lock(&s->state_mutex);
    s->bytecode = copy;
    s->bytecode_len = out.len;
    s->run_map = s->latest_map;
    s->run_map_count = s->latest_map_count;
    cosmic_mutex_unlock(&s->state_mutex);
    session_set_diag_none(s);
    s->last_error = "";
    compile_outcome_free(&out);
    return 0;
}

static int session_check_impl(CosmicSessionImpl *s, const char *path) {
    if (!path || !*path) {
        session_set_last_error(s, "invalid source path");
        return COSMIC_SESSION_ERR_INVALID_ARG;
    }
    CompileOutcome out;
    session_compile_pipeline(s, path, NULL, 0, 0, 0, &out);
    session_store_frontend_views(s, path, &out);
    if (!out.ok) {
        session_set_diag_from_front(s, &out.diag, path, &out.map);
        compile_outcome_free(&out);
        return 1;
    }
    session_set_diag_none(s);
    s->last_error = "";
    compile_outcome_free(&out);
    return 0;
}

static int session_preprocess_impl(CosmicSessionImpl *s, const char *path) {
    if (!path || !*path) {
        session_set_last_error(s, "invalid source path");
        return COSMIC_SESSION_ERR_INVALID_ARG;
    }
    FrontDiag diag;
    memset(&diag, 0, sizeof(diag));
    FrontLineMap loaded_map;
    FrontLineMap expanded_map;
    memset(&loaded_map, 0, sizeof(loaded_map));
    memset(&expanded_map, 0, sizeof(expanded_map));
    char *loaded = front_load_source_mapped(path, &diag, &loaded_map);
    char *expanded = NULL;
    if (loaded) expanded = front_expand_hop_mapped(loaded, &diag, &loaded_map, &expanded_map);
    free(loaded);
    front_line_map_free(&loaded_map);
    s->compile_path = arena_strdup(s, path);
    if (!expanded) {
        session_set_diag_from_front(s, &diag, path, NULL);
        front_line_map_free(&expanded_map);
        front_diag_free(&diag);
        return 1;
    }
    s->pre_text = arena_strdup(s, expanded);
    s->pre_text_len = strlen(s->pre_text);
    size_t n = 0;
    s->latest_map = session_store_map(s, &expanded_map, path, &n);
    s->latest_map_count = n;
    session_set_diag_none(s);
    s->last_error = "";
    free(expanded);
    front_line_map_free(&expanded_map);
    front_diag_free(&diag);
    return 0;
}

static int session_build_exe_impl(CosmicSessionImpl *s, const char *path, const char *out_path) {
    if (!path || !*path || !out_path || !*out_path) {
        session_set_last_error(s, "invalid source or output path");
        return COSMIC_SESSION_ERR_INVALID_ARG;
    }
    CompileOutcome out;
    session_compile_pipeline(s, path, NULL, 0, 0, 1, &out);
    session_store_frontend_views(s, path, &out);
    if (!out.ok) {
        session_set_diag_from_front(s, &out.diag, path, &out.map);
        compile_outcome_free(&out);
        return 1;
    }
    AotError aot;
    memset(&aot, 0, sizeof(aot));
    int arc = x64_aot_compile(out.bytes, out.len, out_path, &aot);
    if (arc != 0) {
        int line = aot.line > 0 ? aot.line : 1;
        const char *file = path;
        if (out.map.n > 0) {
            const char *mf = NULL;
            int ml = line;
            front_line_map_resolve(&out.map, line, &mf, &ml);
            if (mf) file = mf;
            if (ml > 0) line = ml;
        }
        session_set_diag_single(s, file, line, "error",
                                aot.message ? aot.message : "x64 backend failed");
        aot_error_free(&aot);
        compile_outcome_free(&out);
        return 1;
    }
    aot_error_free(&aot);
    session_set_diag_none(s);
    s->last_error = "";
    compile_outcome_free(&out);
    return 0;
}

/* ============================================================
 * ValueSpec <-> internal Value conversions (host functions)
 * ============================================================ */
typedef struct TempAlloc {
    void *ptr;
    struct TempAlloc *next;
} TempAlloc;

static void *temp_alloc(TempAlloc **list, size_t size) {
    void *p = xmalloc(size ? size : 1);
    TempAlloc *node = (TempAlloc *)xmalloc(sizeof(TempAlloc));
    node->ptr = p;
    node->next = *list;
    *list = node;
    return p;
}

static void temp_free_all(TempAlloc *list) {
    while (list) {
        TempAlloc *n = list->next;
        free(list->ptr);
        free(list);
        list = n;
    }
}

static int spec_from_value(const Value *v, CosmicValueSpec *out, TempAlloc **tmp) {
    memset(out, 0, sizeof(*out));
    if (!v) {
        out->kind = COSMIC_VK_NONE;
        return 0;
    }
    switch (v->tag) {
        case V_NONE:
            out->kind = COSMIC_VK_NONE;
            return 0;
        case V_INT:
            out->kind = COSMIC_VK_INT;
            out->i = v->u.i;
            return 0;
        case V_FLOAT:
            out->kind = COSMIC_VK_FLOAT;
            out->f = v->u.f;
            return 0;
        case V_TEXT: {
            const char *text = v->u.s ? v->u.s : "";
            size_t len = strlen(text);
            char *copy = (char *)temp_alloc(tmp, len + 1);
            memcpy(copy, text, len + 1);
            out->kind = COSMIC_VK_TEXT;
            out->text = copy;
            out->text_len = len;
            return 0;
        }
        case V_COMPLEX:
            out->kind = COSMIC_VK_COMPLEX;
            out->re = v->u.c.re;
            out->im = v->u.c.im;
            return 0;
        case V_BIGINT: {
            char *text = bi_to_text(v->u.big);
            out->kind = COSMIC_VK_BIGINT;
            out->text = (const char *)temp_alloc(tmp, strlen(text) + 1);
            strcpy((char *)out->text, text);
            out->text_len = strlen(out->text);
            free(text);
            return 0;
        }
        case V_ARRAY: {
            const ArrayVal *a = v->u.arr;
            out->kind = COSMIC_VK_ARRAY;
            if (a) {
                double *copy = NULL;
                if (a->len > 0 && a->data) {
                    copy = (double *)temp_alloc(tmp, a->len * sizeof(double));
                    memcpy(copy, a->data, a->len * sizeof(double));
                }
                out->array = copy;
                out->array_len = a->len;
            }
            return 0;
        }
        case V_RECORD: {
            const RecordVal *r = v->u.rec;
            out->kind = COSMIC_VK_RECORD;
            if (r && r->nfields > 0) {
                CosmicValueSpec *fields = (CosmicValueSpec *)temp_alloc(
                    tmp, sizeof(CosmicValueSpec) * (size_t)r->nfields);
                for (int i = 0; i < r->nfields; i++) {
                    if (spec_from_value(&r->fields[i], &fields[i], tmp) != 0) return -1;
                }
                out->fields = fields;
                out->field_count = (size_t)r->nfields;
            }
            return 0;
        }
        case V_BYTES: {
            const BytesVal *b = v->u.bytes;
            out->kind = COSMIC_VK_BYTES;
            if (b) {
                unsigned char *copy = NULL;
                if (b->len > 0 && b->data) {
                    copy = (unsigned char *)temp_alloc(tmp, b->len);
                    memcpy(copy, b->data, b->len);
                }
                out->bytes = copy;
                out->bytes_len = b->len;
            }
            return 0;
        }
    }
    out->kind = COSMIC_VK_NONE;
    return 0;
}

static int value_from_spec(const CosmicValueSpec *spec, Value *out);

/* v23.4: host->VM copies stay untracked (never owned by any VM heap) */
static int value_from_spec_inner(const CosmicValueSpec *spec, Value *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    *out = v_none();
    if (!spec) return 0;
    switch (spec->kind) {
        case COSMIC_VK_NONE:
            *out = v_none();
            return 0;
        case COSMIC_VK_INT:
            *out = v_int(spec->i);
            return 0;
        case COSMIC_VK_FLOAT:
            *out = v_float(spec->f);
            return 0;
        case COSMIC_VK_TEXT: {
            const char *text = spec->text;
            size_t len = spec->text_len;
            if (!text) {
                if (len > 0) return -1;
                *out = v_text("");
                return 0;
            }
            if (len == 0) len = strlen(text);
            if (len > (size_t)64u * 1024u * 1024u) return -1;
            char *copy = xstrndup(text, len);
            *out = v_text(copy);
            free(copy);
            return 0;
        }
        case COSMIC_VK_COMPLEX:
            *out = v_complex(spec->re, spec->im);
            return 0;
        case COSMIC_VK_BIGINT: {
            const char *text = spec->text;
            if (!text) {
                *out = v_bigint(bi_from_i64(0));
                return 0;
            }
            size_t len = spec->text_len ? spec->text_len : strlen(text);
            if (len > 1024u * 1024u) return -1;
            char *copy = xstrndup(text, len);
            BigInt *b = bi_from_text(copy);
            free(copy);
            if (!b) return -1;
            *out = v_bigint(b);
            return 0;
        }
        case COSMIC_VK_ARRAY: {
            size_t len = spec->array ? spec->array_len : 0;
            if (len > (size_t)64u * 1024u * 1024u) return -1;
            ArrayVal *a = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
            a->len = len;
            a->rows = 0;
            a->cols = 0;
            a->is_matrix = 0;
            a->data = (double *)gc_data_alloc((len ? len : 1) * sizeof(double), 1);
            if (len && spec->array) memcpy(a->data, spec->array, len * sizeof(double));
            *out = v_array(a);
            return 0;
        }
        case COSMIC_VK_RECORD: {
            size_t n = spec->fields ? spec->field_count : 0;
            if (n > 1024u * 1024u) return -1;
            RecordVal *r = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
            r->nfields = (int)n;
            r->fields = (Value *)gc_data_alloc((n ? n : 1) * sizeof(Value), 1);
            for (size_t i = 0; i < n; i++) {
                if (value_from_spec(&spec->fields[i], &r->fields[i]) != 0) return -1;
            }
            *out = v_record(r);
            return 0;
        }
        case COSMIC_VK_BYTES: {
            size_t len = spec->bytes ? spec->bytes_len : 0;
            if (len > (size_t)64u * 1024u * 1024u) return -1;
            BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
            b->len = len;
            b->cap = len;
            b->data = (unsigned char *)gc_data_alloc(len ? len : 1, 1);
            if (len && spec->bytes) memcpy(b->data, spec->bytes, len);
            *out = v_bytes(b);
            return 0;
        }
        default:
            /* Unknown kind: forgivingly treat as nil. */
            *out = v_none();
            return 0;
    }
}

static int value_from_spec(const CosmicValueSpec *spec, Value *out) {
    GcHeap *prev = gc_set_current_heap(NULL);
    int rc = value_from_spec_inner(spec, out);
    gc_set_current_heap(prev);
    return rc;
}

static int arena_spec_from_value(CosmicSessionImpl *s, const Value *v, CosmicValueSpec *out) {
    memset(out, 0, sizeof(*out));
    if (!v) {
        out->kind = COSMIC_VK_NONE;
        return 0;
    }
    switch (v->tag) {
        case V_NONE:
            out->kind = COSMIC_VK_NONE;
            return 0;
        case V_INT:
            out->kind = COSMIC_VK_INT;
            out->i = v->u.i;
            return 0;
        case V_FLOAT:
            out->kind = COSMIC_VK_FLOAT;
            out->f = v->u.f;
            return 0;
        case V_TEXT: {
            const char *text = v->u.s ? v->u.s : "";
            size_t len = strlen(text);
            out->kind = COSMIC_VK_TEXT;
            out->text = arena_strndup(s, text, len);
            out->text_len = len;
            return 0;
        }
        case V_COMPLEX:
            out->kind = COSMIC_VK_COMPLEX;
            out->re = v->u.c.re;
            out->im = v->u.c.im;
            return 0;
        case V_BIGINT: {
            char *text = bi_to_text(v->u.big);
            out->kind = COSMIC_VK_BIGINT;
            out->text = arena_strdup(s, text ? text : "0");
            out->text_len = strlen(out->text);
            free(text);
            return 0;
        }
        case V_ARRAY: {
            const ArrayVal *a = v->u.arr;
            out->kind = COSMIC_VK_ARRAY;
            if (a) {
                double *copy = NULL;
                if (a->len > 0 && a->data) {
                    copy = (double *)arena_alloc(s, a->len * sizeof(double));
                    memcpy(copy, a->data, a->len * sizeof(double));
                }
                out->array = copy;
                out->array_len = a->len;
            }
            return 0;
        }
        case V_RECORD: {
            const RecordVal *r = v->u.rec;
            out->kind = COSMIC_VK_RECORD;
            if (r && r->nfields > 0) {
                CosmicValueSpec *fields = (CosmicValueSpec *)arena_alloc(
                    s, sizeof(CosmicValueSpec) * (size_t)r->nfields);
                for (int i = 0; i < r->nfields; i++) {
                    if (arena_spec_from_value(s, &r->fields[i], &fields[i]) != 0) return -1;
                }
                out->fields = fields;
                out->field_count = (size_t)r->nfields;
            }
            return 0;
        }
        case V_BYTES: {
            const BytesVal *b = v->u.bytes;
            out->kind = COSMIC_VK_BYTES;
            if (b) {
                unsigned char *copy = NULL;
                if (b->len > 0 && b->data) {
                    copy = (unsigned char *)arena_alloc(s, b->len);
                    memcpy(copy, b->data, b->len);
                }
                out->bytes = copy;
                out->bytes_len = b->len;
            }
            return 0;
        }
    }
    out->kind = COSMIC_VK_NONE;
    return 0;
}

/* ============================================================
 * VM hooks
 * ============================================================ */
static void session_hook_write(void *ud, const char *bytes, size_t len) {
    SessionRunCtx *ctx = (SessionRunCtx *)ud;
    if (!ctx || !ctx->s->host.write) return; /* write=NULL discards output */
    ctx->s->host.write(ctx->s->host.userdata, bytes, len);
}

static int session_hook_read_line(void *ud, char *buf, size_t cap) {
    SessionRunCtx *ctx = (SessionRunCtx *)ud;
    if (!ctx || !buf || cap == 0) return 0;
    buf[0] = 0;
    if (!ctx->s->host.read_line) return 0; /* read_line=NULL => EOF */
    int rc = ctx->s->host.read_line(ctx->s->host.userdata, buf, cap);
    buf[cap - 1] = 0;
    return rc ? 1 : 0;
}

static int session_hook_exec(void *ud, const char *cmd, char *out, size_t cap, size_t *out_len) {
    SessionRunCtx *ctx = (SessionRunCtx *)ud;
    if (out_len) *out_len = 0;
    if (!ctx || !ctx->s->host.exec) return -1; /* exec=NULL disables external commands */
    return ctx->s->host.exec(ctx->s->host.userdata, cmd, out, cap, out_len);
}

static HostFnRecord *session_find_hostfn(CosmicSessionImpl *s, const char *name) {
    if (!s || !name) return NULL;
    for (size_t i = 0; i < s->nhost_fns; i++) {
        if (str_ieq(s->host_fns[i].name, name)) return &s->host_fns[i];
    }
    return NULL;
}

static int session_hook_call(void *ud, const char *name, const Value *args, int argc, Value *result) {
    SessionRunCtx *ctx = (SessionRunCtx *)ud;
    if (!ctx) return 1;
    CosmicSessionImpl *s = ctx->s;
    HostFnRecord *hf = session_find_hostfn(s, name);
    if (!hf) return 1; /* unknown: let VM continue its normal resolution/error */

    TempAlloc *tmp = NULL;
    CosmicValueSpec *spec_args = NULL;
    if (argc > 0) {
        if (argc > 1024) {
            temp_free_all(tmp);
            vm_fail(ctx->vm, "host function '%s' has too many arguments", name ? name : "");
        }
        spec_args = (CosmicValueSpec *)temp_alloc(&tmp, sizeof(CosmicValueSpec) * (size_t)argc);
        for (int i = 0; i < argc; i++) {
            if (spec_from_value(&args[i], &spec_args[i], &tmp) != 0) {
                temp_free_all(tmp);
                vm_fail(ctx->vm, "host function '%s' argument conversion failed", name ? name : "");
            }
        }
    }
    CosmicValueSpec result_spec;
    memset(&result_spec, 0, sizeof(result_spec));
    result_spec.kind = COSMIC_VK_NONE;
    int rc = hf->fn(hf->userdata, spec_args, (size_t)argc, &result_spec);
    if (rc != 0) {
        temp_free_all(tmp);
        char msg[256];
        snprintf(msg, sizeof(msg), "host function '%s' failed", name ? name : "");
        vm_fail(ctx->vm, "%s", msg);
    }
    /* Convert before releasing temporary argument views: a callback may return
     * one of its borrowed arguments directly. */
    *result = v_none();
    int conv_rc = value_from_spec(&result_spec, result);
    temp_free_all(tmp);
    if (conv_rc != 0) {
        vm_fail(ctx->vm, "host function '%s' returned an unsupported value", name ? name : "");
    }
    return 0;
}

static void session_apply_vm_settings(CosmicSessionImpl *s, Vm *vm, SessionRunCtx *ctx) {
    vm->allow_external_commands = s->opts.allow_external ? 1 : 0;
    vm->no_input = s->opts.no_input < 0 ? (s->host.read_line ? 0 : 1)
                                         : (s->opts.no_input ? 1 : 0);
    vm->max_loop_iterations = (long)(s->opts.max_loop > 0 ? s->opts.max_loop : 0);
    if (s->opts.strict >= 0) vm->strict = s->opts.strict ? 1 : 0;
    vm_set_no_warnings(vm, s->opts.no_warnings);
    vm->prog_argc = s->opts.argc;
    vm->prog_argv = s->opts.argv;
    vm_jit_configure(vm, s->opts.jit ? 1 : 0, 200, 0);
    vm->host.userdata = ctx;
    vm->host.write = session_hook_write;
    vm->host.read_line = session_hook_read_line;
    vm->host.exec = session_hook_exec;
    vm->host.call = session_hook_call;
}

/* ============================================================
 * Run
 * ============================================================ */
static const char *session_err_message(const char *err) {
    if (!err) return "runtime error";
    if (strncmp(err, "line ", 5) == 0) {
        const char *colon = strchr(err, ':');
        if (colon) {
            const char *p = colon + 1;
            if (*p == ' ') p++;
            return *p ? p : err;
        }
    }
    return err;
}

static void session_resolve_line(const SessionMapEntry *map, size_t map_count,
                                 const char *fallback_file, int gen_line,
                                 const char **out_file, int *out_line) {
    const char *file = fallback_file ? fallback_file : "";
    int line = gen_line > 0 ? gen_line : 0;
    if (map && gen_line > 0 && (size_t)gen_line <= map_count) {
        file = map[gen_line - 1].file;
        line = map[gen_line - 1].line;
    }
    if (out_file) *out_file = file;
    if (out_line) *out_line = line;
}

static int session_run_impl(CosmicSessionImpl *s) {
    const unsigned char *bc = NULL;
    size_t bc_len = 0;
    const SessionMapEntry *run_map = NULL;
    size_t run_map_count = 0;
    const char *run_path = "";
    char *wd = NULL;

    cosmic_mutex_lock(&s->state_mutex);
    if (s->running) {
        cosmic_mutex_unlock(&s->state_mutex);
        return COSMIC_RUN_BUSY;
    }
    if (!s->bytecode || s->bytecode_len == 0) {
        cosmic_mutex_unlock(&s->state_mutex);
        session_make_result(s, COSMIC_RUN_LOAD_ERROR, 0, s->compile_path, 0,
                            "no bytecode loaded");
        return COSMIC_RUN_LOAD_ERROR;
    }
    bc = s->bytecode;
    bc_len = s->bytecode_len;
    run_map = s->run_map;
    run_map_count = s->run_map_count;
    run_path = s->compile_path;
    s->running = 1;
    s->stop_requested = 0;
    s->vm = NULL;
    cosmic_mutex_unlock(&s->state_mutex);

    wd = s->opts.working_dir ? xstrdup(s->opts.working_dir) : NULL;

    char *load_err = NULL;
    Vm *vm = vm_load(bc, bc_len, &load_err);
    if (!vm) {
        cosmic_mutex_lock(&s->state_mutex);
        s->running = 0;
        s->vm = NULL;
        cosmic_mutex_unlock(&s->state_mutex);
        session_make_result(s, COSMIC_RUN_LOAD_ERROR, 0, run_path, 0,
                            load_err ? load_err : "invalid bytecode");
        free(load_err);
        free(wd);
        return COSMIC_RUN_LOAD_ERROR;
    }

    cosmic_mutex_lock(&s->state_mutex);
    s->vm = vm;
    if (s->stop_requested) vm->stop_requested = 1;
    cosmic_mutex_unlock(&s->state_mutex);

    SessionRunCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.s = s;
    ctx.vm = vm;
    session_apply_vm_settings(s, vm, &ctx);
    if (vm->strict && vm->tolerant) {
        cosmic_mutex_lock(&s->state_mutex);
        s->vm = NULL;
        s->running = 0;
        s->stop_requested = 0;
        cosmic_mutex_unlock(&s->state_mutex);
        vm_free(vm);
        free(wd);
        session_make_result(s, COSMIC_RUN_INVALID, 0, run_path, 0,
                            "strict and tolerant are mutually exclusive");
        return COSMIC_RUN_INVALID;
    }

    int use_cwd = (wd && *wd && path_is_dir(wd)) ? 1 : 0;
    char *oldcwd = NULL;
    if (use_cwd) {
        cosmic_mutex_lock(&g_cwd_lock);
        oldcwd = get_cwd();
        if (!oldcwd || cosmic_chdir(wd) != 0) {
            free(oldcwd);
            oldcwd = NULL;
            use_cwd = 0;
            cosmic_mutex_unlock(&g_cwd_lock);
        }
    }

    char *err = NULL;
    int exit_code = 0;
    int run_rc = vm_run(vm, &exit_code, &err);

    cosmic_mutex_lock(&s->state_mutex);
    int stop_req = s->stop_requested;
    int vm_stopped = vm->stopped;
    s->vm = NULL;
    s->running = 0;
    s->stop_requested = 0;
    cosmic_mutex_unlock(&s->state_mutex);

    int gen_line = vm->error_line;
    char vm_msg[1024];
    vm_msg[0] = 0;
    if (vm->error_message[0]) snprintf(vm_msg, sizeof(vm_msg), "%s", vm->error_message);

    vm_free(vm);
    vm = NULL;

    if (use_cwd) {
        if (oldcwd) {
            cosmic_chdir(oldcwd);
            free(oldcwd);
        }
        cosmic_mutex_unlock(&g_cwd_lock);
    }
    free(wd);

    if (stop_req || vm_stopped) {
        const char *mapped_file = NULL;
        int mapped_line = gen_line;
        session_resolve_line(run_map, run_map_count, run_path, gen_line,
                             &mapped_file, &mapped_line);
        session_make_result(s, COSMIC_RUN_STOPPED, 0, mapped_file, mapped_line,
                            "execution stopped");
        free(err);
        return COSMIC_RUN_STOPPED;
    }
    if (run_rc != 0) {
        if (gen_line <= 0 && err) {
            int parsed = 0;
            if (sscanf(err, "line %d", &parsed) == 1) gen_line = parsed;
        }
        const char *msg = vm_msg[0] ? vm_msg : session_err_message(err);
        const char *mapped_file = NULL;
        int mapped_line = gen_line;
        session_resolve_line(run_map, run_map_count, run_path, gen_line,
                             &mapped_file, &mapped_line);
        session_make_result(s, COSMIC_RUN_RUNTIME_ERROR, 0, mapped_file, mapped_line, msg);
        free(err);
        return COSMIC_RUN_RUNTIME_ERROR;
    }
    free(err);
    session_make_result(s, COSMIC_RUN_OK, exit_code, "", 0, "");
    return COSMIC_RUN_OK;
}

/* ============================================================
 * call into .cos
 * ============================================================ */
static int session_call_impl(CosmicSessionImpl *s, const char *name,
                             const CosmicValueSpec *args, size_t argc,
                             CosmicValueSpec *out) {
    if (!name || !*name || argc > 1024) {
        session_set_last_error(s, "invalid function name or argument count");
        return COSMIC_SESSION_ERR_INVALID_ARG;
    }
    if (out) memset(out, 0, sizeof(*out));

    const unsigned char *bc = NULL;
    size_t bc_len = 0;
    cosmic_mutex_lock(&s->state_mutex);
    if (s->running) {
        cosmic_mutex_unlock(&s->state_mutex);
        return COSMIC_SESSION_ERR_BUSY;
    }
    if (!s->bytecode || s->bytecode_len == 0) {
        cosmic_mutex_unlock(&s->state_mutex);
        session_set_last_error(s, "no bytecode loaded");
        return COSMIC_SESSION_ERR_IO;
    }
    bc = s->bytecode;
    bc_len = s->bytecode_len;
    s->running = 1;
    s->stop_requested = 0;
    s->vm = NULL;
    cosmic_mutex_unlock(&s->state_mutex);

    char *load_err = NULL;
    Vm *vm = vm_load(bc, bc_len, &load_err);
    if (!vm) {
        cosmic_mutex_lock(&s->state_mutex);
        s->running = 0;
        cosmic_mutex_unlock(&s->state_mutex);
        session_set_last_error(s, load_err ? load_err : "invalid bytecode");
        free(load_err);
        return COSMIC_RUN_LOAD_ERROR;
    }
    cosmic_mutex_lock(&s->state_mutex);
    s->vm = vm;
    cosmic_mutex_unlock(&s->state_mutex);

    SessionRunCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.s = s;
    ctx.vm = vm;
    session_apply_vm_settings(s, vm, &ctx);

    Value *vargs = argc ? (Value *)xcalloc(argc, sizeof(Value)) : NULL;
    int conv_ok = 1;
    for (size_t i = 0; i < argc; i++) {
        if (!args || value_from_spec(&args[i], &vargs[i]) != 0) {
            conv_ok = 0;
            break;
        }
    }

    Vm *runvm = vm;
    jmp_buf jb;
    jmp_buf *prev = runvm->err_jmp;
    volatile int raised = 0;
    int found = 0;
    Value out_val = v_none();
    if (conv_ok) {
        if (setjmp(jb) == 0) {
            runvm->err_jmp = &jb;
            found = vm_call_function(runvm, name, vargs, (int)argc, &out_val);
            runvm->err_jmp = prev;
        } else {
            runvm->err_jmp = prev;
            raised = 1;
        }
    }
    free(vargs);

    cosmic_mutex_lock(&s->state_mutex);
    int vm_stopped = runvm->stopped;
    s->vm = NULL;
    s->running = 0;
    s->stop_requested = 0;
    cosmic_mutex_unlock(&s->state_mutex);

    int gen_line = runvm->error_line;
    char errmsg[1024];
    errmsg[0] = 0;
    if (runvm->error_message[0]) snprintf(errmsg, sizeof(errmsg), "%s", runvm->error_message);

    int rc = 0;
    if (!conv_ok) {
        rc = COSMIC_SESSION_ERR_INVALID_ARG;
        session_set_last_error(s, "invalid argument value");
    } else if (vm_stopped) {
        rc = COSMIC_RUN_STOPPED;
        session_set_last_error(s, "execution stopped");
    } else if (raised) {
        rc = COSMIC_SESSION_ERR_BUSY;
        char mapped[1200];
        const char *mf = NULL;
        int ml = gen_line;
        session_resolve_line(s->run_map, s->run_map_count, s->compile_path,
                             gen_line, &mf, &ml);
        if (ml > 0)
            snprintf(mapped, sizeof(mapped), "%s:%d: %s", mf ? mf : "", ml,
                     errmsg[0] ? errmsg : "runtime error");
        else
            snprintf(mapped, sizeof(mapped), "%s", errmsg[0] ? errmsg : "runtime error");
        session_set_last_error(s, mapped);
    } else if (!found) {
        rc = COSMIC_SESSION_ERR_INVALID_ARG;
        session_set_last_error(s, "unknown function");
    } else if (out) {
        if (arena_spec_from_value(s, &out_val, out) != 0) {
            rc = COSMIC_SESSION_ERR_IO;
            session_set_last_error(s, "cannot convert result value");
        }
    }

    vm_free(runvm);
    return rc;
}

/* ============================================================
 * Public API
 * ============================================================ */
int cosmic_runtime_abi_version(void) { return COSMIC_RUNTIME_ABI_VERSION; }

const char *cosmic_runtime_version_string(void) { return "cosmic 6.0.0 (Nyx)"; }

CosmicSession cosmic_session_new(const CosmicRunOptions *options, const CosmicHostTable *host) {
    CosmicSessionImpl *s = (CosmicSessionImpl *)xcalloc(1, sizeof(CosmicSessionImpl));
    cosmic_mutex_init(&s->state_mutex);
    session_copy_options(s, options);
    session_copy_host(s, host);
    s->last_error = "";
    s->refcount = 1;
    s->closing = 0;

    cosmic_mutex_lock(&g_registry_lock);
    size_t idx = g_slot_count;
    int reuse = 0;
    for (size_t i = 0; i < g_slot_count; i++) {
        if (!g_slots[i].impl) {
            idx = i;
            reuse = 1;
            break;
        }
    }
    if (!reuse) {
        if (g_slot_count == g_slot_cap) {
            g_slot_cap = g_slot_cap ? g_slot_cap * 2 : 16;
            g_slots = (SessionSlot *)xrealloc(g_slots, g_slot_cap * sizeof(SessionSlot));
        }
        g_slot_count++;
    }
    uint32_t gen = g_next_generation++;
    if (gen == 0) gen = g_next_generation++;
    if (g_next_generation == 0) g_next_generation = 1;
    g_slots[idx].impl = s;
    g_slots[idx].generation = gen;
    CosmicSession handle = ((uint64_t)gen << 32) | (uint64_t)(idx + 1);
    cosmic_mutex_unlock(&g_registry_lock);
    return handle;
}

int cosmic_session_free(CosmicSession h) {
    if (h == 0) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    uint32_t low = (uint32_t)(h & 0xffffffffu);
    uint32_t gen = (uint32_t)(h >> 32);
    if (low == 0 || gen == 0) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    size_t idx = (size_t)(low - 1);

    cosmic_mutex_lock(&g_registry_lock);
    if (idx >= g_slot_count || !g_slots[idx].impl || g_slots[idx].generation != gen) {
        cosmic_mutex_unlock(&g_registry_lock);
        return COSMIC_SESSION_ERR_INVALID_HANDLE;
    }
    CosmicSessionImpl *s = g_slots[idx].impl;
    g_slots[idx].impl = NULL;
    g_slots[idx].generation = 0;
    s->closing = 1;

    cosmic_mutex_lock(&s->state_mutex);
    s->stop_requested = 1;
    if (s->vm) s->vm->stop_requested = 1;
    cosmic_mutex_unlock(&s->state_mutex);

    if (s->refcount > 0) s->refcount--;
    int destroy = (s->refcount == 0);
    cosmic_mutex_unlock(&g_registry_lock);
    if (destroy) session_destroy(s);
    return COSMIC_SESSION_OK;
}

int cosmic_session_compile(CosmicSession h, const char *path) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    int rc = session_compile_impl(s, path);
    session_release(s);
    return rc;
}

int cosmic_session_compile_source(CosmicSession h, const char *path_for_includes,
                                  const char *source, size_t len) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    int rc = session_compile_source_impl(s, path_for_includes, source, len);
    session_release(s);
    return rc;
}

int cosmic_session_check(CosmicSession h, const char *path) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    int rc = session_check_impl(s, path);
    session_release(s);
    return rc;
}

int cosmic_session_preprocess(CosmicSession h, const char *path) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    int rc = session_preprocess_impl(s, path);
    session_release(s);
    return rc;
}

int cosmic_session_build_exe(CosmicSession h, const char *path, const char *out_path) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    int rc = session_build_exe_impl(s, path, out_path);
    session_release(s);
    return rc;
}

int cosmic_session_run(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_RUN_INVALID;
    int rc = session_run_impl(s);
    session_release(s);
    return rc;
}

int cosmic_session_compile_and_run(CosmicSession h, const char *path) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_RUN_INVALID;
    int rc = session_compile_impl(s, path);
    if (rc != 0) {
        if (rc > 0) {
            session_make_compile_result(s);
            session_release(s);
            return COSMIC_RUN_COMPILE_ERROR;
        }
        session_release(s);
        return COSMIC_RUN_INVALID;
    }
    int rr = session_run_impl(s);
    session_release(s);
    return rr;
}

int cosmic_session_reset(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    cosmic_mutex_lock(&s->state_mutex);
    s->stop_requested = 0;
    if (s->vm) s->vm->stop_requested = 0;
    cosmic_mutex_unlock(&s->state_mutex);
    session_release(s);
    return COSMIC_SESSION_OK;
}

int cosmic_session_request_stop(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    cosmic_mutex_lock(&s->state_mutex);
    s->stop_requested = 1;
    if (s->vm) s->vm->stop_requested = 1;
    cosmic_mutex_unlock(&s->state_mutex);
    session_release(s);
    return COSMIC_SESSION_OK;
}

/* ---------- borrowed views ---------- */
const char *cosmic_session_last_error(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return "";
    const char *p = s->last_error ? s->last_error : "";
    session_release(s);
    return p;
}

size_t cosmic_session_diagnostic_count(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return 0;
    size_t n = s->latest_diag_count;
    session_release(s);
    return n;
}

const CosmicDiagnostic *cosmic_session_diagnostic(CosmicSession h, size_t i) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return NULL;
    const CosmicDiagnostic *d = (i < s->latest_diag_count) ? &s->latest_diags[i] : NULL;
    session_release(s);
    return d;
}

const char *cosmic_diagnostic_file(const CosmicDiagnostic *d) { return d && d->file ? d->file : ""; }
int cosmic_diagnostic_line(const CosmicDiagnostic *d) { return d ? d->line : 0; }
int cosmic_diagnostic_column(const CosmicDiagnostic *d) { return d ? d->column : 0; }
const char *cosmic_diagnostic_severity(const CosmicDiagnostic *d) {
    return d && d->severity ? d->severity : "";
}
const char *cosmic_diagnostic_message(const CosmicDiagnostic *d) {
    return d && d->message ? d->message : "";
}

const CosmicRunResult *cosmic_session_result(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return NULL;
    const CosmicRunResult *r = s->latest_result;
    session_release(s);
    return r;
}

int cosmic_result_status(const CosmicRunResult *r) { return r ? r->status : COSMIC_RUN_INVALID; }
int cosmic_result_exit_code(const CosmicRunResult *r) { return r ? r->exit_code : 0; }
const char *cosmic_result_error_file(const CosmicRunResult *r) {
    return r && r->error_file ? r->error_file : "";
}
int cosmic_result_error_line(const CosmicRunResult *r) { return r ? r->error_line : 0; }
int cosmic_result_error_column(const CosmicRunResult *r) { return r ? r->error_column : 0; }
const char *cosmic_result_error_message(const CosmicRunResult *r) {
    return r && r->error_message ? r->error_message : "";
}

const char *cosmic_session_preprocessed_text(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return NULL;
    const char *p = s->pre_text;
    session_release(s);
    return p;
}

const unsigned char *cosmic_session_bytecode(CosmicSession h, size_t *out_len) {
    if (out_len) *out_len = 0;
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return NULL;
    cosmic_mutex_lock(&s->state_mutex);
    const unsigned char *p = s->bytecode;
    size_t n = s->bytecode_len;
    cosmic_mutex_unlock(&s->state_mutex);
    session_release(s);
    if (out_len) *out_len = n;
    return p;
}

size_t cosmic_session_line_map_count(CosmicSession h) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return 0;
    size_t n = s->latest_map_count;
    session_release(s);
    return n;
}

int cosmic_session_map_line(CosmicSession h, int generated_line,
                            const char **file_out, int *line_out) {
    if (file_out) *file_out = NULL;
    if (line_out) *line_out = generated_line;
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    int rc = -1;
    if (generated_line > 0 && s->latest_map &&
        (size_t)generated_line <= s->latest_map_count) {
        const SessionMapEntry *e = &s->latest_map[generated_line - 1];
        if (file_out) *file_out = e->file;
        if (line_out) *line_out = e->line;
        rc = 0;
    }
    session_release(s);
    return rc;
}

int cosmic_session_call(CosmicSession h, const char *name,
                        const CosmicValueSpec *args, size_t argc,
                        CosmicValueSpec *out) {
    CosmicSessionImpl *s = session_acquire(h);
    if (!s) return COSMIC_SESSION_ERR_INVALID_HANDLE;
    int rc = session_call_impl(s, name, args, argc, out);
    session_release(s);
    return rc;
}

int cosmic_run_once(const char *path, const CosmicHostTable *host,
                    const CosmicRunOptions *options, CosmicRunSummary *out) {
    if (!out) return COSMIC_RUN_INVALID;
    CosmicRunSummary tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.struct_size = out->struct_size ? out->struct_size : sizeof(CosmicRunSummary);
    tmp.status = COSMIC_RUN_INVALID;
    CosmicSession h = cosmic_session_new(options, host);
    if (h == 0) {
        tmp.error_message[0] = 0;
        snprintf(tmp.error_message, sizeof(tmp.error_message), "cannot create session");
        size_t n = out->struct_size ? (out->struct_size < sizeof(tmp) ? out->struct_size : sizeof(tmp))
                                    : sizeof(tmp);
        memcpy(out, &tmp, n);
        return COSMIC_RUN_INVALID;
    }
    if (!path || !*path) {
        tmp.status = COSMIC_RUN_COMPILE_ERROR;
        snprintf(tmp.error_message, sizeof(tmp.error_message), "invalid source path");
    } else {
        int rc = cosmic_session_compile_and_run(h, path);
        tmp.status = rc;
        const CosmicRunResult *r = cosmic_session_result(h);
        if (r) {
            tmp.exit_code = cosmic_result_exit_code(r);
            tmp.error_line = cosmic_result_error_line(r);
            tmp.error_column = cosmic_result_error_column(r);
            snprintf(tmp.error_file, sizeof(tmp.error_file), "%s", cosmic_result_error_file(r));
            snprintf(tmp.error_message, sizeof(tmp.error_message), "%s",
                     cosmic_result_error_message(r));
        }
        size_t dc = cosmic_session_diagnostic_count(h);
        tmp.diagnostic_count = (int32_t)dc;
        if (tmp.status == COSMIC_RUN_COMPILE_ERROR && dc > 0) {
            const CosmicDiagnostic *d = cosmic_session_diagnostic(h, 0);
            if (d) {
                tmp.error_line = cosmic_diagnostic_line(d);
                tmp.error_column = cosmic_diagnostic_column(d);
                snprintf(tmp.error_file, sizeof(tmp.error_file), "%s", cosmic_diagnostic_file(d));
                snprintf(tmp.error_message, sizeof(tmp.error_message), "%s",
                         cosmic_diagnostic_message(d));
            }
        }
    }
    int status = tmp.status;
    size_t n = out->struct_size ? (out->struct_size < sizeof(tmp) ? out->struct_size : sizeof(tmp))
                                : sizeof(tmp);
    memcpy(out, &tmp, n);
    cosmic_session_free(h);
    return status;
}
