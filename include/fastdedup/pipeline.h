/* pipeline.h - Stages 1-3 of the elimination pipeline.
 *
 *   Stage 1: group by size, resolve identity, collapse hardlinks   (no I/O)
 *   Stage 2: SHA-256(first 4 KiB || last 4 KiB); files <= 8 KiB are
 *            read whole here and are final                       (<= 8 KiB/file)
 *   Stage 3: full SHA-256 of what is left
 *
 * Stages 2 and 3 run on a fixed worker pool (-j, decision D-2). The result is
 * fully sorted, so output is deterministic. See docs/ARCHITECTURE.md §3.
 */
#ifndef FASTDEDUP_PIPELINE_H
#define FASTDEDUP_PIPELINE_H

#include <stdint.h>

#include "fastdedup/arena.h"
#include "fastdedup/sha256.h"
#include "fastdedup/walker.h"

#define FD_PARTIAL_BLOCK 4096u
#define FD_SMALL_FILE_MAX (2u * FD_PARTIAL_BLOCK) /* 8 KiB fast path */
#define FD_FULL_READ_BUF ((size_t)1 << 20)

typedef struct fd_pipeline_stats {
    uint64_t stage1_candidates;   /* files sharing their size with at least one other file */
    uint64_t hardlinks_collapsed; /* paths folded into a representative (same identity) */
    uint64_t stage2_candidates;   /* physical files partially hashed */
    uint64_t stage2_final;        /* duplicates settled in stage 2 (<= 8 KiB) */
    uint64_t stage3_candidates;   /* physical files fully hashed */
    uint64_t bytes_read;
    uint64_t groups;              /* duplicate groups */
    uint64_t duplicate_files;     /* redundant copies: sum of (files - 1) */
    uint64_t reclaimable_bytes;   /* sum of size * (files - 1) */
} fd_pipeline_stats;

typedef struct fd_dup_file {
    const char *path;
    int64_t mtime_ns;    /* as seen by the scan: re-checked before any action */
    fd_identity id;      /* physical identity, shared by its aliases */
    const char **aliases; /* other paths of the same physical file (hardlinks), sorted */
    uint32_t n_aliases;
} fd_dup_file;

typedef struct fd_dup_group {
    uint64_t size;
    uint8_t sha256[FD_SHA256_DIGEST_LEN]; /* of the full content */
    fd_dup_file *files;                   /* >= 2 distinct physical files, sorted by path */
    uint32_t n_files;
} fd_dup_group;

typedef struct fd_result {
    fd_arena arena;
    fd_dup_group *groups; /* sorted: size desc, then first path */
    size_t n_groups;
    fd_pipeline_stats st;
} fd_result;

/* Runs stages 1-3 on a completed scan. Read errors are appended to
 * scan->errors and the affected files are excluded. Returns FD_OK or a fatal
 * FD_E_NOMEM. fd_result_free() must be called in both cases. */
/* threads: number of hashing workers (1 = run on the calling thread). */
fd_err fd_pipeline_run(fd_scan *scan, unsigned threads, fd_result *res);
void fd_result_free(fd_result *res);

#endif /* FASTDEDUP_PIPELINE_H */
