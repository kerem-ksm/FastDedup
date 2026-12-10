#include "fastdedup/cli.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fastdedup/pipeline.h"
#include "fastdedup/platform.h"
#include "fastdedup/version.h"
#include "fastdedup/walker.h"

void fd_cli_usage(FILE *out) {
    fputs(
        "Usage: fastdedup [OPTIONS] <path>...\n"
        "Find byte-identical duplicate files with minimal disk I/O.\n"
        "Without --delete or --hardlink nothing on disk is modified.\n"
        "\n"
        "Options:\n"
        "  -j, --threads N        worker threads, 1-256 (default: min(CPU cores, 8))\n"
        "  -f, --format FMT       report format: text (default), json, csv\n"
        "  -o, --output FILE      write the report to FILE instead of stdout\n"
        "      --min-size SIZE    ignore files smaller than SIZE (default 1)\n"
        "      --max-size SIZE    ignore files larger than SIZE\n"
        "                         SIZE accepts K, M, G, T suffixes (powers of 1024)\n"
        "      --include-empty    report all 0-byte files as one group\n"
        "      --follow-symlinks  follow symlinks and junctions (loop-protected)\n"
        "      --include-cloud    also read cloud placeholders (triggers downloads!)\n"
        "\n"
        "Actions (at least one copy of every group is always kept):\n"
        "      --delete           permanently delete duplicates (asks per group)\n"
        "      --hardlink         replace duplicates by hardlinks to the kept copy\n"
        "      --keep POLICY      which copy to keep: oldest, newest or shortest (path)\n"
        "      --yes              apply --keep without asking (requires --keep)\n"
        "      --dry-run          show what an action would do; change nothing\n"
        "\n"
        "  -q, --quiet            do not print warnings to stderr\n"
        "  -v, --verbose          print extra diagnostics to stderr\n"
        "  -h, --help             show this help\n"
        "  -V, --version          show version\n"
        "\n"
        "Exit status: 0 no duplicates, 1 duplicates found,\n"
        "             2 some paths could not be read or an action was skipped/failed,\n"
        "             3 usage or fatal error.\n",
        out);
}

int fd_parse_size(const char *s, uint64_t *out) {
    if (!s || !isdigit((unsigned char)*s)) return -1;
    uint64_t v = 0;
    while (isdigit((unsigned char)*s)) {
        unsigned d = (unsigned)(*s - '0');
        if (v > (UINT64_MAX - d) / 10) return -1;
        v = v * 10 + d;
        s++;
    }
    unsigned shift = 0;
    switch (toupper((unsigned char)*s)) {
    case '\0': break;
    case 'K': shift = 10; s++; break;
    case 'M': shift = 20; s++; break;
    case 'G': shift = 30; s++; break;
    case 'T': shift = 40; s++; break;
    case 'B': break;
    default: return -1;
    }
    if (shift && toupper((unsigned char)*s) == 'I') s++;
    if (toupper((unsigned char)*s) == 'B') s++;
    if (*s != '\0') return -1;
    if (shift && v > (UINT64_MAX >> shift)) return -1;
    *out = v << shift;
    return 0;
}

static int parse_uint(const char *s, unsigned *out) {
    uint64_t v;
    if (fd_parse_size(s, &v) != 0 || strpbrk(s, "kKmMgGtTbB")) return -1;
    if (v > UINT32_MAX) return -1;
    *out = (unsigned)v;
    return 0;
}

enum opt_id {
    OPT_THREADS, OPT_FORMAT, OPT_OUTPUT, OPT_MIN_SIZE, OPT_MAX_SIZE, OPT_INCLUDE_EMPTY,
    OPT_FOLLOW, OPT_CLOUD, OPT_QUIET, OPT_VERBOSE, OPT_HELP, OPT_VERSION, OPT_DRY_RUN, OPT_DELETE,
    OPT_HARDLINK, OPT_KEEP, OPT_YES
};

typedef struct {
    const char *long_name;
    char short_name;
    bool has_arg;
    enum opt_id id;
} opt_def;

static const opt_def OPTS[] = {
    {"threads", 'j', true, OPT_THREADS},
    {"format", 'f', true, OPT_FORMAT},
    {"output", 'o', true, OPT_OUTPUT},
    {"min-size", 0, true, OPT_MIN_SIZE},
    {"max-size", 0, true, OPT_MAX_SIZE},
    {"include-empty", 0, false, OPT_INCLUDE_EMPTY},
    {"follow-symlinks", 0, false, OPT_FOLLOW},
    {"include-cloud", 0, false, OPT_CLOUD},
    {"quiet", 'q', false, OPT_QUIET},
    {"verbose", 'v', false, OPT_VERBOSE},
    {"help", 'h', false, OPT_HELP},
    {"version", 'V', false, OPT_VERSION},
    {"delete", 0, false, OPT_DELETE},
    {"hardlink", 0, false, OPT_HARDLINK},
    {"keep", 0, true, OPT_KEEP},
    {"yes", 0, false, OPT_YES},
    {"dry-run", 0, false, OPT_DRY_RUN},
};
#define N_OPTS (sizeof OPTS / sizeof OPTS[0])

static int apply(fd_cli *cli, const opt_def *o, const char *name, const char *arg, char *err,
                 size_t cap, bool *threads_given) {
    switch (o->id) {
    case OPT_THREADS:
        if (parse_uint(arg, &cli->threads) != 0 || cli->threads < 1 || cli->threads > FD_MAX_THREADS) {
            snprintf(err, cap, "invalid thread count '%s' (expected 1-%u)", arg, FD_MAX_THREADS);
            return -1;
        }
        *threads_given = true;
        return 0;
    case OPT_FORMAT:
        if (strcmp(arg, "text") == 0) cli->format = FD_FMT_TEXT;
        else if (strcmp(arg, "json") == 0) cli->format = FD_FMT_JSON;
        else if (strcmp(arg, "csv") == 0) cli->format = FD_FMT_CSV;
        else {
            snprintf(err, cap, "unknown format '%s' (expected text, json or csv)", arg);
            return -1;
        }
        return 0;
    case OPT_OUTPUT: cli->output = arg; return 0;
    case OPT_MIN_SIZE:
    case OPT_MAX_SIZE: {
        uint64_t v;
        if (fd_parse_size(arg, &v) != 0) {
            snprintf(err, cap, "invalid size '%s' for --%s", arg, name);
            return -1;
        }
        if (o->id == OPT_MIN_SIZE) cli->min_size = v;
        else cli->max_size = v;
        return 0;
    }
    case OPT_INCLUDE_EMPTY: cli->include_empty = true; return 0;
    case OPT_FOLLOW: cli->follow_symlinks = true; return 0;
    case OPT_CLOUD: cli->include_cloud = true; return 0;
    case OPT_QUIET: cli->quiet = true; return 0;
    case OPT_VERBOSE: cli->verbose = true; return 0;
    case OPT_HELP: cli->help = true; return 0;
    case OPT_VERSION: cli->version = true; return 0;
    case OPT_DRY_RUN: cli->dry_run = true; return 0;
    case OPT_DELETE:
    case OPT_HARDLINK: {
        fd_action a = o->id == OPT_DELETE ? FD_ACTION_DELETE : FD_ACTION_HARDLINK;
        if (cli->action != FD_ACTION_NONE && cli->action != a) {
            snprintf(err, cap, "--delete and --hardlink cannot be combined");
            return -1;
        }
        cli->action = a;
        return 0;
    }
    case OPT_KEEP:
        if (strcmp(arg, "oldest") == 0) cli->keep = FD_KEEP_OLDEST;
        else if (strcmp(arg, "newest") == 0) cli->keep = FD_KEEP_NEWEST;
        else if (strcmp(arg, "shortest") == 0) cli->keep = FD_KEEP_SHORTEST;
        else {
            snprintf(err, cap, "unknown --keep policy '%s' (expected oldest, newest or shortest)", arg);
            return -1;
        }
        return 0;
    case OPT_YES: cli->yes = true; return 0;
    }
    return -1;
}

int fd_cli_parse(int argc, char **argv, fd_cli *cli, char *err, size_t cap) {
    memset(cli, 0, sizeof *cli);
    cli->min_size = 1;
    cli->format = FD_FMT_TEXT;
    err[0] = '\0';
    cli->roots = (const char **)calloc((size_t)(argc > 0 ? argc : 1), sizeof *cli->roots);
    if (!cli->roots) {
        snprintf(err, cap, "out of memory");
        return -1;
    }
    bool threads_given = false, only_paths = false;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (only_paths || a[0] != '-' || a[1] == '\0') {
            cli->roots[cli->nroots++] = a;
            continue;
        }
        if (strcmp(a, "--") == 0) {
            only_paths = true;
            continue;
        }
        if (a[1] == '-') { /* --name or --name=value */
            const char *name = a + 2;
            const char *eq = strchr(name, '=');
            size_t nl = eq ? (size_t)(eq - name) : strlen(name);
            const opt_def *o = NULL;
            for (size_t k = 0; k < N_OPTS; k++)
                if (strlen(OPTS[k].long_name) == nl && strncmp(OPTS[k].long_name, name, nl) == 0)
                    o = &OPTS[k];
            if (!o) {
                snprintf(err, cap, "unknown option '%.*s'", (int)(nl + 2), a);
                return -1;
            }
            const char *arg = NULL;
            if (o->has_arg) {
                if (eq) arg = eq + 1;
                else if (i + 1 < argc) arg = argv[++i];
                else {
                    snprintf(err, cap, "option '--%s' requires a value", o->long_name);
                    return -1;
                }
            } else if (eq) {
                snprintf(err, cap, "option '--%s' does not take a value", o->long_name);
                return -1;
            }
            if (apply(cli, o, o->long_name, arg, err, cap, &threads_given) != 0) return -1;
            continue;
        }
        /* short options; may be clustered (-qv) and take attached values (-j4) */
        for (const char *p = a + 1; *p; p++) {
            const opt_def *o = NULL;
            for (size_t k = 0; k < N_OPTS; k++)
                if (OPTS[k].short_name == *p) o = &OPTS[k];
            if (!o) {
                snprintf(err, cap, "unknown option '-%c'", *p);
                return -1;
            }
            const char *arg = NULL;
            if (o->has_arg) {
                if (p[1]) arg = p + 1;
                else if (i + 1 < argc) arg = argv[++i];
                else {
                    snprintf(err, cap, "option '-%c' requires a value", *p);
                    return -1;
                }
            }
            if (apply(cli, o, o->long_name, arg, err, cap, &threads_given) != 0) return -1;
            if (o->has_arg) break;
        }
    }

    if (cli->help || cli->version) return 0;
    if (cli->nroots == 0) {
        snprintf(err, cap, "no paths given");
        return -1;
    }
    if (cli->include_empty) cli->min_size = 0;
    if ((cli->keep != FD_KEEP_NONE || cli->yes) && cli->action == FD_ACTION_NONE) {
        snprintf(err, cap, "--keep and --yes need an action (--delete or --hardlink)");
        return -1;
    }
    if (cli->yes && cli->keep == FD_KEEP_NONE) {
        snprintf(err, cap, "--yes requires --keep to say which copy to keep");
        return -1;
    }
    if (cli->max_size && cli->max_size < cli->min_size) {
        snprintf(err, cap, "--max-size is smaller than --min-size");
        return -1;
    }
    if (!threads_given) {
        unsigned n = fd_cpu_count();
        cli->threads = n < FD_DEFAULT_THREAD_CAP ? n : FD_DEFAULT_THREAD_CAP;
    }
    return 0;
}

void fd_cli_free(fd_cli *cli) {
    free((void *)cli->roots);
    cli->roots = NULL;
    cli->nroots = 0;
}

/* ------------------------------------------------------------------------- */
/* Application                                                               */
/* ------------------------------------------------------------------------- */

static void warn_cb(void *ctx, const char *path, const char *op, fd_err err) {
    (void)ctx;
    fprintf(stderr, "fastdedup: warning: %s '%s': %s\n", op, path, fd_err_str(err));
}

static double now_seconds(void) {
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int fd_app_main(int argc, char **argv) {
    fd_cli cli;
    char err[512];
    if (fd_cli_parse(argc, argv, &cli, err, sizeof err) != 0) {
        fprintf(stderr, "fastdedup: %s\nTry 'fastdedup --help' for more information.\n", err);
        fd_cli_free(&cli);
        return FD_EXIT_USAGE;
    }
    if (cli.help || cli.version) {
        if (cli.help) fd_cli_usage(stdout);
        else printf("fastdedup %s\n", FASTDEDUP_VERSION);
        fd_cli_free(&cli);
        return FD_EXIT_NO_DUPS;
    }

    /* Open the output first: fail before a possibly long scan. */
    FILE *out = stdout;
    if (cli.output) {
        out = fd_fopen(cli.output, "wb");
        if (!out) {
            fprintf(stderr, "fastdedup: cannot open output file '%s'\n", cli.output);
            fd_cli_free(&cli);
            return FD_EXIT_USAGE;
        }
    }
    if (cli.verbose)
        fprintf(stderr, "fastdedup: %zu root(s), %u hashing thread(s)\n", cli.nroots, cli.threads);

    fd_scan_opts so;
    memset(&so, 0, sizeof so);
    so.follow_symlinks = cli.follow_symlinks;
    so.include_cloud = cli.include_cloud;
    so.min_size = cli.min_size;
    so.max_size = cli.max_size;
    so.on_error = cli.quiet ? NULL : warn_cb;

    double t0 = now_seconds();
    int rc = FD_EXIT_USAGE;
    fd_scan scan;
    fd_result res;
    memset(&res, 0, sizeof res);
    fd_err e = fd_scan_init(&scan, &so);
    if (e == FD_OK) e = fd_scan_run(&scan, cli.roots, cli.nroots);
    if (e == FD_OK) e = fd_pipeline_run(&scan, cli.threads, &res);

    if (e != FD_OK) {
        fprintf(stderr, "fastdedup: fatal: %s\n", fd_err_str(e));
    } else {
        fd_report_meta meta = {cli.roots, cli.nroots};
        if (!cli.quiet)
            fprintf(stderr, "fastdedup: finished in %.2f s (%u thread(s))\n", now_seconds() - t0,
                    cli.threads);
        if (fd_report_write(out, cli.format, &scan, &res, &meta) != 0) {
            fprintf(stderr, "fastdedup: error writing the report\n");
        } else if (scan.n_errors) {
            rc = FD_EXIT_PARTIAL;
        } else {
            rc = res.n_groups ? FD_EXIT_DUPS : FD_EXIT_NO_DUPS;
        }
        if (rc != FD_EXIT_USAGE && cli.action != FD_ACTION_NONE && res.n_groups) {
            if (out != stdout) fflush(out); /* the report is complete before acting */
            fd_action_opts ao = {cli.action, cli.keep, cli.yes, cli.dry_run, stdin, stderr};
            fd_action_stats as;
            if (fd_actions_run(&res, &ao, &as) != FD_OK) {
                fprintf(stderr, "fastdedup: fatal: out of memory during actions\n");
                rc = FD_EXIT_USAGE;
            } else if (as.failed || as.skipped_changed || as.skipped_xdev) {
                rc = FD_EXIT_PARTIAL;
            }
        }
    }

    fd_result_free(&res);
    fd_scan_free(&scan);
    if (out != stdout && fclose(out) != 0) {
        fprintf(stderr, "fastdedup: error closing '%s'\n", cli.output);
        rc = FD_EXIT_USAGE;
    }
    fd_cli_free(&cli);
    return rc;
}
