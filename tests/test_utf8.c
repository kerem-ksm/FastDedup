#include "fastdedup/utf.h"
#include "test_util.h"

static int roundtrip_ok(const uint16_t *s, size_t n) {
    char u8[256];
    size_t len = fd_wtf8_from_utf16(s, n, u8, sizeof u8);
    if (len >= sizeof u8) return 0;
    uint16_t back[128];
    size_t m = fd_utf16_from_wtf8(u8, len, back, 128);
    return m == n && memcmp(back, s, n * sizeof *s) == 0;
}

static void test_ascii_and_bmp(void) {
    const uint16_t s[] = {'a', 'b', 0x00E7, 0x011F, 0x0130, 0x65E5, 0x672C}; /* a b ç ğ İ 日 本 */
    char out[64];
    size_t len = fd_wtf8_from_utf16(s, 7, out, sizeof out);
    CHECK_STR(out, "ab\xC3\xA7\xC4\x9F\xC4\xB0\xE6\x97\xA5\xE6\x9C\xAC");
    CHECK_EQ_U64(len, 14);
    CHECK(roundtrip_ok(s, 7));
}

static void test_supplementary_pair(void) {
    const uint16_t s[] = {0xD83D, 0xDE00}; /* U+1F600 */
    char out[8];
    CHECK_EQ_U64(fd_wtf8_from_utf16(s, 2, out, sizeof out), 4);
    CHECK_STR(out, "\xF0\x9F\x98\x80");
    CHECK(roundtrip_ok(s, 2));
}

static void test_lone_surrogates_roundtrip(void) {
    /* Legal NTFS names that are not valid UTF-16. */
    const uint16_t hi[] = {'x', 0xD800, 'y'};
    const uint16_t lo[] = {0xDC00};
    const uint16_t rev[] = {0xDC00, 0xD800}; /* reversed pair is two lone surrogates */
    char out[16];
    fd_wtf8_from_utf16(hi, 3, out, sizeof out);
    CHECK_STR(out, "x\xED\xA0\x80y");
    CHECK(roundtrip_ok(hi, 3));
    CHECK(roundtrip_ok(lo, 1));
    CHECK(roundtrip_ok(rev, 2));
}

static void test_malformed_decodes_to_replacement(void) {
    uint16_t out[16];
    /* overlong '/', stray continuation, truncated 3-byte sequence */
    const char *bad = "\xC0\xAF" "\x80" "\xE6\x97";
    size_t n = fd_utf16_from_wtf8(bad, 5, out, 16);
    CHECK_EQ_U64(n, 5);
    int all_fffd = 1;
    for (size_t i = 0; i < n; i++) all_fffd &= out[i] == 0xFFFD;
    CHECK(all_fffd);
    /* > U+10FFFF */
    n = fd_utf16_from_wtf8("\xF4\x90\x80\x80", 4, out, 16);
    CHECK(n >= 1 && out[0] == 0xFFFD);
}

static void test_capacity_semantics(void) {
    const uint16_t s[] = {'h', 'i', 0x00E7};
    char small[3] = "zz";
    CHECK_EQ_U64(fd_wtf8_from_utf16(s, 3, small, sizeof small), 4);
    CHECK(small[0] == '\0');
    CHECK_EQ_U64(fd_wtf8_from_utf16(s, 3, NULL, 0), 4);
    CHECK_EQ_U64(fd_utf16_from_wtf8("hi", 2, NULL, 0), 2);
}

int main(void) {
    RUN_TEST(test_ascii_and_bmp);
    RUN_TEST(test_supplementary_pair);
    RUN_TEST(test_lone_surrogates_roundtrip);
    RUN_TEST(test_malformed_decodes_to_replacement);
    RUN_TEST(test_capacity_semantics);
    return TEST_SUMMARY();
}
