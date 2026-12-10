/* Parallel hashing must not change results: -j 1 and -j N produce
 * byte-identical reports in every format, and identical statistics. */
#include "fastdedup/cli.h"
#include "fastdedup/pipeline.h"
#include "fastdedup/walker.h"
#include "fixture.h"
#include "test_util.h"

static char *slurp(const char *path, size_t *len_out) {
    FILE *f = fd_fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 1 << 16, len = 0, n;
    char *s = (char *)malloc(cap);
    while (s && (n = fread(s + len, 1, cap - len, f)) > 0) {
        len += n;
        if (len == cap) {
            char *t = (char *)realloc(s, cap *= 2);
            if (!t) free(s);
            s = t;
        }
    }
    fclose(f);
    *len_out = len;
    return s;
}

/* A tree with many groups across all stages: small (stage 2 final), large
 * (stage 3, > 1 MiB so several read buffers), same size / different
 * content, hardlinks and unique files. */
static char *build_tree(void) {
    char *root = fdt_mktemp("parallel");
    if (!root) return NULL;
    const char *dirs[] = {"a", "b", "a/deep", "c"};
    for (size_t i = 0; i < 4; i++)
        if (!fdt_mkdir(root, dirs[i])) return NULL;
    char rel[64];
    for (int g = 0; g < 48; g++) {
        size_t size = g % 4 == 0 ? (size_t)(1 << 20) + 777 * (size_t)g
                    : g % 4 == 1 ? 100 + (size_t)g
                    : g % 4 == 2 ? 20000
                                 : 8193;
        int copies = 2 + g % 3;
        for (int k = 0; k < copies; k++) {
            snprintf(rel, sizeof rel, "%s/g%02d_%d.bin", dirs[(g + k) % 4], g, k);
            if (!fdt_write_pattern(root, rel, size, (uint32_t)g, FDT_NO_FLIP)) return NULL;
        }
        /* same size, differs only in the middle: eliminated in stage 3 */
        snprintf(rel, sizeof rel, "c/near_g%02d.bin", g);
        if (!fdt_write_pattern(root, rel, size, (uint32_t)g, size / 2)) return NULL;
    }
    char *a = fdt_join(root, "a/g00_0.bin");
    char *h = fdt_join(root, "b/hardlink_g00.bin");
    fd_err e = fd_hardlink_create(a, h);
    free(a);
    free(h);
    return e == FD_OK ? root : NULL;
}

static void test_reports_identical_across_thread_counts(void) {
    char *root = build_tree();
    REQUIRE(root != NULL);
    char *missing1 = fdt_join(root, "zz_missing");
    char *missing2 = fdt_join(root, "aa_missing"); /* errors must come out sorted */
    const char *fmts[] = {"text", "json", "csv"};
    const char *threads[] = {"1", "2", "4", "8"};

    for (size_t f = 0; f < 3; f++) {
        char *ref = NULL;
        size_t ref_len = 0;
        for (size_t t = 0; t < 4; t++) {
            char name[32];
            snprintf(name, sizeof name, "out_%s_%s", fmts[f], threads[t]);
            char *out = fdt_join(root, name);
            const char *argv[] = {"fastdedup", "-q", "-j", threads[t], "-f", fmts[f], "-o", out,
                                  missing1, root, missing2};
            int rc = fd_app_main(11, (char **)argv);
            CHECK_EQ_U64(rc, FD_EXIT_PARTIAL); /* the two missing roots */
            size_t len = 0;
            char *s = slurp(out, &len);
            if (!s) {
                FDT_FAIL("cannot read %s", out);
            } else if (!ref) {
                ref = s;
                ref_len = len;
                CHECK(len > 1000);
            } else {
                if (len != ref_len || memcmp(s, ref, len) != 0)
                    FDT_FAIL("%s report with -j %s differs from -j 1", fmts[f], threads[t]);
                free(s);
            }
            /* Reports land inside the scanned tree; remove before the next run. */
            (void)fd_remove_file(out);
            free(out);
        }
        free(ref);
    }
    free(missing1);
    free(missing2);
    fdt_rmtree(root);
    free(root);
}

static void test_stats_identical(void) {
    char *root = build_tree();
    REQUIRE(root != NULL);
    fd_pipeline_stats ref;
    memset(&ref, 0, sizeof ref);
    for (unsigned j = 1; j <= 8; j *= 2) {
        fd_scan_opts o;
        memset(&o, 0, sizeof o);
        o.min_size = 1;
        fd_scan scan;
        fd_result res;
        const char *roots[1] = {root};
        REQUIRE(fd_scan_init(&scan, &o) == FD_OK);
        REQUIRE(fd_scan_run(&scan, roots, 1) == FD_OK);
        REQUIRE(fd_pipeline_run(&scan, j, &res) == FD_OK);
        CHECK_EQ_U64(res.n_groups, 48);
        CHECK_EQ_U64(res.st.hardlinks_collapsed, 1);
        if (j == 1) {
            ref = res.st;
            CHECK(ref.stage3_candidates > 0 && ref.stage2_final > 0);
        } else {
            CHECK(memcmp(&ref, &res.st, sizeof ref) == 0);
            CHECK_EQ_U64(res.st.bytes_read, ref.bytes_read);
        }
        fd_result_free(&res);
        fd_scan_free(&scan);
    }
    fdt_rmtree(root);
    free(root);
}

int main(void) {
    RUN_TEST(test_reports_identical_across_thread_counts);
    RUN_TEST(test_stats_identical);
    return TEST_SUMMARY();
}
