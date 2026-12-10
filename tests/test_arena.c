#include "fastdedup/arena.h"
#include "test_util.h"

#include <stdint.h>

static void test_alignment(void) {
    fd_arena a;
    fd_arena_init(&a, 256);
    size_t aligns[] = {1, 2, 4, 8, 16, 32, 64, 4096};
    for (int round = 0; round < 50; round++) {
        for (size_t i = 0; i < sizeof aligns / sizeof aligns[0]; i++) {
            unsigned char *p = (unsigned char *)fd_arena_alloc(&a, (size_t)round + 1, aligns[i]);
            REQUIRE(p != NULL);
            CHECK(((uintptr_t)p & (aligns[i] - 1)) == 0);
            memset(p, 0xAB, (size_t)round + 1); /* must be writable; ASan catches overruns */
        }
    }
    fd_arena_destroy(&a);
}

static void test_invalid_align(void) {
    fd_arena a;
    fd_arena_init(&a, 0);
    CHECK(fd_arena_alloc(&a, 8, 0) == NULL);
    CHECK(fd_arena_alloc(&a, 8, 3) == NULL);
    CHECK(fd_arena_alloc(&a, SIZE_MAX, 8) == NULL);
    CHECK(fd_arena_calloc(&a, SIZE_MAX / 2, 4, 4) == NULL);
    fd_arena_destroy(&a);
}

static void test_distinct_and_persistent(void) {
    fd_arena a;
    fd_arena_init(&a, 128); /* tiny blocks force many block switches */
    enum { N = 2000 };
    uint32_t *ptrs[N];
    for (uint32_t i = 0; i < N; i++) {
        ptrs[i] = FD_ARENA_NEW(&a, uint32_t);
        REQUIRE(ptrs[i] != NULL);
        *ptrs[i] = i * 2654435761u;
    }
    for (uint32_t i = 0; i < N; i++) CHECK(*ptrs[i] == i * 2654435761u);
    CHECK(a.bytes_used >= N * sizeof(uint32_t));
    fd_arena_destroy(&a);
}

static void test_large_allocation(void) {
    fd_arena a;
    fd_arena_init(&a, 64);
    unsigned char *big = (unsigned char *)fd_arena_alloc(&a, 1u << 20, 16);
    REQUIRE(big != NULL);
    memset(big, 1, 1u << 20);
    char *s = fd_arena_strdup(&a, "after-big");
    CHECK_STR(s, "after-big");
    fd_arena_destroy(&a);
}

static void test_strdup_calloc_zero(void) {
    fd_arena a;
    fd_arena_init(&a, 0);
    CHECK_STR(fd_arena_strdup(&a, ""), "");
    CHECK_STR(fd_arena_strndup(&a, "hello world", 5), "hello");
    uint64_t *z = FD_ARENA_ARRAY(&a, uint64_t, 100);
    REQUIRE(z != NULL);
    int all_zero = 1;
    for (int i = 0; i < 100; i++) all_zero &= z[i] == 0;
    CHECK(all_zero);
    void *p0 = fd_arena_alloc(&a, 0, 1);
    void *p1 = fd_arena_alloc(&a, 0, 1);
    CHECK(p0 != NULL && p1 != NULL && p0 != p1);
    fd_arena_destroy(&a);
}

static void test_reset_reuses(void) {
    fd_arena a;
    fd_arena_init(&a, 1024);
    for (int i = 0; i < 100; i++) CHECK(fd_arena_alloc(&a, 100, 8) != NULL);
    fd_arena_reset(&a);
    CHECK_EQ_U64(a.bytes_used, 0);
    CHECK(a.head != NULL);
    CHECK_EQ_U64(a.bytes_reserved, 1024); /* only the most recent block is kept */
    char *s = fd_arena_strdup(&a, "again");
    CHECK_STR(s, "again");
    fd_arena_destroy(&a);
    CHECK(a.head == NULL);
}

int main(void) {
    RUN_TEST(test_alignment);
    RUN_TEST(test_invalid_align);
    RUN_TEST(test_distinct_and_persistent);
    RUN_TEST(test_large_allocation);
    RUN_TEST(test_strdup_calloc_zero);
    RUN_TEST(test_reset_reuses);
    return TEST_SUMMARY();
}
