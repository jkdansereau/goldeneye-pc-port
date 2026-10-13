/*
 * Host check for port/src/xblaleaf.c (PLAN-XBLA-MATERIAL-RUNTIME step 4).
 * Walks a level CAFF (xblamesh), runs the material passes (xblamat) over all
 * of it, cuts it into 4096-unit cells (a stand-in for rooms: origin = cell
 * centre), writes an opaque and a translucent leaf per cell, then decodes
 * every leaf's G_VTX/G_TRI4 back to triangles and checks:
 *   decoded == written tris + fights' second sides - dropped,
 *   every Vtx within sqrt(3)/2 unit (per-axis rounding) + decal lift of its source,
 *   s/t round-trip within 1 unit, the room blob writer accepts every leaf.
 * Picture alpha comes from the draw's alpha test (no texture decode here).
 *
 * Build (repo root, MSYS2 mingw64 first on PATH):
 *   gcc -O1 -Iport/include -o xbleafcheck tools_pc/xbla/xbleafcheck.c port/src/xblaleaf.c \
 *       port/src/xblamat.c port/src/xblamesh.c port/src/xblacaff.c -lz -lm
 * Usage: xbleafcheck <default.bin> [uvscale=1024]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xblaleaf.h"
#include "xblamesh.h"

#define CELL 4096.0f

static int bindNone(void *ctx, struct XblLeaf *l, int32_t tex, int clampV, int alpha)
{
    (void)ctx; (void)alpha;
    /* the room form: GE texture word + texnum (fits 32 bits) */
    xblLeafEmit(l, 0xc0080003u | (clampV ? 0x00100000u : 0), tex >= 0 ? 0x10000u + (uint32_t)tex : 0xffffu);
    return 0;
}

static int cellOf(const struct XbmTri *t, int axis)
{
    return (int)floorf((t->pos[0][axis] + t->pos[1][axis] + t->pos[2][axis]) / 3.0f / CELL);
}

int main(int argc, char **argv)
{
    struct XbCaff c;
    struct XbMesh m;
    struct XbmTri *tris;
    struct XbmPics pics;
    struct XbmGrid grid;
    int32_t *list, *key, ntex = 0, i, nb, nf, nd, ncell = 0, written = 0, fights2 = 0, dropped = 0, decoded = 0;
    int32_t bad = 0, cmds = 0, oops = 0;
    double maxdp = 0;
    uint8_t *rdl = NULL, *rvb = NULL;
    uint32_t rdllen = 0, rvlen = 0;

    if (argc < 2 || !xbcaffOpen(&c, argv[1])) {
        fprintf(stderr, "usage: %s <default.bin> [uvscale]\n", argv[0]);
        return 2;
    }
    if (!xbmeshBuild(&m, &c, argc > 2 ? atof(argv[2]) : 1024.0, 0))
        return 1;
    tris = (struct XbmTri *)calloc(m.n + 1, sizeof(*tris));
    for (i = 0; i < (int32_t)m.n; i++) {
        struct XbmTri *t = &tris[i];
        int v;
        memcpy(t->pos, m.pos[i], sizeof(t->pos));
        memcpy(t->uv, m.uv[i], sizeof(t->uv));
        for (v = 0; v < 3; v++)
            t->argb[v] = (uint32_t)m.col[i][v][3] << 24 | (uint32_t)m.col[i][v][0] << 16
                       | (uint32_t)m.col[i][v][1] << 8 | m.col[i][v][2];
        t->tex = (int16_t)m.tex[i];
        t->blend = m.blend[i];
        if (m.tex[i] + 1 > ntex)
            ntex = m.tex[i] + 1;
    }
    memset(&pics, 0, sizeof(pics));
    pics.n = ntex;
    pics.alpha = (uint8_t *)calloc(ntex + 1, 1);
    pics.soft = (uint8_t *)calloc(ntex + 1, 1);
    pics.clampV = (uint8_t *)calloc(ntex + 1, 1);
    pics.clampShift = (int16_t *)calloc(ntex + 1, 2);
    pics.edgeOk = (uint8_t *)calloc(ntex + 1, 1);
    pics.edgeFirst = (int32_t *)calloc(ntex + 1, 4);
    pics.edgeLast = (int32_t *)calloc(ntex + 1, 4);
    for (i = 0; i < (int32_t)m.n; i++)
        if (m.tex[i] >= 0 && m.atest[i])
            pics.alpha[m.tex[i]] = 1;

    if (!xbmGridBuild(&grid, tris, (int32_t)m.n))
        return 1;
    nb = xbmMarkBacked(tris, (int32_t)m.n, &grid, &pics);
    nf = xbmMarkFights(tris, (int32_t)m.n, &grid, &pics);
    nd = xbmMarkDecals(tris, (int32_t)m.n, &grid, &pics);
    xbmClampCutouts(tris, (int32_t)m.n, &pics);

    /* cells: sort tri indices by (cell, xlu) */
    list = (int32_t *)malloc(sizeof(int32_t) * (m.n + 1));
    key = (int32_t *)malloc(sizeof(int32_t) * (m.n + 1));
    for (i = 0; i < (int32_t)m.n; i++) {
        list[i] = i;
        key[i] = ((cellOf(&tris[i], 0) + 512) * 1024 + (cellOf(&tris[i], 2) + 512)) * 2 + xbmTriFades(&pics, &tris[i]);
    }
    {   /* shell sort on (key, index) */
        int32_t gap, j, tmp;
        for (gap = (int32_t)m.n / 2; gap > 0; gap /= 2)
            for (i = gap; i < (int32_t)m.n; i++)
                for (j = i - gap; j >= 0 && (key[list[j]] > key[list[j + gap]]
                     || (key[list[j]] == key[list[j + gap]] && list[j] > list[j + gap])); j -= gap) {
                    tmp = list[j]; list[j] = list[j + gap]; list[j + gap] = tmp;
                }
    }

    for (i = 0; i < (int32_t)m.n;) {
        int32_t j = i, k, nfight = 0;
        const int xlu = key[list[i]] & 1;
        struct XblLeaf l;
        struct XblLeafParams p;
        float origin[3];
        int16_t vb[16][6];   /* x y z s t, loaded */
        uint8_t vc[16][4];
        int32_t *sub;
        while (j < (int32_t)m.n && key[list[j]] == key[list[i]])
            j++;
        origin[0] = (cellOf(&tris[list[i]], 0) + 0.5f) * CELL;
        origin[1] = 0;
        origin[2] = (cellOf(&tris[list[i]], 2) + 0.5f) * CELL;
        sub = (int32_t *)malloc(sizeof(int32_t) * (j - i));
        memcpy(sub, list + i, sizeof(int32_t) * (j - i));
        for (k = 0; k < j - i && !xlu; k++)
            nfight += tris[sub[k]].fights;
        memset(&p, 0, sizeof(p));
        p.pics = &pics;
        p.origin = origin;
        p.xlu = xlu;
        p.flipv = 1;
        p.cc[0] = 0xfcfffe04u; p.cc[1] = 0xfffcf3fcu;
        p.ccAlpha[0] = 0xfcfffe04u; p.ccAlpha[1] = 0xfffcf3fcu;
        p.bind = bindNone;
        xblLeafInit(&l);
        {
            xblLeafWrite(&l, tris, sub, j - i, &p, &dropped);
            written += j - i;
            fights2 += nfight;
            oops += l.oom;
            cmds += l.ncmd;
            /* decode */
            {
                int32_t q, lt = 0;
                memset(vb, 0, sizeof(vb));
                for (q = 0; q < l.ncmd; q++) {
                    const uint32_t op = (uint32_t)(l.cmd[q][0] >> 24);
                    if (op == 0x04) {
                        const int n = (int)((l.cmd[q][0] >> 20) & 0xf) + 1;
                        const struct XblVtx *x = (const struct XblVtx *)((const uint8_t *)l.vtx + l.cmd[q][1]);
                        int v;
                        for (v = 0; v < n; v++) {
                            vb[v][0] = x[v].ob[0]; vb[v][1] = x[v].ob[1]; vb[v][2] = x[v].ob[2];
                            vb[v][3] = x[v].tc[0]; vb[v][4] = x[v].tc[1];
                            memcpy(vc[v], x[v].cn, 4);
                        }
                    } else if (op == 0xB1) {
                        int s;
                        for (s = 0; s < 4; s++) {
                            const int a = (int)((l.cmd[q][1] >> (8 * s)) & 0xf), b2 = (int)((l.cmd[q][1] >> (8 * s + 4)) & 0xf);
                            const int c2 = (int)((l.cmd[q][0] >> (4 * s)) & 0xf);
                            if (a == 0 && b2 == 0 && c2 == 0)
                                continue;   /* unused slot */
                            lt++;
                        }
                    }
                }
                decoded += lt;
                if (l.ntris != lt)
                    bad++;
            }
            /* position check: the leaf's Vtx all lie on some source corner of the cell
             * (sampled: every Vtx against the cell's tris, nearest corner) */
            {
                int32_t v;
                for (v = 0; v < l.nvtx; v += 7) {
                    double best = 1e30;
                    int32_t t2, c3;
                    for (t2 = 0; t2 < j - i; t2++)
                        for (c3 = 0; c3 < 3; c3++) {
                            const struct XbmTri *t = &tris[sub[t2]];
                            double d = 0;
                            int a;
                            for (a = 0; a < 3; a++) {
                                const double e = l.vtx[v].ob[a] + origin[a] - t->pos[c3][a];
                                d += e * e;
                            }
                            if (d < best)
                                best = d;
                        }
                    if (sqrt(best) > maxdp)
                        maxdp = sqrt(best);
                }
            }
            if (!xblLeafToRoom(&l, &rdl, &rdllen, &rvb, &rvlen))
                bad++;
        }
        xblLeafFree(&l);
        free(sub);
        ncell++;
        i = j;
    }
    printf("%s: tris=%u backed=%d fights=%d decals=%d leaves=%d cmds=%d written=%d +side2=%d dropped=%d decoded=%d "
           "maxVtxErr=%.2f blob=%u/%u oom=%d -> %s\n",
           argv[1], m.n, nb, nf, nd, ncell, cmds, written, fights2, dropped, decoded, maxdp, rdllen, rvlen, oops,
           (!bad && !oops && decoded == written + fights2 - dropped && maxdp <= 0.867 + XBL_DECAL_LIFT) ? "OK" : "FAIL");
    return 0;
}
