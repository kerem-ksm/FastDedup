/* platform.h - the only OS-facing interface the core uses.
 *
 * All paths crossing this interface are UTF-8 (WTF-8 on Windows, raw bytes on
 * POSIX). Implementations: src/platform/platform_win32.c and
 * src/platform/platform_posix.c. See docs/ARCHITECTURE.md section 5.
 */
#ifndef FASTDEDUP_PLATFORM_H
#define FASTDEDUP_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef _WIN32
#define FD_PATH_SEP '\\'
#else
#define FD_PATH_SEP '/'
#endif

typedef enum fd_err {
    FD_OK = 0,
    FD_E_ACCESS,       /* permission denied */
    FD_E_NOENT,        /* not found */
    FD_E_BUSY,         /* sharing / lock violation */
    FD_E_NAMETOOLONG,
    FD_E_NOMEM,
    FD_E_IO,
    FD_E_LOOP,         /* symlink loop / unresolvable link */
    FD_E_EXIST,
    FD_E_NOTSUP,
    FD_E_NOTDIR,
    FD_E_CHANGED,      /* file changed while being read */
    FD_E_NOTREG,       /* not a regular file */
    FD_E_INVAL,
    FD_E_OTHER
} fd_err;

const char *fd_err_str(fd_err e);

typedef enum fd_ftype {
    FD_FT_UNKNOWN = 0,
    FD_FT_FILE,
    FD_FT_DIR,
    FD_FT_SYMLINK,  /* symlink, or Windows symlink/junction reparse point */
    FD_FT_OTHER     /* FIFO, socket, device ... */
} fd_ftype;

/* Attribute bits */
#define FD_ATTR_CLOUD 0x1u /* cloud placeholder: reading data may trigger a download */

/* Physical file identity: equal identities == same file (hardlinks). */
typedef struct fd_identity {
    uint64_t dev;
    uint64_t id_lo, id_hi; /* inode, or 64/128-bit NTFS/ReFS file id */
} fd_identity;

static inline bool fd_identity_eq(const fd_identity *a, const fd_identity *b) {
    return a->dev == b->dev && a->id_lo == b->id_lo && a->id_hi == b->id_hi;
}

typedef struct fd_stat {
    fd_ftype type;
    uint32_t attrs;
    uint64_t size;
    int64_t mtime_ns;      /* nanoseconds since the Unix epoch */
    uint32_t nlink;        /* 0 if unknown */
    bool has_identity;     /* POSIX directory listings provide it for free */
    fd_identity id;
} fd_stat;

typedef struct fd_dirent {
    const char *name;  /* valid until the next fd_dir_next() / fd_dir_close() */
    size_t name_len;
    fd_stat st;
    fd_err st_err;     /* != FD_OK if metadata for this entry could not be read */
} fd_dirent;

typedef struct fd_dir fd_dir;
typedef struct fd_file fd_file;

/* --- Directory listing ("." and ".." are never returned) --- */
fd_err fd_dir_open(const char *path, fd_dir **out);
/* *end is set when the listing is exhausted. */
fd_err fd_dir_next(fd_dir *d, fd_dirent *ent, bool *end);
void fd_dir_close(fd_dir *d);

/* --- Metadata --- */
/* Full metadata including identity; follow selects stat() vs lstat() semantics. */
fd_err fd_stat_path(const char *path, bool follow, fd_stat *out);

/* --- Reading --- */
/* Opens a regular file for sequential reading. Refuses non-regular files
 * (FD_E_NOTREG) without ever blocking on FIFOs. */
fd_err fd_file_open_read(const char *path, fd_file **out);
/* Reads up to n bytes at off, retrying short reads; *got < n only at EOF. */
fd_err fd_file_pread(fd_file *f, void *buf, size_t n, uint64_t off, size_t *got);
void fd_file_close(fd_file *f);

/* fopen() taking a UTF-8 path (uses _wfopen on Windows). */
FILE *fd_fopen(const char *path, const char *mode);

/* --- Paths --- */
/* Normalize a user-supplied root: Windows makes it absolute (GetFullPathNameW);
 * both strip trailing separators except on a filesystem root.
 * *out is malloc'd. */
fd_err fd_path_normalize(const char *in, char **out);

/* --- Filesystem mutation (used by actions and tests) --- */
fd_err fd_mkdir(const char *path);
fd_err fd_rmdir(const char *path);
fd_err fd_remove_file(const char *path); /* also removes file/dir symlinks */
fd_err fd_hardlink_create(const char *existing, const char *new_path);
fd_err fd_symlink_create(const char *target, const char *link_path, bool target_is_dir);
/* Atomically replace dst with src (same directory/volume): POSIX rename(),
 * Win32 MoveFileExW(MOVEFILE_REPLACE_EXISTING). Either dst is the old file or
 * the new one; it never disappears. Cross-volume: FD_E_NOTSUP. */
fd_err fd_rename_replace(const char *src, const char *dst);

/* --- Process / system --- */
fd_err fd_temp_dir(char **out); /* malloc'd, no trailing separator */
unsigned fd_cpu_count(void);
unsigned long fd_process_id(void);

/* Windows: switch the console to UTF-8 output. POSIX: no-op. */
void fd_console_init(void);

/* Windows: rebuild argv from GetCommandLineW() as UTF-8 (the CRT's argv is
 * in the ANSI code page and loses characters). POSIX: returns argv as is.
 * The result lives for the whole process. */
fd_err fd_utf8_argv(int argc, char **argv, int *out_argc, char ***out_argv);

/* --- Threads (Win32: CreateThread / SRWLOCK / CONDITION_VARIABLE; POSIX: pthreads) ---
 * Opaque, heap-allocated handles. Lock/unlock/wait/signal cannot fail once
 * the object exists (failures there are programming errors and abort). */
typedef struct fd_thread fd_thread;
typedef struct fd_mutex fd_mutex;
typedef struct fd_cond fd_cond;
typedef void (*fd_thread_fn)(void *arg);

fd_err fd_thread_create(fd_thread **out, fd_thread_fn fn, void *arg);
void fd_thread_join(fd_thread *t); /* waits and frees */

fd_err fd_mutex_create(fd_mutex **out);
void fd_mutex_destroy(fd_mutex *m);
void fd_mutex_lock(fd_mutex *m);
void fd_mutex_unlock(fd_mutex *m);

fd_err fd_cond_create(fd_cond **out);
void fd_cond_destroy(fd_cond *c);
void fd_cond_wait(fd_cond *c, fd_mutex *m); /* may wake spuriously: wait in a loop */
void fd_cond_signal(fd_cond *c);
void fd_cond_broadcast(fd_cond *c);

#endif /* FASTDEDUP_PLATFORM_H */
