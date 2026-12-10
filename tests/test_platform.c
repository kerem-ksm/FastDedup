#include "fastdedup/platform.h"
#include "fixture.h"
#include "test_util.h"

static void test_stat_and_identity(void) {
    char *root = fdt_mktemp("plat_stat");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write_pattern(root, "a.bin", 5000, 1, FDT_NO_FLIP));
    REQUIRE(fdt_write_pattern(root, "b.bin", 5000, 1, FDT_NO_FLIP));
    char *a = fdt_join(root, "a.bin");
    char *b = fdt_join(root, "b.bin");
    char *h = fdt_join(root, "a_hardlink.bin");

    fd_stat sa, sb, sh, sr;
    CHECK(fd_stat_path(a, false, &sa) == FD_OK);
    CHECK(sa.type == FD_FT_FILE);
    CHECK_EQ_U64(sa.size, 5000);
    CHECK(sa.has_identity);
    CHECK(sa.mtime_ns > 0);
    CHECK(fd_stat_path(b, false, &sb) == FD_OK);
    CHECK(!fd_identity_eq(&sa.id, &sb.id)); /* same content, different files */

    CHECK(fd_hardlink_create(a, h) == FD_OK);
    CHECK(fd_stat_path(h, false, &sh) == FD_OK);
    CHECK(fd_identity_eq(&sa.id, &sh.id)); /* hardlink = same physical file */
    CHECK_EQ_U64(sh.nlink, 2);

    CHECK(fd_stat_path(root, false, &sr) == FD_OK);
    CHECK(sr.type == FD_FT_DIR);

    char *missing = fdt_join(root, "nope");
    fd_stat sm;
    CHECK(fd_stat_path(missing, false, &sm) == FD_E_NOENT);

    free(missing);
    free(a);
    free(b);
    free(h);
    fdt_rmtree(root);
    free(root);
}

static void test_listing(void) {
    char *root = fdt_mktemp("plat_list");
    REQUIRE(root != NULL);
    const char *uname = "\xC3\xA7\xC4\x9F\xC3\xBC_\xE6\x97\xA5\xE6\x9C\xAC.txt"; /* çğü_日本.txt */
    REQUIRE(fdt_write(root, uname, "hello", 5));
    REQUIRE(fdt_mkdir(root, "sub"));
    REQUIRE(fdt_write(root, "empty", "", 0));

    fd_dir *d;
    REQUIRE(fd_dir_open(root, &d) == FD_OK);
    int seen_u = 0, seen_sub = 0, seen_empty = 0, seen_dots = 0, total = 0;
    fd_dirent e;
    bool end = false;
    while (fd_dir_next(d, &e, &end) == FD_OK && !end) {
        total++;
        CHECK(e.st_err == FD_OK);
        if (strcmp(e.name, uname) == 0) {
            seen_u++;
            CHECK(e.st.type == FD_FT_FILE);
            CHECK_EQ_U64(e.st.size, 5);
            CHECK_EQ_U64(e.name_len, strlen(uname));
        } else if (strcmp(e.name, "sub") == 0) {
            seen_sub++;
            CHECK(e.st.type == FD_FT_DIR);
        } else if (strcmp(e.name, "empty") == 0) {
            seen_empty++;
            CHECK_EQ_U64(e.st.size, 0);
        } else if (e.name[0] == '.') {
            seen_dots++;
        }
    }
    CHECK(end);
    fd_dir_close(d);
    CHECK_EQ_U64(total, 3);
    CHECK(seen_u == 1 && seen_sub == 1 && seen_empty == 1 && seen_dots == 0);

    char *file = fdt_join(root, uname);
    fd_dir *nd;
    CHECK(fd_dir_open(file, &nd) != FD_OK); /* not a directory */
    free(file);
    fdt_rmtree(root);
    free(root);
}

static void test_pread(void) {
    char *root = fdt_mktemp("plat_read");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write(root, "f", "0123456789", 10));
    char *p = fdt_join(root, "f");
    fd_file *f;
    REQUIRE(fd_file_open_read(p, &f) == FD_OK);
    char buf[16];
    size_t got;
    CHECK(fd_file_pread(f, buf, 4, 3, &got) == FD_OK);
    CHECK(got == 4 && memcmp(buf, "3456", 4) == 0);
    CHECK(fd_file_pread(f, buf, 16, 6, &got) == FD_OK); /* short read at EOF */
    CHECK(got == 4 && memcmp(buf, "6789", 4) == 0);
    CHECK(fd_file_pread(f, buf, 4, 100, &got) == FD_OK);
    CHECK_EQ_U64(got, 0);
    fd_file_close(f);

    fd_file *df = NULL;
    CHECK(fd_file_open_read(root, &df) != FD_OK); /* directories are refused */
    CHECK(df == NULL);
    free(p);
    fdt_rmtree(root);
    free(root);
}

static void test_symlink(void) {
    char *root = fdt_mktemp("plat_link");
    REQUIRE(root != NULL);
    REQUIRE(fdt_write(root, "target", "data", 4));
    char *t = fdt_join(root, "target");
    char *l = fdt_join(root, "link");
    fd_err e = fd_symlink_create(t, l, false);
    if (e == FD_E_NOTSUP || e == FD_E_ACCESS) {
        fprintf(stderr, "  (skipped: symlinks need Developer Mode or admin rights here)\n");
    } else {
        CHECK(e == FD_OK);
        fd_stat sl, sf, st;
        CHECK(fd_stat_path(l, false, &sl) == FD_OK);
        CHECK(sl.type == FD_FT_SYMLINK);
        CHECK(fd_stat_path(l, true, &sf) == FD_OK);
        CHECK(sf.type == FD_FT_FILE);
        CHECK(fd_stat_path(t, false, &st) == FD_OK);
        CHECK(fd_identity_eq(&sf.id, &st.id));
        CHECK(fd_remove_file(l) == FD_OK);
        CHECK(fd_stat_path(t, false, &st) == FD_OK); /* removing the link keeps the target */
    }
    free(t);
    free(l);
    fdt_rmtree(root);
    free(root);
}

static void test_long_paths(void) {
    /* > 260 characters: exercises the \\?\ prefix on Windows. */
    char *root = fdt_mktemp("plat_long");
    REQUIRE(root != NULL);
    char rel[600] = "";
    const char *seg = "a_rather_long_directory_name_for_testing_0123456789";
    for (int i = 0; i < 7; i++) {
        if (i) strcat(rel, "/");
        strcat(rel, seg);
        REQUIRE(fdt_mkdir(root, rel));
    }
    strcat(rel, "/leaf.txt");
    REQUIRE(fdt_write(root, rel, "x", 1));
    char *p = fdt_join(root, rel);
    CHECK(strlen(p) > 300);
    fd_stat st;
    CHECK(fd_stat_path(p, false, &st) == FD_OK);
    CHECK_EQ_U64(st.size, 1);
    free(p);
    fdt_rmtree(root);
    free(root);
}

static void test_normalize_and_system(void) {
    char *out = NULL;
    char *tmp = NULL;
    REQUIRE(fd_temp_dir(&tmp) == FD_OK);
    size_t tl = strlen(tmp);
    CHECK(tl > 0 && tmp[tl - 1] != FD_PATH_SEP);

    char with_seps[512];
    snprintf(with_seps, sizeof with_seps, "%s%c%c", tmp, FD_PATH_SEP, FD_PATH_SEP);
    CHECK(fd_path_normalize(with_seps, &out) == FD_OK);
    CHECK_STR(out, tmp);
    free(out);
#ifdef _WIN32
    CHECK(fd_path_normalize("C:\\", &out) == FD_OK);
    CHECK_STR(out, "C:\\");
    free(out);
    CHECK(fd_path_normalize("C:/Windows/", &out) == FD_OK);
    CHECK_STR(out, "C:\\Windows");
    free(out);
#else
    CHECK(fd_path_normalize("/", &out) == FD_OK);
    CHECK_STR(out, "/");
    free(out);
#endif
    CHECK(fd_path_normalize("", &out) == FD_E_INVAL);
    CHECK(fd_cpu_count() >= 1);
    CHECK(strcmp(fd_err_str(FD_E_ACCESS), "permission denied") == 0);
    free(tmp);
}

int main(void) {
    RUN_TEST(test_stat_and_identity);
    RUN_TEST(test_listing);
    RUN_TEST(test_pread);
    RUN_TEST(test_symlink);
    RUN_TEST(test_long_paths);
    RUN_TEST(test_normalize_and_system);
    return TEST_SUMMARY();
}
