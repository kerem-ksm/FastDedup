/* test_util.h - dependency-free micro test harness for FastDedup.
 *
 * CHECK*   records a failure and continues.
 * REQUIRE  records a failure and returns from the current test function.
 * Each test executable ends with TEST_SUMMARY(), returning non-zero on failure.
 */
#ifndef FASTDEDUP_TEST_UTIL_H
#define FASTDEDUP_TEST_UTIL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fdt_failures;
static int fdt_checks;

#define FDT_FAIL(fmt, ...)                                                              \
    do {                                                                                \
        fdt_failures++;                                                                 \
        fprintf(stderr, "%s:%d: FAIL: " fmt "\n", __FILE__, __LINE__, __VA_ARGS__);    \
    } while (0)

#define CHECK(cond)                                                                     \
    do {                                                                                \
        fdt_checks++;                                                                   \
        if (!(cond)) FDT_FAIL("%s", #cond);                                             \
    } while (0)

#define REQUIRE(cond)                                                                   \
    do {                                                                                \
        fdt_checks++;                                                                   \
        if (!(cond)) {                                                                  \
            FDT_FAIL("required: %s", #cond);                                            \
            return;                                                                     \
        }                                                                               \
    } while (0)

#define CHECK_EQ_U64(a, b)                                                              \
    do {                                                                                \
        unsigned long long fdt_a_ = (unsigned long long)(a);                            \
        unsigned long long fdt_b_ = (unsigned long long)(b);                            \
        fdt_checks++;                                                                   \
        if (fdt_a_ != fdt_b_) FDT_FAIL("%s == %s (%llu != %llu)", #a, #b, fdt_a_, fdt_b_); \
    } while (0)

#define CHECK_STR(a, b)                                                                 \
    do {                                                                                \
        const char *fdt_sa_ = (a);                                                      \
        const char *fdt_sb_ = (b);                                                      \
        fdt_checks++;                                                                   \
        if (!fdt_sa_ || !fdt_sb_ || strcmp(fdt_sa_, fdt_sb_) != 0)                      \
            FDT_FAIL("%s == %s (\"%s\" != \"%s\")", #a, #b, fdt_sa_ ? fdt_sa_ : "(null)", \
                     fdt_sb_ ? fdt_sb_ : "(null)");                                     \
    } while (0)

#define RUN_TEST(fn)                                                                    \
    do {                                                                                \
        int fdt_before_ = fdt_failures;                                                 \
        fn();                                                                           \
        fprintf(stderr, "[%s] %s\n", fdt_failures == fdt_before_ ? " OK " : "FAIL", #fn); \
    } while (0)

#define TEST_SUMMARY()                                                                  \
    (fprintf(stderr, "%d checks, %d failures\n", fdt_checks, fdt_failures),            \
     fdt_failures ? EXIT_FAILURE : EXIT_SUCCESS)

#endif /* FASTDEDUP_TEST_UTIL_H */
