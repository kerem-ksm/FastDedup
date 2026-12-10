#include "fastdedup/pathpool.h"
#include "test_util.h"

static void test_posix_style(void) {
    fd_pathpool pp;
    REQUIRE(fd_pathpool_init(&pp, '/') == 0);
    uint32_t root, a, b, name;
    REQUIRE(fd_pathpool_add_dir(&pp, FD_NONE, "/data", 5, &root) == 0);
    REQUIRE(fd_pathpool_add_dir(&pp, root, "photos", 6, &a) == 0);
    REQUIRE(fd_pathpool_add_dir(&pp, a, "2024", 4, &b) == 0);
    REQUIRE(fd_pathpool_add_name(&pp, "IMG_0001.jpg", 12, &name) == 0);

    char *p = fd_pathpool_build_alloc(&pp, b, name);
    CHECK_STR(p, "/data/photos/2024/IMG_0001.jpg");
    free(p);
    p = fd_pathpool_build_alloc(&pp, a, FD_NONE);
    CHECK_STR(p, "/data/photos");
    free(p);
    p = fd_pathpool_build_alloc(&pp, root, FD_NONE);
    CHECK_STR(p, "/data");
    free(p);
    p = fd_pathpool_build_alloc(&pp, FD_NONE, name);
    CHECK_STR(p, "IMG_0001.jpg");
    free(p);
    fd_pathpool_free(&pp);
}

static void test_root_with_trailing_sep(void) {
    fd_pathpool pp;
    REQUIRE(fd_pathpool_init(&pp, '\\') == 0);
    uint32_t root, sub, name;
    REQUIRE(fd_pathpool_add_dir(&pp, FD_NONE, "C:\\", 3, &root) == 0);
    REQUIRE(fd_pathpool_add_dir(&pp, root, "Users", 5, &sub) == 0);
    REQUIRE(fd_pathpool_add_name(&pp, "a.txt", 5, &name) == 0);
    char *p = fd_pathpool_build_alloc(&pp, sub, name);
    CHECK_STR(p, "C:\\Users\\a.txt");
    free(p);
    p = fd_pathpool_build_alloc(&pp, root, name);
    CHECK_STR(p, "C:\\a.txt");
    free(p);

    uint32_t slash_root, f;
    REQUIRE(fd_pathpool_add_dir(&pp, FD_NONE, "/", 1, &slash_root) == 0);
    REQUIRE(fd_pathpool_add_name(&pp, "etc", 3, &f) == 0);
    p = fd_pathpool_build_alloc(&pp, slash_root, f);
    CHECK_STR(p, "/etc");
    free(p);
    fd_pathpool_free(&pp);
}

static void test_snprintf_semantics(void) {
    fd_pathpool pp;
    REQUIRE(fd_pathpool_init(&pp, '/') == 0);
    uint32_t root, name;
    REQUIRE(fd_pathpool_add_dir(&pp, FD_NONE, "/r", 2, &root) == 0);
    REQUIRE(fd_pathpool_add_name(&pp, "file", 4, &name) == 0);
    char small[4] = "xyz";
    CHECK_EQ_U64(fd_pathpool_build(&pp, root, name, small, sizeof small), 7);
    CHECK(small[0] == '\0'); /* truncated output is an empty string, never partial */
    char exact[8];
    CHECK_EQ_U64(fd_pathpool_build(&pp, root, name, exact, sizeof exact), 7);
    CHECK_STR(exact, "/r/file");
    CHECK_EQ_U64(fd_pathpool_build(&pp, root, name, NULL, 0), 7);
    fd_pathpool_free(&pp);
}

static void test_many_and_growth(void) {
    fd_pathpool pp;
    REQUIRE(fd_pathpool_init(&pp, '/') == 0);
    uint32_t dir;
    REQUIRE(fd_pathpool_add_dir(&pp, FD_NONE, "root", 4, &dir) == 0);
    /* Deep chain: 3000 nested dirs forces dirs[] and chars[] to grow. */
    for (int i = 0; i < 3000; i++) {
        char nm[16];
        int n = snprintf(nm, sizeof nm, "d%d", i);
        REQUIRE(fd_pathpool_add_dir(&pp, dir, nm, (size_t)n, &dir) == 0);
    }
    CHECK_EQ_U64(pp.ndirs, 3001);
    char *p = fd_pathpool_build_alloc(&pp, dir, FD_NONE);
    REQUIRE(p != NULL);
    CHECK(strncmp(p, "root/d0/d1/d2/", 14) == 0);
    size_t len = strlen(p);
    CHECK(len > 6 && strcmp(p + len - 6, "/d2999") == 0);
    free(p);
    /* Names are stored with embedded-NUL-free copies of the given length. */
    uint32_t off;
    REQUIRE(fd_pathpool_add_name(&pp, "abcdef", 3, &off) == 0);
    CHECK_STR(fd_pathpool_name(&pp, off), "abc");
    fd_pathpool_free(&pp);
}

int main(void) {
    RUN_TEST(test_posix_style);
    RUN_TEST(test_root_with_trailing_sep);
    RUN_TEST(test_snprintf_semantics);
    RUN_TEST(test_many_and_growth);
    return TEST_SUMMARY();
}
