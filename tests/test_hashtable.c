#include "fastdedup/hashtable.h"
#include "test_util.h"

#include <stdint.h>

typedef struct {
    const uint64_t *keys;
} key_ctx;

static bool eq_keys(void *ctx, uint32_t a, uint32_t b) {
    const key_ctx *k = (const key_ctx *)ctx;
    return k->keys[a] == k->keys[b];
}

/* Every slot's probe distance may grow by at most one per step along the
 * table, and an empty slot is always followed by a distance-0 slot. */
static int robin_hood_invariant_holds(const fd_ht *ht) {
    for (size_t i = 0; i < ht->cap; i++) {
        size_t next = (i + 1) & (ht->cap - 1);
        if (!ht->slots[next].hash) continue;
        size_t dn = fd_ht_probe_distance(ht, next);
        if (!ht->slots[i].hash) {
            if (dn != 0) return 0;
        } else if (dn > fd_ht_probe_distance(ht, i) + 1) {
            return 0;
        }
    }
    return 1;
}

static void test_grouping_counts(void) {
    enum { N = 50000, DISTINCT = 1000 };
    uint64_t *keys = (uint64_t *)malloc(N * sizeof *keys);
    uint32_t *next = (uint32_t *)malloc(N * sizeof *next);
    REQUIRE(keys && next);
    for (uint32_t i = 0; i < N; i++) keys[i] = (uint64_t)(i % DISTINCT) * 7919u;
    key_ctx ctx = {keys};

    fd_ht ht;
    REQUIRE(fd_ht_init(&ht, 4) == 0); /* tiny start: forces many resizes */
    for (uint32_t i = 0; i < N; i++) {
        bool ins;
        fd_ht_slot *s = fd_ht_upsert(&ht, fd_hash_u64(keys[i]), i, eq_keys, &ctx, &ins);
        REQUIRE(s != NULL);
        if (ins) {
            next[i] = UINT32_MAX;
        } else {
            next[i] = next[s->head];
            next[s->head] = i;
        }
    }
    CHECK_EQ_U64(ht.len, DISTINCT);
    CHECK(robin_hood_invariant_holds(&ht));
    CHECK(ht.len <= ht.cap - ht.cap / 4);

    size_t total = 0, groups = 0;
    int lists_ok = 1;
    for (size_t i = 0; i < ht.cap; i++) {
        fd_ht_slot *s = &ht.slots[i];
        if (!s->hash) continue;
        groups++;
        CHECK_EQ_U64(s->count, N / DISTINCT);
        uint32_t walked = 0;
        for (uint32_t it = s->head; it != UINT32_MAX; it = next[it]) {
            lists_ok &= keys[it] == keys[s->head];
            walked++;
        }
        lists_ok &= walked == s->count;
        total += s->count;
    }
    CHECK(lists_ok);
    CHECK_EQ_U64(groups, DISTINCT);
    CHECK_EQ_U64(total, N);
    fd_ht_free(&ht);
    free(keys);
    free(next);
}

static void test_forced_collisions(void) {
    /* Terrible hash (only 8 distinct values) - correctness must come from eq. */
    enum { N = 4000 };
    uint64_t keys[N];
    for (uint32_t i = 0; i < N; i++) keys[i] = i;
    key_ctx ctx = {keys};
    fd_ht ht;
    REQUIRE(fd_ht_init(&ht, 0) == 0);
    for (uint32_t i = 0; i < N; i++) {
        bool ins;
        REQUIRE(fd_ht_upsert(&ht, keys[i] % 8, i, eq_keys, &ctx, &ins) != NULL);
        CHECK(ins);
    }
    CHECK_EQ_U64(ht.len, N);
    CHECK(robin_hood_invariant_holds(&ht));
    int found_all = 1;
    for (uint32_t i = 0; i < N; i++) {
        fd_ht_slot *s = fd_ht_find(&ht, keys[i] % 8, i, eq_keys, &ctx);
        found_all &= s != NULL && s->head == i && s->count == 1;
    }
    CHECK(found_all);
    fd_ht_free(&ht);
}

static void test_zero_hash_and_miss(void) {
    uint64_t keys[3] = {10, 20, 30};
    key_ctx ctx = {keys};
    fd_ht ht;
    REQUIRE(fd_ht_init(&ht, 2) == 0);
    bool ins;
    REQUIRE(fd_ht_upsert(&ht, 0, 0, eq_keys, &ctx, &ins) != NULL); /* hash 0 is legal */
    CHECK(ins);
    CHECK(fd_ht_find(&ht, 0, 0, eq_keys, &ctx) != NULL);
    CHECK(fd_ht_find(&ht, 0, 1, eq_keys, &ctx) == NULL); /* same hash, different key */
    CHECK(fd_ht_find(&ht, 12345, 2, eq_keys, &ctx) == NULL);
    fd_ht_clear(&ht);
    CHECK_EQ_U64(ht.len, 0);
    CHECK(fd_ht_find(&ht, 0, 0, eq_keys, &ctx) == NULL);
    fd_ht_free(&ht);

    fd_ht empty = {0};
    CHECK(fd_ht_find(&empty, 1, 0, eq_keys, &ctx) == NULL);
}

int main(void) {
    RUN_TEST(test_grouping_counts);
    RUN_TEST(test_forced_collisions);
    RUN_TEST(test_zero_hash_and_miss);
    return TEST_SUMMARY();
}
