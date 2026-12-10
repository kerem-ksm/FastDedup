#include "fastdedup/threadpool.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    fd_pool *pool;
    unsigned id;
} worker_arg;

struct fd_pool {
    unsigned n;
    fd_thread **threads;
    worker_arg *args;
    fd_mutex *mu;
    fd_cond *work_cv; /* new job or shutdown */
    fd_cond *done_cv; /* job finished */
    /* current job, guarded by mu */
    fd_task_fn fn;
    void *arg;
    size_t count, next, done;
    bool stop;
};

static void worker_main(void *p) {
    worker_arg *wa = (worker_arg *)p;
    fd_pool *pool = wa->pool;
    fd_mutex_lock(pool->mu);
    for (;;) {
        while (!pool->stop && (pool->fn == NULL || pool->next >= pool->count))
            fd_cond_wait(pool->work_cv, pool->mu);
        if (pool->stop) break;
        size_t i = pool->next++;
        fd_task_fn fn = pool->fn;
        void *arg = pool->arg;
        fd_mutex_unlock(pool->mu);

        fn(arg, i, wa->id); /* the actual work runs without the lock */

        fd_mutex_lock(pool->mu);
        if (++pool->done == pool->count) fd_cond_signal(pool->done_cv);
    }
    fd_mutex_unlock(pool->mu);
}

unsigned fd_pool_size(const fd_pool *p) { return p->n; }

void fd_pool_destroy(fd_pool *p) {
    if (!p) return;
    if (p->threads) {
        fd_mutex_lock(p->mu);
        p->stop = true;
        fd_cond_broadcast(p->work_cv);
        fd_mutex_unlock(p->mu);
        for (unsigned i = 0; i < p->n; i++)
            if (p->threads[i]) fd_thread_join(p->threads[i]);
    }
    fd_cond_destroy(p->done_cv);
    fd_cond_destroy(p->work_cv);
    fd_mutex_destroy(p->mu);
    free(p->threads);
    free(p->args);
    free(p);
}

fd_err fd_pool_create(fd_pool **out, unsigned workers) {
    *out = NULL;
    fd_pool *p = (fd_pool *)calloc(1, sizeof *p);
    if (!p) return FD_E_NOMEM;
    p->n = workers ? workers : 1;
    if (p->n == 1) { /* inline mode: no threads, no locks */
        *out = p;
        return FD_OK;
    }
    fd_err e = fd_mutex_create(&p->mu);
    if (e == FD_OK) e = fd_cond_create(&p->work_cv);
    if (e == FD_OK) e = fd_cond_create(&p->done_cv);
    if (e == FD_OK) {
        p->threads = (fd_thread **)calloc(p->n, sizeof *p->threads);
        p->args = (worker_arg *)calloc(p->n, sizeof *p->args);
        if (!p->threads || !p->args) e = FD_E_NOMEM;
    }
    for (unsigned i = 0; e == FD_OK && i < p->n; i++) {
        p->args[i].pool = p;
        p->args[i].id = i;
        e = fd_thread_create(&p->threads[i], worker_main, &p->args[i]);
    }
    if (e != FD_OK) {
        fd_pool_destroy(p); /* joins the threads that did start */
        return e;
    }
    *out = p;
    return FD_OK;
}

void fd_pool_run(fd_pool *p, fd_task_fn fn, void *arg, size_t count) {
    if (count == 0) return;
    if (p->n == 1) {
        for (size_t i = 0; i < count; i++) fn(arg, i, 0);
        return;
    }
    fd_mutex_lock(p->mu);
    p->fn = fn;
    p->arg = arg;
    p->count = count;
    p->next = 0;
    p->done = 0;
    fd_cond_broadcast(p->work_cv);
    while (p->done < p->count) fd_cond_wait(p->done_cv, p->mu);
    p->fn = NULL;
    p->arg = NULL;
    fd_mutex_unlock(p->mu);
}
