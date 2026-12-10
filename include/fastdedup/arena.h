/* arena.h - bump-pointer arena allocator.
 *
 * Allocations are O(1) and individually unfreeable; the whole arena is
 * released at once with fd_arena_destroy() or recycled with fd_arena_reset().
 * See docs/ARCHITECTURE.md section 4.1.
 */
#ifndef FASTDEDUP_ARENA_H
#define FASTDEDUP_ARENA_H

#include <stddef.h>

#define FD_ARENA_DEFAULT_BLOCK ((size_t)1 << 20) /* 1 MiB */

typedef struct fd_arena_block fd_arena_block;

typedef struct fd_arena {
    fd_arena_block *head;   /* current block; older blocks follow via ->next */
    size_t block_size;      /* nominal size for new blocks */
    size_t bytes_used;      /* sum of bytes handed out (incl. alignment padding) */
    size_t bytes_reserved;  /* sum of block capacities */
} fd_arena;

/* block_size == 0 selects FD_ARENA_DEFAULT_BLOCK. Never fails (no allocation). */
void fd_arena_init(fd_arena *a, size_t block_size);

/* Returns NULL on out-of-memory, size overflow or an align that is not a
 * power of two. size == 0 returns a valid unique pointer. */
void *fd_arena_alloc(fd_arena *a, size_t size, size_t align);

/* Zero-filled allocation of n elements of elem_size bytes (overflow checked). */
void *fd_arena_calloc(fd_arena *a, size_t n, size_t elem_size, size_t align);

char *fd_arena_strdup(fd_arena *a, const char *s);
char *fd_arena_strndup(fd_arena *a, const char *s, size_t len);

/* Forget all allocations; keeps the most recent block for reuse. */
void fd_arena_reset(fd_arena *a);

/* Free every block. The arena may be re-used after fd_arena_init(). */
void fd_arena_destroy(fd_arena *a);

#define FD_ARENA_NEW(a, type) ((type *)fd_arena_calloc((a), 1, sizeof(type), _Alignof(type)))
#define FD_ARENA_ARRAY(a, type, n) ((type *)fd_arena_calloc((a), (n), sizeof(type), _Alignof(type)))

#endif /* FASTDEDUP_ARENA_H */
