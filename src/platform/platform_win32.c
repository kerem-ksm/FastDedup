/* Win32 implementation of platform.h.
 *
 * - Paths are WTF-8 at the interface and UTF-16 at the API boundary.
 * - Absolute paths get the \\?\ (or \\?\UNC\) prefix so MAX_PATH does not apply.
 * - Directory listings use FindFirstFileExW(FindExInfoBasic, LARGE_FETCH):
 *   size, timestamps and attributes come with the listing, no per-file open.
 * - Identity (volume serial + 128-bit file id) needs an open handle, so the
 *   core only asks for it for files that survive size grouping.
 */
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0602
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602 /* Windows 8: FileIdInfo */
#endif

#include <windows.h>
#include <shellapi.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "fastdedup/platform.h"
#include "fastdedup/utf.h"

_Static_assert(sizeof(wchar_t) == sizeof(uint16_t), "Windows wchar_t must be UTF-16");

#ifndef FILE_ATTRIBUTE_RECALL_ON_OPEN
#define FILE_ATTRIBUTE_RECALL_ON_OPEN 0x00040000
#endif
#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
#ifndef ERROR_CANT_ACCESS_FILE
#define ERROR_CANT_ACCESS_FILE 1920L
#endif
#ifndef ERROR_CANT_RESOLVE_FILENAME
#define ERROR_CANT_RESOLVE_FILENAME 1921L
#endif

#define CLOUD_ATTRS \
    (FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_OFFLINE)

static fd_err map_err(DWORD e) {
    switch (e) {
    case ERROR_SUCCESS: return FD_OK;
    case ERROR_ACCESS_DENIED:
    case ERROR_CANT_ACCESS_FILE:
    case ERROR_PRIVILEGE_NOT_HELD: return FD_E_ACCESS;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME:
    case ERROR_INVALID_DRIVE: return FD_E_NOENT;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: return FD_E_BUSY;
    case ERROR_FILENAME_EXCED_RANGE: return FD_E_NAMETOOLONG;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return FD_E_NOMEM;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS: return FD_E_EXIST;
    case ERROR_NOT_SUPPORTED:
    case ERROR_INVALID_FUNCTION:
    case ERROR_NOT_SAME_DEVICE: return FD_E_NOTSUP;
    case ERROR_DIRECTORY: return FD_E_NOTDIR;
    case ERROR_CANT_RESOLVE_FILENAME: return FD_E_LOOP;
    case ERROR_INVALID_NAME:
    case ERROR_INVALID_PARAMETER: return FD_E_INVAL;
    case ERROR_CRC:
    case ERROR_READ_FAULT:
    case ERROR_GEN_FAILURE: return FD_E_IO;
    default: return FD_E_OTHER;
    }
}

static fd_err last_err(void) { return map_err(GetLastError()); }

static bool is_sep(char c) { return c == '\\' || c == '/'; }

/* UTF-8 path -> malloc'd UTF-16. With long_prefix, absolute drive and UNC
 * paths get \\?\ resp. \\?\UNC\ so they are not limited to MAX_PATH.
 * Forward slashes are converted (the \\?\ form disables that normalization). */
static wchar_t *widen(const char *path, bool long_prefix) {
    const wchar_t *prefix = L"";
    const char *body = path;
    if (long_prefix) {
        bool already = (is_sep(path[0]) && is_sep(path[1]) && (path[2] == '?' || path[2] == '.') &&
                        is_sep(path[3]));
        if (!already) {
            if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
                path[1] == ':' && is_sep(path[2])) {
                prefix = L"\\\\?\\";
            } else if (is_sep(path[0]) && is_sep(path[1]) && path[2] != '\0') {
                prefix = L"\\\\?\\UNC\\";
                body = path + 2;
            }
        }
    }
    size_t plen = wcslen(prefix);
    size_t blen = strlen(body);
    size_t units = fd_utf16_from_wtf8(body, blen, NULL, 0);
    wchar_t *w = (wchar_t *)malloc((plen + units + 1) * sizeof(wchar_t));
    if (!w) return NULL;
    memcpy(w, prefix, plen * sizeof(wchar_t));
    fd_utf16_from_wtf8(body, blen, (uint16_t *)(w + plen), units + 1);
    for (size_t i = plen; i < plen + units; i++)
        if (w[i] == L'/') w[i] = L'\\';
    return w;
}

static char *narrow(const wchar_t *w, size_t n) {
    size_t len = fd_wtf8_from_utf16((const uint16_t *)w, n, NULL, 0);
    char *s = (char *)malloc(len + 1);
    if (!s) return NULL;
    fd_wtf8_from_utf16((const uint16_t *)w, n, s, len + 1);
    return s;
}

static int64_t filetime_to_unix_ns(FILETIME ft) {
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime; /* 100ns since 1601 */
    return ((int64_t)t - 116444736000000000LL) * 100;
}

static fd_ftype type_from_attrs(DWORD attrs, DWORD reparse_tag) {
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        /* Only name-surrogate links are "symlinks". Other reparse points
         * (OneDrive/cloud files, dedup, WSL ...) are regular files/dirs. */
        if (reparse_tag == IO_REPARSE_TAG_SYMLINK || reparse_tag == IO_REPARSE_TAG_MOUNT_POINT)
            return FD_FT_SYMLINK;
    }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) return FD_FT_DIR;
    if (attrs & FILE_ATTRIBUTE_DEVICE) return FD_FT_OTHER;
    return FD_FT_FILE;
}

/* ------------------------------------------------------------------------- */
/* Directory listing                                                         */
/* ------------------------------------------------------------------------- */

struct fd_dir {
    HANDLE h;
    WIN32_FIND_DATAW fd;
    bool pending; /* fd holds an entry not yet returned */
    char name[4 * MAX_PATH];
};

fd_err fd_dir_open(const char *path, fd_dir **out) {
    *out = NULL;
    size_t plen = strlen(path);
    char *pat = (char *)malloc(plen + 3);
    if (!pat) return FD_E_NOMEM;
    memcpy(pat, path, plen);
    size_t p = plen;
    if (p == 0 || !is_sep(pat[p - 1])) pat[p++] = '\\';
    pat[p++] = '*';
    pat[p] = '\0';
    wchar_t *w = widen(pat, true);
    free(pat);
    if (!w) return FD_E_NOMEM;

    fd_dir *d = (fd_dir *)calloc(1, sizeof *d);
    if (!d) {
        free(w);
        return FD_E_NOMEM;
    }
    d->h = FindFirstFileExW(w, FindExInfoBasic, &d->fd, FindExSearchNameMatch, NULL,
                            FIND_FIRST_EX_LARGE_FETCH);
    DWORD e = GetLastError();
    free(w);
    if (d->h == INVALID_HANDLE_VALUE) {
        if (e == ERROR_FILE_NOT_FOUND) { /* empty volume root: no entries at all */
            d->pending = false;
            *out = d;
            return FD_OK;
        }
        free(d);
        return map_err(e);
    }
    d->pending = true;
    *out = d;
    return FD_OK;
}

static void fill_from_find(const WIN32_FIND_DATAW *fd, fd_stat *st) {
    memset(st, 0, sizeof *st);
    DWORD tag = (fd->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? fd->dwReserved0 : 0;
    st->type = type_from_attrs(fd->dwFileAttributes, tag);
    st->attrs = (fd->dwFileAttributes & CLOUD_ATTRS) ? FD_ATTR_CLOUD : 0;
    st->size = st->type == FD_FT_FILE
                   ? ((uint64_t)fd->nFileSizeHigh << 32) | fd->nFileSizeLow
                   : 0;
    st->mtime_ns = filetime_to_unix_ns(fd->ftLastWriteTime);
    st->has_identity = false;
}

fd_err fd_dir_next(fd_dir *d, fd_dirent *ent, bool *end) {
    *end = false;
    for (;;) {
        if (!d->pending) {
            if (d->h == INVALID_HANDLE_VALUE || !FindNextFileW(d->h, &d->fd)) {
                DWORD e = d->h == INVALID_HANDLE_VALUE ? ERROR_NO_MORE_FILES : GetLastError();
                if (e == ERROR_NO_MORE_FILES) {
                    *end = true;
                    return FD_OK;
                }
                return map_err(e);
            }
        }
        d->pending = false;
        const wchar_t *n = d->fd.cFileName;
        if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0))) continue;
        size_t len = fd_wtf8_from_utf16((const uint16_t *)n, wcslen(n), d->name, sizeof d->name);
        if (len >= sizeof d->name) return FD_E_NAMETOOLONG; /* cannot happen: 255 units max */
        ent->name = d->name;
        ent->name_len = len;
        ent->st_err = FD_OK;
        fill_from_find(&d->fd, &ent->st);
        return FD_OK;
    }
}

void fd_dir_close(fd_dir *d) {
    if (!d) return;
    if (d->h != INVALID_HANDLE_VALUE) FindClose(d->h);
    free(d);
}

/* ------------------------------------------------------------------------- */
/* Metadata                                                                  */
/* ------------------------------------------------------------------------- */

static fd_err stat_handle(HANDLE h, bool follow, fd_stat *out) {
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h, &bi)) return last_err();
    memset(out, 0, sizeof *out);

    DWORD tag = 0;
    if (!follow && (bi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        FILE_ATTRIBUTE_TAG_INFO ti;
        if (GetFileInformationByHandleEx(h, FileAttributeTagInfo, &ti, sizeof ti))
            tag = ti.ReparseTag;
    }
    out->type = type_from_attrs(bi.dwFileAttributes, tag);
    out->attrs = (bi.dwFileAttributes & CLOUD_ATTRS) ? FD_ATTR_CLOUD : 0;
    out->size = out->type == FD_FT_FILE ? ((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow : 0;
    out->mtime_ns = filetime_to_unix_ns(bi.ftLastWriteTime);
    out->nlink = bi.nNumberOfLinks;
    out->has_identity = true;

    FILE_ID_INFO fi;
    if (GetFileInformationByHandleEx(h, FileIdInfo, &fi, sizeof fi)) {
        out->id.dev = fi.VolumeSerialNumber;
        memcpy(&out->id.id_lo, fi.FileId.Identifier, 8);
        memcpy(&out->id.id_hi, fi.FileId.Identifier + 8, 8);
    } else { /* pre-Windows 8 or FS without 128-bit ids */
        out->id.dev = bi.dwVolumeSerialNumber;
        out->id.id_lo = ((uint64_t)bi.nFileIndexHigh << 32) | bi.nFileIndexLow;
        out->id.id_hi = 0;
    }
    return FD_OK;
}

fd_err fd_stat_path(const char *path, bool follow, fd_stat *out) {
    wchar_t *w = widen(path, true);
    if (!w) return FD_E_NOMEM;
    /* FILE_READ_ATTRIBUTES never reads file data, so it does not hydrate
     * cloud placeholders that recall on data access. */
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT),
                           NULL);
    fd_err e = h == INVALID_HANDLE_VALUE ? last_err() : FD_OK;
    free(w);
    if (e != FD_OK) return e;
    e = stat_handle(h, follow, out);
    CloseHandle(h);
    return e;
}

/* ------------------------------------------------------------------------- */
/* Reading                                                                   */
/* ------------------------------------------------------------------------- */

struct fd_file {
    HANDLE h;
};

fd_err fd_file_open_read(const char *path, fd_file **out) {
    *out = NULL;
    wchar_t *w = widen(path, true);
    if (!w) return FD_E_NOMEM;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    fd_err e = h == INVALID_HANDLE_VALUE ? last_err() : FD_OK;
    free(w);
    if (e != FD_OK) return e;
    if (GetFileType(h) != FILE_TYPE_DISK) {
        CloseHandle(h);
        return FD_E_NOTREG;
    }
    fd_file *f = (fd_file *)malloc(sizeof *f);
    if (!f) {
        CloseHandle(h);
        return FD_E_NOMEM;
    }
    f->h = h;
    *out = f;
    return FD_OK;
}

fd_err fd_file_pread(fd_file *f, void *buf, size_t n, uint64_t off, size_t *got) {
    unsigned char *p = (unsigned char *)buf;
    size_t done = 0;
    while (done < n) {
        size_t want = n - done;
        DWORD chunk = want > (1u << 30) ? (1u << 30) : (DWORD)want;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.Offset = (DWORD)(off & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)(off >> 32);
        DWORD rd = 0;
        if (!ReadFile(f->h, p + done, chunk, &rd, &ov)) {
            DWORD e = GetLastError();
            if (e == ERROR_HANDLE_EOF) break;
            *got = done;
            return map_err(e);
        }
        if (rd == 0) break;
        done += rd;
        off += rd;
    }
    *got = done;
    return FD_OK;
}

void fd_file_close(fd_file *f) {
    if (!f) return;
    CloseHandle(f->h);
    free(f);
}

FILE *fd_fopen(const char *path, const char *mode) {
    wchar_t wmode[16];
    size_t i = 0;
    for (; mode[i] && i + 1 < sizeof wmode / sizeof wmode[0]; i++) wmode[i] = (wchar_t)mode[i];
    wmode[i] = 0;
    wchar_t *w = widen(path, true);
    if (!w) return NULL;
    FILE *f = _wfopen(w, wmode);
    free(w);
    return f;
}

/* ------------------------------------------------------------------------- */
/* Paths                                                                     */
/* ------------------------------------------------------------------------- */

static void strip_trailing_seps(char *s) {
    size_t len = strlen(s);
    while (len > 1 && is_sep(s[len - 1])) {
        if (len == 3 && s[1] == ':') break; /* keep "C:\" */
        if (len == 7 && strncmp(s, "\\\\?\\", 4) == 0 && s[5] == ':') break; /* "\\?\C:\" */
        s[--len] = '\0';
    }
}

fd_err fd_path_normalize(const char *in, char **out) {
    *out = NULL;
    if (!in || !*in) return FD_E_INVAL;
    if (is_sep(in[0]) && is_sep(in[1]) && in[2] == '?' && is_sep(in[3])) {
        char *s = _strdup(in);
        if (!s) return FD_E_NOMEM;
        strip_trailing_seps(s);
        *out = s;
        return FD_OK;
    }
    wchar_t *w = widen(in, false);
    if (!w) return FD_E_NOMEM;
    DWORD need = GetFullPathNameW(w, 0, NULL, NULL);
    if (need == 0) {
        fd_err e = last_err();
        free(w);
        return e;
    }
    wchar_t *full = (wchar_t *)malloc(need * sizeof(wchar_t));
    if (!full) {
        free(w);
        return FD_E_NOMEM;
    }
    DWORD got = GetFullPathNameW(w, need, full, NULL);
    free(w);
    if (got == 0 || got >= need) {
        free(full);
        return got == 0 ? last_err() : FD_E_OTHER;
    }
    char *s = narrow(full, got);
    free(full);
    if (!s) return FD_E_NOMEM;
    strip_trailing_seps(s);
    *out = s;
    return FD_OK;
}

/* ------------------------------------------------------------------------- */
/* Mutation                                                                  */
/* ------------------------------------------------------------------------- */

#define WITH_WIDE(path, expr)                 \
    do {                                      \
        wchar_t *w_ = widen((path), true);    \
        if (!w_) return FD_E_NOMEM;           \
        BOOL ok_ = (expr);                    \
        fd_err e_ = ok_ ? FD_OK : last_err(); \
        free(w_);                             \
        return e_;                            \
    } while (0)

fd_err fd_mkdir(const char *path) { WITH_WIDE(path, CreateDirectoryW(w_, NULL)); }

fd_err fd_rmdir(const char *path) { WITH_WIDE(path, RemoveDirectoryW(w_)); }

fd_err fd_remove_file(const char *path) {
    wchar_t *w = widen(path, true);
    if (!w) return FD_E_NOMEM;
    fd_err e = FD_OK;
    if (!DeleteFileW(w)) {
        DWORD err = GetLastError();
        DWORD attrs = GetFileAttributesW(w);
        /* A directory symlink/junction is removed with RemoveDirectoryW. */
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            e = RemoveDirectoryW(w) ? FD_OK : last_err();
        } else {
            e = map_err(err);
        }
    }
    free(w);
    return e;
}

fd_err fd_hardlink_create(const char *existing, const char *new_path) {
    wchar_t *we = widen(existing, true);
    wchar_t *wn = widen(new_path, true);
    fd_err e = FD_E_NOMEM;
    if (we && wn) e = CreateHardLinkW(wn, we, NULL) ? FD_OK : last_err();
    free(we);
    free(wn);
    return e;
}

fd_err fd_rename_replace(const char *src, const char *dst) {
    wchar_t *ws = widen(src, true);
    wchar_t *wd = widen(dst, true);
    fd_err e = FD_E_NOMEM;
    /* No MOVEFILE_COPY_ALLOWED: a cross-volume move must fail, not copy. */
    if (ws && wd) e = MoveFileExW(ws, wd, MOVEFILE_REPLACE_EXISTING) ? FD_OK : last_err();
    free(ws);
    free(wd);
    return e;
}

fd_err fd_symlink_create(const char *target, const char *link_path, bool target_is_dir) {
    wchar_t *wt = widen(target, false); /* stored verbatim inside the link */
    wchar_t *wl = widen(link_path, true);
    fd_err e = FD_E_NOMEM;
    if (wt && wl) {
        DWORD flags = target_is_dir ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
        /* Developer Mode allows unprivileged symlinks; older systems reject the flag. */
        if (CreateSymbolicLinkW(wl, wt, flags | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
            e = FD_OK;
        } else if (GetLastError() == ERROR_INVALID_PARAMETER && CreateSymbolicLinkW(wl, wt, flags)) {
            e = FD_OK;
        } else {
            DWORD err = GetLastError();
            e = err == ERROR_PRIVILEGE_NOT_HELD ? FD_E_NOTSUP : map_err(err);
        }
    }
    free(wt);
    free(wl);
    return e;
}

/* ------------------------------------------------------------------------- */
/* Process / system                                                          */
/* ------------------------------------------------------------------------- */

fd_err fd_temp_dir(char **out) {
    wchar_t buf[MAX_PATH + 2];
    DWORD n = GetTempPathW(MAX_PATH + 2, buf);
    if (n == 0 || n > MAX_PATH + 1) return n == 0 ? last_err() : FD_E_NAMETOOLONG;
    char *s = narrow(buf, n);
    if (!s) return FD_E_NOMEM;
    strip_trailing_seps(s);
    *out = s;
    return FD_OK;
}

unsigned fd_cpu_count(void) {
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (unsigned)n : 1u;
}

unsigned long fd_process_id(void) { return (unsigned long)GetCurrentProcessId(); }

void fd_console_init(void) { SetConsoleOutputCP(CP_UTF8); }

fd_err fd_utf8_argv(int argc, char **argv, int *out_argc, char ***out_argv) {
    (void)argc;
    (void)argv;
    int n = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!wargv) return last_err();
    char **v = (char **)calloc((size_t)n + 1, sizeof *v);
    if (!v) {
        LocalFree(wargv);
        return FD_E_NOMEM;
    }
    for (int i = 0; i < n; i++) {
        v[i] = narrow(wargv[i], wcslen(wargv[i]));
        if (!v[i]) {
            for (int j = 0; j < i; j++) free(v[j]);
            free(v);
            LocalFree(wargv);
            return FD_E_NOMEM;
        }
    }
    LocalFree(wargv);
    *out_argc = n;
    *out_argv = v;
    return FD_OK;
}

/* ------------------------------------------------------------------------- */
/* Threads                                                                   */
/* ------------------------------------------------------------------------- */

struct fd_thread {
    HANDLE h;
    fd_thread_fn fn;
    void *arg;
};

struct fd_mutex {
    SRWLOCK lock;
};

struct fd_cond {
    CONDITION_VARIABLE cv;
};

static DWORD WINAPI thread_trampoline(LPVOID p) {
    fd_thread *t = (fd_thread *)p;
    t->fn(t->arg);
    return 0;
}

fd_err fd_thread_create(fd_thread **out, fd_thread_fn fn, void *arg) {
    *out = NULL;
    fd_thread *t = (fd_thread *)malloc(sizeof *t);
    if (!t) return FD_E_NOMEM;
    t->fn = fn;
    t->arg = arg;
    t->h = CreateThread(NULL, 0, thread_trampoline, t, 0, NULL);
    if (!t->h) {
        fd_err e = last_err();
        free(t);
        return e;
    }
    *out = t;
    return FD_OK;
}

void fd_thread_join(fd_thread *t) {
    if (!t) return;
    if (WaitForSingleObject(t->h, INFINITE) != WAIT_OBJECT_0) abort();
    CloseHandle(t->h);
    free(t);
}

fd_err fd_mutex_create(fd_mutex **out) {
    fd_mutex *m = (fd_mutex *)malloc(sizeof *m);
    if (!m) return FD_E_NOMEM;
    InitializeSRWLock(&m->lock);
    *out = m;
    return FD_OK;
}

void fd_mutex_destroy(fd_mutex *m) { free(m); } /* SRW locks need no cleanup */
void fd_mutex_lock(fd_mutex *m) { AcquireSRWLockExclusive(&m->lock); }
void fd_mutex_unlock(fd_mutex *m) { ReleaseSRWLockExclusive(&m->lock); }

fd_err fd_cond_create(fd_cond **out) {
    fd_cond *c = (fd_cond *)malloc(sizeof *c);
    if (!c) return FD_E_NOMEM;
    InitializeConditionVariable(&c->cv);
    *out = c;
    return FD_OK;
}

void fd_cond_destroy(fd_cond *c) { free(c); }

void fd_cond_wait(fd_cond *c, fd_mutex *m) {
    if (!SleepConditionVariableSRW(&c->cv, &m->lock, INFINITE, 0)) abort();
}

void fd_cond_signal(fd_cond *c) { WakeConditionVariable(&c->cv); }
void fd_cond_broadcast(fd_cond *c) { WakeAllConditionVariable(&c->cv); }
