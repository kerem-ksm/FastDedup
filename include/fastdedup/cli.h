/* cli.h - command line parsing and the application entry point.
 * See docs/ARCHITECTURE.md section 10. */
#ifndef FASTDEDUP_CLI_H
#define FASTDEDUP_CLI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "fastdedup/actions.h"
#include "fastdedup/report.h"

/* Exit codes (ARCHITECTURE.md §6.4) */
#define FD_EXIT_NO_DUPS 0
#define FD_EXIT_DUPS 1
#define FD_EXIT_PARTIAL 2 /* some paths could not be read, or an action was skipped/failed */
#define FD_EXIT_USAGE 3   /* usage or fatal error */

#define FD_MAX_THREADS 256u
#define FD_DEFAULT_THREAD_CAP 8u

typedef struct fd_cli {
    const char **roots; /* malloc'd array of pointers into argv */
    size_t nroots;
    unsigned threads;   /* resolved: explicit -j or min(cpu, 8) */
    fd_format format;
    const char *output; /* NULL = stdout */
    uint64_t min_size;
    uint64_t max_size;  /* 0 = unlimited */
    bool include_empty, follow_symlinks, include_cloud;
    fd_action action;   /* --delete / --hardlink */
    fd_keep keep;       /* --keep */
    bool yes, dry_run;  /* --yes, --dry-run */
    bool quiet, verbose, help, version;
} fd_cli;

/* Returns 0 on success; on error writes a message to err and returns -1.
 * fd_cli_free() must be called in both cases. */
int fd_cli_parse(int argc, char **argv, fd_cli *cli, char *err, size_t err_cap);
void fd_cli_free(fd_cli *cli);
void fd_cli_usage(FILE *out);

/* "4096", "4K", "1.5M" is rejected; suffixes K M G T (binary, optional
 * "B"/"iB"), case-insensitive. Returns 0 / -1. */
int fd_parse_size(const char *s, uint64_t *out);

/* The whole program; argv must be UTF-8. Returns an FD_EXIT_* code. */
int fd_app_main(int argc, char **argv);

#endif /* FASTDEDUP_CLI_H */
