/* fixture.h - temporary directory trees for filesystem tests.
 * Built only on the platform layer, so the same tests run on Win32 and POSIX.
 * Trees live under the system temp dir (never inside the source tree). */
#ifndef FASTDEDUP_TEST_FIXTURE_H
#define FASTDEDUP_TEST_FIXTURE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fastdedup/platform.h"

/* malloc'd "a<SEP>b" */
static inline char *fdt_join(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    char *s = (char *)malloc(la + lb + 2);
    if (!s) abort();
    memcpy(s, a, la);
    s[la] = FD_PATH_SEP;
    memcpy(s + la + 1, b, lb + 1);
    for (size_t i = la + 1; i < la + 1 + lb; i++)
        if (s[i] == '/') s[i] = FD_PATH_SEP; /* rel paths in tests use '/' */
    return s;
}

/* Creates a fresh unique directory; returns malloc'd path or NULL. */
static inline char *fdt_mktemp(const char *tag) {
    static unsigned counter;
    char *base = NULL;
    if (fd_temp_dir(&base) != FD_OK) return NULL;
    char name[128];
    snprintf(name, sizeof name, "fdtest_%s_%lu_%u", tag, fd_process_id(), counter++);
    char *dir = fdt_join(base, name);
    free(base);
    if (fd_mkdir(dir) != FD_OK) {
        free(dir);
        return NULL;
    }
    return dir;
}

static inline bool fdt_mkdir(const char *root, const char *rel) {
    char *p = fdt_join(root, rel);
    bool ok = fd_mkdir(p) == FD_OK;
    free(p);
    return ok;
}

static inline bool fdt_write(const char *root, const char *rel, const void *data, size_t len) {
    char *p = fdt_join(root, rel);
    FILE *f = fd_fopen(p, "wb");
    free(p);
    if (!f) return false;
    bool ok = len == 0 || fwrite(data, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

/* Deterministic pseudo-random content of the given size; seed selects the
 * stream. If flip_at < size, the byte at that offset is inverted, giving a
 * file that differs from the unflipped one in exactly one byte. */
static inline bool fdt_write_pattern(const char *root, const char *rel, size_t size,
                                     uint32_t seed, size_t flip_at) {
    unsigned char *buf = (unsigned char *)malloc(size ? size : 1);
    if (!buf) return false;
    uint32_t x = seed * 2654435761u + 12345u;
    for (size_t i = 0; i < size; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        buf[i] = (unsigned char)x;
    }
    if (flip_at < size) buf[flip_at] = (unsigned char)~buf[flip_at];
    bool ok = fdt_write(root, rel, buf, size);
    free(buf);
    return ok;
}

#define FDT_NO_FLIP ((size_t)-1)

/* rm -rf without following symlinks. */
static inline void fdt_rmtree(const char *path) {
    fd_dir *d;
    if (fd_dir_open(path, &d) == FD_OK) {
        fd_dirent e;
        bool end = false;
        while (fd_dir_next(d, &e, &end) == FD_OK && !end) {
            char *child = fdt_join(path, e.name);
            if (e.st_err == FD_OK && e.st.type == FD_FT_DIR) fdt_rmtree(child);
            else (void)fd_remove_file(child);
            free(child);
        }
        fd_dir_close(d);
    }
    (void)fd_rmdir(path);
}

#endif /* FASTDEDUP_TEST_FIXTURE_H */
