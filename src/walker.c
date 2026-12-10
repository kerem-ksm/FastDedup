#include "fastdedup/walker.h"

#include <stdlib.h>
#include <string.h>

#include "fastdedup/hashtable.h"

/* ------------------------------------------------------------------------- */
/* Small growable helpers                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *p;
    size_t cap;
} strbuf;

static int sb_reserve(strbuf *b, size_t need) {
    if (need <= b->cap) return 0;
    size_t cap = b->cap ? b->cap : 512;
    while (cap < need) cap *= 2;
    char *n = (char *)realloc(b->p, cap);
    if (!n) return -1;
    b->p = n;
    b->cap = cap;
    return 0;
}

/* b = path of dir [+ sep + name] */
static int sb_dir_path(strbuf *b, const fd_pathpool *pp, uint32_t dir) {
    size_t len = fd_pathpool_build(pp, dir, FD_NONE, NULL, 0);
    if (sb_reserve(b, len + 1) != 0) return -1;
    fd_pathpool_build(pp, dir, FD_NONE, b->p, b->cap);
    return 0;
}

static int sb_child(strbuf *dst, const char *dir, const char *name, size_t name_len) {
    size_t dl = strlen(dir);
    if (sb_reserve(dst, dl + name_len + 2) != 0) return -1;
    memcpy(dst->p, dir, dl);
    size_t pos = dl;
    if (dl == 0 || (dir[dl - 1] != FD_PATH_SEP && dir[dl - 1] != '/')) dst->p[pos++] = FD_PATH_SEP;
    memcpy(dst->p + pos, name, name_len);
    dst->p[pos + name_len] = '\0';
    return 0;
}

/* Set of visited directory identities (loop / overlap protection). */
typedef struct {
    fd_identity *ids;
    uint32_t n, cap;
    fd_ht ht;
} idset;

static bool idset_eq(void *ctx, uint32_t a, uint32_t b) {
    const idset *s = (const idset *)ctx;
    return fd_identity_eq(&s->ids[a], &s->ids[b]);
}

static uint64_t identity_hash(const fd_identity *id) {
    return fd_hash_u64(id->id_lo ^ fd_hash_u64(id->dev ^ fd_hash_u64(id->id_hi)));
}

/* 1 = first visit, 0 = seen before, -1 = OOM */
static int idset_visit(idset *s, const fd_identity *id) {
    if (s->n == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 256;
        fd_identity *n = (fd_identity *)realloc(s->ids, cap * sizeof *n);
        if (!n) return -1;
        s->ids = n;
        s->cap = cap;
    }
    s->ids[s->n] = *id;
    bool inserted;
    if (!fd_ht_upsert(&s->ht, identity_hash(id), s->n, idset_eq, s, &inserted)) return -1;
    if (!inserted) return 0;
    s->n++;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Scan object                                                               */
/* ------------------------------------------------------------------------- */

fd_err fd_scan_init(fd_scan *s, const fd_scan_opts *opts) {
    memset(s, 0, sizeof *s);
    if (opts) s->opts = *opts;
    fd_arena_init(&s->arena, 64 * 1024);
    if (fd_pathpool_init(&s->paths, FD_PATH_SEP) != 0) return FD_E_NOMEM;
    return FD_OK;
}

void fd_scan_free(fd_scan *s) {
    fd_pathpool_free(&s->paths);
    free(s->entries);
    free(s->errors);
    fd_arena_destroy(&s->arena);
    memset(s, 0, sizeof *s);
}

fd_err fd_scan_record_error(fd_scan *s, const char *path, const char *op, fd_err err) {
    if (s->n_errors == s->cap_errors) {
        size_t cap = s->cap_errors ? s->cap_errors * 2 : 16;
        fd_error_rec *n = (fd_error_rec *)realloc(s->errors, cap * sizeof *n);
        if (!n) return FD_E_NOMEM;
        s->errors = n;
        s->cap_errors = cap;
    }
    const char *p = fd_arena_strdup(&s->arena, path);
    if (!p) return FD_E_NOMEM;
    s->errors[s->n_errors].path = p;
    s->errors[s->n_errors].op = op;
    s->errors[s->n_errors].err = err;
    s->n_errors++;
    if (s->opts.on_error) s->opts.on_error(s->opts.on_error_ctx, path, op, err);
    return FD_OK;
}

size_t fd_scan_entry_path(const fd_scan *s, uint32_t idx, char *buf, size_t cap) {
    const fd_entry *e = &s->entries[idx];
    return fd_pathpool_build(&s->paths, e->dir, e->name_off, buf, cap);
}

static fd_err add_entry(fd_scan *s, uint32_t dir, const char *name, size_t name_len,
                        const fd_stat *st) {
    if (s->n_entries == s->cap_entries) {
        if (s->cap_entries >= FD_NONE / 2) return FD_E_NOMEM; /* 32-bit index space */
        uint32_t cap = s->cap_entries ? s->cap_entries * 2 : 4096;
        fd_entry *n = (fd_entry *)realloc(s->entries, (size_t)cap * sizeof *n);
        if (!n) return FD_E_NOMEM;
        s->entries = n;
        s->cap_entries = cap;
    }
    fd_entry *e = &s->entries[s->n_entries];
    memset(e, 0, sizeof *e);
    if (fd_pathpool_add_name(&s->paths, name, name_len, &e->name_off) != 0) return FD_E_NOMEM;
    e->dir = dir;
    e->size = st->size;
    e->mtime_ns = st->mtime_ns;
    e->next = FD_NONE;
    e->alias_next = FD_NONE;
    if (st->has_identity) {
        e->id = st->id;
        e->flags |= FD_ENT_HAS_ID;
    }
    s->n_entries++;
    s->st.files++;
    s->st.bytes += st->size;
    return FD_OK;
}

/* Applies cloud and size filters; returns true if the file should be kept. */
static bool accept_file(fd_scan *s, const fd_stat *st) {
    if ((st->attrs & FD_ATTR_CLOUD) && !s->opts.include_cloud) {
        s->st.cloud_skipped++;
        return false;
    }
    if (st->size < s->opts.min_size) {
        if (st->size == 0) s->st.empty_skipped++;
        else s->st.size_filtered++;
        return false;
    }
    if (s->opts.max_size && st->size > s->opts.max_size) {
        s->st.size_filtered++;
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Walk                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    fd_scan *s;
    uint32_t *stack;
    size_t n, cap;
    bool track_dirs;
    idset visited;
    strbuf dirpath, child;
} walk_ctx;

static fd_err push_dir(walk_ctx *w, uint32_t dir) {
    if (w->n == w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 256;
        uint32_t *n = (uint32_t *)realloc(w->stack, cap * sizeof *n);
        if (!n) return FD_E_NOMEM;
        w->stack = n;
        w->cap = cap;
    }
    w->stack[w->n++] = dir;
    return FD_OK;
}

/* Returns FD_OK and *enter = whether the directory should be descended. */
static fd_err check_visit(walk_ctx *w, const char *path, const fd_stat *st, bool *enter) {
    *enter = true;
    if (!w->track_dirs) return FD_OK;
    fd_stat full;
    const fd_stat *use = st;
    if (!st->has_identity) { /* Windows listings carry no identity */
        fd_err e = fd_stat_path(path, true, &full);
        if (e != FD_OK) {
            *enter = false;
            return fd_scan_record_error(w->s, path, "stat directory", e);
        }
        use = &full;
    }
    int r = idset_visit(&w->visited, &use->id);
    if (r < 0) return FD_E_NOMEM;
    if (r == 0) {
        w->s->st.dirs_revisited++;
        *enter = false;
    }
    return FD_OK;
}

static fd_err handle_entry(walk_ctx *w, uint32_t dir, const fd_dirent *ent) {
    fd_scan *s = w->s;
    if (sb_child(&w->child, w->dirpath.p, ent->name, ent->name_len) != 0) return FD_E_NOMEM;
    if (ent->st_err != FD_OK) return fd_scan_record_error(s, w->child.p, "stat", ent->st_err);

    fd_stat st = ent->st;
    if (st.type == FD_FT_SYMLINK) {
        if (!s->opts.follow_symlinks) {
            s->st.symlinks_skipped++;
            return FD_OK;
        }
        fd_err e = fd_stat_path(w->child.p, true, &st);
        if (e == FD_E_NOENT || e == FD_E_LOOP) {
            s->st.broken_symlinks++;
            return FD_OK;
        }
        if (e != FD_OK) return fd_scan_record_error(s, w->child.p, "follow symlink", e);
    }

    switch (st.type) {
    case FD_FT_FILE:
        if (!accept_file(s, &st)) return FD_OK;
        return add_entry(s, dir, ent->name, ent->name_len, &st);
    case FD_FT_DIR: {
        if ((st.attrs & FD_ATTR_CLOUD) && !s->opts.include_cloud) {
            s->st.cloud_skipped++;
            return FD_OK;
        }
        bool enter;
        fd_err e = check_visit(w, w->child.p, &st, &enter);
        if (e != FD_OK || !enter) return e;
        uint32_t idx;
        if (fd_pathpool_add_dir(&s->paths, dir, ent->name, ent->name_len, &idx) != 0)
            return FD_E_NOMEM;
        return push_dir(w, idx);
    }
    default:
        s->st.special_skipped++;
        return FD_OK;
    }
}

static fd_err walk_dir(walk_ctx *w, uint32_t dir) {
    fd_scan *s = w->s;
    if (sb_dir_path(&w->dirpath, &s->paths, dir) != 0) return FD_E_NOMEM;
    fd_dir *d;
    fd_err e = fd_dir_open(w->dirpath.p, &d);
    if (e != FD_OK) return fd_scan_record_error(s, w->dirpath.p, "open directory", e);
    s->st.dirs++;
    for (;;) {
        fd_dirent ent;
        bool end;
        e = fd_dir_next(d, &ent, &end);
        if (e != FD_OK) {
            e = fd_scan_record_error(s, w->dirpath.p, "read directory", e);
            break;
        }
        if (end) break;
        e = handle_entry(w, dir, &ent);
        if (e != FD_OK) break; /* only FD_E_NOMEM reaches here */
    }
    fd_dir_close(d);
    return e;
}

static fd_err add_root(walk_ctx *w, const char *given) {
    fd_scan *s = w->s;
    char *root = NULL;
    fd_err e = fd_path_normalize(given, &root);
    if (e != FD_OK) return e == FD_E_NOMEM ? e : fd_scan_record_error(s, given, "resolve root", e);

    fd_stat st;
    e = fd_stat_path(root, true, &st); /* roots named by the user are always followed */
    if (e != FD_OK) {
        e = fd_scan_record_error(s, root, "stat root", e);
    } else if (st.type == FD_FT_DIR) {
        bool enter = true;
        if (w->track_dirs) {
            int r = idset_visit(&w->visited, &st.id);
            if (r < 0) e = FD_E_NOMEM;
            else if (r == 0) {
                s->st.dirs_revisited++;
                enter = false;
            }
        }
        uint32_t idx;
        if (e == FD_OK && enter) {
            if (fd_pathpool_add_dir(&s->paths, FD_NONE, root, strlen(root), &idx) != 0)
                e = FD_E_NOMEM;
            else
                e = push_dir(w, idx);
        }
    } else if (st.type == FD_FT_FILE) {
        if (accept_file(s, &st)) e = add_entry(s, FD_NONE, root, strlen(root), &st);
    } else {
        s->st.special_skipped++;
    }
    free(root);
    return e;
}

fd_err fd_scan_run(fd_scan *s, const char *const *roots, size_t nroots) {
    walk_ctx w;
    memset(&w, 0, sizeof w);
    w.s = s;
    /* Identity tracking is needed only when a directory can be reached twice:
     * through followed links or through overlapping roots. */
    w.track_dirs = s->opts.follow_symlinks || nroots > 1;
    fd_err e = FD_OK;
    if (w.track_dirs && fd_ht_init(&w.visited.ht, 1024) != 0) e = FD_E_NOMEM;

    /* All roots are registered first so a root nested inside another root is
     * scanned once, as itself. */
    for (size_t i = 0; e == FD_OK && i < nroots; i++) e = add_root(&w, roots[i]);
    /* Reverse so the first root is walked first (stack is LIFO). */
    for (size_t i = 0; i < w.n / 2; i++) {
        uint32_t t = w.stack[i];
        w.stack[i] = w.stack[w.n - 1 - i];
        w.stack[w.n - 1 - i] = t;
    }
    while (e == FD_OK && w.n > 0) e = walk_dir(&w, w.stack[--w.n]);

    free(w.stack);
    free(w.dirpath.p);
    free(w.child.p);
    free(w.visited.ids);
    fd_ht_free(&w.visited.ht);
    return e;
}
