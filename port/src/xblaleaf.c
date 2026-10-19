/*
 * XBLA leaf display lists: see port/include/xblaleaf.h. Port of
 * perfect-dark-dabs-mod port/src/gebeanstage.c (MIT, Dab) batch +
 * writeLeaf(), gebeanstage.c:925-1030 and 1289-1560.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "xblaleaf.h"

/* The N64 include/stdlib.h + math.h shadow the host ones here (see pngread.c). */
extern void *realloc(void *ptr, size_t size);
extern void free(void *ptr);
extern float roundf(float);
extern float floorf(float);
extern float sqrtf(float);

/* F3D opcodes / bits (GE's gbi.h; no game headers here) */
#define OP_VTX 0x04
#define OP_TRI4 0xB1
#define OP_ENDDL 0xB8
#define OP_SETOTHERMODE_L 0xB9
#define OP_CLEARGEOMETRYMODE 0xB6
#define OP_SETGEOMETRYMODE 0xB7
#define OP_PIPESYNC 0xE7
#define OP_SETDEPTHBIAS_EXT 0x48   /* port/fast3d/gbiex.h G_SETDEPTHBIAS_EXT */
#define CULL_FRONT 0x1000
#define CULL_BACK 0x2000

/* Render modes, gebeanstage.c:1376-1385 (cycle 1 G_RM_PASS: the fog swap's) */
#define RM_SOLID 0x0c182078u        /* AA_ZB_OPA_SURF */
#define RM_CUTOUT 0x0c183078u       /* + CVG_X_ALPHA: the texture edge */
#define RM_XLU 0x0c184dd8u          /* AA_ZB_XLU_SURF */
#define RM_DECAL_OPA 0x00552d78u    /* G_RM_AA_ZB_OPA_DECAL | ..2 | Z_UPD */
#define RM_DECAL_XLU 0x00504dd8u    /* G_RM_AA_ZB_XLU_DECAL | ..2 */
#define RM_CYCLE1 0xcccc0000u

struct batch {
    struct XblVtx v[XBL_BATCHVERTS];
    int32_t numv;
    uint8_t tris[64][3];
    int32_t numtris;
    float shiftu, shiftv;
    int32_t shifted;
};

void xblLeafInit(struct XblLeaf *l)
{
    memset(l, 0, sizeof(*l));
}

void xblLeafFree(struct XblLeaf *l)
{
    free(l->cmd);
    free(l->vtx);
    memset(l, 0, sizeof(*l));
}

void xblLeafEmit(struct XblLeaf *l, uintptr_t w0, uintptr_t w1)
{
    if (l->ncmd >= l->capcmd) {
        int32_t cap = l->capcmd ? l->capcmd * 2 : 256;
        uintptr_t (*n)[2] = (uintptr_t (*)[2])realloc(l->cmd, sizeof(*n) * (size_t)cap);
        if (!n) {
            l->oom = 1;
            return;
        }
        l->cmd = n;
        l->capcmd = cap;
    }
    l->cmd[l->ncmd][0] = w0;
    l->cmd[l->ncmd][1] = w1;
    l->ncmd++;
}

static void leafAddVtx(struct XblLeaf *l, const struct XblVtx *v)
{
    if (l->nvtx >= l->capvtx) {
        int32_t cap = l->capvtx ? l->capvtx * 2 : 1024;
        struct XblVtx *n = (struct XblVtx *)realloc(l->vtx, sizeof(*n) * (size_t)cap);
        if (!n) {
            l->oom = 1;
            return;
        }
        l->vtx = n;
        l->capvtx = cap;
    }
    l->vtx[l->nvtx++] = *v;
}

/* gebeanstage.c:973 batchFlush; G_VTX w1 = byte offset in the leaf's Vtx */
static void batchFlush(struct XblLeaf *l, struct batch *b)
{
    const uintptr_t offset = (uintptr_t)l->nvtx * sizeof(struct XblVtx);
    int32_t i, k;

    if (b->numv == 0)
        return;
    for (i = 0; i < b->numv; i++)
        leafAddVtx(l, &b->v[i]);
    xblLeafEmit(l, ((uintptr_t)OP_VTX << 24) | ((uintptr_t)(b->numv - 1) << 20) | (uintptr_t)(b->numv * 16), offset);
    for (i = 0; i < b->numtris; i += 4) {
        uintptr_t w0 = (uintptr_t)OP_TRI4 << 24, w1 = 0;
        for (k = 0; k < 4 && i + k < b->numtris; k++) {
            w1 |= (uintptr_t)b->tris[i + k][0] << (k * 8);
            w1 |= (uintptr_t)b->tris[i + k][1] << (k * 8 + 4);
            w0 |= (uintptr_t)b->tris[i + k][2] << (k * 4);
        }
        xblLeafEmit(l, w0, w1);
    }
    l->ntris += b->numtris;
    b->numv = 0;
    b->numtris = 0;
    b->shifted = 0;
}

static int32_t batchFind(const struct batch *b, const struct XblVtx *v)
{
    int32_t i;
    for (i = 0; i < b->numv; i++)
        if (memcmp(&b->v[i], v, sizeof(*v)) == 0)
            return i;
    return -1;
}

static int clampS16(float f, int16_t *out)
{
    const float r = roundf(f);
    if (r < -32768.0f || r > 32767.0f)
        return 0;
    *out = (int16_t)r;
    return 1;
}

static float triUvMiddle(const struct XbmTri *t, int axis)   /* gebeanstage.c:1192 */
{
    float lo = t->uv[0][axis], hi = lo;
    int k;
    for (k = 1; k < 3; k++) {
        lo = t->uv[k][axis] < lo ? t->uv[k][axis] : lo;
        hi = t->uv[k][axis] > hi ? t->uv[k][axis] : hi;
    }
    return (lo + hi) * 0.5f;
}

static float triNormal(const struct XbmTri *t, float *n)    /* gebeanstage.c:1757 */
{
    float e1[3], e2[3], len;
    int k;
    for (k = 0; k < 3; k++) {
        e1[k] = t->pos[1][k] - t->pos[0][k];
        e2[k] = t->pos[2][k] - t->pos[0][k];
    }
    n[0] = e1[1] * e2[2] - e1[2] * e2[1];
    n[1] = e1[2] * e2[0] - e1[0] * e2[2];
    n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len > 0) {
        n[0] /= len;
        n[1] /= len;
        n[2] /= len;
    }
    return len;
}

static void setOtherModeL(struct XblLeaf *l, int shift, int len, uint32_t bits)
{
    xblLeafEmit(l, ((uintptr_t)OP_SETOTHERMODE_L << 24) | ((uintptr_t)shift << 8) | (uintptr_t)len, bits);
}

/* The whole word for a room; for a prop only the fields fast3d reads that
 * the mode changes (bits 3-15 and cycle 2's blender), so the node's cycle-1
 * fog blender stays as the game set it */
static void renderMode(struct XblLeaf *l, const struct XblLeafParams *p, uint32_t mode)
{
    if (!p->propModes) {
        setOtherModeL(l, 3, 29, mode);
        return;
    }
    setOtherModeL(l, 3, 13, mode & 0xfff8u);
    setOtherModeL(l, 16, 2, mode & (3u << 16));
    setOtherModeL(l, 20, 2, mode & (3u << 20));
    setOtherModeL(l, 24, 2, mode & (3u << 24));
    setOtherModeL(l, 28, 2, mode & (3u << 28));
}

int xblLeafWrite(struct XblLeaf *l, const struct XbmTri *tris, int32_t *list, int32_t num,
                 const struct XblLeafParams *p, int32_t *dropped)
{
    static const float zero[3] = { 0, 0, 0 };
    const float *roompos = p->origin ? p->origin : zero;
    const float vs = p->vscale > 0.0f ? p->vscale : 1.0f;   /* D1009: whole-number s16 corners at a finer unit */
    const int xlu = p->xlu;
    struct batch b;
    int32_t curtex = -2, curdecal = -1, curalpha = -1, curnofog = 0, curbacked = -1;
    /* Dab starts at -1 (the room's culling) for the solid pictures: a room
     * leaf leaves them to bg.c's per-room cull (D921, xblaLevelRoomCull: both
     * sides from inside the level, backs culled when an authored camera is
     * outside it). A prop leaf clears both first (the model's own state). A
     * two-faced sheet turns back-culling on either way. */
    int32_t curcull = p->propModes ? 0 : -1;
    int32_t numfights = 0, i, side;
    float ss = XBL_TILE_SCALE, ts = XBL_TILE_SCALE;

    if (num == 0)
        return 0;
    for (i = 0; i < num && !xlu; i++)
        numfights += tris[list[i]].fights;

    xbmSort(tris, p->pics, list, num, !xlu);
    memset(&b, 0, sizeof(b));

    xblLeafEmit(l, (uintptr_t)OP_PIPESYNC << 24, 0);
    if (!p->propModes) {
        /* A room sets its own othermode-H, as Dab's leaf does (gebeanstage.c:
         * 1319-1335): rooms are drawn one after another and would otherwise
         * inherit the previous room's cycle type, LOD, detail, filter and TLUT.
         * Deltas: G_TL_TILE, not Dab's G_TL_LOD (the stand-ins have no mips;
         * the offline emit's fix, emit.py), and TLUT off (Dab's 0xC0 texture
         * word sets it; the stand-in binder has none). */
        xblLeafEmit(l, 0xBA001402u, 0x00100000u);   /* G_CYC_2CYCLE */
        xblLeafEmit(l, 0xBA001001u, 0x00000000u);   /* G_TL_TILE */
        xblLeafEmit(l, 0xBA001102u, 0x00000000u);   /* G_TD_CLAMP */
        xblLeafEmit(l, 0xBA000C02u, 0x00002000u);   /* G_TF_BILERP */
        xblLeafEmit(l, 0xBA000E02u, 0x00000000u);   /* G_TT_NONE */
        xblLeafEmit(l, 0xFB000000u, 0x000000FFu);   /* env colour, read by the alpha combiner */
        /* gebeanstage.c:1320: the leaf's render mode up front; the translucent
         * leaf sets none per picture (only the nofog swap), so without this it
         * drew in the previous room's mode */
        renderMode(l, p, xlu ? (p->rmodes ? p->rmodes[XBL_RM_XLU] : RM_XLU)
                             : (p->rmodes ? p->rmodes[XBL_RM_SOLID] : RM_SOLID));
    }
    if (p->propModes)
        xblLeafEmit(l, (uintptr_t)OP_CLEARGEOMETRYMODE << 24, CULL_FRONT | CULL_BACK);

    /* Side 0 is every triangle, side 1 the backs of those that fight another
     * face back to back (xbmMarkFights): culled to their backs and pushed away
     * from the eye, so a face turned to the camera is always drawn over the
     * back of the one it shares its plane with (gebeanstage.c:1337-1356) */
    for (side = 0; side < (numfights ? 2 : 1); side++) {
        if (side == 1) {
            batchFlush(l, &b);
            memset(&b, 0, sizeof(b));
            curtex = -2;
            curdecal = -1;
            curalpha = -1;
            curbacked = -1;
            curcull = 0;
            xblLeafEmit(l, (uintptr_t)OP_CLEARGEOMETRYMODE << 24, CULL_BACK);
            xblLeafEmit(l, (uintptr_t)OP_SETGEOMETRYMODE << 24, CULL_FRONT);
            xblLeafEmit(l, (uintptr_t)OP_SETDEPTHBIAS_EXT << 24, XBL_FIGHT_DEPTH_BIAS);
        }

        for (i = 0; i < num; i++) {
            const struct XbmTri *t = &tris[list[i]];
            const int clampv = t->tex >= 0 && p->pics->clampV[t->tex];
            const int clampu = t->tex >= 0 && p->pics->clampU && p->pics->clampU[t->tex];   /* D938 */
            struct XblVtx rv[3];
            float lift[3];
            uint8_t idx[3];
            int ok = 1, need = 0, pass, k;

            if (side == 1 && !t->fights)
                continue;

            /* compared whole in batchFind, padding and all */
            memset(rv, 0, sizeof(rv));

            if (t->tex != curtex || t->decal != curdecal || t->nofog != curnofog || xbmTriCulled(t) != curbacked) {
                const int alpha = xlu || xbmTexHasAlpha(p->pics, t->tex);

                batchFlush(l, &b);

                if (alpha != curalpha || t->decal != curdecal || t->nofog != curnofog) {
                    if (alpha != curalpha) {
                        const uint32_t *cc = alpha ? p->ccAlpha : p->cc;
                        xblLeafEmit(l, cc[0], cc[1]);
                    }
                    /* gebeanstage.c:1363-1393: a cut-out in the opaque leaf is a
                     * texture edge (CVG_X_ALPHA); a decal takes the decal modes
                     * (ZMODE_DEC) and a solid one writes depth too; no fog where
                     * GoldenEye draws the surface without (cycle 1 all zeros) */
                    if (!xlu || t->nofog != curnofog) {
                        /* p->rmodes: the caller's words for the same five
                         * cases (GE rooms: the keys of GoldenEye's fog LUT) */
                        const uint32_t *rm = p->rmodes;
                        uint32_t mode = xlu ? (rm ? rm[XBL_RM_XLU] : RM_XLU)
                                      : t->decal ? (alpha ? (rm ? rm[XBL_RM_DECAL_XLU] : RM_DECAL_XLU)
                                                          : (rm ? rm[XBL_RM_DECAL_OPA] : RM_DECAL_OPA))
                                      : (alpha ? (rm ? rm[XBL_RM_CUTOUT] : RM_CUTOUT)
                                               : (rm ? rm[XBL_RM_SOLID] : RM_SOLID));
                        if (t->nofog)
                            mode &= ~RM_CYCLE1;
                        renderMode(l, p, mode);
                    }
                    curalpha = alpha;
                    curdecal = t->decal;
                    curnofog = t->nofog;
                }

                /* a two-faced sheet culls, whatever else in the leaf does
                 * (xbmMarkBacked; gebeanstage.c:1396-1426) */
                if (side == 1) {
                    /* culled to the back already, for the whole side */
                } else if (!xlu && xbmTriCulled(t) && curcull != 1) {
                    curcull = 1;
                    xblLeafEmit(l, (uintptr_t)OP_SETGEOMETRYMODE << 24, CULL_BACK);
                } else if (!xlu && !xbmTriCulled(t) && xbmTexHasAlpha(p->pics, t->tex) && curcull != 0) {
                    curcull = 0;
                    xblLeafEmit(l, (uintptr_t)OP_CLEARGEOMETRYMODE << 24, CULL_BACK);
                }
                curbacked = xbmTriCulled(t);

                if (p->bind(p->ctx, l, t->tex, clampv, alpha))
                    curalpha = -1;   /* the binder set its own combiner (water): ours again next */
                ss = ts = XBL_TILE_SCALE;
                if (p->scale)
                    p->scale(p->ctx, t->tex, &ss, &ts);
                curtex = t->tex;
            }

            if (!b.shifted) {
                b.shiftu = clampu ? 0.0f : floorf(t->uv[0][0]);
                b.shiftv = clampv ? p->pics->clampShift[t->tex] : floorf(t->uv[0][1]);
                b.shifted = 1;
            }

            /* A decal is lifted off its base before its corners are rounded to
             * whole units (gebeanstage.c:1440-1455) */
            lift[0] = lift[1] = lift[2] = 0.0f;
            if (t->decal) {
                float n[3];
                if (triNormal(t, n) > 0.0f)
                    for (k = 0; k < 3; k++)
                        lift[k] = n[k] * XBL_DECAL_LIFT;
            }

            for (pass = 0; pass < 2; pass++) {
                ok = 1;
                for (k = 0; k < 3 && ok; k++) {
                    const float tv = p->flipv ? b.shiftv - t->uv[k][1] : t->uv[k][1] - b.shiftv;
                    ok = clampS16((t->pos[k][0] + lift[0] - roompos[0]) * vs, &rv[k].ob[0])
                      && clampS16((t->pos[k][1] + lift[1] - roompos[1]) * vs, &rv[k].ob[1])
                      && clampS16((t->pos[k][2] + lift[2] - roompos[2]) * vs, &rv[k].ob[2])
                      && clampS16((t->uv[k][0] - b.shiftu) * ss, &rv[k].tc[0])
                      && clampS16(tv * ts, &rv[k].tc[1]);
                    /* inline colour (GE Vtx), A R G B -> R G B A */
                    rv[k].cn[0] = (uint8_t)(t->argb[k] >> 16);
                    rv[k].cn[1] = (uint8_t)(t->argb[k] >> 8);
                    rv[k].cn[2] = (uint8_t)t->argb[k];
                    rv[k].cn[3] = (uint8_t)(t->argb[k] >> 24);
                }
                if (ok || pass == 1)
                    break;
                /* outside this batch's texture window: start one centred on
                 * this triangle's UV middle (gebeanstage.c:1476-1490) */
                batchFlush(l, &b);
                b.shiftu = clampu ? 0.0f : floorf(triUvMiddle(t, 0));
                b.shiftv = clampv ? p->pics->clampShift[t->tex] : floorf(triUvMiddle(t, 1));
                b.shifted = 1;
            }

            if (!ok) {
                (*dropped)++;
                continue;
            }

            for (k = 0; k < 3; k++)
                if (batchFind(&b, &rv[k]) < 0)
                    need++;
            if (b.numv + need > XBL_BATCHVERTS || b.numtris >= 64) {
                const float su = b.shiftu, sv = b.shiftv;
                batchFlush(l, &b);
                b.shiftu = su;
                b.shiftv = sv;
                b.shifted = 1;
            }
            for (k = 0; k < 3; k++) {
                int32_t at = batchFind(&b, &rv[k]);
                if (at < 0) {
                    at = b.numv++;
                    b.v[at] = rv[k];
                }
                idx[k] = (uint8_t)at;
            }
            b.tris[b.numtris][0] = idx[0];
            b.tris[b.numtris][1] = idx[1];
            b.tris[b.numtris][2] = idx[2];
            b.numtris++;
        }
    }

    batchFlush(l, &b);

    if (numfights) {
        xblLeafEmit(l, (uintptr_t)OP_CLEARGEOMETRYMODE << 24, CULL_FRONT);
        xblLeafEmit(l, (uintptr_t)OP_SETDEPTHBIAS_EXT << 24, 0);
    }
    /* culling back off for what follows in the room */
    if (curcull == 1)
        xblLeafEmit(l, (uintptr_t)OP_CLEARGEOMETRYMODE << 24, CULL_BACK);
    xblLeafEmit(l, (uintptr_t)OP_ENDDL << 24, 0);
    return 1;
}

static void put32(uint8_t *d, uint32_t v)
{
    d[0] = (uint8_t)(v >> 24);
    d[1] = (uint8_t)(v >> 16);
    d[2] = (uint8_t)(v >> 8);
    d[3] = (uint8_t)v;
}

int xblLeafToRoom(const struct XblLeaf *l, uint8_t **dl, uint32_t *dllen, uint8_t **vbuf, uint32_t *vlen)
{
    const uint32_t vbase0 = *vlen;
    uint8_t *d = (uint8_t *)realloc(*dl, (size_t)*dllen + (size_t)l->ncmd * 8);
    uint8_t *v;
    int32_t i, k;

    if (!d)
        return 0;
    *dl = d;
    v = (uint8_t *)realloc(*vbuf, (size_t)*vlen + (size_t)l->nvtx * 16 + 1);
    if (!v)
        return 0;
    *vbuf = v;
    for (i = 0; i < l->ncmd; i++) {
        uintptr_t w0 = l->cmd[i][0], w1 = l->cmd[i][1];
        if ((w0 >> 24) == OP_VTX)
            w1 = 0x0E000000u + vbase0 + (uint32_t)w1;
        if ((uint64_t)w1 > 0xffffffffu)
            return 0;
        put32(d + *dllen + 8 * i, (uint32_t)w0);
        put32(d + *dllen + 8 * i + 4, (uint32_t)w1);
    }
    *dllen += (uint32_t)l->ncmd * 8;
    for (i = 0; i < l->nvtx; i++) {
        const struct XblVtx *x = &l->vtx[i];
        uint8_t *o = v + *vlen + 16 * i;
        for (k = 0; k < 3; k++) {
            o[2 * k] = (uint8_t)((uint16_t)x->ob[k] >> 8);
            o[2 * k + 1] = (uint8_t)x->ob[k];
        }
        o[6] = (uint8_t)(x->flag >> 8);
        o[7] = (uint8_t)x->flag;
        for (k = 0; k < 2; k++) {
            o[8 + 2 * k] = (uint8_t)((uint16_t)x->tc[k] >> 8);
            o[9 + 2 * k] = (uint8_t)x->tc[k];
        }
        memcpy(o + 12, x->cn, 4);
    }
    *vlen += (uint32_t)l->nvtx * 16;
    return 1;
}

int xblLeafToRoomNative(const struct XblLeaf *l, uintptr_t (**gfx)[2], uint32_t *ngfx,
                        struct XblVtx **vtx, uint32_t *nvtx)
{
    const uint32_t vbase0 = *nvtx * (uint32_t)sizeof(struct XblVtx);
    uintptr_t (*g)[2] = (uintptr_t (*)[2])realloc(*gfx, sizeof(**gfx) * ((size_t)*ngfx + (size_t)l->ncmd));
    struct XblVtx *v;
    int32_t i;

    if (!g)
        return 0;
    *gfx = g;
    v = (struct XblVtx *)realloc(*vtx, sizeof(**vtx) * ((size_t)*nvtx + (size_t)l->nvtx + 1));
    if (!v)
        return 0;
    *vtx = v;
    for (i = 0; i < l->ncmd; i++) {
        g[*ngfx + i][0] = l->cmd[i][0];
        g[*ngfx + i][1] = (l->cmd[i][0] >> 24) == OP_VTX ? (uintptr_t)(0x0E000000u + vbase0 + (uint32_t)l->cmd[i][1])
                                                          : l->cmd[i][1];
    }
    *ngfx += (uint32_t)l->ncmd;
    if (l->nvtx)
        memcpy(v + *nvtx, l->vtx, sizeof(*v) * (size_t)l->nvtx);
    *nvtx += (uint32_t)l->nvtx;
    return 1;
}

void xblLeafToGfx(const struct XblLeaf *l, uintptr_t (*gfx)[2], struct XblVtx *vtx)
{
    int32_t i;
    if (l->nvtx)
        memcpy(vtx, l->vtx, sizeof(*vtx) * (size_t)l->nvtx);
    for (i = 0; i < l->ncmd; i++) {
        gfx[i][0] = l->cmd[i][0];
        gfx[i][1] = (l->cmd[i][0] >> 24) == OP_VTX ? (uintptr_t)((uint8_t *)vtx + l->cmd[i][1]) : l->cmd[i][1];
    }
}
