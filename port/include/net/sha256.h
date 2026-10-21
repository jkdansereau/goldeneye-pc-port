#ifndef PORT_NET_SHA256_H
#define PORT_NET_SHA256_H

/*
 * SHA-256 (FIPS 180-4), written from the standard — no third-party code,
 * same policy as port/src/sha1.c. D1055: the co-op connect handshake
 * carries the sha256 of the base ROM file (file-level ROM identity);
 * the port layer had no SHA-256 before this.
 */

#include <PR/ultratypes.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_SHA256_BLOCK  64
#define NET_SHA256_DIGEST 32

typedef struct {
    u32 h[8];
    u64 nbytes;
    u8  buf[NET_SHA256_BLOCK];
    u32 buflen;
} netSha256Ctx;

void netSha256Init(netSha256Ctx *ctx);
void netSha256Update(netSha256Ctx *ctx, const void *data, u32 len);
void netSha256Final(netSha256Ctx *ctx, u8 out[NET_SHA256_DIGEST]);
/* Hash the whole file (host path) in 64 KiB chunks, the sha1File() shape.
 * 0 on success, -1 if it cannot be opened/read. */
int  netSha256File(const char *path, u8 out[NET_SHA256_DIGEST]);
/* 64 lowercase hex chars + NUL. */
void netSha256Hex(const u8 in[NET_SHA256_DIGEST], char out[65]);

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_SHA256_H */
