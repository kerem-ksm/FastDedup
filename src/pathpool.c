#include "fastdedup/pathpool.h"

#include <stdlib.h>
#include <string.h>

int fd_pathpool_init(fd_pathpool *pp, char sep) {
    memset(pp, 0, sizeof *pp);
    pp->sep = sep;
    pp->chars_cap = 64 * 1024;
    pp->chars = (char *)malloc(pp->chars_cap);
    pp->dirs_cap = 1024;
    pp->dirs = (fd_dirnode *)malloc(pp->dirs_cap * sizeof *pp->dirs);
    if (!pp->chars || !pp->dirs) {
        fd_pathpool_free(pp);
        return -1;
    }
    return 0;
}

void fd_pathpool_free(fd_pathpool *pp) {
    free(pp->chars);
    free(pp->dirs);
    memset(pp, 0, sizeof *pp);
}

int fd_pathpool_add_name(fd_pathpool *pp, const char *name, size_t len, uint32_t *off_out) {
    size_t need = pp->chars_len + len + 1;
    if (need > (size_t)UINT32_MAX || need < len) return -1;
    if (need > pp->chars_cap) {
        size_t cap = pp->chars_cap ? pp->chars_cap : 4096;
        while (cap < need) cap = cap > SIZE_MAX / 2 ? need : cap * 2;
        char *n = (char *)realloc(pp->chars, cap);
        if (!n) return -1;
        pp->chars = n;
        pp->chars_cap = cap;
    }
    *off_out = (uint32_t)pp->chars_len;
    memcpy(pp->chars + pp->chars_len, name, len);
    pp->chars[pp->chars_len + len] = '\0';
    pp->chars_len = need;
    return 0;
}

const char *fd_pathpool_name(const fd_pathpool *pp, uint32_t off) {
    return pp->chars + off;
}

int fd_pathpool_add_dir(fd_pathpool *pp, uint32_t parent, const char *name, size_t len,
                        uint32_t *idx_out) {
    if (pp->ndirs == FD_NONE - 1) return -1;
    if (pp->ndirs == pp->dirs_cap) {
        uint32_t cap = pp->dirs_cap ? pp->dirs_cap : 64;
        cap = cap > UINT32_MAX / 2 ? UINT32_MAX - 1 : cap * 2;
        fd_dirnode *n = (fd_dirnode *)realloc(pp->dirs, (size_t)cap * sizeof *n);
        if (!n) return -1;
        pp->dirs = n;
        pp->dirs_cap = cap;
    }
    uint32_t off;
    if (fd_pathpool_add_name(pp, name, len, &off) != 0) return -1;
    pp->dirs[pp->ndirs].parent = parent;
    pp->dirs[pp->ndirs].name_off = off;
    *idx_out = pp->ndirs++;
    return 0;
}

static int ends_with_sep(const char *s, size_t len, char sep) {
    return len > 0 && (s[len - 1] == sep || s[len - 1] == '/');
}

/* Path components are written right-to-left so no recursion or temporary
 * component stack is needed. A separator is inserted before a component
 * unless the component above it already ends with one ("/" or "C:\"). */
size_t fd_pathpool_build(const fd_pathpool *pp, uint32_t dir, uint32_t name_off, char *buf,
                         size_t cap) {
    /* Pass 1: total length. */
    size_t total = 0;
    uint32_t below_len_valid = 0; /* whether a component was already counted below */
    if (name_off != FD_NONE) {
        total += strlen(pp->chars + name_off);
        below_len_valid = 1;
    }
    for (uint32_t d = dir; d != FD_NONE; d = pp->dirs[d].parent) {
        const char *n = pp->chars + pp->dirs[d].name_off;
        size_t nl = strlen(n);
        if (below_len_valid && !ends_with_sep(n, nl, pp->sep)) total += 1;
        total += nl;
        below_len_valid = 1;
    }

    if (cap == 0) return total;
    if (total + 1 > cap) {
        buf[0] = '\0';
        return total;
    }

    /* Pass 2: fill from the end. */
    size_t pos = total;
    buf[pos] = '\0';
    int have_below = 0;
    if (name_off != FD_NONE) {
        const char *n = pp->chars + name_off;
        size_t nl = strlen(n);
        pos -= nl;
        memcpy(buf + pos, n, nl);
        have_below = 1;
    }
    for (uint32_t d = dir; d != FD_NONE; d = pp->dirs[d].parent) {
        const char *n = pp->chars + pp->dirs[d].name_off;
        size_t nl = strlen(n);
        if (have_below && !ends_with_sep(n, nl, pp->sep)) buf[--pos] = pp->sep;
        pos -= nl;
        memcpy(buf + pos, n, nl);
        have_below = 1;
    }
    return total;
}

char *fd_pathpool_build_alloc(const fd_pathpool *pp, uint32_t dir, uint32_t name_off) {
    size_t len = fd_pathpool_build(pp, dir, name_off, NULL, 0);
    char *s = (char *)malloc(len + 1);
    if (!s) return NULL;
    fd_pathpool_build(pp, dir, name_off, s, len + 1);
    return s;
}
