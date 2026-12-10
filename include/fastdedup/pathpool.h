/* pathpool.h - tree-compressed path storage ("string pool").
 *
 * Every directory is stored once as (parent index, name offset); files only
 * keep (directory index, name offset). Name bytes live in one contiguous,
 * NUL-separated buffer addressed by 32-bit offsets, so growing the buffer
 * never invalidates stored references. Full paths are rebuilt on demand.
 * See docs/ARCHITECTURE.md section 4.3.
 */
#ifndef FASTDEDUP_PATHPOOL_H
#define FASTDEDUP_PATHPOOL_H

#include <stddef.h>
#include <stdint.h>

#define FD_NONE UINT32_MAX

typedef struct fd_dirnode {
    uint32_t parent;    /* FD_NONE for a scan root */
    uint32_t name_off;  /* root: the full root path; otherwise one component */
} fd_dirnode;

typedef struct fd_pathpool {
    char *chars;
    size_t chars_len, chars_cap;
    fd_dirnode *dirs;
    uint32_t ndirs, dirs_cap;
    char sep;
} fd_pathpool;

/* Returns 0 on success, -1 on allocation failure. */
int fd_pathpool_init(fd_pathpool *pp, char sep);
void fd_pathpool_free(fd_pathpool *pp);

/* Append a name (need not be NUL terminated). Returns 0 / -1 (OOM or >4 GiB). */
int fd_pathpool_add_name(fd_pathpool *pp, const char *name, size_t len, uint32_t *off_out);
const char *fd_pathpool_name(const fd_pathpool *pp, uint32_t off);

/* Add a directory node under parent (FD_NONE for a root). */
int fd_pathpool_add_dir(fd_pathpool *pp, uint32_t parent, const char *name, size_t len,
                        uint32_t *idx_out);

/* Build "<dir path><sep><name>" (or just the dir path when name_off is
 * FD_NONE, or just the name when dir is FD_NONE). Works like snprintf:
 * returns the full length excluding the NUL and writes at most cap bytes
 * (always NUL-terminated when cap > 0). */
size_t fd_pathpool_build(const fd_pathpool *pp, uint32_t dir, uint32_t name_off, char *buf,
                         size_t cap);

/* malloc'd variant of fd_pathpool_build(); NULL on OOM. */
char *fd_pathpool_build_alloc(const fd_pathpool *pp, uint32_t dir, uint32_t name_off);

#endif /* FASTDEDUP_PATHPOOL_H */
