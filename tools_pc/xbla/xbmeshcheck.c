/*
 * Host check for port/src/xblamesh.c: walks a CAFF rendergraph and writes raw
 * little-endian arrays to <outdir>: pos.f32 uv.f32 col.u8 tex.i32 blend.u8
 * draw.u32 water.u8 atest.u16 (triangle count on stdout). Driven by xbmeshcheck.py.
 *
 * Build (from the repo root, MSYS2 mingw64 gcc on PATH):
 *   gcc -O1 -Iport/include -o xbmeshcheck tools_pc/xbla/xbmeshcheck.c port/src/xblamesh.c port/src/xblacaff.c -lz -lm
 * Usage: xbmeshcheck <default.bin> <uvscale> <outdir>
 */
#include <stdio.h>
#include <stdlib.h>
#include "xblamesh.h"

static void dump(const char *dir, const char *nm, const void *p, size_t sz, size_t n)
{
    char fn[1024];
    FILE *f;
    snprintf(fn, sizeof fn, "%s/%s", dir, nm);
    f = fopen(fn, "wb");
    if (f) {
        if (n)
            fwrite(p, sz, n, f);
        fclose(f);
    }
}

int main(int argc, char **argv)
{
    struct XbCaff c;
    struct XbMesh m;
    if (argc < 4) {
        fprintf(stderr, "usage: %s <default.bin> <uvscale> <outdir>\n", argv[0]);
        return 2;
    }
    if (!xbcaffOpen(&c, argv[1])) {
        fprintf(stderr, "cannot open CAFF\n");
        return 1;
    }
    if (!xbmeshBuild(&m, &c, atof(argv[2]), argc > 4 ? atoi(argv[4]) : XBMESH_WATER)) {
        fprintf(stderr, "build failed\n");
        return 1;
    }
    printf("%u\n", m.n);
    dump(argv[3], "pos.f32", m.pos, sizeof(float) * 9, m.n);
    dump(argv[3], "uv.f32", m.uv, sizeof(float) * 6, m.n);
    dump(argv[3], "col.u8", m.col, 12, m.n);
    dump(argv[3], "tex.i32", m.tex, 4, m.n);
    dump(argv[3], "blend.u8", m.blend, 1, m.n);
    dump(argv[3], "draw.u32", m.draw, 4, m.n);
    dump(argv[3], "water.u8", m.water, 1, m.n);
    dump(argv[3], "atest.u16", m.atest, 2, m.n);
    dump(argv[3], "mask.i32", m.mask, 4, m.n);
    dump(argv[3], "maskuv.f32", m.maskuv, 24, m.n);
    dump(argv[3], "maskalpha.u8", m.maskalpha, 3, m.n);
    {
        /* D933: the draw list as rows of 5 u32 (pc, tex, vs, blend, atest) */
        uint32_t *rows = (uint32_t *)malloc((m.ndraws ? m.ndraws : 1) * 20);
        uint32_t i;
        for (i = 0; rows && i < m.ndraws; i++) {
            rows[i * 5 + 0] = m.draws[i].pc;
            rows[i * 5 + 1] = (uint32_t)m.draws[i].tex;
            rows[i * 5 + 2] = m.draws[i].vs;
            rows[i * 5 + 3] = m.draws[i].blend;
            rows[i * 5 + 4] = m.draws[i].atest;
        }
        if (rows)
            dump(argv[3], "drawlist.u32", rows, 20, m.ndraws);
        free(rows);
    }
    dump(argv[3], "glass.u8", m.glass, 1, m.nglass);
    dump(argv[3], "vbo.u32", m.vbo, 4, m.n);
    dump(argv[3], "vi.u32", m.vi, 12, m.n);
    dump(argv[3], "sphere.u8", m.sphere, 1, m.n);
    dump(argv[3], "bone.i16", m.bone, 6, m.n);
    dump(argv[3], "bind.f32", m.bind, 12, (size_t)m.nbones);
    dump(argv[3], "bone4.i16", m.bone4, 24, m.n);
    dump(argv[3], "bonenames.c32", m.bonename, 32, (size_t)m.nbonenames);
    dump(argv[3], "weight4.u8", m.weight4, 12, m.n);
    xbmeshFree(&m);
    xbcaffFree(&c);
    return 0;
}
