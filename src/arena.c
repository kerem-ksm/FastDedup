#include "fastdedup/arena.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct fd_arena_block {
    fd_arena_block *next;
    size_t cap;   /* usable bytes after the header */
    size_t used;
};

/* Header rounded up so the data area starts at max_align_t alignment. */
#define FD_BLOCK_HDR \
    ((sizeof(fd_arena_block) + _Alignof(max_align_t) - 1) & ~(_Alignof(max_align_t) - 1))

static unsigned char *block_data(fd_arena_block *b) {
    return (unsigned char *)b + FD_BLOCK_HDR;
}

void fd_arena_init(fd_arena *a, size_t block_size) {
    a->head = NULL;
    a->block_size = block_size ? block_size : FD_ARENA_DEFAULT_BLOCK;
    a->bytes_used = 0;
    a->bytes_reserved = 0;
}

static fd_arena_block *new_block(fd_arena *a, size_t min_cap) {
    size_t cap = a->block_size > min_cap ? a->block_size : min_cap;
    if (cap > SIZE_MAX - FD_BLOCK_HDR) return NULL;
    fd_arena_block *b = (fd_arena_block *)malloc(FD_BLOCK_HDR + cap);
    if (!b) return NULL;
    b->cap = cap;
    b->used = 0;
    b->next = a->head;
    a->head = b;
    a->bytes_reserved += cap;
    return b;
}

/* Padding needed so that (data + used + pad) is aligned. */
static size_t pad_for(fd_arena_block *b, size_t align) {
    uintptr_t p = (uintptr_t)(block_data(b) + b->used);
    return (size_t)((align - (p & (align - 1))) & (align - 1));
}

void *fd_arena_alloc(fd_arena *a, size_t size, size_t align) {
    if (align == 0 || (align & (align - 1)) != 0) return NULL;
    if (size == 0) size = 1; /* unique, non-NULL pointer */

    fd_arena_block *b = a->head;
    if (b) {
        size_t pad = pad_for(b, align);
        if (pad <= b->cap - b->used && size <= b->cap - b->used - pad) {
            void *p = block_data(b) + b->used + pad;
            b->used += pad + size;
            a->bytes_used += pad + size;
            return p;
        }
    }
    /* Fresh block: data area is max_align_t aligned, so worst case pad is align-1. */
    if (size > SIZE_MAX - align) return NULL;
    b = new_block(a, size + align);
    if (!b) return NULL;
    size_t pad = pad_for(b, align);
    void *p = block_data(b) + pad;
    b->used = pad + size;
    a->bytes_used += pad + size;
    return p;
}

void *fd_arena_calloc(fd_arena *a, size_t n, size_t elem_size, size_t align) {
    if (elem_size != 0 && n > SIZE_MAX / elem_size) return NULL;
    size_t total = n * elem_size;
    void *p = fd_arena_alloc(a, total, align);
    if (p && total) memset(p, 0, total);
    return p;
}

char *fd_arena_strndup(fd_arena *a, const char *s, size_t len) {
    if (len == SIZE_MAX) return NULL;
    char *d = (char *)fd_arena_alloc(a, len + 1, 1);
    if (!d) return NULL;
    memcpy(d, s, len);
    d[len] = '\0';
    return d;
}

char *fd_arena_strdup(fd_arena *a, const char *s) {
    return fd_arena_strndup(a, s, strlen(s));
}

void fd_arena_reset(fd_arena *a) {
    fd_arena_block *keep = a->head;
    if (!keep) return;
    fd_arena_block *b = keep->next;
    while (b) {
        fd_arena_block *next = b->next;
        free(b);
        b = next;
    }
    keep->next = NULL;
    keep->used = 0;
    a->bytes_used = 0;
    a->bytes_reserved = keep->cap;
}

void fd_arena_destroy(fd_arena *a) {
    fd_arena_block *b = a->head;
    while (b) {
        fd_arena_block *next = b->next;
        free(b);
        b = next;
    }
    a->head = NULL;
    a->bytes_used = 0;
    a->bytes_reserved = 0;
}
