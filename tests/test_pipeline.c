/* End-to-end tests of walker + 3-stage pipeline on real temporary trees. */
#include "fastdedup/pipeline.h"
#include "fastdedup/walker.h"
#include "fixture.h"
#include "test_util.h"

typedef struct {
    fd_scan scan;
    fd_result res;
} run_t;

static fd_scan_opts default_opts(void) {
    fd_scan_opts o;
    memset(&o, 0, sizeof o);
    o.min_size = 1;
    return o;
}

static bool run_roots(run_t *r, const char *const *roots, size_t n, const fd_scan_opts *o) {
    if (fd_scan_init(&r->scan, o) != FD_OK) return false;
    if (fd_scan_run(&r->scan, roots, n) != FD_OK) return false;
    return fd_pipeline_run(&r->scan, 1, &r->res) == FD_OK;
}

static bool run1(run_t *r, const char *root, const fd_scan_opts *o) {
    const char *roots[1] = {root};
    return run_roots(r, roots, 1, o);
}

static void run_free(run_t *r) {
    fd_result_free(&r->res);
    fd_scan_free(&r->scan);
}

/* True if group g holds exactly the given relative names (in sorted order). */
static bool group_is(const fd_dup_group *g, const char *root, const char *const *rels, uint32_t n) {
    if (g->n_files != n) return false;
    for (uint32_t i = 0; i < n; i++) {
        char *p = fdt_join(root, rels[i]);
        bool ok = strcmp(g->files[i].path, p) == 0;
        free(p);
        if (!ok) return false;
    }
    return true;
}

/* ------------------------------------------------------------------------- */

static void test_basic_duplicates_large(void) {
    char *root = fdt_mktemp("pipe_basic");
    REQUIRE(root != NULL);
    REQUIRE(fdt_mkdir(root, "sub"));
    REQUIRE(fdt_write_pattern(root, "a.bin", 100000, 7, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "sub/a_copy.bin", 100000, 7, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "unique.bin", 12345, 8, FDT_NO_FLIP));

    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.files, 3);
    CHECK_EQ_U64(r.scan.n_errors, 0);
    CHECK_EQ_U64(r.res.n_groups, 1);
    if (r.res.n_groups == 1) {
        const fd_dup_group *g = &r.res.groups[0];
        const char *want[] = {"a.bin", "sub/a_copy.bin"};
        CHECK(group_is(g, root, want, 2));
        CHECK_EQ_U64(g->size, 100000);
    }
    CHECK_EQ_U64(r.res.st.stage1_candidates, 2);
    CHECK_EQ_U64(r.res.st.stage2_candidates, 2);
    CHECK_EQ_U64(r.res.st.stage3_candidates, 2);
    CHECK_EQ_U64(r.res.st.reclaimable_bytes, 100000);
    /* 2 x 8 KiB partial + 2 x full + 2 x 1-byte growth probe (reads 0 at EOF) */
    CHECK_EQ_U64(r.res.st.bytes_read, 2 * 8192 + 2 * 100000);
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

static void test_digest_matches_sha256_of_content(void) {
    char *root = fdt_mktemp("pipe_digest");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write(root, "x", "abc", 3));
    REQUIRE(fdt_write(root, "y", "abc", 3));
    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run1(&r, root, &o));
    REQUIRE(r.res.n_groups == 1);
    char hex[FD_SHA256_HEX_LEN + 1];
    fd_sha256_hex(r.res.groups[0].sha256, hex);
    CHECK_STR(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

static void test_unique_sizes_read_nothing(void) {
    char *root = fdt_mktemp("pipe_unique");
    REQUIRE(root != NULL);
    for (int i = 1; i <= 20; i++) {
        char name[32];
        snprintf(name, sizeof name, "f%02d", i);
        REQUIRE(fdt_write_pattern(root, name, (size_t)i * 1000, 1, FDT_NO_FLIP));
    }
    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.files, 20);
    CHECK_EQ_U64(r.res.n_groups, 0);
    CHECK_EQ_U64(r.res.st.stage1_candidates, 0);
    CHECK_EQ_U64(r.res.st.bytes_read, 0); /* stage 1 eliminated everything: zero I/O */
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

static void test_same_size_different_content(void) {
    char *root = fdt_mktemp("pipe_samesize");
    REQUIRE(root != NULL);
    const size_t N = 50000;
    REQUIRE(fdt_write_pattern(root, "base", N, 3, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "diff_first", N, 3, 0));          /* stage 2 */
    REQUIRE(fdt_write_pattern(root, "diff_last", N, 3, N - 1));       /* stage 2 */
    REQUIRE(fdt_write_pattern(root, "diff_middle", N, 3, N / 2));     /* stage 3 */
    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.res.n_groups, 0);
    CHECK_EQ_U64(r.res.st.stage1_candidates, 4);
    CHECK_EQ_U64(r.res.st.stage2_candidates, 4);
    /* first/last differ inside the 4 KiB edges -> only base + middle reach stage 3 */
    CHECK_EQ_U64(r.res.st.stage3_candidates, 2);
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

static void test_small_file_fast_path(void) {
    char *root = fdt_mktemp("pipe_small");
    REQUIRE(root != NULL);
    /* Boundary sizes: 1, 4095, 4096, 4097 (edge blocks overlap), 8192, 8193. */
    const size_t sizes[] = {1, 4095, 4096, 4097, 8192, 8193};
    for (size_t i = 0; i < 6; i++) {
        char a[32], b[32];
        snprintf(a, sizeof a, "s%zu_a", sizes[i]);
        snprintf(b, sizeof b, "s%zu_b", sizes[i]);
        REQUIRE(fdt_write_pattern(root, a, sizes[i], (uint32_t)i + 10, FDT_NO_FLIP));
        REQUIRE(fdt_write_pattern(root, b, sizes[i], (uint32_t)i + 10, FDT_NO_FLIP));
    }
    /* Same small size, differ in the middle: decided in stage 2 (whole file). */
    REQUIRE(fdt_write_pattern(root, "m_a", 6000, 99, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "m_b", 6000, 99, 3000));

    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.res.n_groups, 6);
    CHECK_EQ_U64(r.res.st.stage2_final, 10);      /* 5 groups of 2 with size <= 8192 */
    CHECK_EQ_U64(r.res.st.stage3_candidates, 2);  /* only the 8193-byte pair */
    /* sorted by size descending */
    if (r.res.n_groups == 6) {
        CHECK_EQ_U64(r.res.groups[0].size, 8193);
        CHECK_EQ_U64(r.res.groups[5].size, 1);
        uint8_t d[FD_SHA256_DIGEST_LEN];
        unsigned char *buf = (unsigned char *)malloc(8192);
        REQUIRE(buf != NULL);
        char *p = fdt_join(root, "s8192_a");
        FILE *f = fd_fopen(p, "rb");
        free(p);
        REQUIRE(f != NULL);
        size_t got = fread(buf, 1, 8192, f);
        fclose(f);
        CHECK_EQ_U64(got, 8192);
        fd_sha256(buf, 8192, d);
        CHECK(memcmp(d, r.res.groups[1].sha256, sizeof d) == 0); /* fast-path digest = full */
        free(buf);
    }
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

static void test_zero_byte_files(void) {
    char *root = fdt_mktemp("pipe_empty");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write(root, "e1", "", 0));
    REQUIRE(fdt_write(root, "e2", "", 0));
    REQUIRE(fdt_write(root, "e3", "", 0));
    REQUIRE(fdt_write(root, "data", "x", 1));

    run_t r;
    fd_scan_opts o = default_opts(); /* min_size 1: empty files excluded */
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.files, 1);
    CHECK_EQ_U64(r.scan.st.empty_skipped, 3);
    CHECK_EQ_U64(r.res.n_groups, 0);
    run_free(&r);

    o.min_size = 0; /* --include-empty */
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.empty_skipped, 0);
    CHECK_EQ_U64(r.res.n_groups, 1);
    if (r.res.n_groups == 1) {
        const char *want[] = {"e1", "e2", "e3"};
        CHECK(group_is(&r.res.groups[0], root, want, 3));
        CHECK_EQ_U64(r.res.st.reclaimable_bytes, 0);
    }
    CHECK_EQ_U64(r.res.st.bytes_read, 0); /* empty files are never opened */
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

static void test_hardlinks_are_not_duplicates(void) {
    char *root = fdt_mktemp("pipe_hardlink");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write_pattern(root, "orig", 30000, 5, FDT_NO_FLIP));
    char *orig = fdt_join(root, "orig");
    char *hl = fdt_join(root, "orig_hardlink");
    REQUIRE(fd_hardlink_create(orig, hl) == FD_OK);

    /* Only one physical file: no duplicates, nothing read. */
    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.files, 2);
    CHECK_EQ_U64(r.res.n_groups, 0);
    CHECK_EQ_U64(r.res.st.hardlinks_collapsed, 1);
    CHECK_EQ_U64(r.res.st.bytes_read, 0);
    run_free(&r);

    /* Add a real copy: one group of 2 physical files, alias reported. */
    REQUIRE(fdt_write_pattern(root, "zcopy", 30000, 5, FDT_NO_FLIP));
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.res.n_groups, 1);
    if (r.res.n_groups == 1) {
        const fd_dup_group *g = &r.res.groups[0];
        CHECK_EQ_U64(g->n_files, 2);
        CHECK_EQ_U64(r.res.st.duplicate_files, 1); /* the hardlink frees no space */
        CHECK_EQ_U64(r.res.st.reclaimable_bytes, 30000);
        uint32_t total_aliases = 0;
        for (uint32_t i = 0; i < g->n_files; i++) total_aliases += g->files[i].n_aliases;
        CHECK_EQ_U64(total_aliases, 1);
        /* The representative is whichever path was seen first; the other is its alias. */
        const fd_dup_file *with = g->files[0].n_aliases ? &g->files[0] : &g->files[1];
        bool pair_ok = (strcmp(with->path, orig) == 0 && strcmp(with->aliases[0], hl) == 0) ||
                       (strcmp(with->path, hl) == 0 && strcmp(with->aliases[0], orig) == 0);
        CHECK(pair_ok);
    }
    CHECK_EQ_U64(r.res.st.stage2_candidates, 2); /* alias never read */
    run_free(&r);
    free(orig);
    free(hl);
    fdt_rmtree(root);
    free(root);
}

static void test_overlapping_roots(void) {
    char *root = fdt_mktemp("pipe_overlap");
    REQUIRE(root != NULL);
    REQUIRE(fdt_mkdir(root, "inner"));
    REQUIRE(fdt_write_pattern(root, "inner/a", 9000, 1, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "b", 9000, 1, FDT_NO_FLIP));
    char *inner = fdt_join(root, "inner");
    const char *roots[3] = {root, inner, root};
    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run_roots(&r, roots, 3, &o));
    CHECK_EQ_U64(r.scan.st.files, 2);          /* nothing counted twice */
    CHECK_EQ_U64(r.scan.st.dirs_revisited, 2); /* duplicate root + inner reached from root */
    CHECK_EQ_U64(r.res.n_groups, 1);
    run_free(&r);
    free(inner);
    fdt_rmtree(root);
    free(root);
}

static void test_symlink_loop(void) {
    char *root = fdt_mktemp("pipe_loop");
    REQUIRE(root != NULL);
    REQUIRE(fdt_mkdir(root, "d"));
    REQUIRE(fdt_write_pattern(root, "d/f1", 20000, 4, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "f2", 20000, 4, FDT_NO_FLIP));
    char *loop = fdt_join(root, "d/loop_to_root");
    char *flink = fdt_join(root, "link_to_f2");
    char *f2 = fdt_join(root, "f2");
    fd_err e = fd_symlink_create(root, loop, true);
    if (e == FD_E_NOTSUP || e == FD_E_ACCESS) {
        fprintf(stderr, "  (skipped: symlinks need Developer Mode or admin rights here)\n");
        goto done;
    }
    REQUIRE(e == FD_OK);
    REQUIRE(fd_symlink_create(f2, flink, false) == FD_OK);

    run_t r;
    fd_scan_opts o = default_opts();
    /* Default: links are not followed at all. */
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.files, 2);
    CHECK_EQ_U64(r.scan.st.symlinks_skipped, 2);
    CHECK_EQ_U64(r.res.n_groups, 1);
    run_free(&r);

    /* Follow: the loop is cut, the file link is the same physical f2. */
    o.follow_symlinks = true;
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.dirs_revisited, 1);
    CHECK_EQ_U64(r.scan.st.files, 3);
    CHECK_EQ_U64(r.res.st.hardlinks_collapsed, 1);
    CHECK_EQ_U64(r.res.n_groups, 1);
    if (r.res.n_groups == 1) CHECK_EQ_U64(r.res.groups[0].n_files, 2);
    run_free(&r);
done:
    free(loop);
    free(flink);
    free(f2);
    fdt_rmtree(root);
    free(root);
}

static void test_size_filters_and_file_roots(void) {
    char *root = fdt_mktemp("pipe_filters");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write_pattern(root, "small1", 100, 1, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "small2", 100, 1, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "big1", 20000, 2, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "big2", 20000, 2, FDT_NO_FLIP));
    run_t r;
    fd_scan_opts o = default_opts();
    o.min_size = 1000;
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.scan.st.size_filtered, 2);
    CHECK_EQ_U64(r.res.n_groups, 1);
    run_free(&r);

    o = default_opts();
    o.max_size = 1000;
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.res.n_groups, 1);
    if (r.res.n_groups == 1) CHECK_EQ_U64(r.res.groups[0].size, 100);
    run_free(&r);

    /* Files can be given directly as roots. */
    char *b1 = fdt_join(root, "big1");
    char *b2 = fdt_join(root, "big2");
    const char *roots[2] = {b1, b2};
    o = default_opts();
    REQUIRE(run_roots(&r, roots, 2, &o));
    CHECK_EQ_U64(r.res.n_groups, 1);
    if (r.res.n_groups == 1) {
        CHECK_STR(r.res.groups[0].files[0].path, b1);
        CHECK_STR(r.res.groups[0].files[1].path, b2);
    }
    run_free(&r);
    free(b1);
    free(b2);
    fdt_rmtree(root);
    free(root);
}

static void test_missing_root_is_error_not_fatal(void) {
    char *root = fdt_mktemp("pipe_missing");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write(root, "a", "same", 4));
    REQUIRE(fdt_write(root, "b", "same", 4));
    char *missing = fdt_join(root, "does_not_exist");
    const char *roots[2] = {missing, root};
    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run_roots(&r, roots, 2, &o));
    CHECK_EQ_U64(r.scan.n_errors, 1);
    if (r.scan.n_errors == 1) CHECK(r.scan.errors[0].err == FD_E_NOENT);
    CHECK_EQ_U64(r.res.n_groups, 1); /* the rest of the scan still works */
    run_free(&r);
    free(missing);
    fdt_rmtree(root);
    free(root);
}

static void test_many_groups_deterministic(void) {
    char *root = fdt_mktemp("pipe_many");
    REQUIRE(root != NULL);
    /* 30 groups of 3 copies each, spread over 3 directories, plus noise. */
    REQUIRE(fdt_mkdir(root, "x"));
    REQUIRE(fdt_mkdir(root, "y"));
    for (int g = 0; g < 30; g++) {
        char a[32], b[32], c[32], n[32];
        size_t sz = (size_t)(g % 5 + 1) * 3000; /* sizes repeat: same size, other content */
        snprintf(a, sizeof a, "g%02d", g);
        snprintf(b, sizeof b, "x/g%02d", g);
        snprintf(c, sizeof c, "y/g%02d", g);
        snprintf(n, sizeof n, "noise%02d", g);
        REQUIRE(fdt_write_pattern(root, a, sz, (uint32_t)g + 100, FDT_NO_FLIP));
        REQUIRE(fdt_write_pattern(root, b, sz, (uint32_t)g + 100, FDT_NO_FLIP));
        REQUIRE(fdt_write_pattern(root, c, sz, (uint32_t)g + 100, FDT_NO_FLIP));
        REQUIRE(fdt_write_pattern(root, n, sz, (uint32_t)g + 1000, FDT_NO_FLIP));
    }
    run_t r;
    fd_scan_opts o = default_opts();
    REQUIRE(run1(&r, root, &o));
    CHECK_EQ_U64(r.res.n_groups, 30);
    CHECK_EQ_U64(r.res.st.duplicate_files, 60);
    int sorted = 1, sizes_ok = 1;
    for (size_t i = 0; i < r.res.n_groups; i++) {
        const fd_dup_group *g = &r.res.groups[i];
        sizes_ok &= g->n_files == 3;
        if (i) {
            const fd_dup_group *p = &r.res.groups[i - 1];
            sorted &= p->size > g->size ||
                      (p->size == g->size && strcmp(p->files[0].path, g->files[0].path) < 0);
        }
        for (uint32_t k = 1; k < g->n_files; k++)
            sorted &= strcmp(g->files[k - 1].path, g->files[k].path) < 0;
    }
    CHECK(sorted);
    CHECK(sizes_ok);
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

int main(void) {
    RUN_TEST(test_basic_duplicates_large);
    RUN_TEST(test_digest_matches_sha256_of_content);
    RUN_TEST(test_unique_sizes_read_nothing);
    RUN_TEST(test_same_size_different_content);
    RUN_TEST(test_small_file_fast_path);
    RUN_TEST(test_zero_byte_files);
    RUN_TEST(test_hardlinks_are_not_duplicates);
    RUN_TEST(test_overlapping_roots);
    RUN_TEST(test_symlink_loop);
    RUN_TEST(test_size_filters_and_file_roots);
    RUN_TEST(test_missing_root_is_error_not_fatal);
    RUN_TEST(test_many_groups_deterministic);
    return TEST_SUMMARY();
}
