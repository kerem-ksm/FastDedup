/* SHA-256 tests: NIST FIPS 180-4 example vectors (as published in the NIST
 * "Cryptographic Standards and Guidelines: Examples with Intermediate Values"
 * and the CAVP SHA test suite) plus streaming/boundary consistency checks. */
#include "fastdedup/sha256.h"
#include "test_util.h"

static void hex_of(const void *data, size_t len, char out[FD_SHA256_HEX_LEN + 1]) {
    uint8_t d[FD_SHA256_DIGEST_LEN];
    fd_sha256(data, len, d);
    fd_sha256_hex(d, out);
}

static void test_nist_vectors(void) {
    static const struct {
        const char *msg;
        const char *hex;
    } v[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        /* 448-bit message (two blocks after padding) */
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
        /* 896-bit message */
        {"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
         "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
         "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"},
    };
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        char hex[FD_SHA256_HEX_LEN + 1];
        hex_of(v[i].msg, strlen(v[i].msg), hex);
        CHECK_STR(hex, v[i].hex);
    }
}

static void test_cavp_short_msg(void) {
    /* CAVP SHA256ShortMsg: Len = 8, Msg = d3 */
    const uint8_t m1[] = {0xd3};
    char hex[FD_SHA256_HEX_LEN + 1];
    hex_of(m1, sizeof m1, hex);
    CHECK_STR(hex, "28969cdfa74a12c82f3bad960b0b000aca2ac329deea5c2328ebc6f2ba9802c1");
    /* Len = 16, Msg = 11af */
    const uint8_t m2[] = {0x11, 0xaf};
    hex_of(m2, sizeof m2, hex);
    CHECK_STR(hex, "5ca7133fa735326081558ac312c620eeca9970d1e70a4b95533d956f072d1f98");
}

static void test_million_a(void) {
    /* 1,000,000 x 'a', fed in uneven chunks to exercise buffering. */
    static uint8_t chunk[1000];
    memset(chunk, 'a', sizeof chunk);
    fd_sha256_ctx c;
    fd_sha256_init(&c);
    size_t left = 1000000, step = 1;
    while (left) {
        size_t n = step < left ? step : left;
        if (n > sizeof chunk) n = sizeof chunk;
        fd_sha256_update(&c, chunk, n);
        left -= n;
        step = step * 3 % 997 + 1;
    }
    uint8_t d[FD_SHA256_DIGEST_LEN];
    char hex[FD_SHA256_HEX_LEN + 1];
    fd_sha256_final(&c, d);
    fd_sha256_hex(d, hex);
    CHECK_STR(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

/* Every length around the padding boundaries (55/56/63/64/65 ...) must give
 * the same digest whether fed at once or byte-by-byte / split at any point. */
static void test_streaming_matches_oneshot(void) {
    uint8_t msg[300];
    for (size_t i = 0; i < sizeof msg; i++) msg[i] = (uint8_t)(i * 31 + 7);
    int mismatches = 0;
    for (size_t len = 0; len <= sizeof msg; len++) {
        uint8_t ref[FD_SHA256_DIGEST_LEN];
        fd_sha256(msg, len, ref);

        fd_sha256_ctx c;
        uint8_t d[FD_SHA256_DIGEST_LEN];
        fd_sha256_init(&c);
        for (size_t i = 0; i < len; i++) fd_sha256_update(&c, msg + i, 1);
        fd_sha256_final(&c, d);
        mismatches += memcmp(ref, d, sizeof d) != 0;

        for (size_t split = 0; split <= len; split += 13) {
            fd_sha256_init(&c);
            fd_sha256_update(&c, msg, split);
            fd_sha256_update(&c, msg + split, 0);
            fd_sha256_update(&c, msg + split, len - split);
            fd_sha256_final(&c, d);
            mismatches += memcmp(ref, d, sizeof d) != 0;
        }
    }
    CHECK_EQ_U64(mismatches, 0);
}

static void test_distinct_boundary_lengths(void) {
    /* Messages that differ only in length must hash differently (padding). */
    uint8_t zeros[130] = {0};
    uint8_t prev[FD_SHA256_DIGEST_LEN] = {0};
    int collisions = 0;
    for (size_t len = 50; len <= 130; len++) {
        uint8_t d[FD_SHA256_DIGEST_LEN];
        fd_sha256(zeros, len, d);
        collisions += memcmp(prev, d, sizeof d) == 0;
        memcpy(prev, d, sizeof d);
    }
    CHECK_EQ_U64(collisions, 0);
}

int main(void) {
    RUN_TEST(test_nist_vectors);
    RUN_TEST(test_cavp_short_msg);
    RUN_TEST(test_million_a);
    RUN_TEST(test_streaming_matches_oneshot);
    RUN_TEST(test_distinct_boundary_lengths);
    return TEST_SUMMARY();
}
