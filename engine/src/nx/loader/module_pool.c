/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/loader/module_pool.h"
#include "nx/loader/module.h"
#include "common/utilities/common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

typedef struct {
    const SnxUnitPool* pool;
    size_t next, done;
    int failed;
    char error[1024];
#ifdef _WIN32
    CRITICAL_SECTION lock;
#else
    pthread_mutex_t lock;
#endif
} Queue;

static void lock(Queue* q) {
#ifdef _WIN32
    EnterCriticalSection(&q->lock);
#else
    pthread_mutex_lock(&q->lock);
#endif
}
static void unlock(Queue* q) {
#ifdef _WIN32
    LeaveCriticalSection(&q->lock);
#else
    pthread_mutex_unlock(&q->lock);
#endif
}

int snx_module_save_ir(SnxIr* ir, const char* dir, const char* name) {
    char *text = snx_ir_text(ir), *file = snx_format("%s.ll", name), *path = snx_path_join(dir, file);
    int rc = snx_write_file(path, text, strlen(text));
    LLVMDisposeMessage(text);
    free(file);
    free(path);
    return rc;
}

static void worker(Queue* q) {
    const SnxUnitPool* pool = q->pool;
    char error[1024], name[32], *label;
    double start, seconds;
    for (;;) {
        size_t i;
        int rc;
        lock(q);
        if (pool->abortable && snx_abort_requested() && !q->failed) {
            q->failed = 1;
            snprintf(q->error, sizeof(q->error), "aborted by the player, %zu of %zu code units compiled", q->done,
                     pool->count);
        }
        if (q->failed || q->next == pool->count) {
            unlock(q);
            return;
        }
        i = q->next++;
        unlock(q);
        error[0] = 0;
        start = snx_seconds();
        rc = pool->compile(pool->context, i, error, sizeof(error));
        seconds = snx_seconds() - start;
        label = (rc || !pool->label) ? NULL : pool->label(pool->context, i);
        lock(q);
        ++q->done;
        if (rc && !q->failed) {
            q->failed = 1;
            snprintf(q->error, sizeof(q->error), "%s", error);
        }
        if (label) {
            /* every unit: a line every few seconds or minutes, whichever the machine manages; + 1, the descriptor */
            sprintf(name, "code_%03lu", (unsigned long)i);
            snx_report_unit(q->done, pool->count + 1, name, label, pool->units[i].reused, seconds);
        }
        unlock(q);
        free(label);
    }
}
#ifdef _WIN32
static DWORD WINAPI thread_main(LPVOID p) {
    worker((Queue*)p);
    return 0;
}
#else
static void* thread_main(void* p) {
    worker((Queue*)p);
    return NULL;
}
#endif

int snx_unit_pool_run(const SnxUnitPool* pool, char* error, size_t error_size) {
    Queue q;
    unsigned i, jobs = pool->jobs, created = 0;
#ifdef _WIN32
    HANDLE* threads;
#else
    pthread_t* threads;
#endif
    memset(&q, 0, sizeof(q));
    q.pool = pool;
#ifdef _WIN32
    InitializeCriticalSection(&q.lock);
#else
    if (pthread_mutex_init(&q.lock, NULL)) { snprintf(error, error_size, "cannot initialise worker mutex"); return -1; }
#endif
    if (jobs > pool->count) jobs = (unsigned)pool->count;
    if (jobs < 1) jobs = 1;
    threads = snx_alloc(jobs * sizeof(*threads));
    for (i = 1; i < jobs; ++i) {
#ifdef _WIN32
        HANDLE h = CreateThread(NULL, 0, thread_main, &q, 0, NULL);
        if (!h) break;
        threads[created++] = h;
#else
        if (pthread_create(&threads[created], NULL, thread_main, &q)) break;
        ++created;
#endif
    }
    worker(&q);
    for (i = 0; i < created; ++i) {
#ifdef _WIN32
        WaitForSingleObject(threads[i], INFINITE);
        CloseHandle(threads[i]);
#else
        pthread_join(threads[i], NULL);
#endif
    }
#ifdef _WIN32
    DeleteCriticalSection(&q.lock);
#else
    pthread_mutex_destroy(&q.lock);
#endif
    free(threads);
    if (q.failed) snprintf(error, error_size, "%s", q.error);
    return q.failed;
}

const char* snx_module_base_name(const char* path) {
    const char *name = path, *s;
    for (s = path; *s; ++s)
        if (*s == '/' || *s == '\\') name = s + 1;
    return name;
}
