/* Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>
 * SPDX-License-Identifier: MIT
 * Incremental SHA-256, independently implemented from FIPS 180-4.
 */
#ifndef XH_SHA256_H
#define XH_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct XhSha256 {
    uint32_t state[8];
    uint64_t bytes;
    unsigned char block[64];
    size_t used;
} XhSha256;

/* No allocation or I/O. A zero-length update permits data == NULL.
 * bytes counts input modulo 2^64; the encoded bit length is modulo 2^64.
 * final consumes the context; call init before reuse. Updating or finalizing
 * again without init is undefined by this API. No secure erasure is promised.
 * Input, digest and hex output buffers must not overlap the context or each
 * other. digest has 32 bytes; hex output has 65 including the terminating NUL.
 */
void xh_sha256_init(XhSha256 *ctx);
void xh_sha256_update(XhSha256 *ctx, const void *data, size_t len);
void xh_sha256_final(XhSha256 *ctx, unsigned char digest[32]);
void xh_sha256_hex(const unsigned char digest[32], char out[65]);

#endif
