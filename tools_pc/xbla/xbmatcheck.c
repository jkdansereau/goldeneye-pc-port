/*
 * Host check for port/src/xblamat.c: walks a CAFF with xblamesh.c, fills
 * XbmTri, reads a picture-class file written by xbmatcheck.py (line 1: the
 * picture count; then one "o alpha soft edgeOk edgeFirst edgeLast" line per
 * referenced picture), runs Dab's build() passes in order (gebeanstage.c:
 * clampCutouts 3071, then grid 3104-3105, markBacked/markFights/markDecals,
 * compareTex sort 1312-1314) and writes raw little-endian arrays to <outdir>:
 * decal.u8 backed.u8 fights.u8 fades.u8 clampv.u8 clampshift.i16
 * sortlist.i32 (the counts on stdout).
 *
 * Build (from the repo root, MSYS2 mingw64 gcc on PATH):
 *   gcc -O1 -Iport/include -o xbmatcheck tools_pc/xbla/xbmatcheck.c \
 *       port/src/xblamat.c port/src/xblamesh.c port/src/xblacaff.c -lz -lm
 * Usage: xbmatcheck <default.bin> <uvscale> <pics.txt> <outdir>
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xblamesh.h"
#include "xblamat.h"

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
    struct XbmTri *tris;
    struct XbmPics p;
    struct XbmGrid g;
    int32_t *list;
    uint8_t *fades;
    uint8_t *cv;
    uint8_t *decal,
            *backed,
            *fights;
    int32_t n;

    if (argc < 5) {
        fprintf(stderr, "usage: %s <default.bin> <uvscale> <pics.txt> <outdir>\n", argv[0]);
        return 2;
    }

    if (!xbcaffOpen(&c, argv[1])) {
        fprintf(stderr, "cannot open CAFF\n");
        return 1;
    }
    if (!xbmeshBuild(&m, &c, atof(argv[2]), XBMESH_WATER)) {
        fprintf(stderr, "build failed\n");
        return 1;
    }

    n = (int32_t)m.n;
    tris = calloc(n > 0 ? n : 1, sizeof(*tris));
    for (int32_t i = 0; i < n; i++) {
        struct XbmTri *t = &tris[i];

        memcpy(t->pos, m.pos[i], sizeof(t->pos));
        memcpy(t->uv, m.uv[i], sizeof(t->uv));
        for (int32_t k = 0; k < 3; k++) {
            // xblamesh.h: col is R,G,B,A (file bytes are A B G R)
            t->argb[k] = (uint32_t)m.col[i][k][3] << 24 | (uint32_t)m.col[i][k][0] << 16
                | (uint32_t)m.col[i][k][1] << 8 | m.col[i][k][2];
        }
        if (m.tex[i] < -32768 || m.tex[i] > 32767) {
            fprintf(stderr, "texture ordinal %d does not fit XbmTri.tex (int16)\n", m.tex[i]);
            return 1;
        }
        t->tex = (int16_t)m.tex[i];
        t->room = 0;
        t->blend = m.blend[i];
    }

    // The picture-class file (xbmatcheck.py); the arrays' the caller's
    // gebeanstage.c:112-117, n entries, indexed by texture ordinal
    p.n = 0;
    p.alpha = p.soft = p.clampV = p.edgeOk = NULL;
    p.clampShift = NULL;
    p.edgeFirst = p.edgeLast = NULL;
    {
        FILE *f = fopen(argv[3], "r");
        int32_t v[6];

        if (!f || !fscanf(f, "%d", &p.n) || p.n <= 0) {
            fprintf(stderr, "cannot read %s\n", argv[3]);
            return 1;
        }
        p.alpha = calloc(p.n, 1);
        p.soft = calloc(p.n, 1);
        p.clampV = calloc(p.n, 1);      // gebeanstage.c:3021 zeroes them before
        p.edgeOk = calloc(p.n, 1);      // clampCutouts
        p.clampShift = calloc(p.n, sizeof(int16_t));
        p.edgeFirst = calloc(p.n, sizeof(int32_t));
        p.edgeLast = calloc(p.n, sizeof(int32_t));
        while (fscanf(f, "%d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) {
            if (v[0] < 0 || v[0] >= p.n)
                continue;
            p.alpha[v[0]] = v[1];
            p.soft[v[0]] = v[2];
            p.edgeOk[v[0]] = v[3];
            p.edgeFirst[v[0]] = v[4];
            p.edgeLast[v[0]] = v[5];
        }
        fclose(f);
    }

    if (!xbmGridBuild(&g, tris, n)) {
        fprintf(stderr, "grid build failed\n");
        return 1;
    }

    // Dab's build() order (gebeanstage.c:3071-3108): the cut-outs' t-clamp
    // first, then the grid and the three marks
    xbmClampCutouts(tris, n, &p);
    {
        const int32_t nbacked = xbmMarkBacked(tris, n, &g, &p);
        const int32_t nfights = xbmMarkFights(tris, n, &g, &p);
        const int32_t ndecals = xbmMarkDecals(tris, n, &g, &p);
        int32_t fadesn = 0, clampv = 0;

        fades = calloc(n > 0 ? n : 1, 1);
        decal = calloc(n > 0 ? n : 1, 1);
        backed = calloc(n > 0 ? n : 1, 1);
        fights = calloc(n > 0 ? n : 1, 1);
        for (int32_t i = 0; i < n; i++) {
            decal[i] = tris[i].decal;
            backed[i] = tris[i].backed;
            fights[i] = tris[i].fights;
            fades[i] = xbmTriFades(&p, &tris[i]);
            fadesn += fades[i];
        }
        for (int32_t t = 0; t < p.n; t++) {
            clampv += p.clampV[t];
        }
        cv = p.clampV;

        // the opaque leaf's leaf order (writeLeaf() with xlu 0)
        list = malloc(sizeof(*list) * (n > 0 ? n : 1));
        for (int32_t i = 0; i < n; i++) {
            list[i] = i;
        }
        xbmSort(tris, &p, list, n, 1);

        printf("tris=%d decal=%d backed=%d fights=%d fades=%d clampv=%d pics=%d\n",
               n, ndecals, nbacked, nfights, fadesn, clampv, p.n);

        dump(argv[4], "decal.u8", decal, 1, n);
        dump(argv[4], "backed.u8", backed, 1, n);
        dump(argv[4], "fights.u8", fights, 1, n);
        dump(argv[4], "fades.u8", fades, 1, n);
        dump(argv[4], "clampv.u8", cv, 1, p.n);
        dump(argv[4], "clampshift.i16", p.clampShift, 2, p.n);
        dump(argv[4], "sortlist.i32", list, 4, n);
    }

    xbmGridFree(&g);
    free(tris);
    xbmeshFree(&m);
    xbcaffFree(&c);
    return 0;
}
