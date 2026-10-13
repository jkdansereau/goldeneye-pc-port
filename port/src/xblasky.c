/*
 * GoldenEye XBLA's own sky over a level on the HD route: Dab's gebeansky.c
 * (D930), ported onto GE's skyRender() slot (xblabackdrop.c
 * portSkyRenderHook).
 *
 * A sky file (new/skydome/<name>/default.bin) is one dome and a cloud cap,
 * each a draw with a picture of its own (the dome's a whole turn of the
 * horizon, the cap's 512x512), in the level's Bean axes up to a scale, so the
 * dome needs nothing but the camera's turn. It is drawn round the eye: the
 * view's rotation with its translation taken out, no depth test, no fog, its
 * farthest vertex at half the far plane, over a fill of the level's sky
 * colour (what shows under the dome's lowest ring). The dome's own height is
 * kept. Its UVs are a model's 1/16384ths (Dab gebean.c gebeanSkyOpen :10830).
 *
 * Which levels: without the Community Edition only Surface (sevx) takes the
 * release's sky - the release's skies are all one picture, Surface's daylight
 * over its own peaks panorama; anywhere else it is wrong and the level keeps
 * GoldenEye's (Dab gebeansky.c releaseSkyNames). Surface 2 (sevxb) keeps
 * GoldenEye's. The CE's per-level skies are a later item (gebeance.c).
 *
 * Built once (the vertices and lists come from the XBLA arena: GBI sources
 * must sit at or above 4 GiB, D913/D928) and kept for the process.
 */
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <ultra64.h>
#include "game/bondview.h"
#include "game/bg.h"
#include "game/bgfog.h"
#include "game/dyn.h"
#include "game/lv.h"
#include "fr.h"
#include "xbla.h"
#include "xblacaff.h"
#include "xblamesh.h"
#include "xblapics.h"
#include "xblaprops.h"
#include "xblalevelgame.h"
#include "system.h"

/* the N64 headers shadow <math.h>/<stdio.h>/<stdlib.h> */
extern void *malloc(size_t);
extern void *calloc(size_t, size_t);
extern void free(void *);
extern int snprintf(char *, size_t, const char *, ...);
extern float sqrtf(float);
extern void guMtxF2L(float mf[4][4], Mtx *m);
extern void viGetZRange(f32 *zrange);
extern void *xblaArenaAlloc(size_t n);   /* xblaarena.c: >= 4 GiB, GBI-safe */

#define XSKY_MAXTEX 4
#define XSKY_BATCH  15         /* vertices a load: five whole triangles */
#define XSKY_EXTENT 30000.0f   /* the farthest vertex, in what a Vtx holds */
#define XSKY_TILE   1024.0f    /* one repeat of a 32x32 stand-in in S10.5 */

/* Dab gebeansky.c releaseSkyNames: the stage -> the release's sky drawn
 * without the Community Edition */
static const struct { int stage; const char *sky; } s_skies[] = {
    { 36, "surface" },   /* LEVELID_SURFACE (sevx); Surface 2 keeps GoldenEye's */
};

struct XSkyList {
    void *stand;
    int alpha;
    int ntris;
    Gfx *gdl;
};

static struct {
    int stage;               /* built (or tried) for; -1 none */
    int ok;
    int nlists;
    struct XSkyList lists[XSKY_MAXTEX];
} s_sky = { -1 };

static const char *skyFor(int stage)
{
    int i;
    for (i = 0; i < (int)(sizeof(s_skies) / sizeof(s_skies[0])); i++)
        if (s_skies[i].stage == stage)
            return s_skies[i].sky;
    return NULL;
}

/* Dab skyCapFade: Rare's own cap fades in its picture's alpha - whole to 0.33
 * of the way out, gone by 0.475; a cap with no alpha takes that fade */
static uint8_t capFade(float u, float v)
{
    const float r = sqrtf((u - 0.5f) * (u - 0.5f) + (v - 0.5f) * (v - 0.5f));
    float t;
    if (r <= 0.33f)
        return 255;
    if (r >= 0.475f)
        return 0;
    t = (0.475f - r) / (0.475f - 0.33f);
    return (uint8_t)(255.0f * t * t * (3.0f - 2.0f * t));
}

static int16_t s16of(float x)
{
    return (int16_t)(x < -32768.0f ? -32768.0f : x > 32767.0f ? 32767.0f : x);
}

/* Dab skyBuildList: a list per picture, five triangles a load */
static int buildList(struct XSkyList *l, const struct XbMesh *m, int tex, float k, int fade)
{
    const int nv = l->ntris * 3, nloads = (nv + XSKY_BATCH - 1) / XSKY_BATCH;
    Vtx *vtx = (Vtx *)xblaArenaAlloc(sizeof(Vtx) * nv);
    Gfx *g = (Gfx *)xblaArenaAlloc(sizeof(Gfx) * (nloads * (1 + XSKY_BATCH / 3) + 1));
    uint32_t i;
    int n = 0, first;

    if (!vtx || !g)
        return 0;
    for (i = 0; i < m->n; i++) {
        int v;
        if (m->tex[i] != tex)
            continue;
        for (v = 0; v < 3; v++, n++) {
            Vtx *o = &vtx[n];
            const float u = m->uv[i][v][0], w = m->uv[i][v][1];
            o->v.ob[0] = s16of(m->pos[i][v][0] * k);
            o->v.ob[1] = s16of(m->pos[i][v][1] * k);
            o->v.ob[2] = s16of(m->pos[i][v][2] * k);
            o->v.flag = 0;
            /* the dome's u runs one repeat past 1 (0.48 to 1.48) and wraps; v
             * turned over, the stand-in being bound bottom row first */
            o->v.tc[0] = s16of(u * XSKY_TILE);
            o->v.tc[1] = s16of((1.0f - w) * XSKY_TILE);
            o->v.cn[0] = o->v.cn[1] = o->v.cn[2] = 0xff;
            o->v.cn[3] = fade ? capFade(u, w) : 0xff;
        }
    }
    l->gdl = g;
    for (first = 0; first < nv; first += XSKY_BATCH) {
        const int c = nv - first < XSKY_BATCH ? nv - first : XSKY_BATCH;
        int t;
        gSPVertex(g++, &vtx[first], c, 0);   /* arena memory: the raw pointer (D946) */
        for (t = 0; t + 3 <= c; t += 3)
            gSP1Triangle(g++, t, t + 1, t + 2, 0);
    }
    gSPEndDisplayList(g++);
    return 1;
}

static void build(int stage)
{
    const char *files = xblaDumpFiles(), *name = skyFor(stage);
    char path[512];
    struct XbCaff c;
    struct XbMesh m;
    float extent = 0.0f;
    uint32_t i;
    int t;

    memset(&s_sky, 0, sizeof(s_sky));
    s_sky.stage = stage;
    if (!files || !name)
        return;
    snprintf(path, sizeof(path), "%s/new/skydome/%s/default.bin", files, name);
    memset(&c, 0, sizeof(c));
    memset(&m, 0, sizeof(m));
    if (!xbcaffOpen(&c, path)) {
        sysLogPrintf(LOG_WARNING, "xblasky: no sky at %s: GoldenEye's sky", path);
        return;
    }
    if (xbmeshBuild(&m, &c, 16384.0, 0) && m.n) {
        for (i = 0; i < m.n; i++) {
            int v;
            if (m.tex[i] < 0 || m.tex[i] >= XSKY_MAXTEX)
                continue;
            if (m.tex[i] >= s_sky.nlists)
                s_sky.nlists = m.tex[i] + 1;
            s_sky.lists[m.tex[i]].ntris++;
            for (v = 0; v < 3; v++) {
                const float *p = m.pos[i][v];
                const float r = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                if (r > extent)
                    extent = r;
            }
        }
        for (t = 0; t < s_sky.nlists && extent > 0.0f; t++) {
            struct XSkyList *l = &s_sky.lists[t];
            struct XblaPic pic;
            if (!l->ntris)
                continue;
            if (!xblaPicLoad(&c, t, 0, 1, &pic) || !pic.stand) {
                l->ntris = 0;
                continue;
            }
            l->stand = pic.stand;
            l->alpha = pic.cls != XBLAPIC_OPAQUE;
            /* past the first (the dome) is the cloud cap, faded where its
             * picture does not fade it */
            if (!buildList(l, &m, t, XSKY_EXTENT / extent, t > 0 && !l->alpha))
                l->ntris = 0;
            s_sky.ok |= l->ntris > 0;
        }
    }
    sysLogPrintf(s_sky.ok ? LOG_NOTE : LOG_WARNING, "xblasky: stage %d: %s: %d pictures, %d + %d triangles, extent %.0f%s",
                 stage, name, s_sky.nlists, s_sky.lists[0].ntris, s_sky.nlists > 1 ? s_sky.lists[1].ntris : 0,
                 (double)extent, s_sky.ok ? "" : " - not drawn, GoldenEye's sky");
    xbmeshFree(&m);
    xbcaffFree(&c);
}

/* Dab gebeanSkyRender: NULL when GoldenEye's own sky is to be drawn */
Gfx *xblaSkyRender(Gfx *gdl)
{
    const int stage = (int)lvlGetCurrentStageToLoad();
    struct CurrentEnvironmentRecord *env = fogGetCurrentEnvironmentp();
    f32 zr[2], mf[4][4], k;
    Mtx *mtx, *proj;
    Mtxf *view, *projf;
    int i, j;

    if (!skyFor(stage) || !xblaLevelRouteWanted(stage) || !env)
        return NULL;
    /* a level with GoldenEye's sea under its sky keeps GoldenEye's (Dab
     * draws the sea plane after his dome; no route level with a release sky
     * has one) */
    if (env->IsWater)
        return NULL;
    if (s_sky.stage != stage)
        build(stage);
    if (!s_sky.ok)
        return NULL;

    viGetZRange(zr);
    mtx = dynAllocateMatrix();
    proj = dynAllocateMatrix();
    view = camGetWorldToScreenMtxf();
    projf = currentPlayerGetProjectionMatrixF();
    if (!mtx || !proj || !view || !projf)
        return NULL;

    /* under the dome's lowest ring: the level's own sky colour, as GoldenEye
     * fills a level with no clouds (skyRender) */
    gDPPipeSync(gdl++);
    gDPSetCycleType(gdl++, G_CYC_FILL);
    gdl = viSetFillColor(gdl, env->Red, env->Green, env->Blue);
    gDPSetRenderMode(gdl++, G_RM_NOOP, G_RM_NOOP2);
    gDPFillRectangle(gdl++, viGetViewLeft(), viGetViewTop(),
                     viGetViewLeft() + viGetViewWidth() - 1, viGetViewTop() + viGetViewHeight() - 1);
    gDPPipeSync(gdl++);

    /* the camera's turn and nothing of its position, the farthest vertex at
     * half the far plane: no depth test, but the far plane clips */
    k = zr[1] * 0.5f / XSKY_EXTENT;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            mf[i][j] = (i < 3 && j < 3) ? view->m[i][j] * k : 0.0f;
    mf[3][3] = 1.0f;
    guMtxF2L(mf, mtx);
    guMtxF2L(projf->m, proj);

    gdl = bgScissorCurrentPlayerViewDefault(gdl);
    gDPSetCycleType(gdl++, G_CYC_1CYCLE);
    gDPSetTexturePersp(gdl++, G_TP_PERSP);
    gDPSetTextureLOD(gdl++, G_TL_TILE);
    gDPSetTextureConvert(gdl++, G_TC_FILT);
    gDPSetTextureFilter(gdl++, G_TF_BILERP);
    gDPSetAlphaCompare(gdl++, G_AC_NONE);
    gSPClearGeometryMode(gdl++, G_ZBUFFER | G_LIGHTING | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR | G_FOG | G_CULL_BOTH);
    gSPSetGeometryMode(gdl++, G_SHADE | G_SHADING_SMOOTH);
    gSPMatrix(gdl++, osVirtualToPhysical(proj), G_MTX_NOPUSH | G_MTX_LOAD | G_MTX_PROJECTION);
    gSPMatrix(gdl++, osVirtualToPhysical(mtx), G_MTX_NOPUSH | G_MTX_LOAD | G_MTX_MODELVIEW);
    gSPTexture(gdl++, 0xffff, 0xffff, 0, G_TX_RENDERTILE, G_ON);

    /* the dome, then the cloud cap blended over it: colour the picture's,
     * alpha the picture's times the vertex's fade */
    for (i = 0; i < s_sky.nlists; i++) {
        const struct XSkyList *l = &s_sky.lists[i];
        if (!l->ntris)
            continue;
        gDPPipeSync(gdl++);
        if (i > 0) {
            gDPSetRenderMode(gdl++, G_RM_XLU_SURF, G_RM_XLU_SURF2);
            gDPSetCombineLERP(gdl++, 0, 0, 0, TEXEL0, TEXEL0, 0, SHADE, 0, 0, 0, 0, TEXEL0, TEXEL0, 0, SHADE, 0);
        } else {
            gDPSetRenderMode(gdl++, G_RM_OPA_SURF, G_RM_OPA_SURF2);
            gDPSetCombineMode(gdl++, G_CC_DECALRGB, G_CC_DECALRGB);
        }
        /* the dome's u wraps round the horizon; nothing else repeats */
        gDPLoadTextureBlock(gdl++, l->stand, G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                            i > 0 ? G_TX_CLAMP : G_TX_WRAP, G_TX_CLAMP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
        gSPDisplayList(gdl++, l->gdl);   /* arena memory: the raw pointer (D946) */
    }
    gSPSetGeometryMode(gdl++, G_ZBUFFER);
    gDPPipeSync(gdl++);
    return gdl;
}
