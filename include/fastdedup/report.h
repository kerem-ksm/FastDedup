/* report.h - human-readable text, JSON and CSV reports.
 * See docs/ARCHITECTURE.md section 7. */
#ifndef FASTDEDUP_REPORT_H
#define FASTDEDUP_REPORT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "fastdedup/pipeline.h"
#include "fastdedup/walker.h"

typedef enum fd_format { FD_FMT_TEXT = 0, FD_FMT_JSON, FD_FMT_CSV } fd_format;

typedef struct fd_report_meta {
    const char *const *roots;
    size_t nroots;
} fd_report_meta;

/* Reports contain no timing or thread-dependent data: the same input gives a
 * byte-identical report for any -j. Returns 0 on success, -1 on write error. */
int fd_report_write(FILE *out, fd_format fmt, const fd_scan *scan, const fd_result *res,
                    const fd_report_meta *meta);

/* "512 B", "1.5 KiB", "3.25 GiB" ... */
void fd_format_size(uint64_t bytes, char *buf, size_t cap);

/* JSON string literal (with quotes). Valid UTF-8 passes through; WTF-8 lone
 * surrogates become \uXXXX; other invalid bytes become the JSON escape for U+FFFD. */
void fd_json_write_string(FILE *out, const char *s);

/* RFC 4180 field: quoted only when it contains , " CR or LF. */
void fd_csv_write_field(FILE *out, const char *s);

#endif /* FASTDEDUP_REPORT_H */
