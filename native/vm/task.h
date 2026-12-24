#ifndef COSMIC_TASK_H
#define COSMIC_TASK_H

#include "vm.h"
#include <stddef.h>
#include <stdint.h>

/* Task status values returned by task_api_status(). */
enum {
    TASK_STATUS_UNKNOWN = 0,
    TASK_STATUS_RUNNING = 1,
    TASK_STATUS_DONE = 2,
    TASK_STATUS_ERROR = 3,
    TASK_STATUS_STOPPED = 4
};

/* Return codes for task_api_wait(). */
enum {
    TASK_WAIT_OK = 0,
    TASK_WAIT_TIMEOUT = 1,
    TASK_WAIT_FAILED = 2,
    TASK_WAIT_UNKNOWN = 3
};

int64_t task_api_start(Vm *vm, const char *fn, const Value *args, int argc);
int task_api_wait(Vm *vm, int64_t id, int has_timeout, int64_t timeout_ms,
                  Value *out, char *err, size_t errcap);
int task_api_status(Vm *vm, int64_t id);
int task_api_result(Vm *vm, int64_t id, Value *out);
const char *task_api_error(Vm *vm, int64_t id);
void task_api_cancel(Vm *vm, int64_t id);
void task_api_release(Vm *vm, int64_t id);
int task_api_count(Vm *vm);

int64_t chan_api_new(Vm *vm, int capacity);
void chan_api_send(Vm *vm, int64_t id, const Value *v);
int chan_api_recv(Vm *vm, int64_t id, Value *out);
int chan_api_try_recv(Vm *vm, int64_t id, Value *out);
void chan_api_close(Vm *vm, int64_t id);
int chan_api_len(Vm *vm, int64_t id);
int chan_api_is_closed(Vm *vm, int64_t id);
void chan_api_free(Vm *vm, int64_t id);

int64_t mutex_api_new(Vm *vm);
void mutex_api_lock(Vm *vm, int64_t id);
int mutex_api_try_lock(Vm *vm, int64_t id);
void mutex_api_unlock(Vm *vm, int64_t id);
void mutex_api_free(Vm *vm, int64_t id);
int mutex_api_is_locked(Vm *vm, int64_t id);

int64_t atomic_api_new(Vm *vm, int64_t init);
int64_t atomic_api_get(Vm *vm, int64_t id);
void atomic_api_set(Vm *vm, int64_t id, int64_t v);
int64_t atomic_api_add(Vm *vm, int64_t id, int64_t delta);
int64_t atomic_api_cas(Vm *vm, int64_t id, int64_t expected, int64_t desired);
void atomic_api_free(Vm *vm, int64_t id);

#endif
