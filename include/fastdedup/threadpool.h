/* threadpool.h - fixed-size worker pool running "parallel for" jobs.
 *
 * fd_pool_run(pool, fn, arg, count) calls fn(arg, i, worker) exactly once
 * for every i in [0, count) and returns when all calls have finished.
 * Indices are handed out in increasing order; `worker` (< fd_pool_size())
 * identifies the calling worker so tasks can use per-worker scratch state
 * without locking. A pool of size 1 runs everything inline on the caller's
 * thread, so -j 1 really is single-threaded.
 * See docs/ARCHITECTURE.md section 8.
 */
#ifndef FASTDEDUP_THREADPOOL_H
#define FASTDEDUP_THREADPOOL_H

#include <stddef.h>

#include "fastdedup/platform.h"

typedef struct fd_pool fd_pool;
typedef void (*fd_task_fn)(void *arg, size_t index, unsigned worker);

fd_err fd_pool_create(fd_pool **out, unsigned workers);
unsigned fd_pool_size(const fd_pool *p);
void fd_pool_run(fd_pool *p, fd_task_fn fn, void *arg, size_t count);
void fd_pool_destroy(fd_pool *p);

#endif /* FASTDEDUP_THREADPOOL_H */
