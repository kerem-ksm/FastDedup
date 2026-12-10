/* CLI parsing, report formatting and end-to-end runs of fd_app_main(). */
#include "fastdedup/cli.h"
#include "fastdedup/report.h"
#include "fixture.h"
#include "test_util.h"

/* ---- helpers ------------------------------------------------------------ */

static char *slurp(const char *path) {
    FILE *f = fd_fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, len = 0;
    char *s = (char *)malloc(cap);
    size_t n;
    while (s && (n = fread(s + len, 1, cap - len - 1, f)) > 0) {
        len += n;
        if (cap - len < 2) {
            char *t = (char *)realloc(s, cap *= 2);
            if (!t) {
                free(s);
                s = NULL;
            } else {
                s = t;
            }
        }
    }
    fclose(f);
    if (s) s[len] = '\0';
    return s;
}

/* Writes the output of fn(FILE*, arg) to a temp file and returns it. */
static char *capture_json_string(const char *in) {
    char *dir = fdt_mktemp("cli_cap");
    if (!dir) return NULL;
    char *p = fdt_join(dir, "out.txt");
    FILE *f = fd_fopen(p, "wb");
    char *s = NULL;
    if (f) {
        fd_json_write_string(f, in);
        fclose(f);
        s = slurp(p);
    }
    free(p);
    fdt_rmtree(dir);
    free(dir);
    return s;
}

static char *capture_csv_field(const char *in) {
    char *dir = fdt_mktemp("cli_cap");
    if (!dir) return NULL;
    char *p = fdt_join(dir, "out.txt");
    FILE *f = fd_fopen(p, "wb");
    char *s = NULL;
    if (f) {
        fd_csv_write_field(f, in);
        fclose(f);
        s = slurp(p);
    }
    free(p);
    fdt_rmtree(dir);
    free(dir);
    return s;
}

static int parse(fd_cli *cli, char *err, size_t cap, int argc, const char **argv) {
    return fd_cli_parse(argc, (char **)argv, cli, err, cap);
}

/* ---- unit tests --------------------------------------------------------- */

static void test_parse_size(void) {
    uint64_t v;
    CHECK(fd_parse_size("0", &v) == 0 && v == 0);
    CHECK(fd_parse_size("4096", &v) == 0 && v == 4096);
    CHECK(fd_parse_size("4K", &v) == 0 && v == 4096);
    CHECK(fd_parse_size("4kib", &v) == 0 && v == 4096);
    CHECK(fd_parse_size("2MB", &v) == 0 && v == 2u << 20);
    CHECK(fd_parse_size("1G", &v) == 0 && v == 1ull << 30);
    CHECK(fd_parse_size("3T", &v) == 0 && v == 3ull << 40);
    CHECK(fd_parse_size("12B", &v) == 0 && v == 12);
    CHECK(fd_parse_size("", &v) != 0);
    CHECK(fd_parse_size("-1", &v) != 0);
    CHECK(fd_parse_size("1.5M", &v) != 0);
    CHECK(fd_parse_size("10X", &v) != 0);
    CHECK(fd_parse_size("99999999999999999999", &v) != 0);   /* > 2^64 */
    CHECK(fd_parse_size("16777216T", &v) != 0);              /* 2^24 * 2^40 overflows */
}

static void test_cli_parse(void) {
    fd_cli c;
    char err[256];
    const char *a1[] = {"fd", "-j", "4", "--format=json", "-o", "r.json", "--min-size", "1K",
                        "--follow-symlinks", "-qv", "dirA", "dirB"};
    CHECK(parse(&c, err, sizeof err, 12, a1) == 0);
    CHECK_EQ_U64(c.threads, 4);
    CHECK(c.format == FD_FMT_JSON);
    CHECK_STR(c.output, "r.json");
    CHECK_EQ_U64(c.min_size, 1024);
    CHECK(c.follow_symlinks && c.quiet && c.verbose);
    CHECK_EQ_U64(c.nroots, 2);
    if (c.nroots == 2) {
        CHECK_STR(c.roots[0], "dirA");
        CHECK_STR(c.roots[1], "dirB");
    }
    fd_cli_free(&c);

    const char *a2[] = {"fd", "-j8", "--", "-weird-name", "--dry-run"};
    CHECK(parse(&c, err, sizeof err, 5, a2) == 0);
    CHECK_EQ_U64(c.threads, 8);
    CHECK_EQ_U64(c.nroots, 2); /* after "--" everything is a path */
    fd_cli_free(&c);

    const char *a3[] = {"fd", "--include-empty", "--dry-run", "x"};
    CHECK(parse(&c, err, sizeof err, 4, a3) == 0);
    CHECK_EQ_U64(c.min_size, 0);
    CHECK(c.threads >= 1 && c.threads <= FD_DEFAULT_THREAD_CAP); /* default min(cores, 8) */
    CHECK(c.format == FD_FMT_TEXT);
    fd_cli_free(&c);

    const char *bad[][3] = {
        {"fd", "-j", "0"},          {"fd", "-j", "257"},      {"fd", "-j", "4K"},
        {"fd", "--format", "xml"},  {"fd", "--bogus", "x"},   {"fd", "--yes", "x"},
        {"fd", "--keep", "oldest"}, {"fd", "--min-size", "x"}, {"fd", "-Z", "x"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(parse(&c, err, sizeof err, 3, bad[i]) != 0);
        CHECK(err[0] != '\0');
        fd_cli_free(&c);
    }
    const char *none[] = {"fd", "-q"};
    CHECK(parse(&c, err, sizeof err, 2, none) != 0); /* no paths */
    fd_cli_free(&c);
    const char *missing_val[] = {"fd", "x", "-o"};
    CHECK(parse(&c, err, sizeof err, 3, missing_val) != 0);
    fd_cli_free(&c);
    const char *minmax[] = {"fd", "--min-size", "10K", "--max-size", "1K", "x"};
    CHECK(parse(&c, err, sizeof err, 6, minmax) != 0);
    fd_cli_free(&c);
    const char *help[] = {"fd", "--help"};
    CHECK(parse(&c, err, sizeof err, 2, help) == 0 && c.help);
    fd_cli_free(&c);
}

static void test_format_size(void) {
    char b[32];
    fd_format_size(0, b, sizeof b);
    CHECK_STR(b, "0 B");
    fd_format_size(1023, b, sizeof b);
    CHECK_STR(b, "1023 B");
    fd_format_size(1536, b, sizeof b);
    CHECK_STR(b, "1.50 KiB");
    fd_format_size(100u << 20, b, sizeof b);
    CHECK_STR(b, "100 MiB");
    fd_format_size(UINT64_MAX, b, sizeof b);
    CHECK_STR(b, "16.0 EiB");
}

static void test_json_escaping(void) {
    char *s = capture_json_string("a\"b\\c\n\t\x01");
    CHECK_STR(s, "\"a\\\"b\\\\c\\n\\t\\u0001\"");
    free(s);
    s = capture_json_string("C:\\Users\\\xC3\xA7\xF0\x9F\x98\x80"); /* ç + emoji pass through */
    CHECK_STR(s, "\"C:\\\\Users\\\\\xC3\xA7\xF0\x9F\x98\x80\"");
    free(s);
    s = capture_json_string("x\xED\xA0\x80y"); /* WTF-8 lone surrogate */
    CHECK_STR(s, "\"x\\ud800y\"");
    free(s);
    s = capture_json_string("bad\xFFz"); /* not UTF-8 at all */
    CHECK_STR(s, "\"bad\\ufffdz\"");
    free(s);
}

static void test_csv_quoting(void) {
    char *s = capture_csv_field("plain/path.txt");
    CHECK_STR(s, "plain/path.txt");
    free(s);
    s = capture_csv_field("a,b \"q\"");
    CHECK_STR(s, "\"a,b \"\"q\"\"\"");
    free(s);
    s = capture_csv_field("line\nbreak");
    CHECK_STR(s, "\"line\nbreak\"");
    free(s);
}

/* ---- end to end --------------------------------------------------------- */

static void test_app_end_to_end(void) {
    char *root = fdt_mktemp("cli_e2e");
    REQUIRE(root != NULL);
    REQUIRE(fdt_mkdir(root, "data"));
    REQUIRE(fdt_write_pattern(root, "data/one.bin", 20000, 1, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "data/two, copy.bin", 20000, 1, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "data/other.bin", 20000, 2, FDT_NO_FLIP));
    char *data = fdt_join(root, "data");
    char *json = fdt_join(root, "r.json");
    char *csv = fdt_join(root, "r.csv");
    char *txt = fdt_join(root, "r.txt");

    const char *aj[] = {"fastdedup", "-q", "--format", "json", "-o", json, data};
    CHECK_EQ_U64(fd_app_main(7, (char **)aj), FD_EXIT_DUPS);
    char *s = slurp(json);
    REQUIRE(s != NULL);
    CHECK(strstr(s, "\"version\": 1") != NULL);
    CHECK(strstr(s, "\"groups\": 1,") != NULL);
    CHECK(strstr(s, "\"duplicate_files\": 1,") != NULL);
    CHECK(strstr(s, "\"reclaimable_bytes\": 20000,") != NULL);
    CHECK(strstr(s, "two, copy.bin\"") != NULL);
    CHECK(strstr(s, "\"errors\": []") != NULL);
    free(s);

    const char *ac[] = {"fastdedup", "-f", "csv", "-o", csv, data};
    CHECK_EQ_U64(fd_app_main(6, (char **)ac), FD_EXIT_DUPS);
    s = slurp(csv);
    REQUIRE(s != NULL);
    const char *hdr = "group_id,size,sha256,path,is_hardlink_alias\r\n";
    CHECK(strncmp(s, hdr, strlen(hdr)) == 0);
    CHECK(strstr(s, "two, copy.bin\",0\r\n") != NULL); /* quoted: contains a comma */
    int rows = 0;
    for (const char *p = s; (p = strstr(p, "\r\n")) != NULL; p += 2) rows++;
    CHECK_EQ_U64(rows, 3); /* header + 2 files */
    free(s);

    const char *at[] = {"fastdedup", "--output", txt, data};
    CHECK_EQ_U64(fd_app_main(4, (char **)at), FD_EXIT_DUPS);
    s = slurp(txt);
    REQUIRE(s != NULL);
    CHECK(strstr(s, "[1] 2 files x 19.5 KiB") != NULL);
    CHECK(strstr(s, "Summary") != NULL);
    free(s);

    /* exit codes: no duplicates, missing path (partial), usage errors */
    char *other = fdt_join(data, "other.bin");
    const char *an[] = {"fastdedup", "-o", txt, other};
    CHECK_EQ_U64(fd_app_main(4, (char **)an), FD_EXIT_NO_DUPS);
    char *missing = fdt_join(root, "missing");
    const char *am[] = {"fastdedup", "-q", "-o", txt, missing, data};
    CHECK_EQ_U64(fd_app_main(6, (char **)am), FD_EXIT_PARTIAL);
    const char *au[] = {"fastdedup", "--delete", "--yes", data}; /* --yes needs --keep */
    CHECK_EQ_U64(fd_app_main(4, (char **)au), FD_EXIT_USAGE);
    const char *ab[] = {"fastdedup"};
    CHECK_EQ_U64(fd_app_main(1, (char **)ab), FD_EXIT_USAGE);

    free(other);
    free(missing);
    free(data);
    free(json);
    free(csv);
    free(txt);
    fdt_rmtree(root);
    free(root);
}

int main(void) {
    RUN_TEST(test_parse_size);
    RUN_TEST(test_cli_parse);
    RUN_TEST(test_format_size);
    RUN_TEST(test_json_escaping);
    RUN_TEST(test_csv_quoting);
    RUN_TEST(test_app_end_to_end);
    return TEST_SUMMARY();
}
