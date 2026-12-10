/* hashtable.h - Robin Hood open-addressing table used for grouping.
 *
 * The table stores no keys. Each slot holds a 64-bit hash, the index of the
 * first item of a group (head) and the group size. Key equality is decided
 * by a caller callback that compares two item indices, so one table type
 * serves size grouping, identity collapsing and digest grouping.
 * Capacity is a power of two; max load factor 0.75. No deletion.
 * See docs/ARCHITECTURE.md section 4.2.
 */
#ifndef FASTDEDUP_HASHTABLE_H
#define FASTDEDUP_HASHTABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct fd_ht_slot {
    uint64_t hash;  /* 0 = empty */
    uint32_t head;  /* item index of the group's representative */
    uint32_t count; /* number of items upserted into this group */
} fd_ht_slot;

/* Return true when items a and b have equal keys. */
typedef bool (*fd_ht_eq_fn)(void *ctx, uint32_t a, uint32_t b);

typedef struct fd_ht {
    fd_ht_slot *slots;
    size_t cap;  /* power of two (0 before init) */
    size_t len;  /* occupied slots */
} fd_ht;

/* Returns 0 / -1 (OOM). expected is a sizing hint. */
int fd_ht_init(fd_ht *ht, size_t expected);
void fd_ht_free(fd_ht *ht);
void fd_ht_clear(fd_ht *ht);

/* Find the group whose key equals item's key, or create {hash, item, 1}.
 * On a hit the slot's count is incremented and *inserted is false; linking
 * item into the group is the caller's job. Returns NULL on OOM.
 * The pointer stays valid until the next upsert. */
fd_ht_slot *fd_ht_upsert(fd_ht *ht, uint64_t hash, uint32_t item, fd_ht_eq_fn eq, void *ctx,
                         bool *inserted);

/* Lookup only; probe is an item index whose key is compared via eq. */
fd_ht_slot *fd_ht_find(const fd_ht *ht, uint64_t hash, uint32_t probe, fd_ht_eq_fn eq,
                       void *ctx);

/* Probe distance of the slot at index i (for tests / diagnostics). */
size_t fd_ht_probe_distance(const fd_ht *ht, size_t i);

/* Good 64-bit mixer (splitmix64 finalizer) for integer keys. */
static inline uint64_t fd_hash_u64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

#endif /* FASTDEDUP_HASHTABLE_H */
