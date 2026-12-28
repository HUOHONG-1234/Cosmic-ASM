#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "task.h"

#include "jit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* ============================================================
 * Platform primitives
 * ============================================================ */
#ifdef _WIN32
typedef CRITICAL_SECTION TaskMutex;
typedef CONDITION_VARIABLE TaskCond;
typedef SRWLOCK SyncMutex;
typedef HANDLE TaskThread;

static void tm_init(TaskMutex *m) { InitializeCriticalSection(m); }
static void tm_destroy(TaskMutex *m) { DeleteCriticalSection(m); }
static void tm_lock(TaskMutex *m) { EnterCriticalSection(m); }
static void tm_unlock(TaskMutex *m) { LeaveCriticalSection(m); }
static void tc_init(TaskCond *c) { InitializeConditionVariable(c); }
static void tc_destroy(TaskCond *c) { (void)c; }
static void tc_wait(TaskCond *c, TaskMutex *m, int ms) {
    DWORD w = ms < 0 ? INFINITE : (DWORD)ms;
    SleepConditionVariableCS(c, m, w);
}
static void tc_broadcast(TaskCond *c) { WakeAllConditionVariable(c); }

static void sm_init(SyncMutex *m) { InitializeSRWLock(m); }
static void sm_destroy(SyncMutex *m) { (void)m; }
static void sm_lock(SyncMutex *m) { AcquireSRWLockExclusive(m); }
static int sm_trylock(SyncMutex *m) { return TryAcquireSRWLockExclusive(m) ? 1 : 0; }
static void sm_unlock(SyncMutex *m) { ReleaseSRWLockExclusive(m); }
#else
typedef pthread_mutex_t TaskMutex;
typedef pthread_cond_t TaskCond;
typedef pthread_mutex_t SyncMutex;
typedef pthread_t TaskThread;

static void tm_init(TaskMutex *m) { pthread_mutex_init(m, NULL); }
static void tm_destroy(TaskMutex *m) { pthread_mutex_destroy(m); }
static void tm_lock(TaskMutex *m) { pthread_mutex_lock(m); }
static void tm_unlock(TaskMutex *m) { pthread_mutex_unlock(m); }
static void tc_init(TaskCond *c) { pthread_cond_init(c, NULL); }
static void tc_destroy(TaskCond *c) { pthread_cond_destroy(c); }
static void tc_wait(TaskCond *c, TaskMutex *m, int ms) {
    if (ms < 0) {
        pthread_cond_wait(c, m);
        return;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(c, m, &ts);
}
static void tc_broadcast(TaskCond *c) { pthread_cond_broadcast(c); }

static void sm_init(SyncMutex *m) { pthread_mutex_init(m, NULL); }
static void sm_destroy(SyncMutex *m) { pthread_mutex_destroy(m); }
static void sm_lock(SyncMutex *m) { pthread_mutex_lock(m); }
static int sm_trylock(SyncMutex *m) { return pthread_mutex_trylock(m) == 0 ? 1 : 0; }
static void sm_unlock(SyncMutex *m) { pthread_mutex_unlock(m); }
#endif

static int64_t now_ms64(void) {
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
#endif
}

static uint64_t current_thread_id(void) {
#ifdef _WIN32
    return (uint64_t)GetCurrentThreadId();
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}

/* ============================================================
 * Deep-copy helper (workers must not share mutable Value storage).
 * v23.4: copies must be untracked (never freed by any VM's GC), so the
 * current GC heap is temporarily cleared while copying.
 * ============================================================ */
static BigInt *bi_clone(const BigInt *b) {
    if (!b) return NULL;
    int n = b->len > 0 ? b->len : 1;
    BigInt *c = (BigInt *)gc_untracked_alloc_sized(sizeof(BigInt) + (size_t)n * sizeof(uint64_t));
    c->sign = b->sign;
    c->len = n;
    c->cap = n;
    c->d = (uint64_t *)(c + 1);
    if (b->len > 0 && b->d) memcpy(c->d, b->d, (size_t)b->len * sizeof(uint64_t));
    else c->d[0] = 0;
    return c;
}

static Value v_deep_copy(const Value *src);

static Value v_deep_copy_inner(const Value *src) {
    if (!src) return v_none();
    Value v = *src;
    switch (src->tag) {
        case V_NONE:
        case V_INT:
        case V_FLOAT:
        case V_COMPLEX:
            return v;
        case V_TEXT:
            return v_text(src->u.s ? src->u.s : "");
        case V_BIGINT:
            return v_bigint(bi_clone(src->u.big));
        case V_ARRAY: {
            if (!src->u.arr) return v_none();
            ArrayVal *a = (ArrayVal *)gc_alloc(GC_KIND_ARRAY, sizeof(ArrayVal));
            a->len = src->u.arr->len;
            a->rows = src->u.arr->rows;
            a->cols = src->u.arr->cols;
            a->is_matrix = src->u.arr->is_matrix;
            a->data = (double *)gc_data_alloc((a->len ? a->len : 1) * sizeof(double), 1);
            if (a->len > 0) memcpy(a->data, src->u.arr->data, a->len * sizeof(double));
            return v_array(a);
        }
        case V_RECORD: {
            if (!src->u.rec) return v_none();
            RecordVal *r = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
            r->nfields = src->u.rec->nfields;
            r->fields = (Value *)gc_data_alloc((size_t)(r->nfields > 0 ? r->nfields : 1) * sizeof(Value), 1);
            if (r->nfields > 0) {
                for (int i = 0; i < r->nfields; i++)
                    r->fields[i] = v_deep_copy(&src->u.rec->fields[i]);
            }
            return v_record(r);
        }
        case V_BYTES: {
            if (!src->u.bytes) return v_none();
            BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
            b->len = src->u.bytes->len;
            b->cap = src->u.bytes->len ? src->u.bytes->len : 1;
            b->data = (unsigned char *)gc_data_alloc(b->cap, 0);
            if (b->len > 0) memcpy(b->data, src->u.bytes->data, b->len);
            return v_bytes(b);
        }
        default:
            return v;
    }
}

static Value v_deep_copy(const Value *src) {
    GcHeap *prev = gc_set_current_heap(NULL);
    Value r = v_deep_copy_inner(src);
    gc_set_current_heap(prev);
    return r;
}

/* ============================================================
 * Runtime / object tables
 * ============================================================ */
typedef struct Task Task;
typedef struct TaskRuntime TaskRuntime;

typedef struct TaskBridge {
    Task *task;
} TaskBridge;

typedef struct Chan {
    TaskRuntime *rt;
    TaskMutex m;
    TaskCond cv;
    int cap;
    Value *buf;
    int head, tail, count;
    int rv_busy;
    int rv_have;
    Value rv_val;
    int closed;
    int freed;
} Chan;

typedef struct MutexObj {
    TaskRuntime *rt;
    TaskMutex m;
    TaskCond cv;
    int locked;
    uint64_t owner;
    int freed;
} MutexObj;

typedef struct AtomicObj {
    TaskRuntime *rt;
    volatile int64_t value;
    int freed;
} AtomicObj;

typedef struct ThreadImpl {
#ifdef _WIN32
    HANDLE h;
    int valid;
#else
    pthread_t t;
    int valid;
#endif
} ThreadImpl;

struct Task {
    TaskRuntime *rt;
    Vm *parent;
    char *fn;
    Value *args;
    int argc;
    Vm *vm; /* protected by rt->lock */
    TaskBridge bridge;
    ThreadImpl thread;
    int status;
    int cancel;
    int released;
    int joined;
    int has_result;
    Value result;
    char *error;
    int64_t id;
};

struct TaskRuntime {
    Vm *owner;
    TaskMutex lock;
    TaskCond cv;
    TaskMutex io_lock;
    Task **tasks;
    int ntasks, cap_tasks;
    Chan **chans;
    int nchans, cap_chans;
    MutexObj **mutexes;
    int nmutexes, cap_mutexes;
    AtomicObj **atomics;
    int natomics, cap_atomics;
};

static TaskRuntime *task_rt_get(Vm *vm) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (rt) return rt;
    rt = xcalloc(1, sizeof(TaskRuntime));
    rt->owner = vm;
    tm_init(&rt->lock);
    tc_init(&rt->cv);
    tm_init(&rt->io_lock);
    vm->task_rt = rt;
    return rt;
}

static Task *task_lookup_locked(TaskRuntime *rt, int64_t id) {
    if (id <= 0) return NULL;
    int idx = (int)(id - 1);
    if (idx < 0 || idx >= rt->ntasks) return NULL;
    Task *t = rt->tasks[idx];
    if (!t || t->released) return NULL;
    return t;
}

static Chan *chan_lookup_locked(TaskRuntime *rt, int64_t id) {
    if (id <= 0) return NULL;
    int idx = (int)(id - 1);
    if (idx < 0 || idx >= rt->nchans) return NULL;
    return rt->chans[idx];
}

static MutexObj *mutex_lookup_locked(TaskRuntime *rt, int64_t id) {
    if (id <= 0) return NULL;
    int idx = (int)(id - 1);
    if (idx < 0 || idx >= rt->nmutexes) return NULL;
    return rt->mutexes[idx];
}

static AtomicObj *atomic_lookup_locked(TaskRuntime *rt, int64_t id) {
    if (id <= 0) return NULL;
    int idx = (int)(id - 1);
    if (idx < 0 || idx >= rt->natomics) return NULL;
    return rt->atomics[idx];
}

static void task_finish(Task *t, int status, Value result, int has_result, char *error) {
    TaskRuntime *rt = t->rt;
    tm_lock(&rt->lock);
    t->vm = NULL;
    t->status = status;
    if (has_result) {
        t->result = result;
        t->has_result = 1;
    }
    if (error) t->error = error;
    tc_broadcast(&rt->cv);
    tm_unlock(&rt->lock);
}

/* ============================================================
 * Worker host-hook bridges (serialized callbacks into parent)
 * ============================================================ */
static void bridge_write(void *ud, const char *bytes, size_t len) {
    TaskBridge *b = (TaskBridge *)ud;
    Task *t = b ? b->task : NULL;
    Vm *p = t ? t->parent : NULL;
    if (!p) return;
    tm_lock(&t->rt->io_lock);
    if (p->host.write) p->host.write(p->host.userdata, bytes, len);
    else if (p->out) fwrite(bytes, 1, len, p->out);
    tm_unlock(&t->rt->io_lock);
}

static int bridge_read_line(void *ud, char *buf, size_t cap) {
    TaskBridge *b = (TaskBridge *)ud;
    Task *t = b ? b->task : NULL;
    Vm *p = t ? t->parent : NULL;
    if (!p || !p->host.read_line) return 0;
    tm_lock(&t->rt->io_lock);
    int r = p->host.read_line(p->host.userdata, buf, cap);
    tm_unlock(&t->rt->io_lock);
    return r;
}

static int bridge_exec(void *ud, const char *cmd, char *out, size_t cap, size_t *out_len) {
    TaskBridge *b = (TaskBridge *)ud;
    Task *t = b ? b->task : NULL;
    Vm *p = t ? t->parent : NULL;
    if (!p || !p->host.exec) return 1;
    tm_lock(&t->rt->io_lock);
    int r = p->host.exec(p->host.userdata, cmd, out, cap, out_len);
    tm_unlock(&t->rt->io_lock);
    return r;
}

static void task_worker_exec(Task *t) {
    TaskRuntime *rt = t->rt;
    Vm *parent = t->parent;
    char *load_err = NULL;
    Vm *w = vm_load(parent->data, parent->data_len, &load_err);
    if (!w) {
        char buf[1024];
        snprintf(buf, sizeof(buf), "worker VM load failed: %s", load_err ? load_err : "unknown");
        free(load_err);
        task_finish(t, TASK_STATUS_ERROR, v_none(), 0, xstrdup(buf));
        return;
    }
    w->task_rt = rt;
    w->is_task_worker = 1;
    w->strict = parent->strict;
    w->precision = parent->precision;
    w->allow_external_commands = parent->allow_external_commands;
    w->no_input = parent->no_input;
    w->max_loop_iterations = parent->max_loop_iterations;
    w->prog_argc = parent->prog_argc;
    w->prog_argv = parent->prog_argv;
    w->out = parent->out;
    w->errout = parent->errout;
    w->gc_lazy = parent->gc_lazy;
    /* v22.3: workers inherit the parent's JIT configuration (and CPU tier), so
     * task loops are compiled instead of being interpreted. */
    w->cpu_tier = parent->cpu_tier;
    vm_jit_clone_config(w, parent);
    t->bridge.task = t;
    w->host.userdata = &t->bridge;
    w->host.write = bridge_write;
    if (parent->host.read_line) w->host.read_line = bridge_read_line;
    if (parent->host.exec) w->host.exec = bridge_exec;
    /* host.call is intentionally not inherited: host callbacks run on the caller thread. */

    tm_lock(&rt->lock);
    if (t->cancel) w->stop_requested = 1;
    t->vm = w;
    tm_unlock(&rt->lock);

    int failed = 0;
    int not_found = 0;
    Value result = v_none();
    int has_result = 0;
    char *err_copy = NULL;
    jmp_buf jb;
    w->err_jmp = &jb;
    if (setjmp(jb) == 0) {
        Value out = v_none();
        int found = vm_call_function(w, t->fn, t->args, t->argc, &out);
        w->err_jmp = NULL;
        if (!found) {
            not_found = 1;
        } else {
            result = v_deep_copy(&out);
            has_result = 1;
        }
    } else {
        w->err_jmp = NULL;
        failed = 1;
        err_copy = xstrdup(w->error_message[0] ? w->error_message : "task error");
    }
    int stopped = t->cancel || w->stopped || w->stop_requested;
    if (not_found) {
        char buf[1024];
        snprintf(buf, sizeof(buf), "task function not found: %s", t->fn);
        err_copy = xstrdup(buf);
        failed = 1;
    }
    w->task_rt = NULL;
    task_finish(t, stopped ? TASK_STATUS_STOPPED : (failed ? TASK_STATUS_ERROR : TASK_STATUS_DONE),
                result, has_result, err_copy);
    vm_free(w);
}

#ifdef _WIN32
static DWORD WINAPI task_worker_entry(LPVOID arg) {
    task_worker_exec((Task *)arg);
    return 0;
}
#else
static void *task_worker_entry(void *arg) {
    task_worker_exec((Task *)arg);
    return NULL;
}
#endif

static int thread_start(Task *t) {
#ifdef _WIN32
    t->thread.h = CreateThread(NULL, 0, task_worker_entry, t, 0, NULL);
    t->thread.valid = t->thread.h != NULL;
    return t->thread.valid ? 0 : -1;
#else
    int rc = pthread_create(&t->thread.t, NULL, task_worker_entry, t);
    t->thread.valid = rc == 0;
    return rc == 0 ? 0 : -1;
#endif
}

static void thread_join(Task *t) {
    if (!t->thread.valid || t->joined) return;
    t->joined = 1;
#ifdef _WIN32
    WaitForSingleObject(t->thread.h, INFINITE);
    CloseHandle(t->thread.h);
    t->thread.h = NULL;
#else
    pthread_join(t->thread.t, NULL);
#endif
    t->thread.valid = 0;
}

/* ============================================================
 * Task API
 * ============================================================ */
int64_t task_api_start(Vm *vm, const char *fn, const Value *args, int argc) {
    if (!fn || !fn[0]) vm_fail(vm, "task_start requires a function name");
    TaskRuntime *rt = task_rt_get(vm);
    Vm *root = rt->owner;
    int found = 0;
    for (int i = 0; i < root->nfuncs; i++) {
        if (root->funcs[i].flags & FUNC_FLAG_BLOCK) continue;
        if (str_ieq(root->funcs[i].name, fn)) { found = 1; break; }
    }
    if (!found) vm_fail(vm, "unknown task function '%s'", fn);
    Task *t = xcalloc(1, sizeof(Task));
    t->rt = rt;
    t->parent = rt->owner;
    t->fn = xstrdup(fn);
    t->argc = argc > 0 ? argc : 0;
    if (t->argc > 0) {
        t->args = xcalloc((size_t)t->argc, sizeof(Value));
        for (int i = 0; i < t->argc; i++) t->args[i] = v_deep_copy(&args[i]);
    }
    t->status = TASK_STATUS_RUNNING;
    t->result = v_none();

    tm_lock(&rt->lock);
    if (rt->ntasks == rt->cap_tasks) {
        rt->cap_tasks = rt->cap_tasks ? rt->cap_tasks * 2 : 16;
        rt->tasks = xrealloc(rt->tasks, (size_t)rt->cap_tasks * sizeof(rt->tasks[0]));
    }
    int idx = rt->ntasks++;
    t->id = (int64_t)idx + 1;
    rt->tasks[idx] = t;
    tm_unlock(&rt->lock);

    if (thread_start(t) != 0) {
        t->thread.valid = 0;
        char msg[1024];
        snprintf(msg, sizeof(msg), "failed to start task thread for '%s'", fn);
        task_finish(t, TASK_STATUS_ERROR, v_none(), 0, xstrdup(msg));
        vm_fail(vm, "failed to start task thread for '%s'", fn);
    }
    return t->id;
}

int task_api_wait(Vm *vm, int64_t id, int has_timeout, int64_t timeout_ms,
                  Value *out, char *err, size_t errcap) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (err && errcap) err[0] = 0;
    if (!rt) return TASK_WAIT_UNKNOWN;
    int64_t deadline = 0;
    if (has_timeout) {
        if (timeout_ms < 0) timeout_ms = 0;
        deadline = now_ms64() + timeout_ms;
    }
    tm_lock(&rt->lock);
    Task *t = task_lookup_locked(rt, id);
    if (!t) {
        tm_unlock(&rt->lock);
        return TASK_WAIT_UNKNOWN;
    }
    while (t->status == TASK_STATUS_RUNNING) {
        int wait_ms = 50;
        if (has_timeout) {
            int64_t rem = deadline - now_ms64();
            if (rem <= 0) {
                tm_unlock(&rt->lock);
                return TASK_WAIT_TIMEOUT;
            }
            if (rem < wait_ms) wait_ms = (int)rem;
        }
        tc_wait(&rt->cv, &rt->lock, wait_ms);
    }
    int st = t->status;
    if (st == TASK_STATUS_DONE) {
        if (out) *out = v_deep_copy(&t->result);
        tm_unlock(&rt->lock);
        return TASK_WAIT_OK;
    }
    if (err && errcap) {
        const char *m = t->error ? t->error : (st == TASK_STATUS_STOPPED ? "task stopped" : "task error");
        snprintf(err, errcap, "%s", m);
    }
    tm_unlock(&rt->lock);
    return TASK_WAIT_FAILED;
}

int task_api_status(Vm *vm, int64_t id) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return TASK_STATUS_UNKNOWN;
    tm_lock(&rt->lock);
    Task *t = task_lookup_locked(rt, id);
    int st = t ? t->status : TASK_STATUS_UNKNOWN;
    tm_unlock(&rt->lock);
    return st;
}

int task_api_result(Vm *vm, int64_t id, Value *out) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return 0;
    tm_lock(&rt->lock);
    Task *t = task_lookup_locked(rt, id);
    int ok = t && t->status == TASK_STATUS_DONE && t->has_result;
    if (ok && out) *out = v_deep_copy(&t->result);
    tm_unlock(&rt->lock);
    return ok;
}

const char *task_api_error(Vm *vm, int64_t id) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return "";
    tm_lock(&rt->lock);
    Task *t = task_lookup_locked(rt, id);
    const char *e = (t && t->error) ? t->error : "";
    tm_unlock(&rt->lock);
    return e;
}

void task_api_cancel(Vm *vm, int64_t id) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return;
    tm_lock(&rt->lock);
    Task *t = task_lookup_locked(rt, id);
    if (t) {
        t->cancel = 1;
        if (t->vm) t->vm->stop_requested = 1;
        tc_broadcast(&rt->cv);
    }
    tm_unlock(&rt->lock);
}

void task_api_release(Vm *vm, int64_t id) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return;
    tm_lock(&rt->lock);
    Task *t = task_lookup_locked(rt, id);
    if (!t) {
        tm_unlock(&rt->lock);
        return;
    }
    if (t->status == TASK_STATUS_RUNNING) {
        t->cancel = 1;
        if (t->vm) t->vm->stop_requested = 1;
        tc_broadcast(&rt->cv);
    }
    tm_unlock(&rt->lock);
    thread_join(t);
    tm_lock(&rt->lock);
    if (t->args) {
        free(t->args);
        t->args = NULL;
    }
    t->released = 1;
    tm_unlock(&rt->lock);
}

int task_api_count(Vm *vm) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return 0;
    tm_lock(&rt->lock);
    int n = 0;
    for (int i = 0; i < rt->ntasks; i++)
        if (rt->tasks[i] && !rt->tasks[i]->released) n++;
    tm_unlock(&rt->lock);
    return n;
}

/* ============================================================
 * Channel API
 * ============================================================ */
int64_t chan_api_new(Vm *vm, int capacity) {
    if (capacity < 0 || capacity > 4096) vm_fail(vm, "chan_new capacity must be 0..4096");
    TaskRuntime *rt = task_rt_get(vm);
    Chan *c = xcalloc(1, sizeof(Chan));
    c->rt = rt;
    c->cap = capacity;
    c->rv_val = v_none();
    tm_init(&c->m);
    tc_init(&c->cv);
    if (capacity > 0) c->buf = xcalloc((size_t)capacity, sizeof(Value));
    tm_lock(&rt->lock);
    if (rt->nchans == rt->cap_chans) {
        rt->cap_chans = rt->cap_chans ? rt->cap_chans * 2 : 16;
        rt->chans = xrealloc(rt->chans, (size_t)rt->cap_chans * sizeof(rt->chans[0]));
    }
    int idx = rt->nchans++;
    rt->chans[idx] = c;
    tm_unlock(&rt->lock);
    return (int64_t)idx + 1;
}

static Chan *chan_get(Vm *vm, int64_t id) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return NULL;
    tm_lock(&rt->lock);
    Chan *c = chan_lookup_locked(rt, id);
    tm_unlock(&rt->lock);
    return c;
}

void chan_api_send(Vm *vm, int64_t id, const Value *v) {
    Chan *c = chan_get(vm, id);
    if (!c) vm_fail(vm, "invalid channel handle");
    tm_lock(&c->m);
    if (c->freed) {
        tm_unlock(&c->m);
        vm_fail(vm, "channel has been freed");
    }
    if (c->cap > 0) {
        while (c->count == c->cap && !c->closed && !vm->stop_requested && !c->freed)
            tc_wait(&c->cv, &c->m, 50);
        if (c->closed || c->freed) {
            tm_unlock(&c->m);
            vm_fail(vm, "send on closed channel");
            return;
        }
        if (vm->stop_requested) {
            vm->stopped = 1;
            tm_unlock(&c->m);
            return;
        }
        c->buf[c->tail] = v_deep_copy(v);
        c->tail = (c->tail + 1) % c->cap;
        c->count++;
        tc_broadcast(&c->cv);
        tm_unlock(&c->m);
        return;
    }
    /* capacity 0: rendezvous */
    while (c->rv_busy && !c->closed && !vm->stop_requested && !c->freed)
        tc_wait(&c->cv, &c->m, 50);
    if (c->closed || c->freed) {
        tm_unlock(&c->m);
        vm_fail(vm, "send on closed channel");
        return;
    }
    if (vm->stop_requested) {
        vm->stopped = 1;
        tm_unlock(&c->m);
        return;
    }
    c->rv_busy = 1;
    c->rv_have = 1;
    c->rv_val = v_deep_copy(v);
    tc_broadcast(&c->cv);
    while (c->rv_have && !c->closed && !vm->stop_requested && !c->freed)
        tc_wait(&c->cv, &c->m, 50);
    int delivered = !c->rv_have;
    if (!delivered) {
        c->rv_have = 0;
        c->rv_busy = 0;
        tc_broadcast(&c->cv);
        int was_closed = c->closed || c->freed;
        if (!was_closed) vm->stopped = 1;
        tm_unlock(&c->m);
        if (was_closed) vm_fail(vm, "send on closed channel");
        return;
    }
    c->rv_busy = 0;
    tc_broadcast(&c->cv);
    tm_unlock(&c->m);
}

int chan_api_recv(Vm *vm, int64_t id, Value *out) {
    Chan *c = chan_get(vm, id);
    if (!c) vm_fail(vm, "invalid channel handle");
    tm_lock(&c->m);
    if (c->freed) {
        tm_unlock(&c->m);
        vm_fail(vm, "channel has been freed");
    }
    if (c->cap > 0) {
        while (c->count == 0 && !c->closed && !vm->stop_requested && !c->freed)
            tc_wait(&c->cv, &c->m, 50);
        if (c->count > 0) {
            if (out) *out = v_deep_copy(&c->buf[c->head]);
            c->head = (c->head + 1) % c->cap;
            c->count--;
            tc_broadcast(&c->cv);
            tm_unlock(&c->m);
            return 1;
        }
        int closed = c->closed || c->freed;
        if (!closed) vm->stopped = 1;
        tm_unlock(&c->m);
        return 0;
    }
    while (!c->rv_have && !c->closed && !vm->stop_requested && !c->freed)
        tc_wait(&c->cv, &c->m, 50);
    if (c->rv_have) {
        if (out) *out = v_deep_copy(&c->rv_val);
        c->rv_have = 0;
        tc_broadcast(&c->cv);
        tm_unlock(&c->m);
        return 1;
    }
    int closed = c->closed || c->freed;
    if (!closed) vm->stopped = 1;
    tm_unlock(&c->m);
    return 0;
}

int chan_api_try_recv(Vm *vm, int64_t id, Value *out) {
    Chan *c = chan_get(vm, id);
    if (!c) vm_fail(vm, "invalid channel handle");
    tm_lock(&c->m);
    if (c->freed) {
        tm_unlock(&c->m);
        vm_fail(vm, "channel has been freed");
    }
    if (c->cap > 0) {
        if (c->count > 0) {
            if (out) *out = v_deep_copy(&c->buf[c->head]);
            c->head = (c->head + 1) % c->cap;
            c->count--;
            tc_broadcast(&c->cv);
            tm_unlock(&c->m);
            return 1;
        }
        tm_unlock(&c->m);
        return 0;
    }
    if (c->rv_have) {
        if (out) *out = v_deep_copy(&c->rv_val);
        c->rv_have = 0;
        tc_broadcast(&c->cv);
        tm_unlock(&c->m);
        return 1;
    }
    tm_unlock(&c->m);
    return 0;
}

void chan_api_close(Vm *vm, int64_t id) {
    Chan *c = chan_get(vm, id);
    if (!c) vm_fail(vm, "invalid channel handle");
    tm_lock(&c->m);
    c->closed = 1;
    tc_broadcast(&c->cv);
    tm_unlock(&c->m);
}

int chan_api_is_closed(Vm *vm, int64_t id) {
    Chan *c = chan_get(vm, id);
    if (!c) vm_fail(vm, "invalid channel handle");
    tm_lock(&c->m);
    if (c->freed) {
        tm_unlock(&c->m);
        vm_fail(vm, "channel has been freed");
    }
    int closed = c->closed;
    tm_unlock(&c->m);
    return closed;
}

int chan_api_len(Vm *vm, int64_t id) {
    Chan *c = chan_get(vm, id);
    if (!c) vm_fail(vm, "invalid channel handle");
    tm_lock(&c->m);
    if (c->freed) {
        tm_unlock(&c->m);
        vm_fail(vm, "channel has been freed");
    }
    int n = c->cap > 0 ? c->count : (c->rv_have ? 1 : 0);
    tm_unlock(&c->m);
    return n;
}

void chan_api_free(Vm *vm, int64_t id) {
    Chan *c = chan_get(vm, id);
    if (!c) return;
    tm_lock(&c->m);
    c->closed = 1;
    c->freed = 1;
    tc_broadcast(&c->cv);
    tm_unlock(&c->m);
}

/* ============================================================
 * Mutex API
 * ============================================================ */
int64_t mutex_api_new(Vm *vm) {
    TaskRuntime *rt = task_rt_get(vm);
    MutexObj *m = xcalloc(1, sizeof(MutexObj));
    m->rt = rt;
    tm_init(&m->m);
    tc_init(&m->cv);
    tm_lock(&rt->lock);
    if (rt->nmutexes == rt->cap_mutexes) {
        rt->cap_mutexes = rt->cap_mutexes ? rt->cap_mutexes * 2 : 16;
        rt->mutexes = xrealloc(rt->mutexes, (size_t)rt->cap_mutexes * sizeof(rt->mutexes[0]));
    }
    int idx = rt->nmutexes++;
    rt->mutexes[idx] = m;
    tm_unlock(&rt->lock);
    return (int64_t)idx + 1;
}

static MutexObj *mutex_get(Vm *vm, int64_t id) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return NULL;
    tm_lock(&rt->lock);
    MutexObj *m = mutex_lookup_locked(rt, id);
    tm_unlock(&rt->lock);
    return m;
}

int mutex_api_is_locked(Vm *vm, int64_t id) {
    MutexObj *m = mutex_get(vm, id);
    if (!m) vm_fail(vm, "invalid mutex handle");
    tm_lock(&m->m);
    if (m->freed) { tm_unlock(&m->m); vm_fail(vm, "mutex has been freed"); }
    int locked = m->locked;
    tm_unlock(&m->m);
    return locked;
}

void mutex_api_lock(Vm *vm, int64_t id) {
    MutexObj *m = mutex_get(vm, id);
    if (!m) vm_fail(vm, "invalid mutex handle");
    uint64_t self = current_thread_id();
    tm_lock(&m->m);
    if (m->freed) { tm_unlock(&m->m); vm_fail(vm, "mutex has been freed"); }
    if (m->locked && m->owner == self) {
        tm_unlock(&m->m);
        vm_fail(vm, "mutex is already locked by this task");
    }
    while (m->locked && !vm->stop_requested && !m->freed)
        tc_wait(&m->cv, &m->m, 50);
    if (m->freed) { tm_unlock(&m->m); vm_fail(vm, "mutex has been freed"); }
    if (vm->stop_requested) {
        vm->stopped = 1;
        tm_unlock(&m->m);
        return;
    }
    m->locked = 1;
    m->owner = self;
    tm_unlock(&m->m);
}

int mutex_api_try_lock(Vm *vm, int64_t id) {
    MutexObj *m = mutex_get(vm, id);
    if (!m) vm_fail(vm, "invalid mutex handle");
    uint64_t self = current_thread_id();
    tm_lock(&m->m);
    if (m->freed) { tm_unlock(&m->m); vm_fail(vm, "mutex has been freed"); }
    int ok = 0;
    if (!m->locked) {
        m->locked = 1;
        m->owner = self;
        ok = 1;
    }
    tm_unlock(&m->m);
    return ok;
}

void mutex_api_unlock(Vm *vm, int64_t id) {
    MutexObj *m = mutex_get(vm, id);
    if (!m) vm_fail(vm, "invalid mutex handle");
    uint64_t self = current_thread_id();
    tm_lock(&m->m);
    if (m->freed) { tm_unlock(&m->m); vm_fail(vm, "mutex has been freed"); }
    if (!m->locked || m->owner != self) {
        tm_unlock(&m->m);
        vm_fail(vm, "mutex is not locked by this task");
    }
    m->locked = 0;
    m->owner = 0;
    tc_broadcast(&m->cv);
    tm_unlock(&m->m);
}

void mutex_api_free(Vm *vm, int64_t id) {
    MutexObj *m = mutex_get(vm, id);
    if (!m) return;
    tm_lock(&m->m);
    m->freed = 1;
    tc_broadcast(&m->cv);
    tm_unlock(&m->m);
}

/* ============================================================
 * Atomic API
 * ============================================================ */
int64_t atomic_api_new(Vm *vm, int64_t init) {
    TaskRuntime *rt = task_rt_get(vm);
    AtomicObj *a = xcalloc(1, sizeof(AtomicObj));
    a->rt = rt;
    a->value = init;
    tm_lock(&rt->lock);
    if (rt->natomics == rt->cap_atomics) {
        rt->cap_atomics = rt->cap_atomics ? rt->cap_atomics * 2 : 16;
        rt->atomics = xrealloc(rt->atomics, (size_t)rt->cap_atomics * sizeof(rt->atomics[0]));
    }
    int idx = rt->natomics++;
    rt->atomics[idx] = a;
    tm_unlock(&rt->lock);
    return (int64_t)idx + 1;
}

static AtomicObj *atomic_get(Vm *vm, int64_t id) {
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt) return NULL;
    tm_lock(&rt->lock);
    AtomicObj *a = atomic_lookup_locked(rt, id);
    tm_unlock(&rt->lock);
    return a;
}

int64_t atomic_api_get(Vm *vm, int64_t id) {
    AtomicObj *a = atomic_get(vm, id);
    if (!a) vm_fail(vm, "invalid atomic handle");
    if (a->freed) vm_fail(vm, "atomic has been freed");
    return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST);
}

void atomic_api_set(Vm *vm, int64_t id, int64_t v) {
    AtomicObj *a = atomic_get(vm, id);
    if (!a) vm_fail(vm, "invalid atomic handle");
    if (a->freed) vm_fail(vm, "atomic has been freed");
    __atomic_store_n(&a->value, v, __ATOMIC_SEQ_CST);
}

int64_t atomic_api_add(Vm *vm, int64_t id, int64_t delta) {
    AtomicObj *a = atomic_get(vm, id);
    if (!a) vm_fail(vm, "invalid atomic handle");
    if (a->freed) vm_fail(vm, "atomic has been freed");
    return __atomic_add_fetch(&a->value, delta, __ATOMIC_SEQ_CST);
}

int64_t atomic_api_cas(Vm *vm, int64_t id, int64_t expected, int64_t desired) {
    AtomicObj *a = atomic_get(vm, id);
    if (!a) vm_fail(vm, "invalid atomic handle");
    if (a->freed) vm_fail(vm, "atomic has been freed");
    int64_t exp = expected;
    __atomic_compare_exchange_n(&a->value, &exp, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return exp;
}

void atomic_api_free(Vm *vm, int64_t id) {
    AtomicObj *a = atomic_get(vm, id);
    if (!a) return;
    a->freed = 1;
}

/* ============================================================
 * Shutdown
 * ============================================================ */
void vm_tasks_shutdown(Vm *vm) {
    if (!vm) return;
    TaskRuntime *rt = (TaskRuntime *)vm->task_rt;
    if (!rt || rt->owner != vm) return;
    /* Cancel and join every task. */
    tm_lock(&rt->lock);
    for (int i = 0; i < rt->ntasks; i++) {
        Task *t = rt->tasks[i];
        if (t && t->status == TASK_STATUS_RUNNING) {
            t->cancel = 1;
            if (t->vm) t->vm->stop_requested = 1;
        }
    }
    tc_broadcast(&rt->cv);
    tm_unlock(&rt->lock);
    for (int i = 0; i < rt->ntasks; i++) {
        Task *t = rt->tasks[i];
        if (t) {
            thread_join(t);
            if (t->args) free(t->args);
            free(t->fn);
            free(t->error);
            free(t);
        }
    }
    for (int i = 0; i < rt->nchans; i++) {
        Chan *c = rt->chans[i];
        if (c) {
            tm_lock(&c->m);
            c->closed = 1;
            c->freed = 1;
            tc_broadcast(&c->cv);
            tm_unlock(&c->m);
            tm_destroy(&c->m);
            tc_destroy(&c->cv);
            free(c->buf);
            free(c);
        }
    }
    for (int i = 0; i < rt->nmutexes; i++) {
        MutexObj *m = rt->mutexes[i];
        if (m) {
            tm_destroy(&m->m);
            tc_destroy(&m->cv);
            free(m);
        }
    }
    for (int i = 0; i < rt->natomics; i++) free(rt->atomics[i]);
    free(rt->tasks);
    free(rt->chans);
    free(rt->mutexes);
    free(rt->atomics);
    tm_destroy(&rt->io_lock);
    tc_destroy(&rt->cv);
    tm_destroy(&rt->lock);
    vm->task_rt = NULL;
    free(rt);
}
