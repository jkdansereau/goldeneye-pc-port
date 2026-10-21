/*
 * SHA-256 (FIPS 180-4) — written from the standard, no third-party code.
 * D1055: the co-op connect handshake carries the sha256 of the base ROM
 * file (file-level ROM identity). Mirrors port/src/sha1.c (same policy,
 * same host-stdio file helper).
 *
 * <stdio.h> is the host header (the decomp include path does not shadow
 * it); <string.h> would resolve to the decomp stub, so memcpy is
 * declared here the way the D38 notes in the other port files do.
 */

#include <stdio.h>

#include "platform.h"
#include "net/sha256.h"

extern void *memcpy(void *to, const void *from, unsigned long long n);

/* K[round/64], FIPS 180-4 §4.2.2: the first 32 bits of the fractional
 * parts of the cube roots of the first 64 primes. */
static const u32 netSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static u32 netSha256Ror(u32 x, int n)
{
    return (x >> n) | (x << (32 - n));
}

void netSha256Init(netSha256Ctx *ctx)
{
    /* Initial hash values H0..H7 (FIPS 180-4 §5.3.1): the first 32 bits
     * of the fractional parts of the square roots of the first 8 primes. */
    ctx->h[0] = 0x6a09e667u;
    ctx->h[1] = 0xbb67ae85u;
    ctx->h[2] = 0x3c6ef372u;
    ctx->h[3] = 0xa54ff53au;
    ctx->h[4] = 0x510e527fu;
    ctx->h[5] = 0x9b05688cu;
    ctx->h[6] = 0x1f83d9abu;
    ctx->h[7] = 0x5be0cd19u;
    ctx->nbytes = 0;
    ctx->buflen = 0;
}

static void netSha256Block(netSha256Ctx *ctx, const u8 *p)
{
    u32 w[64];
    u32 a, b, c, d, e, f, g, h;
    int t;

    /* Load the 16 32-bit message words, big-endian. */
    for (t = 0; t < 16; t++)
        w[t] = ((u32)p[t * 4] << 24) | ((u32)p[t * 4 + 1] << 16) |
               ((u32)p[t * 4 + 2] << 8) | (u32)p[t * 4 + 3];
    /* Expand the schedule: W[t] = s1(W[t-15]) + W[t-2] + s0(W[t-7]) +
     * W[t-16] (FIPS 180-4 §6.2.1). Written as true rotates. */
    for (t = 16; t < 64; t++) {
        u32 s0 = netSha256Ror(w[t - 15], 7) ^ netSha256Ror(w[t - 15], 18) ^
                 (w[t - 15] >> 3);
        u32 s1 = netSha256Ror(w[t - 2], 17) ^ netSha256Ror(w[t - 2], 19) ^
                 (w[t - 2] >> 10);
        w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }

    a = ctx->h[0]; b = ctx->h[1]; c = ctx->h[2]; d = ctx->h[3];
    e = ctx->h[4]; f = ctx->h[5]; g = ctx->h[6]; h = ctx->h[7];

    for (t = 0; t < 64; t++) {
        u32 S1 = netSha256Ror(e, 6) ^ netSha256Ror(e, 11) ^
                 netSha256Ror(e, 25);
        u32 ch = (e & f) ^ (~e & g);
        u32 T1 = h + S1 + ch + netSha256K[t] + w[t];
        u32 S0 = netSha256Ror(a, 2) ^ netSha256Ror(a, 13) ^
                 netSha256Ror(a, 22);
        u32 maj = (a & b) ^ (a & c) ^ (b & c);
        u32 T2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + T1;
        d = c;
        c = b;
        b = a;
        a = T1 + T2;
    }

    ctx->h[0] += a;
    ctx->h[1] += b;
    ctx->h[2] += c;
    ctx->h[3] += d;
    ctx->h[4] += e;
    ctx->h[5] += f;
    ctx->h[6] += g;
    ctx->h[7] += h;
}

void netSha256Update(netSha256Ctx *ctx, const void *data, u32 len)
{
    const u8 *p = (const u8 *)data;
    ctx->nbytes += (u64)len;
    while (len) {
        u32 n = NET_SHA256_BLOCK - ctx->buflen;
        if (n > len)
            n = len;
        memcpy(ctx->buf + ctx->buflen, p, n);
        ctx->buflen += n;
        p += n;
        len -= n;
        if (ctx->buflen == NET_SHA256_BLOCK) {
            netSha256Block(ctx, ctx->buf);
            ctx->buflen = 0;
        }
    }
}

void netSha256Final(netSha256Ctx *ctx, u8 out[NET_SHA256_DIGEST])
{
    /* Padding: 0x80, zeros, then the 64-bit BIG-endian message length in
     * bits (FIPS 180-4 §6.2.2). The pad buffer holds one or two blocks;
     * process every full block it ends up with. */
    u64 bits = ctx->nbytes * 8u;
    u8 pad[NET_SHA256_BLOCK * 2];
    const u8 *pb = pad;
    int i, n = (int)ctx->buflen;

    for (i = 0; i < n; i++)
        pad[i] = ctx->buf[i];
    pad[n++] = 0x80;
    /* Zeros up to the 56-byte mark of the block, then the 8-byte length:
     * when the tail is >= 56 bytes the length spills into a second block. */
    while (n % NET_SHA256_BLOCK != 56)
        pad[n++] = 0;
    for (i = 0; i < 8; i++)
        pad[n++] = (u8)(bits >> (56 - 8 * i));
    while (n >= NET_SHA256_BLOCK) {
        netSha256Block(ctx, pb);
        pb += NET_SHA256_BLOCK;
        n -= NET_SHA256_BLOCK;
    }

    for (i = 0; i < 8; i++) {
        out[i * 4]     = (u8)(ctx->h[i] >> 24);
        out[i * 4 + 1] = (u8)(ctx->h[i] >> 16);
        out[i * 4 + 2] = (u8)(ctx->h[i] >> 8);
        out[i * 4 + 3] = (u8)ctx->h[i];
    }
}

int netSha256File(const char *path, u8 out[NET_SHA256_DIGEST])
{
    FILE *f = fopen(path, "rb");
    netSha256Ctx ctx;
    u8 chunk[64 * 1024];

    if (!f)
        return -1;
    netSha256Init(&ctx);
    for (;;) {
        unsigned long long n =
            fread(chunk, 1, sizeof(chunk), f);
        if (n)
            netSha256Update(&ctx, chunk, (u32)n);
        if (n < sizeof(chunk))
            break;
    }
    netSha256Final(&ctx, out);
    fclose(f);
    return 0;
}

void netSha256Hex(const u8 in[NET_SHA256_DIGEST], char out[65])
{
    static const char hexdigits[] = "0123456789abcdef";
    int i;
    for (i = 0; i < NET_SHA256_DIGEST; i++) {
        out[i * 2] = hexdigits[in[i] >> 4];
        out[i * 2 + 1] = hexdigits[in[i] & 0x0f];
    }
    out[NET_SHA256_DIGEST * 2] = 0;
}
