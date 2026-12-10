/* sha256.h - portable SHA-256 (FIPS 180-4), no external dependencies.
 * See docs/ARCHITECTURE.md decision D-1. */
#ifndef FASTDEDUP_SHA256_H
#define FASTDEDUP_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define FD_SHA256_DIGEST_LEN 32
#define FD_SHA256_BLOCK_LEN 64
#define FD_SHA256_HEX_LEN 64

typedef struct fd_sha256_ctx {
    uint32_t state[8];
    uint64_t total_len;  /* bytes processed so far */
    uint8_t buf[FD_SHA256_BLOCK_LEN];
    size_t buf_len;
} fd_sha256_ctx;

void fd_sha256_init(fd_sha256_ctx *ctx);
void fd_sha256_update(fd_sha256_ctx *ctx, const void *data, size_t len);
void fd_sha256_final(fd_sha256_ctx *ctx, uint8_t out[FD_SHA256_DIGEST_LEN]);

/* One-shot helper. */
void fd_sha256(const void *data, size_t len, uint8_t out[FD_SHA256_DIGEST_LEN]);

/* Lower-case hex; out must hold FD_SHA256_HEX_LEN + 1 bytes. */
void fd_sha256_hex(const uint8_t digest[FD_SHA256_DIGEST_LEN], char out[FD_SHA256_HEX_LEN + 1]);

#endif /* FASTDEDUP_SHA256_H */
