/*
 * Host check for port/src/xblalevel.c (step 6a): walks a CAFF with
 * xblamesh.c, reads the N64 file-rooms file xblevelcheck.py writes
 * (nrooms i32, then nrooms*3 f32 room positions, then a triangle count i32,
 * then per triangle room i32 + 9 f32), builds XblvFile, runs Dab's build()
 * order (gebeanstage.c): takeBackdrop :2184, bean grid :3104, deal +
 * far-triangle move + lists :3115-3203, hidden-room test :3197-3225.
 * Writes raw little-endian arrays to <outdir>: room.u16 (the final room of
 * each triangle after takeBackdrop), room_dealt.u16 (the deal loop's room,
 * before the move step), backdrop_tex.i16 (the picture of each backdrop
 * triangle: takeBackdrop's first, then the deal's farOff), hidden.u8.
 * Prints the counts on stdout.
 *
 * Build (from the repo root, MSYS2 mingw64 gcc on PATH):
 *   gcc -O1 -Iport/include -o xblevelcheck tools_pc/xbla/xblevelcheck.c \
 *       port/src/xblalevel.c port/src/xblamat.c port/src/xblamesh.c \
 *       port/src/xblacaff.c -lz -lm
 * Usage: xblevelcheck <default.bin> <uvscale> <rooms.bin> <outdir> [scale]
 * (scale: the level row's Bean -> bg units, default 1 = Dam)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xblamesh.h"
#include "xblamat.h"
#include "xblalevel.h"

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

/* xblvHidden's fileTris(): room r's file triangles, every one as read (Dab
 * re-walks the room's display lists, fileRoomTrianglesEach). Not the grid:
 * xbmGridAdd skips a triangle spanning more than 4096 cells. */
struct file_tris { int32_t n; int32_t *room; float *v; };

static void file_tris_cb(void *ctx, int32_t r, void (*fn)(void *arg, const float v[3][3]), void *arg)
{
    const struct file_tris *ft = ctx;

    for (int32_t i = 0; i < ft->n; i++)
        if (ft->room[i] == r)
            fn(arg, (const float (*)[3])(ft->v + (size_t)i * 9));
}

int main(int argc, char **argv)
{
    struct XbCaff c;
    struct XbMesh m;
    struct XbmTri *tris;
    struct XblvFile f;
    struct XblvBackdrop bd = { 0 };
    struct XblvDeal deal = { 0 };
    struct XbmGrid bean;
    uint8_t *hidden;
    struct file_tris ft = { 0 };
    int32_t n, kept, taken, dealt, withtris, nhidden;
    FILE *rf;

    if (argc < 5) {
        fprintf(stderr, "usage: %s <default.bin> <uvscale> <rooms.bin> <outdir> [scale]\n", argv[0]);
        return 2;
    }

    const float scale = argc > 5 ? (float)atof(argv[5]) : 1.0f;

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

        // the level row's scale, as xblalevelgame.c build() applies it (offset 0: Dab's fits have none)
        for (int32_t v = 0; v < 3; v++)
            for (int32_t k = 0; k < 3; k++)
                t->pos[v][k] = m.pos[i][v][k] * scale;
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
    }

    rf = fopen(argv[3], "rb");
    if (!rf) {
        fprintf(stderr, "cannot read %s\n", argv[3]);
        return 1;
    }
    {
        int32_t nrooms, ntris, room;
        float v[9];

        if (fread(&nrooms, 4, 1, rf) != 1 || nrooms < 2) {
            fprintf(stderr, "bad rooms file\n");
            return 1;
        }
        if (!xblvFileInit(&f, nrooms)) {
            fprintf(stderr, "xblvFileInit failed\n");
            return 1;
        }
        if (fread(f.pos, 4, (size_t)3 * nrooms, rf) != (size_t)3 * nrooms) {
            fprintf(stderr, "bad room positions\n");
            return 1;
        }
        if (fread(&ntris, 4, 1, rf) != 1 || ntris < 0) {
            fprintf(stderr, "bad triangle count\n");
            return 1;
        }
        ft.room = malloc(sizeof(int32_t) * (ntris + 1));
        ft.v = malloc(sizeof(float) * 9 * (ntris + 1));
        if (!ft.room || !ft.v) {
            fprintf(stderr, "out of memory\n");
            return 1;
        }
        for (int32_t i = 0; i < ntris; i++) {
            if (fread(&room, 4, 1, rf) != 1 || fread(v, 4, 9, rf) != 9) {
                fprintf(stderr, "bad triangle %d\n", i);
                return 1;
            }
            xblvFileAddTri(&f, room, (const float (*)[3])v);
            ft.room[ft.n] = room;
            memcpy(ft.v + (size_t)ft.n * 9, v, sizeof(v));
            ft.n++;
        }
        xblvFileFinish(&f);
    }
    fclose(rf);

    kept = xblvTakeBackdrop(tris, n, &f, &bd);
    taken = n - kept;

    if (!xbmGridBuild(&bean, tris, kept)) {
        fprintf(stderr, "grid build failed\n");
        return 1;
    }
    if (!xblvDeal(tris, kept, &f, &bd, &deal)) {
        fprintf(stderr, "deal failed\n");
        return 1;
    }
    hidden = calloc(f.nrooms > 0 ? f.nrooms : 1, 1);
    nhidden = xblvHidden(&f, &deal, &bean, file_tris_cb, &ft, hidden);

    dealt = withtris = 0;
    for (int32_t r = 1; r < f.nrooms; r++) {
        dealt += deal.listlen[r];
        withtris += deal.listlen[r] > 0;
    }

    {
        uint16_t *rooms = malloc(2 * (kept > 0 ? kept : 1));

        for (int32_t i = 0; i < kept; i++)
            rooms[i] = tris[i].room;
        dump(argv[4], "room.u16", rooms, 2, kept);
        free(rooms);
    }
    dump(argv[4], "room_dealt.u16", deal.pre, 2, kept);
    {
        int16_t *bdtex = malloc(2 * (bd.num > 0 ? bd.num : 1));

        for (int32_t i = 0; i < bd.num; i++)
            bdtex[i] = bd.tris[i].tex;
        dump(argv[4], "backdrop_tex.i16", bdtex, 2, bd.num);
        free(bdtex);
    }
    dump(argv[4], "hidden.u8", hidden, 1, f.nrooms);

    printf("tris_in=%d taken=%d dealt=%d moved=%d faroff=%d rooms_with_tris=%d hidden=%d\n",
        n, taken, dealt, deal.moved, deal.farOff, withtris, nhidden);

    return 0;
}
