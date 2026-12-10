/* POSIX implementation of platform.h (Linux, macOS, *BSD).
 *
 * - Listing: openat + fdopendir; per-entry metadata via
 *   fstatat(dirfd, name, AT_SYMLINK_NOFOLLOW) (lstat semantics, no path
 *   re-resolution). Identity (st_dev, st_ino) comes for free.
 * - Reading: O_NONBLOCK open + fstat so a FIFO swapped in after the scan
 *   can never block us; non-blocking is cleared again for regular files.
 */
/* The build defines _POSIX_C_SOURCE=200809L (C11 without GNU extensions
 * would otherwise hide fdopendir, fstatat, pread, symlink, ...). On Apple
 * that also hides st_mtimespec and _SC_NPROCESSORS_ONLN, hence: */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* also when compiled outside CMake */
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h> /* rename */
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "fastdedup/platform.h"

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif
#ifndef O_NOCTTY
#define O_NOCTTY 0
#endif

static fd_err map_errno(int e) {
    switch (e) {
    case 0: return FD_OK;
    case EACCES:
    case EPERM: return FD_E_ACCESS;
    case ENOENT: return FD_E_NOENT;
    case ENAMETOOLONG: return FD_E_NAMETOOLONG;
    case ENOMEM: return FD_E_NOMEM;
    case EIO: return FD_E_IO;
    case ELOOP: return FD_E_LOOP;
    case EEXIST: return FD_E_EXIST;
    case ENOTDIR: return FD_E_NOTDIR;
    case EBUSY:
    case ETXTBSY: return FD_E_BUSY;
    case EINVAL: return FD_E_INVAL;
    case EXDEV:
#if defined(ENOTSUP)
    case ENOTSUP:
#endif
#if defined(EOPNOTSUPP) && (!defined(ENOTSUP) || EOPNOTSUPP != ENOTSUP)
    case EOPNOTSUPP:
#endif
        return FD_E_NOTSUP;
    default: return FD_E_OTHER;
    }
}

static int64_t mtime_ns_of(const struct stat *st) {
#if defined(__APPLE__)
    return (int64_t)st->st_mtimespec.tv_sec * 1000000000LL + st->st_mtimespec.tv_nsec;
#else
    return (int64_t)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
#endif
}

static void fill_stat(const struct stat *st, fd_stat *out) {
    memset(out, 0, sizeof *out);
    if (S_ISREG(st->st_mode)) out->type = FD_FT_FILE;
    else if (S_ISDIR(st->st_mode)) out->type = FD_FT_DIR;
    else if (S_ISLNK(st->st_mode)) out->type = FD_FT_SYMLINK;
    else out->type = FD_FT_OTHER;
    out->attrs = 0; /* no generic cloud-placeholder flag on POSIX */
    out->size = out->type == FD_FT_FILE ? (uint64_t)st->st_size : 0;
    out->mtime_ns = mtime_ns_of(st);
    out->nlink = (uint32_t)st->st_nlink;
    out->has_identity = true;
    out->id.dev = (uint64_t)st->st_dev;
    out->id.id_lo = (uint64_t)st->st_ino;
    out->id.id_hi = 0;
}

/* ------------------------------------------------------------------------- */
/* Directory listing                                                         */
/* ------------------------------------------------------------------------- */

struct fd_dir {
    DIR *d;
    int fd;
};

fd_err fd_dir_open(const char *path, fd_dir **out) {
    *out = NULL;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return map_errno(errno);
    DIR *d = fdopendir(fd);
    if (!d) {
        int e = errno;
        close(fd);
        return map_errno(e);
    }
    fd_dir *h = (fd_dir *)malloc(sizeof *h);
    if (!h) {
        closedir(d);
        return FD_E_NOMEM;
    }
    h->d = d;
    h->fd = fd;
    *out = h;
    return FD_OK;
}

fd_err fd_dir_next(fd_dir *d, fd_dirent *ent, bool *end) {
    *end = false;
    for (;;) {
        errno = 0;
        struct dirent *de = readdir(d->d);
        if (!de) {
            if (errno) return map_errno(errno);
            *end = true;
            return FD_OK;
        }
        const char *n = de->d_name;
        if (n[0] == '.' && (n[1] == '\0' || (n[1] == '.' && n[2] == '\0'))) continue;
        ent->name = n;
        ent->name_len = strlen(n);
        struct stat st;
        if (fstatat(d->fd, n, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            fill_stat(&st, &ent->st);
            ent->st_err = FD_OK;
        } else {
            memset(&ent->st, 0, sizeof ent->st);
            ent->st_err = map_errno(errno);
        }
        return FD_OK;
    }
}

void fd_dir_close(fd_dir *d) {
    if (!d) return;
    closedir(d->d); /* also closes d->fd */
    free(d);
}

/* ------------------------------------------------------------------------- */
/* Metadata / reading                                                        */
/* ------------------------------------------------------------------------- */

fd_err fd_stat_path(const char *path, bool follow, fd_stat *out) {
    struct stat st;
    int r = follow ? stat(path, &st) : lstat(path, &st);
    if (r != 0) return map_errno(errno);
    fill_stat(&st, out);
    return FD_OK;
}

struct fd_file {
    int fd;
};

fd_err fd_file_open_read(const char *path, fd_file **out) {
    *out = NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) return map_errno(errno);
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        return map_errno(e);
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return FD_E_NOTREG;
    }
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
#if defined(POSIX_FADV_SEQUENTIAL)
    (void)posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
    fd_file *f = (fd_file *)malloc(sizeof *f);
    if (!f) {
        close(fd);
        return FD_E_NOMEM;
    }
    f->fd = fd;
    *out = f;
    return FD_OK;
}

fd_err fd_file_pread(fd_file *f, void *buf, size_t n, uint64_t off, size_t *got) {
    unsigned char *p = (unsigned char *)buf;
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(f->fd, p + done, n - done, (off_t)(off + done));
        if (r < 0) {
            if (errno == EINTR) continue;
            *got = done;
            return map_errno(errno);
        }
        if (r == 0) break;
        done += (size_t)r;
    }
    *got = done;
    return FD_OK;
}

void fd_file_close(fd_file *f) {
    if (!f) return;
    close(f->fd);
    free(f);
}

FILE *fd_fopen(const char *path, const char *mode) { return fopen(path, mode); }

/* ------------------------------------------------------------------------- */
/* Paths / mutation / system                                                 */
/* ------------------------------------------------------------------------- */

fd_err fd_path_normalize(const char *in, char **out) {
    *out = NULL;
    if (!in || !*in) return FD_E_INVAL;
    size_t len = strlen(in);
    char *s = (char *)malloc(len + 1);
    if (!s) return FD_E_NOMEM;
    memcpy(s, in, len + 1);
    while (len > 1 && s[len - 1] == '/') s[--len] = '\0';
    *out = s;
    return FD_OK;
}

fd_err fd_mkdir(const char *path) { return mkdir(path, 0777) == 0 ? FD_OK : map_errno(errno); }
fd_err fd_rmdir(const char *path) { return rmdir(path) == 0 ? FD_OK : map_errno(errno); }
fd_err fd_remove_file(const char *path) { return unlink(path) == 0 ? FD_OK : map_errno(errno); }

fd_err fd_hardlink_create(const char *existing, const char *new_path) {
    return link(existing, new_path) == 0 ? FD_OK : map_errno(errno);
}

fd_err fd_rename_replace(const char *src, const char *dst) {
    return rename(src, dst) == 0 ? FD_OK : map_errno(errno);
}

fd_err fd_symlink_create(const char *target, const char *link_path, bool target_is_dir) {
    (void)target_is_dir;
    return symlink(target, link_path) == 0 ? FD_OK : map_errno(errno);
}

fd_err fd_temp_dir(char **out) {
    const char *t = getenv("TMPDIR");
    if (!t || !*t) t = "/tmp";
    return fd_path_normalize(t, out);
}

unsigned fd_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1u;
}

unsigned long fd_process_id(void) { return (unsigned long)getpid(); }

void fd_console_init(void) {}

fd_err fd_utf8_argv(int argc, char **argv, int *out_argc, char ***out_argv) {
    *out_argc = argc;
    *out_argv = argv;
    return FD_OK;
}

/* ------------------------------------------------------------------------- */
/* Threads                                                                   */
/* ------------------------------------------------------------------------- */

struct fd_thread {
    pthread_t tid;
    fd_thread_fn fn;
    void *arg;
};

struct fd_mutex {
    pthread_mutex_t m;
};

struct fd_cond {
    pthread_cond_t c;
};

static void *thread_trampoline(void *p) {
    fd_thread *t = (fd_thread *)p;
    t->fn(t->arg);
    return NULL;
}

fd_err fd_thread_create(fd_thread **out, fd_thread_fn fn, void *arg) {
    *out = NULL;
    fd_thread *t = (fd_thread *)malloc(sizeof *t);
    if (!t) return FD_E_NOMEM;
    t->fn = fn;
    t->arg = arg;
    int r = pthread_create(&t->tid, NULL, thread_trampoline, t);
    if (r != 0) {
        free(t);
        return r == EAGAIN ? FD_E_NOMEM : map_errno(r);
    }
    *out = t;
    return FD_OK;
}

void fd_thread_join(fd_thread *t) {
    if (!t) return;
    if (pthread_join(t->tid, NULL) != 0) abort();
    free(t);
}

fd_err fd_mutex_create(fd_mutex **out) {
    fd_mutex *m = (fd_mutex *)malloc(sizeof *m);
    if (!m) return FD_E_NOMEM;
    int r = pthread_mutex_init(&m->m, NULL);
    if (r != 0) {
        free(m);
        return map_errno(r);
    }
    *out = m;
    return FD_OK;
}

void fd_mutex_destroy(fd_mutex *m) {
    if (!m) return;
    pthread_mutex_destroy(&m->m);
    free(m);
}

void fd_mutex_lock(fd_mutex *m) {
    if (pthread_mutex_lock(&m->m) != 0) abort();
}

void fd_mutex_unlock(fd_mutex *m) {
    if (pthread_mutex_unlock(&m->m) != 0) abort();
}

fd_err fd_cond_create(fd_cond **out) {
    fd_cond *c = (fd_cond *)malloc(sizeof *c);
    if (!c) return FD_E_NOMEM;
    int r = pthread_cond_init(&c->c, NULL);
    if (r != 0) {
        free(c);
        return map_errno(r);
    }
    *out = c;
    return FD_OK;
}

void fd_cond_destroy(fd_cond *c) {
    if (!c) return;
    pthread_cond_destroy(&c->c);
    free(c);
}

void fd_cond_wait(fd_cond *c, fd_mutex *m) {
    if (pthread_cond_wait(&c->c, &m->m) != 0) abort();
}

void fd_cond_signal(fd_cond *c) { pthread_cond_signal(&c->c); }
void fd_cond_broadcast(fd_cond *c) { pthread_cond_broadcast(&c->c); }
