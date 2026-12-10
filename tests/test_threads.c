/* Platform thread / mutex / condition variable wrappers. */
#include "fastdedup/platform.h"
#include "test_util.h"

enum { NTHREADS = 8, ITERS = 100000 };

typedef struct {
    fd_mutex *mu;
    fd_cond *cv;
    bool go;
    int waiting;
    long counter;
} shared_t;

static void incr_worker(void *arg) {
    shared_t *s = (shared_t *)arg;
    /* Start barrier: nobody increments before every thread is waiting. */
    fd_mutex_lock(s->mu);
    s->waiting++;
    fd_cond_broadcast(s->cv);
    while (!s->go) fd_cond_wait(s->cv, s->mu);
    fd_mutex_unlock(s->mu);

    for (int i = 0; i < ITERS; i++) {
        fd_mutex_lock(s->mu);
        s->counter++; /* non-atomic on purpose: the mutex must make it exact */
        fd_mutex_unlock(s->mu);
    }
}

static void test_mutex_counter_and_barrier(void) {
    shared_t s;
    memset(&s, 0, sizeof s);
    REQUIRE(fd_mutex_create(&s.mu) == FD_OK);
    REQUIRE(fd_cond_create(&s.cv) == FD_OK);
    fd_thread *t[NTHREADS];
    for (int i = 0; i < NTHREADS; i++) REQUIRE(fd_thread_create(&t[i], incr_worker, &s) == FD_OK);

    fd_mutex_lock(s.mu);
    while (s.waiting < NTHREADS) fd_cond_wait(s.cv, s.mu);
    CHECK_EQ_U64(s.counter, 0);
    s.go = true;
    fd_cond_broadcast(s.cv);
    fd_mutex_unlock(s.mu);

    for (int i = 0; i < NTHREADS; i++) fd_thread_join(t[i]);
    CHECK_EQ_U64(s.counter, (long)NTHREADS * ITERS);
    fd_cond_destroy(s.cv);
    fd_mutex_destroy(s.mu);
}

typedef struct {
    fd_mutex *mu;
    fd_cond *cv;
    int turn;  /* 0 = ping's turn, 1 = pong's turn */
    int rounds;
} pingpong_t;

static void pong(void *arg) {
    pingpong_t *p = (pingpong_t *)arg;
    for (int i = 0; i < p->rounds; i++) {
        fd_mutex_lock(p->mu);
        while (p->turn != 1) fd_cond_wait(p->cv, p->mu);
        p->turn = 0;
        fd_cond_signal(p->cv);
        fd_mutex_unlock(p->mu);
    }
}

static void test_cond_signal_pingpong(void) {
    pingpong_t p = {NULL, NULL, 0, 2000};
    REQUIRE(fd_mutex_create(&p.mu) == FD_OK);
    REQUIRE(fd_cond_create(&p.cv) == FD_OK);
    fd_thread *t;
    REQUIRE(fd_thread_create(&t, pong, &p) == FD_OK);
    for (int i = 0; i < p.rounds; i++) {
        fd_mutex_lock(p.mu);
        while (p.turn != 0) fd_cond_wait(p.cv, p.mu);
        p.turn = 1;
        fd_cond_signal(p.cv);
        fd_mutex_unlock(p.mu);
    }
    fd_mutex_lock(p.mu);
    while (p.turn != 0) fd_cond_wait(p.cv, p.mu);
    fd_mutex_unlock(p.mu);
    fd_thread_join(t);
    CHECK_EQ_U64(p.turn, 0);
    fd_cond_destroy(p.cv);
    fd_mutex_destroy(p.mu);
}

int main(void) {
    RUN_TEST(test_mutex_counter_and_barrier);
    RUN_TEST(test_cond_signal_pingpong);
    return TEST_SUMMARY();
}
