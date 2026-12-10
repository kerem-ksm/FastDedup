#include "fastdedup/hashtable.h"

#include <stdlib.h>
#include <string.h>

#define FD_HT_MIN_CAP 16

static uint64_t norm_hash(uint64_t h) { return h ? h : 1; }

static size_t dist_of(const fd_ht *ht, size_t i) {
    size_t home = (size_t)ht->slots[i].hash & (ht->cap - 1);
    return (i - home) & (ht->cap - 1);
}

size_t fd_ht_probe_distance(const fd_ht *ht, size_t i) { return dist_of(ht, i); }

static int alloc_slots(fd_ht *ht, size_t cap) {
    fd_ht_slot *s = (fd_ht_slot *)calloc(cap, sizeof *s);
    if (!s) return -1;
    ht->slots = s;
    ht->cap = cap;
    ht->len = 0;
    return 0;
}

int fd_ht_init(fd_ht *ht, size_t expected) {
    size_t cap = FD_HT_MIN_CAP;
    /* Smallest power of two keeping expected under the 0.75 load limit. */
    while (cap - cap / 4 < expected) {
        if (cap > SIZE_MAX / 2 / sizeof(fd_ht_slot)) return -1;
        cap *= 2;
    }
    return alloc_slots(ht, cap);
}

void fd_ht_free(fd_ht *ht) {
    free(ht->slots);
    ht->slots = NULL;
    ht->cap = ht->len = 0;
}

void fd_ht_clear(fd_ht *ht) {
    if (ht->slots) memset(ht->slots, 0, ht->cap * sizeof *ht->slots);
    ht->len = 0;
}

/* Insert a slot known to be absent (no equality checks); returns its index. */
static size_t place(fd_ht *ht, fd_ht_slot cur) {
    size_t mask = ht->cap - 1;
    size_t i = (size_t)cur.hash & mask;
    size_t d = 0;
    size_t first_pos = SIZE_MAX;
    for (;;) {
        fd_ht_slot *s = &ht->slots[i];
        if (s->hash == 0) {
            *s = cur;
            ht->len++;
            return first_pos == SIZE_MAX ? i : first_pos;
        }
        size_t sd = dist_of(ht, i);
        if (sd < d) { /* Robin Hood: steal from the richer slot */
            fd_ht_slot tmp = *s;
            *s = cur;
            cur = tmp;
            if (first_pos == SIZE_MAX) first_pos = i;
            d = sd;
        }
        i = (i + 1) & mask;
        d++;
    }
}

static int grow(fd_ht *ht) {
    fd_ht old = *ht;
    if (old.cap > SIZE_MAX / 2 / sizeof(fd_ht_slot)) return -1;
    if (alloc_slots(ht, old.cap * 2) != 0) {
        *ht = old;
        return -1;
    }
    for (size_t i = 0; i < old.cap; i++)
        if (old.slots[i].hash) place(ht, old.slots[i]);
    free(old.slots);
    return 0;
}

fd_ht_slot *fd_ht_find(const fd_ht *ht, uint64_t hash, uint32_t probe, fd_ht_eq_fn eq,
                       void *ctx) {
    if (!ht->cap) return NULL;
    hash = norm_hash(hash);
    size_t mask = ht->cap - 1;
    size_t i = (size_t)hash & mask;
    for (size_t d = 0;; d++, i = (i + 1) & mask) {
        fd_ht_slot *s = &ht->slots[i];
        if (s->hash == 0 || dist_of(ht, i) < d) return NULL;
        if (s->hash == hash && eq(ctx, s->head, probe)) return s;
    }
}

fd_ht_slot *fd_ht_upsert(fd_ht *ht, uint64_t hash, uint32_t item, fd_ht_eq_fn eq, void *ctx,
                         bool *inserted) {
    hash = norm_hash(hash);
    fd_ht_slot *hit = fd_ht_find(ht, hash, item, eq, ctx);
    if (hit) {
        hit->count++;
        *inserted = false;
        return hit;
    }
    if (!ht->cap && alloc_slots(ht, FD_HT_MIN_CAP) != 0) return NULL;
    if (ht->len + 1 > ht->cap - ht->cap / 4 && grow(ht) != 0) return NULL;
    fd_ht_slot s = {hash, item, 1};
    *inserted = true;
    return &ht->slots[place(ht, s)];
}
