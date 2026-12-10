/* Platform-independent parts of the platform layer. */
#include "fastdedup/platform.h"

const char *fd_err_str(fd_err e) {
    switch (e) {
    case FD_OK: return "success";
    case FD_E_ACCESS: return "permission denied";
    case FD_E_NOENT: return "no such file or directory";
    case FD_E_BUSY: return "file is locked or in use";
    case FD_E_NAMETOOLONG: return "name too long";
    case FD_E_NOMEM: return "out of memory";
    case FD_E_IO: return "I/O error";
    case FD_E_LOOP: return "too many levels of symbolic links";
    case FD_E_EXIST: return "file exists";
    case FD_E_NOTSUP: return "operation not supported";
    case FD_E_NOTDIR: return "not a directory";
    case FD_E_CHANGED: return "file changed during scan";
    case FD_E_NOTREG: return "not a regular file";
    case FD_E_INVAL: return "invalid argument";
    case FD_E_OTHER: break;
    }
    return "unknown error";
}
