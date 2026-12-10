#include "fastdedup/pipeline.h"

#include <stdlib.h>
#include <string.h>

#include "fastdedup/hashtable.h"

/* A hashed candidate. `next` links members of the same digest group. */
typedef struct {
    uint32_t entry;
    uint32_t next;
    uint8_t digest[FD_SHA256_DIGEST_LEN];
} cand;

typedef struct {
    fd_scan *scan;
    fd_result *res;
    char *path;
    size_t path_cap;
    uint8_t *buf; /* FD_FULL_READ_BUF bytes, also used for partial reads */
    /* growable group array */
    size_t groups_cap;
} pipe_ctx;

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static const char *entry_path(pipe_ctx *c, uint32_t idx) {
    size_t len = fd_scan_entry_path(c->scan, idx, NULL, 0);
    if (len + 1 > c->path_cap) {
        size_t cap = c->path_cap ? c->path_cap : 512;
        while (cap < len + 1) cap *= 2;
        char *n = (char *)realloc(c->path, cap);
        if (!n) return NULL;
        c->path = n;
        c->path_cap = cap;
    }
    fd_scan_entry_path(c->scan, idx, c->path, c->path_cap);
    return c->path;
}

static uint64_t load_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static bool eq_size(void *ctx, uint32_t a, uint32_t b) {
    const fd_entry *e = ((const fd_scan *)ctx)->entries;
    return e[a].size == e[b].size;
}

static bool eq_identity(void *ctx, uint32_t a, uint32_t b) {
    const fd_entry *e = ((const fd_scan *)ctx)->entries;
    return fd_identity_eq(&e[a].id, &e[b].id);
}

typedef struct {
    const fd_entry *entries;
    const cand *cands;
} cand_ctx;

static bool eq_cand(void *ctx, uint32_t a, uint32_t b) {
    const cand_ctx *k = (const cand_ctx *)ctx;
    const cand *x = &k->cands[a], *y = &k->cands[b];
    return k->entries[x->entry].size == k->entries[y->entry].size &&
           memcmp(x->digest, y->digest, FD_SHA256_DIGEST_LEN) == 0;
}

static fd_err mark_error(pipe_ctx *c, uint32_t idx, const char *op, fd_err e) {
    c->scan->entries[idx].flags |= FD_ENT_ERROR;
    const char *p = entry_path(c, idx);
    return fd_scan_record_error(c->scan, p ? p : "?", op, e);
}

/* Reading 1 byte past the expected end detects files that grew. */
static fd_err check_no_growth(fd_file *f, uint64_t size, uint64_t *bytes_read) {
    uint8_t extra;
    size_t got;
    fd_err e = fd_file_pread(f, &extra, 1, size, &got);
    if (e != FD_OK) return e;
    *bytes_read += got;
    return got ? FD_E_CHANGED : FD_OK;
}

/* ------------------------------------------------------------------------- */
/* Hashing                                                                   */
/* ------------------------------------------------------------------------- */

/* Stage 2 digest. For size <= 8 KiB this is the full-content SHA-256. */
static fd_err hash_partial(pipe_ctx *c, const char *path, uint64_t size, uint8_t *out) {
    if (size == 0) { /* no I/O at all for empty files */
        fd_sha256(NULL, 0, out);
        return FD_OK;
    }
    fd_file *f;
    fd_err e = fd_file_open_read(path, &f);
    if (e != FD_OK) return e;
    uint64_t *br = &c->res->st.bytes_read;
    size_t got = 0;
    if (size <= FD_SMALL_FILE_MAX) {
        e = fd_file_pread(f, c->buf, (size_t)size, 0, &got);
        *br += got;
        if (e == FD_OK && got != size) e = FD_E_CHANGED;
        if (e == FD_OK) e = check_no_growth(f, size, br);
        if (e == FD_OK) fd_sha256(c->buf, (size_t)size, out);
    } else {
        e = fd_file_pread(f, c->buf, FD_PARTIAL_BLOCK, 0, &got);
        *br += got;
        if (e == FD_OK && got != FD_PARTIAL_BLOCK) e = FD_E_CHANGED;
        if (e == FD_OK) {
            e = fd_file_pread(f, c->buf + FD_PARTIAL_BLOCK, FD_PARTIAL_BLOCK,
                              size - FD_PARTIAL_BLOCK, &got);
            *br += got;
            if (e == FD_OK && got != FD_PARTIAL_BLOCK) e = FD_E_CHANGED;
        }
        if (e == FD_OK) fd_sha256(c->buf, 2 * FD_PARTIAL_BLOCK, out);
    }
    fd_file_close(f);
    return e;
}

static fd_err hash_full(pipe_ctx *c, const char *path, uint64_t size, uint8_t *out) {
    fd_file *f;
    fd_err e = fd_file_open_read(path, &f);
    if (e != FD_OK) return e;
    uint64_t *br = &c->res->st.bytes_read;
    fd_sha256_ctx sha;
    fd_sha256_init(&sha);
    uint64_t off = 0;
    while (e == FD_OK && off < size) {
        uint64_t left = size - off;
        size_t want = left < FD_FULL_READ_BUF ? (size_t)left : FD_FULL_READ_BUF;
        size_t got;
        e = fd_file_pread(f, c->buf, want, off, &got);
        *br += got;
        if (e == FD_OK && got != want) e = FD_E_CHANGED; /* shrank */
        if (e == FD_OK) fd_sha256_update(&sha, c->buf, got);
        off += got;
    }
    if (e == FD_OK) e = check_no_growth(f, size, br);
    if (e == FD_OK) fd_sha256_final(&sha, out);
    fd_file_close(f);
    return e;
}

/* ------------------------------------------------------------------------- */
/* Result building                                                           */
/* ------------------------------------------------------------------------- */

static int cmp_cstr_ptr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int cmp_dup_file(const void *a, const void *b) {
    return strcmp(((const fd_dup_file *)a)->path, ((const fd_dup_file *)b)->path);
}

static int cmp_group(const void *a, const void *b) {
    const fd_dup_group *x = (const fd_dup_group *)a, *y = (const fd_dup_group *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return strcmp(x->files[0].path, y->files[0].path);
}

/* Emits the group whose members are chained from `head` through cands[].next. */
static fd_err emit_group(pipe_ctx *c, const cand *cands, uint32_t head, uint32_t count) {
    fd_result *r = c->res;
    fd_scan *s = c->scan;
    if (r->n_groups == c->groups_cap) {
        size_t cap = c->groups_cap ? c->groups_cap * 2 : 64;
        fd_dup_group *n = (fd_dup_group *)realloc(r->groups, cap * sizeof *n);
        if (!n) return FD_E_NOMEM;
        r->groups = n;
        c->groups_cap = cap;
    }
    fd_dup_group *g = &r->groups[r->n_groups];
    g->files = FD_ARENA_ARRAY(&r->arena, fd_dup_file, count);
    if (!g->files) return FD_E_NOMEM;
    g->n_files = count;
    g->size = s->entries[cands[head].entry].size;
    memcpy(g->sha256, cands[head].digest, FD_SHA256_DIGEST_LEN);

    uint32_t k = 0;
    for (uint32_t ci = head; ci != FD_NONE; ci = cands[ci].next, k++) {
        uint32_t ei = cands[ci].entry;
        fd_dup_file *df = &g->files[k];
        const char *p = entry_path(c, ei);
        if (!p || !(df->path = fd_arena_strdup(&r->arena, p))) return FD_E_NOMEM;
        df->mtime_ns = s->entries[ei].mtime_ns;
        uint32_t na = 0;
        for (uint32_t a = s->entries[ei].alias_next; a != FD_NONE; a = s->entries[a].alias_next) na++;
        df->n_aliases = na;
        df->aliases = NULL;
        if (na) {
            df->aliases = FD_ARENA_ARRAY(&r->arena, const char *, na);
            if (!df->aliases) return FD_E_NOMEM;
            uint32_t j = 0;
            for (uint32_t a = s->entries[ei].alias_next; a != FD_NONE; a = s->entries[a].alias_next) {
                const char *ap = entry_path(c, a);
                if (!ap || !(df->aliases[j++] = fd_arena_strdup(&r->arena, ap))) return FD_E_NOMEM;
            }
            qsort((void *)df->aliases, na, sizeof *df->aliases, cmp_cstr_ptr);
        }
    }
    qsort(g->files, count, sizeof *g->files, cmp_dup_file);

    r->n_groups++;
    r->st.groups++;
    r->st.duplicate_files += count - 1;
    r->st.reclaimable_bytes += g->size * (count - 1);
    return FD_OK;
}

/* Groups cands[0..n) by (size, digest). For each group of >= 2:
 * final -> emit; otherwise append its entries to *next_stage. */
static fd_err group_cands(pipe_ctx *c, cand *cands, uint32_t n, bool (*is_final)(uint64_t size),
                          uint32_t **next_stage, uint32_t *n_next) {
    if (n < 2) return FD_OK;
    fd_ht ht;
    if (fd_ht_init(&ht, n) != 0) return FD_E_NOMEM;
    cand_ctx kctx = {c->scan->entries, cands};
    fd_err e = FD_OK;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t h = load_u64(cands[i].digest) ^ fd_hash_u64(c->scan->entries[cands[i].entry].size);
        bool ins;
        fd_ht_slot *sl = fd_ht_upsert(&ht, h, i, eq_cand, &kctx, &ins);
        if (!sl) {
            e = FD_E_NOMEM;
            break;
        }
        if (ins) {
            cands[i].next = FD_NONE;
        } else {
            cands[i].next = cands[sl->head].next;
            cands[sl->head].next = i;
        }
    }
    for (size_t si = 0; e == FD_OK && si < ht.cap; si++) {
        fd_ht_slot *sl = &ht.slots[si];
        if (!sl->hash || sl->count < 2) continue;
        uint64_t size = c->scan->entries[cands[sl->head].entry].size;
        if (is_final(size)) {
            e = emit_group(c, cands, sl->head, sl->count);
            /* next_stage != NULL means this is stage 2 */
            if (e == FD_OK && next_stage) c->res->st.stage2_final += sl->count;
        } else {
            for (uint32_t ci = sl->head; ci != FD_NONE; ci = cands[ci].next)
                (*next_stage)[(*n_next)++] = cands[ci].entry;
        }
    }
    fd_ht_free(&ht);
    return e;
}

static bool final_if_small(uint64_t size) { return size <= FD_SMALL_FILE_MAX; }
static bool always_final(uint64_t size) {
    (void)size;
    return true;
}

/* Hash every listed entry with fn; failures are recorded and dropped. */
static fd_err hash_all(pipe_ctx *c, const uint32_t *list, uint32_t n,
                       fd_err (*fn)(pipe_ctx *, const char *, uint64_t, uint8_t *),
                       const char *op, cand *out, uint32_t *n_out) {
    *n_out = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t ei = list[i];
        const char *p = entry_path(c, ei);
        if (!p) return FD_E_NOMEM;
        cand *cd = &out[*n_out];
        fd_err e = fn(c, p, c->scan->entries[ei].size, cd->digest);
        if (e == FD_E_NOMEM) return e;
        if (e != FD_OK) {
            if (mark_error(c, ei, op, e) != FD_OK) return FD_E_NOMEM;
            continue;
        }
        cd->entry = ei;
        cd->next = FD_NONE;
        (*n_out)++;
    }
    return FD_OK;
}

/* ------------------------------------------------------------------------- */
/* Stage 1                                                                   */
/* ------------------------------------------------------------------------- */

/* Fills list with representatives of every size group that still has >= 2
 * distinct physical files after identity collapsing. */
static fd_err stage1(pipe_ctx *c, uint32_t *list, uint32_t *n_list) {
    fd_scan *s = c->scan;
    fd_entry *E = s->entries;
    uint32_t n = s->n_entries;
    *n_list = 0;
    if (n < 2) return FD_OK;

    fd_ht by_size, by_id;
    if (fd_ht_init(&by_size, n) != 0) return FD_E_NOMEM;
    if (fd_ht_init(&by_id, 1024) != 0) {
        fd_ht_free(&by_size);
        return FD_E_NOMEM;
    }
    fd_err e = FD_OK;

    for (uint32_t i = 0; i < n; i++) {
        E[i].next = FD_NONE;
        E[i].alias_next = FD_NONE;
        E[i].flags &= ~FD_ENT_ALIAS;
        bool ins;
        fd_ht_slot *sl = fd_ht_upsert(&by_size, fd_hash_u64(E[i].size), i, eq_size, s, &ins);
        if (!sl) {
            e = FD_E_NOMEM;
            goto out;
        }
        if (!ins) {
            E[i].next = E[sl->head].next;
            E[sl->head].next = i;
        }
    }

    for (size_t si = 0; si < by_size.cap; si++) {
        fd_ht_slot *sl = &by_size.slots[si];
        if (!sl->hash || sl->count < 2) continue;
        c->res->st.stage1_candidates += sl->count;

        uint32_t start = *n_list;
        for (uint32_t i = sl->head; i != FD_NONE; i = E[i].next) {
            /* Lazy identity: only now, and only for files sharing a size. */
            if (!(E[i].flags & FD_ENT_HAS_ID)) {
                const char *p = entry_path(c, i);
                if (!p) {
                    e = FD_E_NOMEM;
                    goto out;
                }
                fd_stat st;
                fd_err se = fd_stat_path(p, false, &st);
                if (se == FD_OK && (st.type != FD_FT_FILE || st.size != E[i].size))
                    se = FD_E_CHANGED;
                if (se != FD_OK) {
                    if (mark_error(c, i, "identify", se) != FD_OK) {
                        e = FD_E_NOMEM;
                        goto out;
                    }
                    continue;
                }
                E[i].id = st.id;
                E[i].flags |= FD_ENT_HAS_ID;
            }
            bool ins;
            fd_ht_slot *il = fd_ht_upsert(&by_id, fd_hash_u64(E[i].id.id_lo ^ fd_hash_u64(E[i].id.dev)),
                                          i, eq_identity, s, &ins);
            if (!il) {
                e = FD_E_NOMEM;
                goto out;
            }
            if (ins) {
                list[(*n_list)++] = i; /* representative */
            } else {                   /* same physical file: hardlink alias */
                uint32_t rep = il->head;
                E[i].flags |= FD_ENT_ALIAS;
                E[i].alias_next = E[rep].alias_next;
                E[rep].alias_next = i;
                c->res->st.hardlinks_collapsed++;
            }
        }
        if (*n_list - start < 2) *n_list = start; /* only one physical file left */
    }
out:
    fd_ht_free(&by_size);
    fd_ht_free(&by_id);
    return e;
}

/* ------------------------------------------------------------------------- */
/* Driver                                                                    */
/* ------------------------------------------------------------------------- */

fd_err fd_pipeline_run(fd_scan *scan, fd_result *res) {
    memset(res, 0, sizeof *res);
    fd_arena_init(&res->arena, 0);
    pipe_ctx c;
    memset(&c, 0, sizeof c);
    c.scan = scan;
    c.res = res;

    uint32_t n = scan->n_entries;
    uint32_t *list = (uint32_t *)malloc(((size_t)n + 1) * sizeof *list);
    cand *cands = (cand *)malloc(((size_t)n + 1) * sizeof *cands);
    c.buf = (uint8_t *)malloc(FD_FULL_READ_BUF);
    fd_err e = (list && cands && c.buf) ? FD_OK : FD_E_NOMEM;

    /* Stage 1 */
    uint32_t n_list = 0;
    if (e == FD_OK) e = stage1(&c, list, &n_list);

    /* Stage 2: partial hash; <= 8 KiB groups are final. */
    uint32_t n_cands = 0, n_next = 0;
    if (e == FD_OK) {
        res->st.stage2_candidates = n_list;
        e = hash_all(&c, list, n_list, hash_partial, "read (partial)", cands, &n_cands);
    }
    if (e == FD_OK) e = group_cands(&c, cands, n_cands, final_if_small, &list, &n_next);

    /* Stage 3: full hash of large files whose partial digests matched. */
    if (e == FD_OK) {
        res->st.stage3_candidates = n_next;
        e = hash_all(&c, list, n_next, hash_full, "read", cands, &n_cands);
    }
    if (e == FD_OK) e = group_cands(&c, cands, n_cands, always_final, NULL, NULL);

    if (e == FD_OK && res->n_groups > 1)
        qsort(res->groups, res->n_groups, sizeof *res->groups, cmp_group);

    free(list);
    free(cands);
    free(c.buf);
    free(c.path);
    return e;
}

void fd_result_free(fd_result *res) {
    free(res->groups);
    fd_arena_destroy(&res->arena);
    memset(res, 0, sizeof *res);
}
