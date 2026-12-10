#include "fastdedup/report.h"

#include <inttypes.h>
#include <string.h>

#include "fastdedup/utf.h"
#include "fastdedup/version.h"

#define MAX_TEXT_ERRORS 20

void fd_format_size(uint64_t bytes, char *buf, size_t cap) {
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    if (bytes < 1024) {
        snprintf(buf, cap, "%" PRIu64 " B", bytes);
        return;
    }
    double v = (double)bytes;
    int u = 0;
    while (v >= 1024.0 && u < 6) {
        v /= 1024.0;
        u++;
    }
    snprintf(buf, cap, v < 10.0 ? "%.2f %s" : v < 100.0 ? "%.1f %s" : "%.0f %s", v, units[u]);
}

void fd_json_write_string(FILE *out, const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    fputc('"', out);
    size_t i = 0;
    while (i < n) {
        unsigned char c = p[i];
        if (c < 0x80) {
            switch (c) {
            case '"': fputs("\\\"", out); break;
            case '\\': fputs("\\\\", out); break;
            case '\b': fputs("\\b", out); break;
            case '\f': fputs("\\f", out); break;
            case '\n': fputs("\\n", out); break;
            case '\r': fputs("\\r", out); break;
            case '\t': fputs("\\t", out); break;
            default:
                if (c < 0x20) fprintf(out, "\\u%04x", c);
                else fputc(c, out);
            }
            i++;
            continue;
        }
        uint32_t cp;
        size_t len = fd_wtf8_decode(p + i, n - i, &cp);
        if (cp >= 0xD800 && cp <= 0xDFFF) {
            fprintf(out, "\\u%04x", (unsigned)cp); /* lone surrogate from an NTFS name */
        } else if (cp == 0xFFFD && len == 1) {
            fputs("\\ufffd", out); /* byte that is not UTF-8 (POSIX names) */
        } else {
            fwrite(p + i, 1, len, out);
        }
        i += len;
    }
    fputc('"', out);
}

void fd_csv_write_field(FILE *out, const char *s) {
    if (!strpbrk(s, ",\"\r\n")) {
        fputs(s, out);
        return;
    }
    fputc('"', out);
    for (; *s; s++) {
        if (*s == '"') fputc('"', out);
        fputc(*s, out);
    }
    fputc('"', out);
}

/* ------------------------------------------------------------------------- */

static int write_json(FILE *out, const fd_scan *scan, const fd_result *res,
                      const fd_report_meta *meta) {
    const fd_scan_stats *ss = &scan->st;
    const fd_pipeline_stats *ps = &res->st;
    fprintf(out, "{\n  \"version\": 1,\n  \"tool\": \"fastdedup %s\",\n  \"roots\": [",
            FASTDEDUP_VERSION);
    for (size_t i = 0; i < meta->nroots; i++) {
        if (i) fputs(", ", out);
        fd_json_write_string(out, meta->roots[i]);
    }
    fputs("],\n  \"summary\": {\n", out);
#define JF(name, val) fprintf(out, "    \"%s\": %" PRIu64 ",\n", name, (uint64_t)(val))
    JF("files_scanned", ss->files);
    JF("dirs_scanned", ss->dirs);
    JF("bytes_scanned", ss->bytes);
    JF("empty_skipped", ss->empty_skipped);
    JF("size_filtered", ss->size_filtered);
    JF("symlinks_skipped", ss->symlinks_skipped);
    JF("broken_symlinks", ss->broken_symlinks);
    JF("cloud_skipped", ss->cloud_skipped);
    JF("special_skipped", ss->special_skipped);
    JF("dirs_revisited", ss->dirs_revisited);
    JF("stage1_candidates", ps->stage1_candidates);
    JF("hardlinks_collapsed", ps->hardlinks_collapsed);
    JF("stage2_candidates", ps->stage2_candidates);
    JF("stage2_final", ps->stage2_final);
    JF("stage3_candidates", ps->stage3_candidates);
    JF("bytes_read", ps->bytes_read);
    JF("groups", ps->groups);
    JF("duplicate_files", ps->duplicate_files);
    JF("reclaimable_bytes", ps->reclaimable_bytes);
#undef JF
    fprintf(out, "    \"errors\": %zu,\n    \"elapsed_seconds\": %.3f\n  },\n", scan->n_errors,
            meta->elapsed_s);

    fputs("  \"groups\": [", out);
    for (size_t g = 0; g < res->n_groups; g++) {
        const fd_dup_group *grp = &res->groups[g];
        char hex[FD_SHA256_HEX_LEN + 1];
        fd_sha256_hex(grp->sha256, hex);
        fprintf(out, "%s\n    {\"size\": %" PRIu64 ", \"sha256\": \"%s\", \"files\": [",
                g ? "," : "", grp->size, hex);
        for (uint32_t f = 0; f < grp->n_files; f++) {
            const fd_dup_file *df = &grp->files[f];
            fputs(f ? ",\n      {\"path\": " : "\n      {\"path\": ", out);
            fd_json_write_string(out, df->path);
            fprintf(out, ", \"mtime_ns\": %" PRId64 ", \"hardlinks\": [", df->mtime_ns);
            for (uint32_t a = 0; a < df->n_aliases; a++) {
                if (a) fputs(", ", out);
                fd_json_write_string(out, df->aliases[a]);
            }
            fputs("]}", out);
        }
        fputs("\n    ]}", out);
    }
    fputs(res->n_groups ? "\n  ],\n" : "],\n", out);

    fputs("  \"errors\": [", out);
    for (size_t i = 0; i < scan->n_errors; i++) {
        const fd_error_rec *e = &scan->errors[i];
        fputs(i ? ",\n    {\"path\": " : "\n    {\"path\": ", out);
        fd_json_write_string(out, e->path);
        fputs(", \"op\": ", out);
        fd_json_write_string(out, e->op);
        fputs(", \"error\": ", out);
        fd_json_write_string(out, fd_err_str(e->err));
        fputc('}', out);
    }
    fputs(scan->n_errors ? "\n  ]\n}\n" : "]\n}\n", out);
    return 0;
}

static int write_csv(FILE *out, const fd_result *res) {
    fputs("group_id,size,sha256,path,is_hardlink_alias\r\n", out);
    for (size_t g = 0; g < res->n_groups; g++) {
        const fd_dup_group *grp = &res->groups[g];
        char hex[FD_SHA256_HEX_LEN + 1];
        fd_sha256_hex(grp->sha256, hex);
        for (uint32_t f = 0; f < grp->n_files; f++) {
            const fd_dup_file *df = &grp->files[f];
            fprintf(out, "%zu,%" PRIu64 ",%s,", g + 1, grp->size, hex);
            fd_csv_write_field(out, df->path);
            fputs(",0\r\n", out);
            for (uint32_t a = 0; a < df->n_aliases; a++) {
                fprintf(out, "%zu,%" PRIu64 ",%s,", g + 1, grp->size, hex);
                fd_csv_write_field(out, df->aliases[a]);
                fputs(",1\r\n", out);
            }
        }
    }
    return 0;
}

static int write_text(FILE *out, const fd_scan *scan, const fd_result *res,
                      const fd_report_meta *meta) {
    char a[32], b[32];
    for (size_t g = 0; g < res->n_groups; g++) {
        const fd_dup_group *grp = &res->groups[g];
        char hex[FD_SHA256_HEX_LEN + 1];
        fd_sha256_hex(grp->sha256, hex);
        fd_format_size(grp->size, a, sizeof a);
        fd_format_size(grp->size * (grp->n_files - 1), b, sizeof b);
        fprintf(out, "[%zu] %u files x %s (reclaimable %s)  sha256 %.16s...\n", g + 1,
                grp->n_files, a, b, hex);
        for (uint32_t f = 0; f < grp->n_files; f++) {
            fprintf(out, "    %s\n", grp->files[f].path);
            for (uint32_t k = 0; k < grp->files[f].n_aliases; k++)
                fprintf(out, "      = hardlink: %s\n", grp->files[f].aliases[k]);
        }
        fputc('\n', out);
    }
    if (res->n_groups == 0) fputs("No duplicate files found.\n\n", out);

    const fd_scan_stats *ss = &scan->st;
    const fd_pipeline_stats *ps = &res->st;
    fputs("Summary\n", out);
    fd_format_size(ss->bytes, a, sizeof a);
    fprintf(out, "  Scanned        : %" PRIu64 " files in %" PRIu64 " directories (%s)\n",
            ss->files, ss->dirs, a);
    fprintf(out,
            "  Skipped        : %" PRIu64 " empty, %" PRIu64 " symlinks, %" PRIu64
            " cloud placeholders, %" PRIu64 " special, %" PRIu64 " by size filter\n",
            ss->empty_skipped, ss->symlinks_skipped + ss->broken_symlinks, ss->cloud_skipped,
            ss->special_skipped, ss->size_filtered);
    fprintf(out, "  Stage 1 (size) : %" PRIu64 " candidates, %" PRIu64 " hardlinks collapsed\n",
            ps->stage1_candidates, ps->hardlinks_collapsed);
    fprintf(out, "  Stage 2 (4+4K) : %" PRIu64 " files hashed, %" PRIu64 " settled (<= 8 KiB)\n",
            ps->stage2_candidates, ps->stage2_final);
    fprintf(out, "  Stage 3 (full) : %" PRIu64 " files hashed\n", ps->stage3_candidates);
    fd_format_size(ps->bytes_read, a, sizeof a);
    double pct = ss->bytes ? 100.0 * (double)ps->bytes_read / (double)ss->bytes : 0.0;
    fprintf(out, "  Bytes read     : %s (%.2f%% of scanned)\n", a, pct);
    fd_format_size(ps->reclaimable_bytes, b, sizeof b);
    fprintf(out, "  Duplicates     : %" PRIu64 " groups, %" PRIu64 " redundant files, %s reclaimable\n",
            ps->groups, ps->duplicate_files, b);
    fprintf(out, "  Errors         : %zu\n", scan->n_errors);
    fprintf(out, "  Time           : %.2f s\n", meta->elapsed_s);

    if (scan->n_errors) {
        fputs("\nErrors\n", out);
        for (size_t i = 0; i < scan->n_errors && i < MAX_TEXT_ERRORS; i++)
            fprintf(out, "  %s: %s (%s)\n", scan->errors[i].path, fd_err_str(scan->errors[i].err),
                    scan->errors[i].op);
        if (scan->n_errors > MAX_TEXT_ERRORS)
            fprintf(out, "  ... and %zu more (use --format json for the full list)\n",
                    scan->n_errors - MAX_TEXT_ERRORS);
    }
    return 0;
}

int fd_report_write(FILE *out, fd_format fmt, const fd_scan *scan, const fd_result *res,
                    const fd_report_meta *meta) {
    switch (fmt) {
    case FD_FMT_JSON: write_json(out, scan, res, meta); break;
    case FD_FMT_CSV: write_csv(out, res); break;
    default: write_text(out, scan, res, meta); break;
    }
    if (fflush(out) != 0 || ferror(out)) return -1;
    return 0;
}
