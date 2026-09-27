/* modpatch — apply a console-mod ROM patch (xdelta/VCDIFF, BPS or IPS) to a
 * base N64 ROM and write the patched ROM. Standalone tools_pc CLI, C2 of the
 * mod-loader plan (docs/dev/notes/MOD-LOADER-PLAN.md).
 *
 * The decoder (rompatch.c) is MIT, Copyright (c) 2022 Ryan Dwyer, from the
 * Perfect Dark PC port fork (perfect-dark-dabs-mod); copied with
 * attribution per AGENTS.md (the PD port is a standing reference).
 *
 * Usage:
 *   modpatch <base.rom> <patch.(xdelta|bps|ips)> <out.rom>
 *
 * Exit 0 on success (prints format + output size), 1 on error with the
 * decoder's reason. Later stages of the mod-loader pipeline (C1 table
 * extraction, C3 mod-directory override) consume the output ROM.
 */
#include <stdio.h>
#include <stdlib.h>
#include <PR/ultratypes.h>
#include "rompatch.h"

static u8 *readAll(const char *path, u32 *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "modpatch: cannot open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    u8 *buf = (u8 *) malloc((size_t) n + 1);
    if (!buf || n < 0 || fread(buf, 1, (size_t) n, f) != (size_t) n) {
        fprintf(stderr, "modpatch: cannot read %s\n", path);
        exit(1);
    }
    fclose(f);
    *len = (u32) n;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s <base.rom> <patch> <out.rom>\n", argv[0]);
        return 2;
    }
    u32 romlen, patchlen;
    u8 *rom = readAll(argv[1], &romlen);
    u8 *patch = readAll(argv[2], &patchlen);

    u8 *out = NULL;
    u32 outlen = 0;
    char err[256] = { 0 };
    s32 kind = rompatchApply(rom, romlen, patch, patchlen, &out, &outlen, err, sizeof(err));
    if (kind < 0) {
        fprintf(stderr, "modpatch: %s\n", err[0] ? err : "unknown error");
        return 1;
    }

    FILE *f = fopen(argv[3], "wb");
    if (!f || fwrite(out, 1, outlen, f) != outlen) {
        fprintf(stderr, "modpatch: cannot write %s\n", argv[3]);
        return 1;
    }
    fclose(f);
    printf("modpatch: %s applied: %u -> %u bytes\n",
           rompatchKindName(kind), romlen, outlen);
    return 0;
}
