/*
 * SHA-1 (FIPS 180-4) — written from the standard, no third-party code.
 * See port/include/sha1.h: used by the mod-loader M3 compat stamp
 * (rommod.c) to hash the base ROM file on disk before romdataInit().
 *
 * <stdio.h> is the host header (the decomp include path does not shadow
 * it); <string.h> would resolve to the decomp stub, so memcpy is
 * declared here the way the D38 notes in the other port files do.
 */

#include <stdio.h>

#include "platform.h"
#include "sha1.h"

extern void *memcpy(void *to, const void *from, unsigned long long n);

/* K[round/20], FIPS 180-4 §5.1. */
static const u32 sha1K[4] = {
    0x5a827999u, 0x6ed9eba1u, 0x8f1bbcdcu, 0xca62c1d6u,
};

void sha1Init(sha1Ctx *ctx)
{
    /* Initial hash values H0..H4 (FIPS 180-4 §5.3.1): the fractional
     * parts of the first five square roots of the first five primes. */
    ctx->h[0] = 0x67452301u;
    ctx->h[1] = 0xefcdab89u;
    ctx->h[2] = 0x98badcfeu;
    ctx->h[3] = 0x10325476u;
    ctx->h[4] = 0xc3d2e1f0u;
    ctx->nbytes = 0;
    ctx->buflen = 0;
}

static void sha1Block(sha1Ctx *ctx, const u8 *p)
{
    u32 w[80];
    u32 a, b, c, d, e;
    int t;

    /* Load the 16 32-bit message words, big-endian. */
    for (t = 0; t < 16; t++)
        w[t] = ((u32)p[t * 4] << 24) | ((u32)p[t * 4 + 1] << 16) |
               ((u32)p[t * 4 + 2] << 8) | (u32)p[t * 4 + 3];
    /* Expand the schedule: W[i] = ROTL1(W[i-3] ^ W[i-8] ^ W[i-14] ^ W[i-16])
     * (FIPS 180-4 §6.1.2). Written as a true rotate, not `x + 1` — that
     * differs from a 1-bit left-rotation when bit 31 is set. */
    for (t = 16; t < 80; t++) {
        u32 x = w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16];
        w[t] = (x << 1) | (x >> 31);
    }

    a = ctx->h[0]; b = ctx->h[1]; c = ctx->h[2];
    d = ctx->h[3]; e = ctx->h[4];

    for (t = 0; t < 80; t++) {
        u32 f, tmp;
        if (t < 20)      f = (b & c) | (~b & d);
        else if (t < 40) f = b ^ c ^ d;
        else if (t < 60) f = (b & c) | (b & d) | (c & d);
        else             f = b ^ c ^ d;
        tmp = ((a << 5) | (a >> 27)) + f + e + sha1K[t / 20] + w[t];  /* ROTL5(a) */
        e = d;
        d = c;
        c = (b >> 2) | (b << 30);  /* ROTL30(B) */
        b = a;
        a = tmp;
    }

    ctx->h[0] += a;
    ctx->h[1] += b;
    ctx->h[2] += c;
    ctx->h[3] += d;
    ctx->h[4] += e;
}

void sha1Update(sha1Ctx *ctx, const void *data, u32 len)
{
    const u8 *p = (const u8 *)data;
    ctx->nbytes += (u64)len;
    while (len) {
        u32 n = SHA1_BLOCK - ctx->buflen;
        if (n > len)
            n = len;
        memcpy(ctx->buf + ctx->buflen, p, n);
        ctx->buflen += n;
        p += n;
        len -= n;
        if (ctx->buflen == SHA1_BLOCK) {
            sha1Block(ctx, ctx->buf);
            ctx->buflen = 0;
        }
    }
}

void sha1Final(sha1Ctx *ctx, u8 out[SHA1_DIGEST])
{
    /* Padding: 0x80, zeros, then the 64-bit BIG-endian message length in
     * bits (FIPS 180-4 §5.1.1). The pad buffer holds one or two blocks;
     * process every full block it ends up with. */
    u64 bits = ctx->nbytes * 8u;
    u8 pad[SHA1_BLOCK * 2];
    const u8 *pb = pad;
    int i, n = (int)ctx->buflen;

    for (i = 0; i < n; i++)
        pad[i] = ctx->buf[i];
    pad[n++] = 0x80;
    /* Zeros up to the 56-byte mark of the block, then the 8-byte length:
     * when the tail is >= 56 bytes the length spills into a second block. */
    while (n % SHA1_BLOCK != 56)
        pad[n++] = 0;
    for (i = 0; i < 8; i++)
        pad[n++] = (u8)(bits >> (56 - 8 * i));
    while (n >= SHA1_BLOCK) {
        sha1Block(ctx, pb);
        pb += SHA1_BLOCK;
        n -= SHA1_BLOCK;
    }

    for (i = 0; i < 5; i++) {
        out[i * 4]     = (u8)(ctx->h[i] >> 24);
        out[i * 4 + 1] = (u8)(ctx->h[i] >> 16);
        out[i * 4 + 2] = (u8)(ctx->h[i] >> 8);
        out[i * 4 + 3] = (u8)ctx->h[i];
    }
}

int sha1File(const char *path, u8 out[SHA1_DIGEST])
{
    FILE *f = fopen(path, "rb");
    sha1Ctx ctx;
    u8 chunk[64 * 1024];

    if (!f)
        return -1;
    sha1Init(&ctx);
    for (;;) {
        unsigned long long n =
            (unsigned long long)fread(chunk, 1, sizeof(chunk), f);
        if (n == 0)
            break;
        sha1Update(&ctx, chunk, (u32)n);
        if (n < (unsigned long long)sizeof(chunk))
            break;
    }
    int err = ferror(f);
    fclose(f);
    if (err)
        return -1;
    sha1Final(&ctx, out);
    return 0;
}

void sha1Hex(const u8 in[SHA1_DIGEST], char out[41])
{
    static const char hexd[] = "0123456789abcdef";
    int i;
    for (i = 0; i < SHA1_DIGEST; i++) {
        out[i * 2] = hexd[in[i] >> 4];
        out[i * 2 + 1] = hexd[in[i] & 15];
    }
    out[SHA1_DIGEST * 2] = 0;
}
