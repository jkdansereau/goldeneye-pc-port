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
static void *xbpPicture(const struct XbCaff *c, int ord)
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

static Gfx *xbpBuild(const char *filename, const Gfx *orig)
{
    const char *files = xblaDumpFiles();
    struct XbPropMesh m;
    struct XbCaff c;
    char path[800];
    const int row = xblapropsRow(filename);
    int npics = 0, pord[XBP_MAXPICS], p;
    void *pstand[XBP_MAXPICS];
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
            pstand[npics] = m.tex[i] >= 0 ? xbpPicture(&c, m.tex[i]) : NULL;
            npics++;
        }
    }
    xbcaffFree(&c);

    /* per batch of <= 4 tris: one G_VTX + one G_TRI4; per picture: 7 load commands */
    vtx = (Vtx *)xblaArenaAlloc(((size_t)m.n * 3 + 1) * sizeof(Vtx));
    gdl = (Gfx *)xblaArenaAlloc(((size_t)m.n * 2 + (size_t)npics * 8 + 16) * sizeof(Gfx));
    if (!vtx || !gdl) {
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

    for (p = 0; p < npics; p++) {
        uint32_t sel[4];
        int ns = 0;
        double bs = 0, bt = 0;

        if (!pstand[p])
            continue;   /* no picture: leave those tris out rather than draw garbage */
        gDPLoadTextureBlock(g++, pstand[p], G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                            G_TX_WRAP, G_TX_WRAP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
        for (i = 0; i <= m.n; i++) {
            const int last = i == m.n;
            if (!last && m.tex[i] != pord[p])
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
    xblapropsFreeMesh(&m);
    sysLogPrintf(LOG_NOTE, "xblaprops: %s -> HD (%u verts, %d pictures, gdl %p)", filename, (unsigned)nvtx, npics, (void *)gdl);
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
