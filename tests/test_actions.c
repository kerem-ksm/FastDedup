/* Action engine: keep policies, the "never remove every copy" invariant,
 * TOCTOU re-checks, atomic hardlink replacement, dry-run and prompts. */
#include "fastdedup/actions.h"
#include "fastdedup/cli.h"
#include "fastdedup/pipeline.h"
#include "fastdedup/walker.h"
#include "fixture.h"
#include "test_util.h"

typedef struct {
    fd_scan scan;
    fd_result res;
} run_t;

static bool scan_root(run_t *r, const char *root) {
    fd_scan_opts o;
    memset(&o, 0, sizeof o);
    o.min_size = 1;
    const char *roots[1] = {root};
    if (fd_scan_init(&r->scan, &o) != FD_OK) return false;
    if (fd_scan_run(&r->scan, roots, 1) != FD_OK) return false;
    return fd_pipeline_run(&r->scan, 2, &r->res) == FD_OK;
}

static void run_free(run_t *r) {
    fd_result_free(&r->res);
    fd_scan_free(&r->scan);
}

static bool exists(const char *root, const char *rel) {
    char *p = fdt_join(root, rel);
    fd_stat st;
    bool ok = fd_stat_path(p, false, &st) == FD_OK;
    free(p);
    return ok;
}

static bool stat_rel(const char *root, const char *rel, fd_stat *st) {
    char *p = fdt_join(root, rel);
    bool ok = fd_stat_path(p, false, st) == FD_OK;
    free(p);
    return ok;
}

static fd_action_opts opts(fd_action a, fd_keep k, bool yes, bool dry) {
    fd_action_opts o;
    memset(&o, 0, sizeof o);
    o.action = a;
    o.keep = k;
    o.yes = yes;
    o.dry_run = dry;
    o.in = NULL;
    o.log = NULL; /* quiet */
    return o;
}

/* Index of rel inside group g, or -1. */
static int index_of(const fd_dup_group *g, const char *root, const char *rel) {
    char *p = fdt_join(root, rel);
    int idx = -1;
    for (uint32_t i = 0; i < g->n_files; i++)
        if (strcmp(g->files[i].path, p) == 0) idx = (int)i;
    free(p);
    return idx;
}

/* ---- pure logic --------------------------------------------------------- */

static void test_keep_policies(void) {
    fd_dup_file f[4];
    memset(f, 0, sizeof f);
    f[0].path = "/b/long/path/x"; f[0].mtime_ns = 300;
    f[1].path = "/a/x";           f[1].mtime_ns = 200;
    f[2].path = "/c/xx";          f[2].mtime_ns = 100;
    f[3].path = "/d/x";           f[3].mtime_ns = 100;
    fd_dup_group g;
    memset(&g, 0, sizeof g);
    g.files = f;
    g.n_files = 4;
    CHECK_EQ_U64(fd_keep_select(&g, FD_KEEP_OLDEST), 3);   /* mtime tie -> shorter path */
    CHECK_EQ_U64(fd_keep_select(&g, FD_KEEP_NEWEST), 0);
    CHECK_EQ_U64(fd_keep_select(&g, FD_KEEP_SHORTEST), 1); /* length tie -> "/a/x" < "/d/x" */
    CHECK(fd_keep_select(&g, FD_KEEP_NONE) == -1);
    f[3].path = "/c/x"; /* full tie on mtime and length: byte order decides */
    f[2].path = "/c/y";
    CHECK_EQ_U64(fd_keep_select(&g, FD_KEEP_OLDEST), 3);
}

static void test_plan_safety_predicate(void) {
    bool all[3] = {true, true, true};
    bool one_kept[3] = {true, false, true};
    CHECK(!fd_plan_is_safe(3, all));
    CHECK(fd_plan_is_safe(3, one_kept));
    CHECK(!fd_plan_is_safe(0, all));
}

/* ---- invariant on disk -------------------------------------------------- */

static void test_refuses_to_remove_every_copy(void) {
    char *root = fdt_mktemp("act_invariant");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write_pattern(root, "a", 5000, 1, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "b", 5000, 1, FDT_NO_FLIP));
    run_t r;
    REQUIRE(scan_root(&r, root));
    REQUIRE(r.res.n_groups == 1);
    bool remove[2] = {true, true};
    fd_action_stats st;
    memset(&st, 0, sizeof st);
    fd_action_opts dl = opts(FD_ACTION_DELETE, FD_KEEP_NONE, true, false);
    CHECK(fd_actions_apply_group(&r.res.groups[0], remove, &dl, &st) == FD_E_INVAL);
    fd_action_opts hl = opts(FD_ACTION_HARDLINK, FD_KEEP_NONE, true, false);
    CHECK(fd_actions_apply_group(&r.res.groups[0], remove, &hl, &st) == FD_E_INVAL);
    CHECK_EQ_U64(st.files_removed, 0);
    CHECK_EQ_U64(st.groups_skipped, 2);
    CHECK(exists(root, "a") && exists(root, "b"));
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

/* ---- delete ------------------------------------------------------------- */

static void test_delete_keep_shortest_yes_cli(void) {
    char *root = fdt_mktemp("act_cli");
    char *outdir = fdt_mktemp("act_cli_out");
    REQUIRE(root && outdir);
    REQUIRE(fdt_mkdir(root, "sub"));
    REQUIRE(fdt_mkdir(root, "sub/deeper"));
    REQUIRE(fdt_write_pattern(root, "a.bin", 30000, 4, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "sub/a_copy.bin", 30000, 4, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "sub/deeper/a3.bin", 30000, 4, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "unique.bin", 30000, 5, FDT_NO_FLIP));
    char *rep = fdt_join(outdir, "report.json");

    /* dry run first: nothing may change */
    const char *dry[] = {"fastdedup", "-q", "--delete", "--keep", "shortest", "--yes",
                         "--dry-run", "-f", "json", "-o", rep, root};
    CHECK_EQ_U64(fd_app_main(12, (char **)dry), FD_EXIT_DUPS);
    CHECK(exists(root, "a.bin") && exists(root, "sub/a_copy.bin") && exists(root, "sub/deeper/a3.bin"));

    const char *real[] = {"fastdedup", "-q", "--delete", "--keep", "shortest", "--yes",
                          "-f", "json", "-o", rep, root};
    CHECK_EQ_U64(fd_app_main(11, (char **)real), FD_EXIT_DUPS);
    CHECK(exists(root, "a.bin"));
    CHECK(!exists(root, "sub/a_copy.bin"));
    CHECK(!exists(root, "sub/deeper/a3.bin"));
    CHECK(exists(root, "unique.bin"));

    /* a second run finds nothing left to do */
    const char *again[] = {"fastdedup", "-q", "-o", rep, root};
    CHECK_EQ_U64(fd_app_main(5, (char **)again), FD_EXIT_NO_DUPS);
    free(rep);
    fdt_rmtree(root);
    fdt_rmtree(outdir);
    free(root);
    free(outdir);
}

static void test_delete_removes_all_names_of_a_victim(void) {
    char *root = fdt_mktemp("act_alias");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write_pattern(root, "k", 20000, 9, FDT_NO_FLIP));       /* shortest: kept */
    REQUIRE(fdt_write_pattern(root, "victim", 20000, 9, FDT_NO_FLIP));
    char *v = fdt_join(root, "victim");
    char *va = fdt_join(root, "victim_alias");
    REQUIRE(fd_hardlink_create(v, va) == FD_OK);
    run_t r;
    REQUIRE(scan_root(&r, root));
    REQUIRE(r.res.n_groups == 1);
    fd_action_stats st;
    fd_action_opts o = opts(FD_ACTION_DELETE, FD_KEEP_SHORTEST, true, false);
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    CHECK(exists(root, "k"));
    CHECK(!exists(root, "victim") && !exists(root, "victim_alias"));
    CHECK_EQ_U64(st.files_removed, 2);
    CHECK_EQ_U64(st.bytes_reclaimed, 20000);
    run_free(&r);
    free(v);
    free(va);
    fdt_rmtree(root);
    free(root);
}

/* ---- TOCTOU ------------------------------------------------------------- */

static void test_toctou_changed_victim_is_skipped(void) {
    char *root = fdt_mktemp("act_toctou");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write_pattern(root, "k", 40000, 2, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "v_grown", 40000, 2, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "v_recreated", 40000, 2, FDT_NO_FLIP));
    run_t r;
    REQUIRE(scan_root(&r, root));
    REQUIRE(r.res.n_groups == 1);

    /* After the scan: one victim grows, the other is replaced by a new file
     * with identical content and size. The new file is created before the old
     * one goes away, so the file system cannot hand back the same inode
     * number (ext4 reuses freed inodes, and coarse timestamps could then
     * make the replacement indistinguishable). */
    char *g = fdt_join(root, "v_grown");
    FILE *f = fd_fopen(g, "ab");
    REQUIRE(f != NULL);
    fputc('!', f);
    fclose(f);
    free(g);
    REQUIRE(fdt_write_pattern(root, "v_recreated.new", 40000, 2, FDT_NO_FLIP));
    char *rc = fdt_join(root, "v_recreated");
    char *rn = fdt_join(root, "v_recreated.new");
    REQUIRE(fd_rename_replace(rn, rc) == FD_OK);
    free(rc);
    free(rn);

    fd_action_stats st;
    fd_action_opts o = opts(FD_ACTION_DELETE, FD_KEEP_SHORTEST, true, false);
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    CHECK(exists(root, "k") && exists(root, "v_grown") && exists(root, "v_recreated"));
    CHECK_EQ_U64(st.files_removed, 0);
    CHECK_EQ_U64(st.skipped_changed, 2);

    /* Same for hardlinking: nothing is replaced. */
    o.action = FD_ACTION_HARDLINK;
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    CHECK_EQ_U64(st.files_removed, 0);
    CHECK_EQ_U64(st.skipped_changed, 2);
    fd_stat sk, sv;
    CHECK(stat_rel(root, "k", &sk) && stat_rel(root, "v_recreated", &sv));
    CHECK(!fd_identity_eq(&sk.id, &sv.id));
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

static void test_toctou_changed_keeper_skips_group(void) {
    char *root = fdt_mktemp("act_keeper");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write_pattern(root, "k", 40000, 3, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "v1", 40000, 3, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "v2", 40000, 3, FDT_NO_FLIP));
    run_t r;
    REQUIRE(scan_root(&r, root));
    REQUIRE(r.res.n_groups == 1);
    const fd_dup_group *grp = &r.res.groups[0];
    int ki = index_of(grp, root, "k");
    REQUIRE(ki >= 0);
    char *k = fdt_join(root, "k");
    REQUIRE(fd_remove_file(k) == FD_OK); /* the copy we meant to keep disappears */
    free(k);

    bool remove[3];
    for (uint32_t i = 0; i < 3; i++) remove[i] = (int)i != ki;
    fd_action_stats st;
    memset(&st, 0, sizeof st);
    fd_action_opts o = opts(FD_ACTION_DELETE, FD_KEEP_NONE, true, false);
    CHECK(fd_actions_apply_group(grp, remove, &o, &st) == FD_E_CHANGED);
    CHECK(exists(root, "v1") && exists(root, "v2")); /* the last copies survive */
    CHECK_EQ_U64(st.files_removed, 0);
    CHECK_EQ_U64(st.groups_skipped, 1);
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

/* ---- hardlink ----------------------------------------------------------- */

static void test_hardlink_makes_identities_equal(void) {
    char *root = fdt_mktemp("act_hardlink");
    REQUIRE(root != NULL);
    REQUIRE(fdt_mkdir(root, "d"));
    REQUIRE(fdt_write_pattern(root, "keep.bin", 70000, 6, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "d/copy1.bin", 70000, 6, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "d/copy2.bin", 70000, 6, FDT_NO_FLIP));
    run_t r;
    REQUIRE(scan_root(&r, root));
    REQUIRE(r.res.n_groups == 1);

    fd_action_stats st;
    fd_action_opts o = opts(FD_ACTION_HARDLINK, FD_KEEP_SHORTEST, true, true); /* dry run */
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    CHECK_EQ_U64(st.files_removed, 2);
    fd_stat k0, c0;
    REQUIRE(stat_rel(root, "keep.bin", &k0) && stat_rel(root, "d/copy1.bin", &c0));
    CHECK(!fd_identity_eq(&k0.id, &c0.id)); /* dry run changed nothing */
    CHECK_EQ_U64(k0.nlink, 1);

    o.dry_run = false;
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    CHECK_EQ_U64(st.files_removed, 2);
    CHECK_EQ_U64(st.bytes_reclaimed, 140000);
    CHECK_EQ_U64(st.failed + st.skipped_changed + st.skipped_xdev, 0);
    fd_stat k, c1, c2;
    REQUIRE(stat_rel(root, "keep.bin", &k) && stat_rel(root, "d/copy1.bin", &c1) &&
            stat_rel(root, "d/copy2.bin", &c2));
    CHECK(fd_identity_eq(&k.id, &c1.id));
    CHECK(fd_identity_eq(&k.id, &c2.id));
    CHECK_EQ_U64(k.nlink, 3);
    CHECK_EQ_U64(c1.size, 70000);
    run_free(&r);

    /* No temporary files are left behind, and a rescan sees only hardlinks. */
    fd_dir *d;
    REQUIRE(fd_dir_open(root, &d) == FD_OK);
    fd_dirent e;
    bool end = false;
    int tmp_left = 0;
    while (fd_dir_next(d, &e, &end) == FD_OK && !end) tmp_left += strncmp(e.name, ".fdtmp", 6) == 0;
    fd_dir_close(d);
    CHECK_EQ_U64(tmp_left, 0);
    REQUIRE(scan_root(&r, root));
    CHECK_EQ_U64(r.res.n_groups, 0);
    CHECK_EQ_U64(r.res.st.hardlinks_collapsed, 2);
    run_free(&r);
    fdt_rmtree(root);
    free(root);
}

/* ---- interactive -------------------------------------------------------- */

static FILE *answers(const char *dir, const char *text) {
    char *p = fdt_join(dir, "answers.txt");
    FILE *f = fd_fopen(p, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
        f = fd_fopen(p, "rb");
    }
    free(p);
    return f;
}

static void test_interactive_prompts(void) {
    char *root = fdt_mktemp("act_prompt");
    char *aux = fdt_mktemp("act_prompt_in");
    REQUIRE(root && aux);
    REQUIRE(fdt_write_pattern(root, "p1", 9000, 8, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "p2", 9000, 8, FDT_NO_FLIP));
    run_t r;
    REQUIRE(scan_root(&r, root));
    REQUIRE(r.res.n_groups == 1);
    fd_action_stats st;
    fd_action_opts o = opts(FD_ACTION_DELETE, FD_KEEP_NONE, false, false);
    char *logp = fdt_join(aux, "log.txt");
    o.log = fd_fopen(logp, "wb");
    REQUIRE(o.log != NULL);

    o.in = answers(aux, "q\n"); /* quit: nothing happens */
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    fclose(o.in);
    CHECK(st.quit);
    CHECK(exists(root, "p1") && exists(root, "p2"));

    o.in = answers(aux, ""); /* end of input is treated like quit, never as consent */
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    fclose(o.in);
    CHECK(st.quit && st.files_removed == 0);

    o.in = answers(aux, "s\n");
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    fclose(o.in);
    CHECK_EQ_U64(st.groups_skipped, 1);
    CHECK(exists(root, "p1") && exists(root, "p2"));

    o.in = answers(aux, "7\nabc\n2\n"); /* invalid answers are asked again */
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    fclose(o.in);
    CHECK(!exists(root, "p1") && exists(root, "p2"));
    CHECK_EQ_U64(st.files_removed, 1);

    fclose(o.log);
    free(logp);
    run_free(&r);
    fdt_rmtree(root);
    fdt_rmtree(aux);
    free(root);
    free(aux);
}

static void test_interactive_enter_accepts_suggestion(void) {
    char *root = fdt_mktemp("act_suggest");
    char *aux = fdt_mktemp("act_suggest_in");
    REQUIRE(root && aux);
    REQUIRE(fdt_write_pattern(root, "zz_long_name", 9000, 8, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "a", 9000, 8, FDT_NO_FLIP));
    run_t r;
    REQUIRE(scan_root(&r, root));
    REQUIRE(r.res.n_groups == 1);
    fd_action_stats st;
    fd_action_opts o = opts(FD_ACTION_DELETE, FD_KEEP_SHORTEST, false, false); /* no --yes */
    char *logp = fdt_join(aux, "log.txt");
    o.log = fd_fopen(logp, "wb");
    o.in = answers(aux, "\n");
    REQUIRE(o.log && o.in);
    CHECK(fd_actions_run(&r.res, &o, &st) == FD_OK);
    fclose(o.in);
    fclose(o.log);
    CHECK(exists(root, "a") && !exists(root, "zz_long_name"));
    free(logp);
    run_free(&r);
    fdt_rmtree(root);
    fdt_rmtree(aux);
    free(root);
    free(aux);
}

int main(void) {
    RUN_TEST(test_keep_policies);
    RUN_TEST(test_plan_safety_predicate);
    RUN_TEST(test_refuses_to_remove_every_copy);
    RUN_TEST(test_delete_keep_shortest_yes_cli);
    RUN_TEST(test_delete_removes_all_names_of_a_victim);
    RUN_TEST(test_toctou_changed_victim_is_skipped);
    RUN_TEST(test_toctou_changed_keeper_skips_group);
    RUN_TEST(test_hardlink_makes_identities_equal);
    RUN_TEST(test_interactive_prompts);
    RUN_TEST(test_interactive_enter_accepts_suggestion);
    return TEST_SUMMARY();
}
