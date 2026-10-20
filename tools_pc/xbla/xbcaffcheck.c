/*
 * Host check for port/src/xblacaff.c: opens a CAFF, enumerates textures and
 * writes each decoded RGBA (w*h*4 raw bytes) to <outdir>/<index>.rgba, plus a
 * manifest line per texture on stdout: index w h fmt swap mips gpulen.
 * Driven by xbcaffcheck.py (compares with x360tex.decode).
 *
 * Build (from the repo root, MSYS2 mingw64 gcc on PATH):
 *   gcc -O1 -Iport/include -o xbcaffcheck tools_pc/xbla/xbcaffcheck.c port/src/xblacaff.c -lz
 * Usage: xbcaffcheck <default.bin> <outdir>
 */
#include <stdio.h>
#include <stdlib.h>
#include "xblacaff.h"

int main(int argc, char **argv)
{
    struct XbCaff c;
    struct XbTex t;
    uint32_t cur = 0;
    char fn[1024];
    if (argc < 3) {
        fprintf(stderr, "usage: %s <default.bin> <outdir>\n", argv[0]);
        return 2;
    }
    if (!xbcaffOpen(&c, argv[1])) {
        fprintf(stderr, "cannot open CAFF %s\n", argv[1]);
        return 1;
    }
    while (xbtexNext(&c, &cur, &t)) {
        uint8_t *img = NULL;
        printf("%u %d %d %d %d %d %u %s\n", t.index, t.w, t.h, t.fmt, t.swap, t.mips, (unsigned)t.gpulen, t.gpu ? "gpu" : "nogpu");
        if (t.gpu && t.w > 0 && t.h > 0)
            img = xbtexDecode(t.gpu, t.gpulen, t.fmt, t.w, t.h, t.swap, t.mips);
        if (img) {
            FILE *f;
            snprintf(fn, sizeof(fn), "%s/%u.rgba", argv[2], t.index);
            f = fopen(fn, "wb");
            if (f) {
                fwrite(img, 1, (size_t)t.w * t.h * 4, f);
                fclose(f);
            }
            free(img);
        }
    }
    xbcaffFree(&c);
    return 0;
}
