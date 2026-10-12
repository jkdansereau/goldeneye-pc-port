/*
 * XBLA HD props, draw half (see port/include/xblaprops.h).
 *
 * xblapropsNodeGdl() is asked, per model display-list node, for the list to
 * draw instead of the node's own: the HD list for the model's first DL node,
 * an empty list for its other DL nodes (the HD mesh is the whole prop, as in
 * Dab's rigid build), or NULL to keep the N64 list. The game's render-mode,
 * fog and segment setup around the node stay as they are; the HD list
 * carries the node's own G_MTX (first command of its N64 list), its own
 * combiner (TEXEL0 x SHADE, cycle 2 passes COMBINED) and one 32x32 stand-in
 * tile per picture, which texpack serves with the decoded XBLA picture
 * (texpackHostAdd + texpackRegister). s/t are in stand-in texels (one repeat
 * = 32 texels = 1024 in s10.5), centred per batch by whole repeats.
 *
 * Inert unless GE_XBPROPS=1 (prototype gate; becomes the HD-props setting)
 * and a dump is present (xblaDumpFiles()).
 */
#include <stdint.h>
#include <string.h>
#include <ultra64.h>
#include "bondtypes.h"
#include "game/chrobjdata.h"
#include "system.h"
#include "texpack.h"
#include "xblacaff.h"
#include "xblaprops.h"

extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);
extern char *getenv(const char *name);
extern int snprintf(char *str, size_t size, const char *format, ...);
extern double floor(double);
extern void *xblaArenaAlloc(size_t n);   /* xblaarena.c: >= 4 GiB, GBI-safe */

#define XBP_MAXMODELS 64
#define XBP_MAXPICS 32

/* picture classes (Dab xblatex.c): opaque = every texel alpha >= 0xF0;
 * blended ("soft") = < 1% of texels opaque; cut-out = the rest */
enum { XBP_OPAQUE, XBP_CUTOUT, XBP_BLEND };
#define XBP_DECAL_DIST 0.75f   /* model units: plane distance for a decal */
#define XBP_DECAL_LIFT 1.0f    /* lift along the decal's normal (Dab lifts level decals 2.0) */

struct XbpModel {
    const void *obj;          /* ModelFileHeader */
    const void *firstnode;    /* the DL node that draws the HD mesh */
    int state;                /* 0 unbuilt, 1 built, -1 none / failed */
    Gfx *gdl;
    Gfx empty[1];
};

static struct XbpModel s_models[XBP_MAXMODELS];
static int s_nmodels;
static int s_on = -1;

static int xbpEnabled(void)
{
    if (s_on < 0) {
        const char *e = getenv("GE_XBPROPS");
        s_on = (e && *e == '1' && xblaDumpFiles()) ? 1 : 0;
    }
    return s_on;
}

static const char *xbpFileName(const void *obj)
{
    s32 i;
    for (i = 0; i < g_PitemZCount; i++)
        if (PitemZ_entries[i].header && (const void *)PitemZ_entries[i].header == obj)
            return PitemZ_entries[i].filename;
    return NULL;
}

/* Decode picture `ord`, serve it as a host image and return its 32x32
 * stand-in (registered to the host texnum), or NULL. */
static void *xbpPicture(const struct XbCaff *c, int ord, int *cls)
{
    struct XbTex t;
    uint32_t cur = 0;
    uint16_t *standin;
    uint8_t *px;
    int tn, k;

    int at = 0, found = 0;

    /* ordinals count textures in enumeration order (xblamesh.c), not the
     * CAFF file index in t.index */
    while (xbtexNext(c, &cur, &t))
        if (at++ == ord) { found = 1; break; }
    if (!found || !t.gpu)
        return NULL;
    px = xbtexDecode(t.gpu, t.gpulen, t.fmt, t.w, t.h, t.swap, t.mips);
    if (!px)
        return NULL;
    {
        size_t n = (size_t)t.w * (size_t)t.h, opq = 0, q;
        for (q = 0; q < n; q++)
            opq += px[4 * q + 3] >= 0xF0;
        *cls = opq == n ? XBP_OPAQUE : opq * 100 < n ? XBP_BLEND : XBP_CUTOUT;
    }
    tn = texpackHostAdd(px, t.w, t.h);   /* px is owned by the host table from here */
    standin = tn >= 0 ? (uint16_t *)xblaArenaAlloc(32 * 32 * 2) : NULL;
    if (!standin) {
        if (tn < 0)
            free(px);
        return NULL;
    }
    for (k = 0; k < 32 * 32; k++)
        standin[k] = 0xFFFF;                 /* opaque RGBA16: no Fix-1 vanilla fallback */
    texpackRegister(standin, tn);
    return standin;
}

static int clamp16(double v)
{
    return v < -32768 ? -32768 : v > 32767 ? 32767 : (int)floor(v + 0.5);
}

static int tcFits(const struct XbPropMesh *m, uint32_t i, double bs, double bt)
{
    int q;
    for (q = 0; q < 3; q++) {
        const double s = (m->uv[i][q][0] - bs) * 1024.0, t = (m->uv[i][q][1] - bt) * 1024.0;
        if (s < -32768 || s > 32767 || t < -32768 || t > 32767)
            return 0;
    }
    return 1;
}

static int xbpClass(const int *pord, const int *pcls, int npics, int tex)
{
    int k;
    for (k = 0; k < npics; k++)
        if (pord[k] == tex)
            return pcls[k];
    return XBP_OPAQUE;
}

/* Decals (Dab beanMarkDecals, simplified for small prop meshes): a triangle
 * whose centre lies on another picture's triangle (same facing, within
 * XBP_DECAL_DIST of its plane, inside it). The decal is the more
 * transparent of the two (ties: the later one); it is lifted off its base
 * along its normal and drawn after it with ZMODE_DEC, so labels and stencils
 * on crates/boxes neither z-fight nor sink. Returns calloc'd flags or NULL. */
static uint8_t *xbpMarkDecals(struct XbPropMesh *m, const int *pord, const int *pcls, int npics)
{
    uint8_t *decal = (uint8_t *)calloc(m->n ? m->n : 1, 1);
    float (*nrm)[3] = (float (*)[3])malloc(sizeof(float) * 3 * (m->n ? m->n : 1));
    float *dd = (float *)malloc(sizeof(float) * (m->n ? m->n : 1));
    uint32_t i, j;
    int q;

    if (!decal || !nrm || !dd) {
        free(nrm);
        free(dd);
        return decal;
    }
    for (i = 0; i < m->n; i++) {
        const float *a = m->pos[i][0], *b = m->pos[i][1], *c = m->pos[i][2];
        const float u0 = b[0] - a[0], u1 = b[1] - a[1], u2 = b[2] - a[2];
        const float v0 = c[0] - a[0], v1 = c[1] - a[1], v2 = c[2] - a[2];
        float nx = u1 * v2 - u2 * v1, ny = u2 * v0 - u0 * v2, nz = u0 * v1 - u1 * v0;
        float l = nx * nx + ny * ny + nz * nz;
        l = l > 0 ? 1.0f / __builtin_sqrtf(l) : 0;
        nrm[i][0] = nx * l; nrm[i][1] = ny * l; nrm[i][2] = nz * l;
        dd[i] = nrm[i][0] * a[0] + nrm[i][1] * a[1] + nrm[i][2] * a[2];
    }
    for (i = 0; i < m->n; i++) {
        float ctr[3];
        if (nrm[i][0] == 0 && nrm[i][1] == 0 && nrm[i][2] == 0)
            continue;
        for (q = 0; q < 3; q++)
            ctr[q] = (m->pos[i][0][q] + m->pos[i][1][q] + m->pos[i][2][q]) / 3.0f;
        for (j = 0; j < m->n && !decal[i]; j++) {
            float e0[3], e1[3], e2[3], d00, d01, d11, d20, d21, den, bv, bw, dist;
            int ci, cj;
            if (j == i || m->tex[j] == m->tex[i])
                continue;
            if (nrm[i][0] * nrm[j][0] + nrm[i][1] * nrm[j][1] + nrm[i][2] * nrm[j][2] < 0.99f)
                continue;
            dist = nrm[j][0] * ctr[0] + nrm[j][1] * ctr[1] + nrm[j][2] * ctr[2] - dd[j];
            if (dist > XBP_DECAL_DIST || dist < -XBP_DECAL_DIST)
                continue;
            for (q = 0; q < 3; q++) {
                e0[q] = m->pos[j][1][q] - m->pos[j][0][q];
                e1[q] = m->pos[j][2][q] - m->pos[j][0][q];
                e2[q] = ctr[q] - m->pos[j][0][q];
            }
            d00 = e0[0] * e0[0] + e0[1] * e0[1] + e0[2] * e0[2];
            d01 = e0[0] * e1[0] + e0[1] * e1[1] + e0[2] * e1[2];
            d11 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2];
            d20 = e2[0] * e0[0] + e2[1] * e0[1] + e2[2] * e0[2];
            d21 = e2[0] * e1[0] + e2[1] * e1[1] + e2[2] * e1[2];
            den = d00 * d11 - d01 * d01;
            if (den == 0)
                continue;
            bv = (d11 * d20 - d01 * d21) / den;
            bw = (d00 * d21 - d01 * d20) / den;
            if (bv < 0 || bw < 0 || bv + bw > 1)
                continue;
            ci = xbpClass(pord, pcls, npics, m->tex[i]);
            cj = xbpClass(pord, pcls, npics, m->tex[j]);
            if (ci > cj || (ci == cj && i > j))
                decal[i] = 1;
        }
        if (decal[i])
            for (q = 0; q < 3; q++) {
                m->pos[i][q][0] += nrm[i][0] * XBP_DECAL_LIFT;
                m->pos[i][q][1] += nrm[i][1] * XBP_DECAL_LIFT;
                m->pos[i][q][2] += nrm[i][2] * XBP_DECAL_LIFT;
            }
    }
    free(nrm);
    free(dd);
    return decal;
}

/* blended tris draw in pass 3 whatever their decal flag (no depth write);
 * the rest: decals in pass 2, others in their class pass */
static int xbpInPass(const uint8_t *decal, uint32_t i, int pass)
{
    if (pass == 3)
        return 1;
    return (decal && decal[i]) == (pass == 2);
}

static Gfx *xbpBuild(const char *filename, const Gfx *orig)
{
    const char *files = xblaDumpFiles();
    struct XbPropMesh m;
    struct XbCaff c;
    char path[800];
    const int row = xblapropsRow(filename);
    int npics = 0, pord[XBP_MAXPICS], p;
    void *pstand[XBP_MAXPICS];
    int pcls[XBP_MAXPICS];
    uint8_t *decal;
    Gfx *gdl, *g;
    Vtx *vtx;
    size_t nvtx = 0;
    uint32_t i;

    if (row < 0 || xblapropsBuildMesh(files, row, &m) <= 0)
        return NULL;

    memset(&c, 0, sizeof(c));
    snprintf(path, sizeof(path), "%s/new/%s/default.bin", files, xblapropsSource(row));
    if (!xbcaffOpen(&c, path)) {
        xblapropsFreeMesh(&m);
        return NULL;
    }
    for (i = 0; i < m.n; i++) {
        for (p = 0; p < npics && pord[p] != m.tex[i]; p++) {}
        if (p == npics && npics < XBP_MAXPICS) {
            pord[npics] = m.tex[i];
            pcls[npics] = XBP_OPAQUE;
            pstand[npics] = m.tex[i] >= 0 ? xbpPicture(&c, m.tex[i], &pcls[npics]) : NULL;
            npics++;
        }
    }
    xbcaffFree(&c);

    decal = xbpMarkDecals(&m, pord, pcls, npics);

    /* per batch of <= 4 tris: one G_VTX + one G_TRI4; per picture: 7 load commands */
    vtx = (Vtx *)xblaArenaAlloc(((size_t)m.n * 3 + 1) * sizeof(Vtx));
    /* + per (pass, picture): 7 state + 7 texture-load commands */
    gdl = (Gfx *)xblaArenaAlloc(((size_t)m.n * 2 + (size_t)npics * 4 * 16 + 16) * sizeof(Gfx));
    if (!vtx || !gdl) {
        free(decal);
        xblapropsFreeMesh(&m);
        return NULL;
    }
    g = gdl;
    /* the node's own G_MTX: the first one in its N64 list, before its first
     * G_VTX (GE lists often open with the 0xC0 texture command, so it is not
     * always command 0). Without it the HD mesh drew under the previous
     * object's matrix: wrong place and scale. No G_MTX found -> no HD. */
    {
        const Gfx *o = orig;
        int k, found = 0;
        for (k = 0; o && k < 64; k++) {
            const uint32_t op = (uint32_t)(o[k].words.w0 >> 24);
            if (op == 0x01) { *g++ = o[k]; found = 1; break; }
            if (op == 0x04 || op == 0xB8) break;   /* G_VTX / G_ENDDL first: none */
        }
        if (!found) {
            for (k = 0; o && k < 4; k++)
                sysLogPrintf(LOG_NOTE, "xblaprops:   gdl[%d] %016llx %016llx", k,
                             (unsigned long long)o[k].words.w0, (unsigned long long)o[k].words.w1);
            free(decal);
            xblapropsFreeMesh(&m);
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: no G_MTX before the first G_VTX; kept N64", filename);
            return NULL;
        }
    }
    gSPClearGeometryMode(g++, G_CULL_BOTH);
    gDPPipeSync(g++);
    gDPSetCombineMode(g++, G_CC_MODULATERGBA, G_CC_PASS2);
    gDPSetTextureLOD(g++, G_TL_TILE);
    gSPTexture(g++, 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);

    /* passes: 0 opaque, 1 cut-out, 2 decals (non-blended), 3 blended */
    for (int pass = 0; pass < 4; pass++)
    for (p = 0; p < npics; p++) {
        uint32_t sel[4];
        int ns = 0, any = 0;
        double bs = 0, bt = 0;

        if (!pstand[p])
            continue;   /* no picture: leave those tris out rather than draw garbage */
        if (pass == 3 ? pcls[p] != XBP_BLEND : pcls[p] == XBP_BLEND || (pass < 2 && pcls[p] != pass))
            continue;
        for (i = 0; i < m.n && !any; i++)
            any = m.tex[i] == pord[p] && xbpInPass(decal, i, pass);
        if (!any)
            continue;
        /* render state: only the bits fast3d reads, so the node's fog
         * (cycle-1 blender) and cycle type stay as the game set them.
         * cut-out: CVG_X_ALPHA|ALPHA_CVG_SEL (alpha-tested edge);
         * blended: cycle-2 blender CLR_MEM/1MA + FORCE_BL, no Z_UPD;
         * decal: ZMODE_DEC. Every group sets all of them. */
        {
            const int cut = pcls[p] == XBP_CUTOUT, bl = pcls[p] == XBP_BLEND, dec = pass == 2;
            gDPPipeSync(g++);
            gSPSetOtherMode(g++, G_SETOTHERMODE_L, 12, 2, cut ? (CVG_X_ALPHA | ALPHA_CVG_SEL) : 0);
            gSPSetOtherMode(g++, G_SETOTHERMODE_L, 20, 2, bl ? GBL_c2(0, 0, G_BL_CLR_MEM, 0) : GBL_c2(0, 0, G_BL_CLR_IN, 0));
            gSPSetOtherMode(g++, G_SETOTHERMODE_L, 16, 2, bl ? GBL_c2(0, 0, 0, G_BL_1MA) : GBL_c2(0, 0, 0, G_BL_A_MEM));
            gSPSetOtherMode(g++, G_SETOTHERMODE_L, 14, 1, bl ? FORCE_BL : 0);
            gSPSetOtherMode(g++, G_SETOTHERMODE_L, 5, 1, bl ? 0 : Z_UPD);
            gSPSetOtherMode(g++, G_SETOTHERMODE_L, 10, 2, dec ? ZMODE_DEC : ZMODE_OPA);
        }
        gDPLoadTextureBlock(g++, pstand[p], G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                            G_TX_WRAP, G_TX_WRAP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
        for (i = 0; i <= m.n; i++) {
            const int last = i == m.n;
            if (!last && (m.tex[i] != pord[p] || !xbpInPass(decal, i, pass)))
                continue;
            if (ns && (last || ns == 4 || !tcFits(&m, i, bs, bt))) {
                Vtx *bv = &vtx[nvtx];
                uintptr_t w0 = (uintptr_t)0xB1 << 24, w1 = 0;
                int k, q;
                for (k = 0; k < ns; k++) {
                    for (q = 0; q < 3; q++) {
                        Vtx_t *v = &vtx[nvtx++].v;
                        v->ob[0] = (short)clamp16(m.pos[sel[k]][q][0]);
                        v->ob[1] = (short)clamp16(m.pos[sel[k]][q][1]);
                        v->ob[2] = (short)clamp16(m.pos[sel[k]][q][2]);
                        v->flag = 0;
                        v->tc[0] = (short)clamp16((m.uv[sel[k]][q][0] - bs) * 1024.0);
                        v->tc[1] = (short)clamp16((m.uv[sel[k]][q][1] - bt) * 1024.0);
                        memcpy(v->cn, m.col[sel[k]][q], 4);
                    }
                    w0 |= (uintptr_t)(3 * k + 2) << (4 * k);
                    w1 |= ((uintptr_t)(3 * k) << (8 * k)) | ((uintptr_t)(3 * k + 1) << (8 * k + 4));
                }
                /* unused tri slots: 0,0,0 (degenerate, dropped by fast3d) */
                g->words.w0 = ((uintptr_t)0x04 << 24) | ((uintptr_t)(3 * ns - 1) << 20) | (uintptr_t)(3 * ns * 16);
                g->words.w1 = (uintptr_t)bv;
                g++;
                g->words.w0 = w0;
                g->words.w1 = w1;
                g++;
                ns = 0;
            }
            if (last)
                break;
            if (!ns) {
                bs = floor((m.uv[i][0][0] + m.uv[i][1][0] + m.uv[i][2][0]) / 3.0 + 0.5);
                bt = floor((m.uv[i][0][1] + m.uv[i][1][1] + m.uv[i][2][1]) / 3.0 + 0.5);
            }
            sel[ns++] = i;
        }
    }
    gSPEndDisplayList(g++);
    {
        int nd = 0, k2, cls[3] = { 0, 0, 0 };
        for (i = 0; decal && i < m.n; i++) nd += decal[i];
        for (k2 = 0; k2 < npics; k2++) cls[pcls[k2]]++;
        sysLogPrintf(LOG_NOTE, "xblaprops: %s -> HD (%u verts, %d pictures: %d opaque %d cut-out %d blended; %d decal tris)",
                     filename, (unsigned)nvtx, npics, cls[0], cls[1], cls[2], nd);
    }
    free(decal);
    xblapropsFreeMesh(&m);
    return gdl;
}

void *xblapropsNodeGdl(const void *obj, const void *node, const void *origv, const void *base)
{
    /* the node's list is usually a segment-5 address into the model file */
    const uintptr_t ov = (uintptr_t)origv;
    const Gfx *orig = (ov >> 24) == 0x05 && ov < 0x10000000u && base
        ? (const Gfx *)((const uint8_t *)base + (ov & 0x00FFFFFEu))
        : (const Gfx *)origv;
    struct XbpModel *e = NULL;
    int k;

    if (!obj || !xbpEnabled())
        return NULL;
    for (k = 0; k < s_nmodels; k++)
        if (s_models[k].obj == obj) { e = &s_models[k]; break; }
    if (!e) {
        if (s_nmodels >= XBP_MAXMODELS)
            return NULL;
        e = &s_models[s_nmodels++];
        memset(e, 0, sizeof(*e));
        e->obj = obj;
    }
    if (e->state == 0) {
        const char *fn = xbpFileName(obj);
        e->state = -1;
        if (fn && xblapropsRow(fn) >= 0) {
            e->firstnode = node;
            e->gdl = xbpBuild(fn, orig);
            if (e->gdl) {
                gSPEndDisplayList(&e->empty[0]);
                e->state = 1;
            }
        }
    }
    if (e->state != 1)
        return NULL;
    return node == e->firstnode ? e->gdl : e->empty;
}
