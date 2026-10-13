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
 * Inert unless the HD setting (Mod.XblaHd, or GE_XBPROPS) is on and a dump
 * is present (xblaHdPropsWanted()).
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
#include "xbla.h"
#include "xblamat.h"
#include "xblaleaf.h"
#include "xblapics.h"

extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);
extern char *getenv(const char *name);
extern int snprintf(char *str, size_t size, const char *format, ...);
extern double floor(double);
extern void *xblaArenaAlloc(size_t n);   /* xblaarena.c: >= 4 GiB, GBI-safe */

#define XBP_MAXMODELS 256   /* every xblaproptable.h row (184), kept across levels */
#define XBP_MAXPICS 32


struct XbpModel {
    const void *obj;          /* ModelFileHeader */
    const void *firstnode;    /* the DL node that draws the HD mesh */
    int state;                /* 0 unbuilt, 1 built, -1 none / failed */
    const char *name;
    int secondaryLogged;
    Gfx *gdl;
    Gfx empty[1];
};

static struct XbpModel s_models[XBP_MAXMODELS];
static int s_nmodels;
static int s_on = -1;
static int s_bindStage = -1;
extern s32 lvlGetCurrentStageToLoad(void);

/* A model header and its nodes live in the stage's memory, so another level
 * can put a different prop file at the same address. The HD list depends only
 * on the file (its G_MTX is a segment address), so on a stage change every
 * built entry is unbound and found again by file name; unbuilt ones go. */
static void xbpRebindOnStageChange(void)
{
    const int stage = (int)lvlGetCurrentStageToLoad();
    int k, n = 0;

    if (stage == s_bindStage)
        return;
    s_bindStage = stage;
    for (k = 0; k < s_nmodels; k++) {
        if (s_models[k].state != 1)
            continue;
        s_models[k].obj = NULL;
        s_models[k].firstnode = NULL;
        s_models[n++] = s_models[k];
    }
    for (k = n; k < s_nmodels; k++)
        memset(&s_models[k], 0, sizeof(s_models[k]));
    s_nmodels = n;
}

static int xbpEnabled(void)
{
    if (s_on < 0)
        s_on = xblaHdPropsWanted();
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

/* Dab beanTexBlendedOnly (gebean.c:4510): every tri of picture `ord` is in
 * the release's blended pass.  His glass-pane exclusion (D934) is applied by
 * the caller (XbPropMesh.glass). */
static int xbpBlendedOnly(const struct XbPropMesh *m, int32_t ord)
{
    uint32_t i;
    int any = 0;
    for (i = 0; i < m->n; i++) {
        if (m->tex[i] != ord)
            continue;
        if (!m->blend[i])
            return 0;
        any = 1;
    }
    return any;
}

/* Picture binding for xblaleaf: the picture's 32x32 stand-in, t clamped
 * when xbmClampCutouts says so */
struct XbpBindCtx {
    void **stand;
};

static int xbpBind(void *ctx, struct XblLeaf *l, int32_t tex, int clampV, int alpha)
{
    const struct XbpBindCtx *b = (const struct XbpBindCtx *)ctx;
    Gfx tmp[8], *g = tmp, *q;
    (void)alpha;
    if (tex < 0)
        return 0;
    gDPLoadTextureBlock(g++, b->stand[tex], G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                        G_TX_WRAP, clampV ? G_TX_CLAMP : G_TX_WRAP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
    for (q = tmp; q < g; q++)
        xblLeafEmit(l, (uintptr_t)q->words.w0, (uintptr_t)q->words.w1);
    return 0;
}

static Gfx *xbpBuild(const char *filename, const Gfx *orig)
{
    const char *files = xblaDumpFiles();
    struct XbPropMesh m;
    struct XbCaff c;
    char path[800];
    const int row = xblapropsRow(filename);
    int npics = 0, pord[XBP_MAXPICS], pcls[XBP_MAXPICS], p;
    void *pstand[XBP_MAXPICS];
    uint8_t alpha[XBP_MAXPICS], soft[XBP_MAXPICS], clampV[XBP_MAXPICS], edgeOk[XBP_MAXPICS];
    int16_t clampShift[XBP_MAXPICS];
    int32_t edgeFirst[XBP_MAXPICS], edgeLast[XBP_MAXPICS];
    struct XbmPics pics;
    struct XbTex *texs = NULL;
    int ntexAll = 0;
    struct XbmGrid grid;
    struct XbmTri *tris;
    int32_t *opa, *xlu, nopa = 0, nxlu = 0, ntri = 0, dropped = 0, nb = 0, nf = 0, nd = 0;
    struct XblLeaf lo, lx;
    struct XblLeafParams lp;
    struct XbpBindCtx bc;
    Gfx head[8], *h = head, *gdl, *g;
    Vtx *vtx;
    uint32_t i;

    if (row < 0 || xblapropsBuildMesh(files, row, &m) <= 0)
        return NULL;

    memset(&c, 0, sizeof(c));
    snprintf(path, sizeof(path), "%s/new/%s/default.bin", files, xblapropsSource(row));
    if (!xbcaffOpen(&c, path)) {
        xblapropsFreeMesh(&m);
        return NULL;
    }
    {
        /* D933: every picture header, for the placeholders' neighbours */
        struct XbTex tx;
        uint32_t cur = 0;
        while (xbtexNext(&c, &cur, &tx))
            ntexAll++;
        texs = (struct XbTex *)calloc((size_t)ntexAll + 1, sizeof(*texs));
        for (cur = 0, p = 0; texs && p < ntexAll && xbtexNext(&c, &cur, &texs[p]); p++)
            ;
    }
    for (i = 0; i < m.n; i++) {
        for (p = 0; p < npics && pord[p] != m.tex[i]; p++) {}
        if (p == npics && npics < XBP_MAXPICS) {
            pord[npics] = m.tex[i];
            struct XblaPic pic;
            int ph = 0, sub = -1, got = 0;
            uint32_t paint = 0;
            pcls[npics] = XBLAPIC_OPAQUE;
            pstand[npics] = NULL;
            /* D933: Rare's magenta placeholder takes a neighbour's picture or
             * is painted (Dab beanBindTexture :4727-4752) */
            if (m.tex[i] >= 0 && texs && m.tex[i] < ntexAll) {
                ph = xblaPicPlaceholder(m.draws, m.ndraws, texs, ntexAll, m.tex[i], &sub, &paint);
                if (ph && sub >= 0)
                    sysLogPrintf(LOG_NOTE, "xblaprops: %s: picture %d is the release's magenta placeholder, drawn with its neighbour %d (D933)",
                                 filename, m.tex[i], sub);
                else if (ph)
                    sysLogPrintf(LOG_NOTE, "xblaprops: %s: picture %d is the release's magenta placeholder, painted %06x (D933)",
                                 filename, m.tex[i], (unsigned)paint);
            }
            /* props bind top row first, v as is (no flip). D934: a glass pane
             * is never keyed and takes alpha 119 when it has none */
            if (m.tex[i] >= 0 && texs && m.tex[i] < ntexAll) {
                const int dec = ph && sub >= 0 ? sub : m.tex[i];
                const int glass = m.glass && (uint32_t)dec < m.nglass && (m.glass[dec] & 1);
                const int keyable = xbpBlendedOnly(&m, m.tex[i]) && !(m.glass && (uint32_t)m.tex[i] < m.nglass && (m.glass[m.tex[i]] & 1));
                got = xblaPicFromTexEx(&texs[m.tex[i]], ph && sub >= 0 ? &texs[sub] : NULL, ph && sub < 0 ? (int32_t)paint : -1,
                                       keyable, 0, glass, &pic);
                if (glass)
                    sysLogPrintf(LOG_NOTE, "xblaprops: %s: picture %d is a glass pane%s (D934)", filename, dec,
                                 (m.glass[dec] & 2) ? ", tinted" : "");
            }
            if (got) {
                pstand[npics] = pic.stand;
                pcls[npics] = pic.cls;
                if (pic.keyed)
                    sysLogPrintf(LOG_NOTE, "xblaprops: %s: picture %d is lettering on black, the black made clear", filename, m.tex[i]);
            }
            npics++;
        }
    }
    free(texs);
    xbcaffFree(&c);

    /* the material layer (xblamat, Dab's passes) over the pictured tris;
     * XbmTri.tex = picture index p */
    memset(&pics, 0, sizeof(pics));
    pics.n = npics;
    pics.alpha = alpha; pics.soft = soft; pics.clampV = clampV; pics.clampShift = clampShift;
    pics.edgeOk = edgeOk; pics.edgeFirst = edgeFirst; pics.edgeLast = edgeLast;
    for (p = 0; p < npics; p++) {
        alpha[p] = pcls[p] != XBLAPIC_OPAQUE;
        soft[p] = pcls[p] == XBLAPIC_BLEND;
        clampV[p] = 0;
        clampShift[p] = 0;
        edgeOk[p] = 0;   /* no edge alpha yet: xbmClampCutouts leaves them wrapping */
        edgeFirst[p] = edgeLast[p] = 0;
    }
    tris = (struct XbmTri *)calloc(m.n + 1, sizeof(*tris));
    opa = (int32_t *)malloc(sizeof(int32_t) * (m.n + 1));
    xlu = (int32_t *)malloc(sizeof(int32_t) * (m.n + 1));
    if (!tris || !opa || !xlu) {
        free(tris); free(opa); free(xlu);
        xblapropsFreeMesh(&m);
        return NULL;
    }
    for (i = 0; i < m.n; i++) {
        struct XbmTri *t = &tris[ntri];
        int v;
        for (p = 0; p < npics && pord[p] != m.tex[i]; p++) {}
        if (p == npics || !pstand[p])
            continue;   /* no picture: leave those tris out rather than draw garbage */
        memcpy(t->pos, m.pos[i], sizeof(t->pos));
        memcpy(t->uv, m.uv[i], sizeof(t->uv));
        for (v = 0; v < 3; v++)
            t->argb[v] = (uint32_t)m.col[i][v][3] << 24 | (uint32_t)m.col[i][v][0] << 16
                       | (uint32_t)m.col[i][v][1] << 8 | m.col[i][v][2];
        t->tex = (int16_t)p;
        t->blend = m.blend[i];
        ntri++;
    }
    if (xbmGridBuild(&grid, tris, ntri)) {
        nb = xbmMarkBacked(tris, ntri, &grid, &pics);
        nf = xbmMarkFights(tris, ntri, &grid, &pics);
        nd = xbmMarkDecals(tris, ntri, &grid, &pics);
        xbmGridFree(&grid);
    }
    xbmClampCutouts(tris, ntri, &pics);
    /* Dab gebeanstage.c:1595: translucent pictures and fading tris in the xlu leaf */
    for (i = 0; i < (uint32_t)ntri; i++) {
        if (xbmTexIsXlu(&pics, tris[i].tex) || xbmTriFades(&pics, &tris[i]))
            xlu[nxlu++] = (int32_t)i;
        else
            opa[nopa++] = (int32_t)i;
    }

    /* combiner TEXEL0 x SHADE (cycle 2 passes it) for every picture; render
     * mode as fields (propModes), so the node's fog blender stays */
    bc.stand = pstand;
    memset(&lp, 0, sizeof(lp));
    lp.pics = &pics;
    lp.propModes = 1;
    {
        Gfx cc[1];
        gDPSetCombineMode(cc, G_CC_MODULATERGBA, G_CC_PASS2);
        lp.cc[0] = lp.ccAlpha[0] = (uint32_t)cc[0].words.w0;
        lp.cc[1] = lp.ccAlpha[1] = (uint32_t)cc[0].words.w1;
    }
    lp.bind = xbpBind;
    lp.ctx = &bc;
    xblLeafInit(&lo);
    xblLeafInit(&lx);
    xblLeafWrite(&lo, tris, opa, nopa, &lp, &dropped);
    lp.xlu = 1;
    xblLeafWrite(&lx, tris, xlu, nxlu, &lp, &dropped);
    free(tris); free(opa); free(xlu);

    /* the node's own G_MTX: the first one in its N64 list, before its first
     * G_VTX (GE lists often open with the 0xC0 texture command, so it is not
     * always command 0). Without it the HD mesh drew under the previous
     * object's matrix: wrong place and scale. No G_MTX found -> no HD. */
    {
        const Gfx *o = orig;
        int k, found = 0;
        for (k = 0; o && k < 64; k++) {
            const uint32_t op = (uint32_t)(o[k].words.w0 >> 24);
            if (op == 0x01) { *h++ = o[k]; found = 1; break; }
            if (op == 0x04 || op == 0xB8) break;   /* G_VTX / G_ENDDL first: none */
        }
        if (!found || lo.oom || lx.oom || lo.ncmd + lx.ncmd == 0) {
            for (k = 0; !found && o && k < 4; k++)
                sysLogPrintf(LOG_NOTE, "xblaprops:   gdl[%d] %016llx %016llx", k,
                             (unsigned long long)o[k].words.w0, (unsigned long long)o[k].words.w1);
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: %s; kept N64", filename,
                         found ? "leaf build failed" : "no G_MTX before the first G_VTX");
            xblLeafFree(&lo);
            xblLeafFree(&lx);
            xblapropsFreeMesh(&m);
            return NULL;
        }
    }
    gDPPipeSync(h++);
    gDPSetTextureLOD(h++, G_TL_TILE);
    gSPTexture(h++, 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);

    /* head + opaque leaf (its G_ENDDL overwritten) + translucent leaf */
    gdl = (Gfx *)xblaArenaAlloc(((size_t)(h - head) + (size_t)lo.ncmd + (size_t)lx.ncmd + 1) * sizeof(Gfx));
    vtx = (Vtx *)xblaArenaAlloc(((size_t)lo.nvtx + (size_t)lx.nvtx + 1) * sizeof(Vtx));
    if (!gdl || !vtx) {
        xblLeafFree(&lo);
        xblLeafFree(&lx);
        xblapropsFreeMesh(&m);
        return NULL;
    }
    memcpy(gdl, head, (size_t)(h - head) * sizeof(Gfx));
    g = gdl + (h - head);
    if (lo.ncmd) {
        xblLeafToGfx(&lo, (uintptr_t (*)[2])g, (struct XblVtx *)vtx);
        g += lo.ncmd - 1;
    }
    if (lx.ncmd)
        xblLeafToGfx(&lx, (uintptr_t (*)[2])g, (struct XblVtx *)vtx + lo.nvtx);
    else
        gSPEndDisplayList(g);

    {
        int k2, cls[3] = { 0, 0, 0 };
        for (k2 = 0; k2 < npics; k2++) cls[pcls[k2]]++;
        sysLogPrintf(LOG_NOTE, "xblaprops: %s -> HD (%d verts, uv 1/%.0f, %d pictures: %d opaque %d cut-out %d blended; "
                     "%d decal %d backed %d fights, %d opaque + %d translucent tris, %d dropped)",
                     filename, lo.nvtx + lx.nvtx, m.uvscale, npics, cls[0], cls[1], cls[2], nd, nb, nf, nopa, nxlu, dropped);
    }
    xblLeafFree(&lo);
    xblLeafFree(&lx);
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
    xbpRebindOnStageChange();
    for (k = 0; k < s_nmodels; k++)
        if (s_models[k].obj == obj) { e = &s_models[k]; break; }
    if (!e) {
        /* a file built on an earlier level: bind this level's header to it */
        const char *fn = xbpFileName(obj);
        for (k = 0; fn && k < s_nmodels; k++)
            if (!s_models[k].obj && s_models[k].name && !strcmp(s_models[k].name, fn)) {
                e = &s_models[k];
                e->obj = obj;
                e->firstnode = node;
                break;
            }
    }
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
            e->name = fn;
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

int xblapropsModelIsHd(const void *obj)
{
    int k;
    if (!obj || s_on != 1)
        return 0;
    for (k = 0; k < s_nmodels; k++) {
        struct XbpModel *e = &s_models[k];
        if (e->obj == obj) {
            if (e->state == 1 && !e->secondaryLogged) {
                e->secondaryLogged = 1;
                sysLogPrintf(LOG_NOTE, "xblaprops: %s: N64 translucent list skipped (HD)", e->name ? e->name : "?");
            }
            return e->state == 1;
        }
    }
    return 0;
}
