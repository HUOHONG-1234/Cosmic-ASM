#include "vm.h"
#include <string.h>

/* ============================================================
 * v23.4 "Marisa": per-VM precise mark-sweep GC + large-buffer pool.
 *
 * Every managed object is one block [GcHdr][payload].  Allocation goes
 * through gc_alloc(), which tracks the block in the *current* VM heap
 * (thread-local, bound while a VM executes).  With no bound heap the block
 * is allocated untracked (process-lifetime), which is how task/channel deep
 * copies and host-side values stay valid across VMs.
 *
 * The collector is non-moving: addresses of live objects never change.
 * Collection only runs at safe points (interpreter dispatch, AOT/JIT call
 * boundaries, explicit gc_collect/The_world(force)); never inside a builtin
 * call where arguments live in C locals.
 * ============================================================ */

#if defined(_MSC_VER)
#define GC_TLS __declspec(thread)
#elif defined(__GNUC__)
#define GC_TLS __thread
#else
#define GC_TLS _Thread_local
#endif

typedef struct GcHdr {
    struct GcHdr *next;
    uint32_t size; /* total block bytes including this header */
    uint8_t kind;  /* GC_KIND_* */
    uint8_t mark;
    uint16_t pad;
} GcHdr;

typedef struct GcDataHdr {
    size_t cls;  /* usable payload bytes (>= requested; power of two for >= 256) */
    void *owner; /* GcHeap that owns this buffer (NULL = untracked) */
} GcDataHdr;

#define GC_POOL_MIN_LG 8  /* 256 B */
#define GC_POOL_MAX_LG 26 /* 64 MB */
#define GC_POOL_BUCKETS (GC_POOL_MAX_LG - GC_POOL_MIN_LG + 1)
#define GC_POOL_PER_BUCKET 4
#define GC_POOL_BUDGET ((size_t)64 * 1024 * 1024)
#define GC_MIN_THRESHOLD ((size_t)2 * 1024 * 1024)

typedef struct GcPoolBucket {
    void *slot[GC_POOL_PER_BUCKET];
    int cnt;
} GcPoolBucket;

struct GcHeap {
    GcHdr *all;
    GcHdr **tbl;
    size_t tbl_cap, tbl_count;
    size_t bytes;
    size_t threshold;
    size_t live_after;
    size_t collections;
    size_t freed_bytes;
    size_t pool_bytes;
    size_t pool_hits;
    int due;
    int collecting;
    Vm *owner;
    GcPoolBucket pool[GC_POOL_BUCKETS];
};

static GC_TLS GcHeap *gc_tls_cur;

/* ---------------- pointer hash set (membership) ---------------- */

static size_t gc_ptr_hash(void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p >> 4;
    x *= 0x9E3779B97F4A7C15ULL;
    x ^= x >> 29;
    return (size_t)x;
}

static void gc_tbl_insert(GcHeap *h, GcHdr *o) {
    size_t mask = h->tbl_cap - 1;
    size_t pos = gc_ptr_hash(o + 1) & mask;
    while (h->tbl[pos]) pos = (pos + 1) & mask;
    h->tbl[pos] = o;
    h->tbl_count++;
}

static GcHdr *gc_tbl_find(GcHeap *h, void *ptr) {
    if (!h || !h->tbl || !ptr) return NULL;
    size_t mask = h->tbl_cap - 1;
    size_t pos = gc_ptr_hash(ptr) & mask;
    for (;;) {
        GcHdr *o = h->tbl[pos];
        if (!o) return NULL;
        if ((void *)(o + 1) == ptr) return o;
        pos = (pos + 1) & mask;
    }
}

static void gc_tbl_rebuild(GcHeap *h) {
    size_t cap = 64;
    while (cap < h->tbl_count * 2 + 16) cap <<= 1;
    GcHdr **nt = (GcHdr **)xcalloc(cap, sizeof(GcHdr *));
    GcHdr **old = h->tbl;
    size_t oldcap = h->tbl_cap;
    h->tbl = nt;
    h->tbl_cap = cap;
    h->tbl_count = 0;
    for (GcHdr *o = h->all; o; o = o->next) gc_tbl_insert(h, o);
    (void)oldcap;
    free(old);
}

/* ---------------- data buffers (pooled, 16-byte aligned payload) ---------------- */

static size_t gc_data_class(size_t bytes) {
    if (bytes < 256) return bytes ? bytes : 1;
    size_t c = 256;
    while (c < bytes) c <<= 1;
    return c;
}

static int gc_data_lg(size_t cls) {
    if (cls < 256 || cls > ((size_t)1 << GC_POOL_MAX_LG)) return -1;
    if ((cls & (cls - 1)) != 0) return -1;
    int lg = 0;
    size_t v = cls;
    while (v > 1) { v >>= 1; lg++; }
    return lg;
}

static inline void gc_note_alloc(GcHeap *h, size_t bytes) {
    if (!h) return;
    h->bytes += bytes;
    if (h->bytes > h->threshold) {
        h->due = 1;
        if (h->owner) h->owner->gc_due = 1;
    }
}

static void *gc_data_alloc_ex(GcHeap *h, size_t bytes, int zero) {
    if (bytes == 0) bytes = 1;
    size_t cls = gc_data_class(bytes);
    int lg = gc_data_lg(cls);
    if (h && lg >= 0) {
        GcPoolBucket *b = &h->pool[lg - GC_POOL_MIN_LG];
        if (b->cnt > 0) {
            void *p = b->slot[--b->cnt];
            h->pool_bytes -= cls;
            h->pool_hits++;
            if (zero) memset(p, 0, bytes);
            gc_note_alloc(h, sizeof(GcDataHdr) + cls);
            return p;
        }
    }
    GcDataHdr *d = (GcDataHdr *)xmalloc(sizeof(GcDataHdr) + cls);
    d->cls = cls;
    d->owner = h;
    void *p = (void *)(d + 1);
    if (zero) memset(p, 0, bytes);
    gc_note_alloc(h, sizeof(GcDataHdr) + cls);
    return p;
}

/* Free a data buffer back to its *owner* heap (untracked buffers just free()).
 * Pools/accounting always use d->owner, never the current thread-local heap, so
 * reallocating/freeing an untracked copy inside a VM never pollutes that VM. */
static void gc_data_free_ex(GcHeap *h, void *p) {
    if (!p) return;
    GcDataHdr *d = ((GcDataHdr *)p) - 1;
    size_t cls = d->cls;
    if (h) {
        size_t total = sizeof(GcDataHdr) + cls;
        h->freed_bytes += total;
        if (h->bytes >= total) h->bytes -= total;
        else h->bytes = 0;
    }
    int lg = gc_data_lg(cls);
    if (h && lg >= 0) {
        GcPoolBucket *b = &h->pool[lg - GC_POOL_MIN_LG];
        if (b->cnt < GC_POOL_PER_BUCKET && h->pool_bytes + cls <= GC_POOL_BUDGET) {
            b->slot[b->cnt++] = p;
            h->pool_bytes += cls;
            return;
        }
    }
    free(d);
}

/* allocate from a specific heap (NULL = untracked) */
static void *gc_data_alloc_ex(GcHeap *h, size_t bytes, int zero);

void *gc_data_alloc(size_t bytes, int zero) { return gc_data_alloc_ex(gc_tls_cur, bytes, zero); }

void *gc_data_realloc(void *p, size_t oldbytes, size_t newbytes, int zero_new) {
    if (!p) return gc_data_alloc(newbytes, zero_new);
    if (newbytes == 0) newbytes = 1;
    GcDataHdr *d = ((GcDataHdr *)p) - 1;
    if (newbytes <= d->cls) {
        if (zero_new && oldbytes < newbytes) memset((char *)p + oldbytes, 0, newbytes - oldbytes);
        return p;
    }
    GcHeap *owner = (GcHeap *)d->owner;
    void *np = gc_data_alloc_ex(owner, newbytes, zero_new);
    size_t cp = oldbytes < newbytes ? oldbytes : newbytes;
    if (cp) memcpy(np, p, cp);
    gc_data_free_ex(owner, p);
    return np;
}

void gc_data_free(void *p) {
    if (!p) return;
    GcDataHdr *d = ((GcDataHdr *)p) - 1;
    gc_data_free_ex((GcHeap *)d->owner, p);
}

/* ---------------- object allocation ---------------- */

GcHeap *gc_heap_new(Vm *owner) {
    GcHeap *h = (GcHeap *)xcalloc(1, sizeof(GcHeap));
    h->owner = owner;
    h->threshold = GC_MIN_THRESHOLD;
    h->tbl_cap = 64;
    h->tbl = (GcHdr **)xcalloc(h->tbl_cap, sizeof(GcHdr *));
    return h;
}

void gc_heap_free(GcHeap *h) {
    if (!h) return;
    if (gc_tls_cur == h) gc_tls_cur = NULL;
    GcHdr *o = h->all;
    while (o) {
        GcHdr *nx = o->next;
        if (o->kind == GC_KIND_ARRAY) {
            ArrayVal *a = (ArrayVal *)(o + 1);
            if (a->data) free(((GcDataHdr *)a->data) - 1);
        } else if (o->kind == GC_KIND_RECORD) {
            RecordVal *r = (RecordVal *)(o + 1);
            if (r->fields) free(((GcDataHdr *)r->fields) - 1);
        } else if (o->kind == GC_KIND_BYTES) {
            BytesVal *b = (BytesVal *)(o + 1);
            if (b->data) free(((GcDataHdr *)b->data) - 1);
        }
        free(o);
        o = nx;
    }
    for (int i = 0; i < GC_POOL_BUCKETS; i++) {
        for (int k = 0; k < h->pool[i].cnt; k++) free(((GcDataHdr *)h->pool[i].slot[k]) - 1);
    }
    free(h->tbl);
    free(h);
}

void *gc_alloc(int kind, size_t payload) {
    GcHeap *h = gc_tls_cur;
    size_t total = sizeof(GcHdr) + payload;
    total = (total + 15) & ~(size_t)15;
    GcHdr *o = (GcHdr *)xmalloc(total);
    memset(o + 1, 0, total - sizeof(GcHdr));
    o->next = NULL;
    o->size = (uint32_t)total;
    o->kind = (uint8_t)kind;
    o->mark = 0;
    if (h) {
        o->next = h->all;
        h->all = o;
        if (h->tbl_count * 10 >= h->tbl_cap * 7) gc_tbl_rebuild(h);
        gc_tbl_insert(h, o);
        h->bytes += total;
        if (h->bytes > h->threshold) {
            h->due = 1;
            if (h->owner) h->owner->gc_due = 1;
        }
    }
    return (void *)(o + 1);
}

void *gc_untracked_alloc_sized(size_t payload) {
    size_t total = sizeof(GcHdr) + payload;
    total = (total + 15) & ~(size_t)15;
    GcHdr *o = (GcHdr *)xmalloc(total);
    memset(o + 1, 0, total - sizeof(GcHdr));
    o->next = NULL;
    o->size = (uint32_t)total;
    o->kind = 0;
    o->mark = 0;
    return (void *)(o + 1);
}

void gc_free_raw(void *payload) {
    if (!payload) return;
    GcHdr *o = ((GcHdr *)payload) - 1;
    free(o);
}

GcHeap *gc_current_heap(void) { return gc_tls_cur; }
GcHeap *gc_set_current_heap(GcHeap *h) {
    GcHeap *prev = gc_tls_cur;
    gc_tls_cur = h;
    return prev;
}
GcHeap *vm_gc_heap(Vm *vm) { return vm ? vm->gc : NULL; }

/* ---------------- marking ---------------- */

static void gc_mark_value(GcHeap *h, Value v);

static void gc_trace(GcHeap *h, GcHdr *o) {
    if (o->kind == GC_KIND_RECORD) {
        RecordVal *r = (RecordVal *)(o + 1);
        for (int i = 0; i < r->nfields; i++) gc_mark_value(h, r->fields[i]);
    }
}

static void gc_mark_ptr(GcHeap *h, void *p) {
    if (!p) return;
    GcHdr *o = gc_tbl_find(h, p);
    if (!o || o->mark) return;
    o->mark = 1;
    gc_trace(h, o);
}

static void gc_mark_value(GcHeap *h, Value v) {
    switch (v.tag) {
        case V_TEXT: gc_mark_ptr(h, (void *)v.u.s); break;
        case V_BIGINT: gc_mark_ptr(h, v.u.big); break;
        case V_ARRAY: gc_mark_ptr(h, v.u.arr); break;
        case V_RECORD: gc_mark_ptr(h, v.u.rec); break;
        case V_BYTES: gc_mark_ptr(h, v.u.bytes); break;
        default: break;
    }
}

static void gc_mark_ctx(GcHeap *h, Ctx *c) {
    if (!c) return;
    for (int i = 0; i < c->nvars; i++) gc_mark_value(h, c->vars[i].value);
}

/* ---------------- collection ---------------- */

void vm_gc_collect(Vm *vm) {
    if (!vm || !vm->gc) return;
    GcHeap *h = (GcHeap *)vm->gc;
    if (h->collecting) return;
    h->collecting = 1;

    /* roots */
    for (int i = 0; i < vm->sp; i++) gc_mark_value(h, vm->stack[i]);
    for (size_t i = 0; i < vm->locals_pool_used; i++) gc_mark_value(h, vm->locals_pool[i]);
    gc_mark_ctx(h, vm->main_ctx);
    gc_mark_ctx(h, vm->ctx);
    for (int i = 0; i < vm->nctx_roots; i++) gc_mark_ctx(h, vm->ctx_roots[i]);
    for (int i = 0; i < vm->ntrap; i++) gc_mark_ctx(h, vm->traps[i].ctx);
    if (vm->last_has) gc_mark_value(h, vm->last_value);

    /* sweep */
    GcHdr **pp = &h->all;
    while (*pp) {
        GcHdr *o = *pp;
        if (o->mark) {
            o->mark = 0;
            pp = &o->next;
            continue;
        }
        *pp = o->next;
        h->bytes -= o->size;
        h->freed_bytes += o->size;
        if (o->kind == GC_KIND_ARRAY) {
            ArrayVal *a = (ArrayVal *)(o + 1);
            if (a->data) gc_data_free_ex(h, a->data);
        } else if (o->kind == GC_KIND_RECORD) {
            RecordVal *r = (RecordVal *)(o + 1);
            if (r->fields) gc_data_free_ex(h, r->fields);
        } else if (o->kind == GC_KIND_BYTES) {
            BytesVal *b = (BytesVal *)(o + 1);
            if (b->data) gc_data_free_ex(h, b->data);
        }
        free(o);
    }
    h->collections++;
    h->live_after = h->bytes;
    /* v23.5: a heap whose live bytes are dominated by a few large buffers
     * (average object >= 32KB) collects cheaply, while a fresh large buffer
     * would page-fault on first touch.  Keep the headroom tight there
     * (live/8, floor 512KB, cap live/2) so the data pool hands the previous
     * result's warm pages to the next allocation; object-heavy heaps keep the
     * old 2x growth so they do not collect more often than before. */
    size_t thr;
    if (h->live_after / ((size_t)h->tbl_count + 1) >= 32u * 1024u) {
        size_t extra = h->live_after / 8;
        if (extra < GC_MIN_THRESHOLD / 4) extra = GC_MIN_THRESHOLD / 4;
        if (extra > h->live_after / 2) extra = h->live_after / 2;
        thr = h->live_after + extra;
    } else {
        thr = h->live_after * 2;
    }
    if (thr < GC_MIN_THRESHOLD) thr = GC_MIN_THRESHOLD;
    h->threshold = thr;
    h->due = 0;
    if (h->owner) h->owner->gc_due = 0;
    gc_tbl_rebuild(h);
    h->collecting = 0;
}

void vm_gc_maybe(Vm *vm) {
    if (!vm || !vm->gc_due || !vm->gc) return;
    GcHeap *h = (GcHeap *)vm->gc;
    if (h->collecting) return;
    if (vm->gc_lazy || vm->world_depth > 0) return;
    vm_gc_collect(vm);
}

int vm_gc_ready(Vm *vm) {
    GcHeap *h = vm ? (GcHeap *)vm->gc : NULL;
    return h && h->due && !h->collecting && !vm->gc_lazy && vm->world_depth <= 0;
}

size_t vm_gc_live_bytes(Vm *vm) { return vm && vm->gc ? ((GcHeap *)vm->gc)->bytes : 0; }
size_t vm_gc_collections(Vm *vm) { return vm && vm->gc ? ((GcHeap *)vm->gc)->collections : 0; }
size_t vm_gc_freed_bytes(Vm *vm) { return vm && vm->gc ? ((GcHeap *)vm->gc)->freed_bytes : 0; }
size_t vm_gc_pool_bytes(Vm *vm) { return vm && vm->gc ? ((GcHeap *)vm->gc)->pool_bytes : 0; }
size_t vm_gc_pool_hits(Vm *vm) { return vm && vm->gc ? ((GcHeap *)vm->gc)->pool_hits : 0; }
