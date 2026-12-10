/* walker.h - Stage 0: directory traversal.
 *
 * Collects regular files (path, size, mtime, identity when free) without
 * reading any file content. Iterative (explicit stack), so deep trees cannot
 * overflow the C stack. See docs/ARCHITECTURE.md sections 3 and 6.
 */
#ifndef FASTDEDUP_WALKER_H
#define FASTDEDUP_WALKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fastdedup/arena.h"
#include "fastdedup/pathpool.h"
#include "fastdedup/platform.h"

typedef void (*fd_error_fn)(void *ctx, const char *path, const char *op, fd_err err);

typedef struct fd_scan_opts {
    bool follow_symlinks; /* follow symlinks/junctions (loop-protected) */
    bool include_cloud;   /* read cloud placeholders (triggers downloads!) */
    uint64_t min_size;    /* smaller files are skipped; 0 also includes empty files */
    uint64_t max_size;    /* 0 = unlimited */
    fd_error_fn on_error; /* optional: called for every recorded error */
    void *on_error_ctx;
} fd_scan_opts;

/* fd_entry.flags */
#define FD_ENT_HAS_ID 0x1u /* id is valid */
#define FD_ENT_ALIAS 0x2u  /* hardlink alias of another entry (its representative) */
#define FD_ENT_ERROR 0x4u  /* unreadable / changed; excluded from results */

typedef struct fd_entry {
    uint64_t size;
    int64_t mtime_ns;
    fd_identity id;
    uint32_t dir;        /* FD_NONE: name holds a full path (a file given as root) */
    uint32_t name_off;
    uint32_t next;       /* group list link, owned by the pipeline */
    uint32_t alias_next; /* hardlink aliases chained off their representative */
    uint32_t flags;
} fd_entry;

typedef struct fd_error_rec {
    const char *path;
    const char *op;
    fd_err err;
} fd_error_rec;

typedef struct fd_scan_stats {
    uint64_t files;            /* regular files accepted */
    uint64_t dirs;             /* directories listed */
    uint64_t bytes;            /* total size of accepted files */
    uint64_t empty_skipped;    /* 0-byte files excluded by min_size */
    uint64_t size_filtered;    /* other files outside [min_size, max_size] */
    uint64_t symlinks_skipped; /* not followed */
    uint64_t broken_symlinks;  /* dangling or looping links (follow mode) */
    uint64_t cloud_skipped;    /* cloud placeholders (files and dirs) */
    uint64_t special_skipped;  /* FIFOs, sockets, devices */
    uint64_t dirs_revisited;   /* directory reached twice (link loop / overlapping roots) */
} fd_scan_stats;

typedef struct fd_scan {
    fd_pathpool paths;
    fd_entry *entries;
    uint32_t n_entries, cap_entries;
    fd_error_rec *errors;
    size_t n_errors, cap_errors;
    fd_arena arena; /* error strings */
    fd_scan_stats st;
    fd_scan_opts opts;
} fd_scan;

fd_err fd_scan_init(fd_scan *s, const fd_scan_opts *opts);
void fd_scan_free(fd_scan *s);

/* Walk all roots. Per-path problems are recorded in s->errors and the walk
 * continues; only FD_E_NOMEM is returned as a fatal error. */
fd_err fd_scan_run(fd_scan *s, const char *const *roots, size_t nroots);

/* Record an error (path copied). Returns FD_E_NOMEM only on allocation failure. */
fd_err fd_scan_record_error(fd_scan *s, const char *path, const char *op, fd_err err);

/* Full path of an entry, snprintf semantics (see fd_pathpool_build). */
size_t fd_scan_entry_path(const fd_scan *s, uint32_t idx, char *buf, size_t cap);

#endif /* FASTDEDUP_WALKER_H */
