#include "fastdedup/threadpool.h"
#include "test_util.h"

#include <stdint.h>

typedef struct {
    unsigned *hits;    /* per index: how often it ran */
    unsigned *who;     /* per index: worker id */
    unsigned workers;
    unsigned bad_worker;
} job_t;

static void task(void *arg, size_t i, unsigned worker) {
    job_t *j = (job_t *)arg;
    j->hits[i]++; /* each index is owned by exactly one task: no race */
    j->who[i] = worker;
    if (worker >= j->workers) j->bad_worker = 1;
    /* a little work so tasks actually overlap */
    volatile uint32_t x = (uint32_t)i;
    for (int k = 0; k < 2000; k++) x = x * 1664525u + 1013904223u;
}

static void run_and_check(unsigned workers, size_t count, int rounds) {
    fd_pool *p;
    REQUIRE(fd_pool_create(&p, workers) == FD_OK);
    CHECK_EQ_U64(fd_pool_size(p), workers ? workers : 1);
    job_t j;
    j.hits = (unsigned *)calloc(count + 1, sizeof *j.hits);
    j.who = (unsigned *)calloc(count + 1, sizeof *j.who);
    j.workers = fd_pool_size(p);
    j.bad_worker = 0;
    REQUIRE(j.hits && j.who);
    for (int r = 0; r < rounds; r++) fd_pool_run(p, task, &j, count); /* pool is reusable */
    int exact = 1;
    for (size_t i = 0; i < count; i++) exact &= j.hits[i] == (unsigned)rounds;
    CHECK(exact);
    CHECK(j.bad_worker == 0);
    if (j.workers == 1) {
        int all_zero = 1;
        for (size_t i = 0; i < count; i++) all_zero &= j.who[i] == 0;
        CHECK(all_zero);
    }
    fd_pool_run(p, task, &j, 0); /* empty job returns immediately */
    fd_pool_destroy(p);
    free(j.hits);
    free(j.who);
}

static void test_inline_pool(void) { run_and_check(1, 1000, 2); }
static void test_zero_means_one(void) { run_and_check(0, 10, 1); }
static void test_four_workers(void) { run_and_check(4, 5000, 3); }
static void test_more_workers_than_tasks(void) { run_and_check(16, 3, 5); }
static void test_many_short_jobs(void) { run_and_check(8, 1, 200); }

int main(void) {
    RUN_TEST(test_inline_pool);
    RUN_TEST(test_zero_means_one);
    RUN_TEST(test_four_workers);
    RUN_TEST(test_more_workers_than_tasks);
    RUN_TEST(test_many_short_jobs);
    return TEST_SUMMARY();
}
