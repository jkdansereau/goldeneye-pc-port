#ifndef PORT_SHA1_H
#define PORT_SHA1_H

/*
 * SHA-1 (FIPS 180-4), written from the standard — no third-party code.
 * The port layer has no SHA implementation; this is the mod-loader M3
 * compat stamp: sha1File() hashes the base ROM file on disk before
 * romdataInit() has run (port/src/rommod.c).
 */

#include <PR/ultratypes.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHA1_BLOCK  64
#define SHA1_DIGEST 20

typedef struct {
    u32 h[5];
    u64 nbytes;
    u8  buf[SHA1_BLOCK];
    u32 buflen;
} sha1Ctx;

void sha1Init(sha1Ctx *ctx);
void sha1Update(sha1Ctx *ctx, const void *data, u32 len);
void sha1Final(sha1Ctx *ctx, u8 out[SHA1_DIGEST]);
/* Hash the whole file in 64 KiB chunks. 0 on success, -1 if it cannot
 * be opened/read. */
int  sha1File(const char *path, u8 out[SHA1_DIGEST]);
/* 40 lowercase hex chars + NUL. */
void sha1Hex(const u8 in[SHA1_DIGEST], char out[41]);

#ifdef __cplusplus
}
#endif

#endif /* PORT_SHA1_H */
