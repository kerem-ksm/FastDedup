/* actions.h - safe action engine: --delete and --hardlink.
 *
 * Invariants (enforced here, in every build type, whatever the flags):
 *   1. A plan that would remove or replace every copy of a group is refused.
 *   2. Right before each operation the target AND the kept copy are
 *      re-checked (type, size, mtime, file identity); anything that changed
 *      since the scan is skipped with a warning.
 *   3. --hardlink never leaves a target missing: the link is created under a
 *      temporary name in the same directory and atomically renamed over the
 *      target. Cross-volume pairs are reported and skipped.
 *   4. --dry-run performs every check but modifies nothing.
 * See docs/ARCHITECTURE.md section 7.
 */
#ifndef FASTDEDUP_ACTIONS_H
#define FASTDEDUP_ACTIONS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "fastdedup/pipeline.h"

typedef enum fd_action { FD_ACTION_NONE = 0, FD_ACTION_DELETE, FD_ACTION_HARDLINK } fd_action;

typedef enum fd_keep {
    FD_KEEP_NONE = 0, /* ask interactively */
    FD_KEEP_OLDEST,   /* smallest mtime */
    FD_KEEP_NEWEST,   /* largest mtime */
    FD_KEEP_SHORTEST  /* shortest path */
} fd_keep;

typedef struct fd_action_opts {
    fd_action action;
    fd_keep keep;
    bool yes;     /* apply the --keep choice without asking */
    bool dry_run; /* report what would happen, change nothing */
    FILE *in;     /* answers to prompts (stdin) */
    FILE *log;    /* prompts and the action log (stderr) */
} fd_action_opts;

typedef struct fd_action_stats {
    uint64_t groups_acted;    /* groups where the plan was executed */
    uint64_t groups_skipped;  /* skipped by the user, refused or keeper changed */
    uint64_t files_removed;   /* deleted, or replaced by a hardlink */
    uint64_t bytes_reclaimed; /* physical copies fully removed/replaced */
    uint64_t skipped_changed; /* paths skipped: changed since the scan */
    uint64_t skipped_xdev;    /* hardlink impossible: different volume */
    uint64_t failed;          /* operations that returned an error */
    bool quit;                /* user answered 'q' (or input ended) */
} fd_action_stats;

/* Index of the file to keep under policy, or -1 for FD_KEEP_NONE.
 * Ties: oldest/newest -> shorter path -> byte-wise smaller path;
 *       shortest      -> byte-wise smaller path. Fully deterministic. */
int fd_keep_select(const fd_dup_group *g, fd_keep policy);

/* True when at least one file of the group is not marked for removal. */
bool fd_plan_is_safe(uint32_t n_files, const bool *remove);

/* Execute one plan: remove[i] marks files to delete / replace by a link to
 * the first kept file. Unsafe plans are refused with FD_E_INVAL and nothing
 * is touched; a changed keeper skips the group with FD_E_CHANGED. */
fd_err fd_actions_apply_group(const fd_dup_group *g, const bool *remove,
                              const fd_action_opts *o, fd_action_stats *st);

/* Walk all groups: choose the keeper (policy and/or prompt), then apply.
 * Returns FD_OK unless memory runs out. */
fd_err fd_actions_run(const fd_result *res, const fd_action_opts *o, fd_action_stats *st);

#endif /* FASTDEDUP_ACTIONS_H */
