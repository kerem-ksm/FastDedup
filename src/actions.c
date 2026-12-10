#include "fastdedup/actions.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fastdedup/platform.h"
#include "fastdedup/report.h"

/* ------------------------------------------------------------------------- */
/* Keeper selection and plan safety                                          */
/* ------------------------------------------------------------------------- */

/* <0 if file a is preferred over b as the keeper under policy. */
static int keep_cmp(const fd_dup_file *a, const fd_dup_file *b, fd_keep policy) {
    if (policy == FD_KEEP_OLDEST && a->mtime_ns != b->mtime_ns) return a->mtime_ns < b->mtime_ns ? -1 : 1;
    if (policy == FD_KEEP_NEWEST && a->mtime_ns != b->mtime_ns) return a->mtime_ns > b->mtime_ns ? -1 : 1;
    size_t la = strlen(a->path), lb = strlen(b->path);
    if (la != lb) return la < lb ? -1 : 1;
    return strcmp(a->path, b->path);
}

int fd_keep_select(const fd_dup_group *g, fd_keep policy) {
    if (policy == FD_KEEP_NONE || g->n_files == 0) return -1;
    uint32_t best = 0;
    for (uint32_t i = 1; i < g->n_files; i++)
        if (keep_cmp(&g->files[i], &g->files[best], policy) < 0) best = i;
    return (int)best;
}

bool fd_plan_is_safe(uint32_t n_files, const bool *remove) {
    for (uint32_t i = 0; i < n_files; i++)
        if (!remove[i]) return true;
    return false;
}

/* ------------------------------------------------------------------------- */
/* TOCTOU verification                                                       */
/* ------------------------------------------------------------------------- */

/* The path must still be the very file the scan hashed. */
static fd_err verify_unchanged(const char *path, uint64_t size, const fd_dup_file *f) {
    fd_stat st;
    fd_err e = fd_stat_path(path, false, &st);
    if (e != FD_OK) return e;
    if (st.type != FD_FT_FILE || st.size != size || st.mtime_ns != f->mtime_ns ||
        !fd_identity_eq(&st.id, &f->id))
        return FD_E_CHANGED;
    return FD_OK;
}

/* ------------------------------------------------------------------------- */
/* Operations                                                                */
/* ------------------------------------------------------------------------- */

static unsigned long g_tmp_counter; /* actions run on the main thread only */

/* "<dir of path><sep>.fdtmp-<pid>-<n>" (short: stays within NAME_MAX). */
static char *temp_sibling(const char *path) {
    const char *slash = strrchr(path, FD_PATH_SEP);
#ifdef _WIN32
    const char *fwd = strrchr(path, '/');
    if (fwd && (!slash || fwd > slash)) slash = fwd;
#endif
    size_t dir_len = slash ? (size_t)(slash - path) + 1 : 0;
    char name[64];
    int n = snprintf(name, sizeof name, ".fdtmp-%lu-%lu", fd_process_id(), ++g_tmp_counter);
    if (n < 0) return NULL;
    char *t = (char *)malloc(dir_len + (size_t)n + 1);
    if (!t) return NULL;
    memcpy(t, path, dir_len);
    memcpy(t + dir_len, name, (size_t)n + 1);
    return t;
}

/* Replace `path` by a hardlink to `keeper`, atomically. */
static fd_err hardlink_replace(const char *keeper, const char *path) {
    char *tmp = temp_sibling(path);
    if (!tmp) return FD_E_NOMEM;
    fd_err e = fd_hardlink_create(keeper, tmp);
    if (e == FD_OK) {
        e = fd_rename_replace(tmp, path);
        if (e != FD_OK) (void)fd_remove_file(tmp); /* path is untouched */
    }
    free(tmp);
    return e;
}

typedef struct {
    const fd_action_opts *o;
    fd_action_stats *st;
    const fd_dup_group *g;
    const fd_dup_file *keeper;
} apply_ctx;

/* Act on one name of a physical copy. Returns true if it was removed/replaced. */
static bool act_on_path(apply_ctx *a, const fd_dup_file *f, const char *path) {
    const fd_action_opts *o = a->o;
    FILE *log = o->log;
    fd_err e = verify_unchanged(path, a->g->size, f);
    if (e != FD_OK) {
        a->st->skipped_changed++;
        if (log) fprintf(log, "  skipped (changed since scan: %s): %s\n", fd_err_str(e), path);
        return false;
    }
    /* Re-check the keeper right before every destructive step: if it was
     * modified or removed meanwhile, this copy may be the last one. */
    e = verify_unchanged(a->keeper->path, a->g->size, a->keeper);
    if (e != FD_OK) {
        a->st->skipped_changed++;
        if (log)
            fprintf(log, "  skipped %s: kept copy changed (%s): %s\n", path, fd_err_str(e),
                    a->keeper->path);
        return false;
    }

    if (o->action == FD_ACTION_HARDLINK) {
        if (f->id.dev != a->keeper->id.dev) {
            a->st->skipped_xdev++;
            if (log) fprintf(log, "  skipped (different volume, cannot hardlink): %s\n", path);
            return false;
        }
        if (o->dry_run) {
            if (log) fprintf(log, "  would hardlink: %s -> %s\n", path, a->keeper->path);
            return true;
        }
        e = hardlink_replace(a->keeper->path, path);
        if (e == FD_E_NOTSUP) {
            a->st->skipped_xdev++;
            if (log) fprintf(log, "  skipped (hardlinks not possible here): %s\n", path);
            return false;
        }
        if (e != FD_OK) {
            a->st->failed++;
            if (log) fprintf(log, "  FAILED to hardlink %s: %s (file left unchanged)\n", path, fd_err_str(e));
            return false;
        }
        /* Post-condition: the name now refers to the keeper's physical file. */
        fd_stat after;
        if (fd_stat_path(path, false, &after) != FD_OK || !fd_identity_eq(&after.id, &a->keeper->id)) {
            a->st->failed++;
            if (log) fprintf(log, "  WARNING: %s is not linked to the kept copy after replace\n", path);
            return false;
        }
        if (log) fprintf(log, "  hardlinked: %s -> %s\n", path, a->keeper->path);
        return true;
    }

    /* FD_ACTION_DELETE */
    if (o->dry_run) {
        if (log) fprintf(log, "  would delete: %s\n", path);
        return true;
    }
    e = fd_remove_file(path);
    if (e != FD_OK) {
        a->st->failed++;
        if (log) fprintf(log, "  FAILED to delete %s: %s\n", path, fd_err_str(e));
        return false;
    }
    if (log) fprintf(log, "  deleted: %s\n", path);
    return true;
}

fd_err fd_actions_apply_group(const fd_dup_group *g, const bool *remove,
                              const fd_action_opts *o, fd_action_stats *st) {
    FILE *log = o->log;
    /* Invariant 1 - checked first, independent of how the plan was built. */
    if (g->n_files == 0 || !fd_plan_is_safe(g->n_files, remove)) {
        st->groups_skipped++;
        if (log)
            fprintf(log, "  REFUSED: the plan would remove every copy of this group; nothing done\n");
        return FD_E_INVAL;
    }
    const fd_dup_file *keeper = NULL;
    for (uint32_t i = 0; i < g->n_files && !keeper; i++)
        if (!remove[i]) keeper = &g->files[i];

    fd_err e = verify_unchanged(keeper->path, g->size, keeper);
    if (e != FD_OK) {
        st->groups_skipped++;
        st->skipped_changed++;
        if (log)
            fprintf(log, "  group skipped: kept copy changed since scan (%s): %s\n", fd_err_str(e),
                    keeper->path);
        return FD_E_CHANGED;
    }

    apply_ctx a = {o, st, g, keeper};
    for (uint32_t i = 0; i < g->n_files; i++) {
        if (!remove[i]) continue;
        const fd_dup_file *f = &g->files[i];
        /* A physical copy is reclaimed only if all of its names are handled. */
        bool all = act_on_path(&a, f, f->path);
        uint64_t names = all ? 1 : 0;
        for (uint32_t k = 0; k < f->n_aliases; k++) {
            bool ok = act_on_path(&a, f, f->aliases[k]);
            all = all && ok;
            names += ok;
        }
        st->files_removed += names;
        if (all) st->bytes_reclaimed += g->size;
    }
    st->groups_acted++;
    return FD_OK;
}

/* ------------------------------------------------------------------------- */
/* Interactive driver                                                        */
/* ------------------------------------------------------------------------- */

static void format_time(int64_t ns, char *buf, size_t cap) {
    time_t t = (time_t)(ns / 1000000000LL);
    struct tm *tm = localtime(&t);
    if (!tm || strftime(buf, cap, "%Y-%m-%d %H:%M:%S", tm) == 0) snprintf(buf, cap, "?");
}

static void print_group(FILE *log, const fd_dup_group *g, size_t gi, size_t ng, int suggested) {
    char sz[32], hex[FD_SHA256_HEX_LEN + 1], when[32];
    fd_format_size(g->size, sz, sizeof sz);
    fd_sha256_hex(g->sha256, hex);
    fprintf(log, "\n[group %zu/%zu] %u files x %s  sha256 %.16s...\n", gi + 1, ng, g->n_files, sz, hex);
    for (uint32_t i = 0; i < g->n_files; i++) {
        format_time(g->files[i].mtime_ns, when, sizeof when);
        fprintf(log, "  %u) %s  (%s)%s\n", i + 1, g->files[i].path, when,
                (int)i == suggested ? "  <- keep (suggested)" : "");
        for (uint32_t k = 0; k < g->files[i].n_aliases; k++)
            fprintf(log, "       = hardlink: %s\n", g->files[i].aliases[k]);
    }
}

/* Returns keeper index, -1 = skip group, -2 = quit. */
static int ask_keeper(const fd_action_opts *o, const fd_dup_group *g, int suggested) {
    FILE *log = o->log ? o->log : stderr;
    const char *verb = o->action == FD_ACTION_DELETE ? "deleted" : "replaced by hardlinks";
    for (int attempt = 0; attempt < 5; attempt++) {
        if (suggested >= 0)
            fprintf(log, "Keep which file? The others will be %s%s. [1-%u, Enter=%d, s=skip, q=quit]: ",
                    verb, o->dry_run ? " (dry run)" : "", g->n_files, suggested + 1);
        else
            fprintf(log, "Keep which file? The others will be %s%s. [1-%u, s=skip, q=quit]: ", verb,
                    o->dry_run ? " (dry run)" : "", g->n_files);
        fflush(log);
        char line[64];
        if (!o->in || !fgets(line, sizeof line, o->in)) {
            fputc('\n', log);
            return -2; /* end of input: stop, never guess */
        }
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if ((*p == '\n' || *p == '\r' || *p == '\0') && suggested >= 0) return suggested;
        if (*p == 's' || *p == 'S') return -1;
        if (*p == 'q' || *p == 'Q') return -2;
        char *end;
        long v = strtol(p, &end, 10);
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
        if (end != p && *end == '\0' && v >= 1 && v <= (long)g->n_files) return (int)(v - 1);
        fprintf(log, "Please answer with a number between 1 and %u, 's' or 'q'.\n", g->n_files);
    }
    return -1;
}

fd_err fd_actions_run(const fd_result *res, const fd_action_opts *o, fd_action_stats *st) {
    memset(st, 0, sizeof *st);
    if (o->action == FD_ACTION_NONE || res->n_groups == 0) return FD_OK;
    FILE *log = o->log;
    if (log) {
        if (o->dry_run)
            fprintf(log, "\nDRY RUN: nothing on disk will be changed.\n");
        else if (o->action == FD_ACTION_DELETE)
            fprintf(log, "\nWARNING: deletion is permanent (files do not go to the Recycle Bin / Trash).\n");
        else
            fprintf(log, "\nHardlinked copies share one data block: editing one changes all of them.\n");
    }

    uint32_t max_files = 0;
    for (size_t i = 0; i < res->n_groups; i++)
        if (res->groups[i].n_files > max_files) max_files = res->groups[i].n_files;
    bool *remove = (bool *)malloc(max_files * sizeof *remove);
    if (!remove) return FD_E_NOMEM;

    for (size_t gi = 0; gi < res->n_groups && !st->quit; gi++) {
        const fd_dup_group *g = &res->groups[gi];
        int keep = fd_keep_select(g, o->keep);
        if (!o->yes || keep < 0) {
            FILE *plog = log ? log : stderr;
            print_group(plog, g, gi, res->n_groups, keep);
            keep = ask_keeper(o, g, keep);
            if (keep == -2) {
                st->quit = true;
                break;
            }
            if (keep == -1) {
                st->groups_skipped++;
                continue;
            }
        } else if (log) {
            fprintf(log, "\n[group %zu/%zu] keeping %s\n", gi + 1, res->n_groups, g->files[keep].path);
        }
        for (uint32_t i = 0; i < g->n_files; i++) remove[i] = (int)i != keep;
        (void)fd_actions_apply_group(g, remove, o, st);
    }
    free(remove);

    if (log) {
        char sz[32];
        fd_format_size(st->bytes_reclaimed, sz, sizeof sz);
        fprintf(log,
                "\n%s: %llu file(s) %s, %s %s; %llu group(s) skipped, %llu path(s) changed since scan, "
                "%llu cross-volume, %llu failed%s\n",
                o->dry_run ? "Dry run" : "Done", (unsigned long long)st->files_removed,
                o->action == FD_ACTION_DELETE ? (o->dry_run ? "would be deleted" : "deleted")
                                              : (o->dry_run ? "would be hardlinked" : "hardlinked"),
                sz, o->dry_run ? "would be reclaimed" : "reclaimed",
                (unsigned long long)st->groups_skipped, (unsigned long long)st->skipped_changed,
                (unsigned long long)st->skipped_xdev, (unsigned long long)st->failed,
                st->quit ? " (stopped by user)" : "");
    }
    return FD_OK;
}
