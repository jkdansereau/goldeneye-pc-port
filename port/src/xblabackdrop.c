/*
 * XBLA level backdrop (D905), drawn the way Dab's gebeanStageRenderBackdrop()
 * does: right after the sky, before the level, camera-relative, with no depth
 * test and no depth write, farthest triangle first.  The level's rooms then
 * cover it, and nothing of it can overlap a mountain.
 *
 * The triangles are a blob in the pccg sidecar image ("xbla-backdrop-<stage>",
 * written by tools_pc/xbla/xbla_rooms/backdrop.py build_blob()).  Without that
 * row (every stock level, and Dam with no XBLA data) the hook is a straight
 * call to the game's skyRender().
 *
 * Hooked by compiling src/game/lv.c with skyRender defined to
 * portSkyRenderHook (CMakeLists.txt): no src/game edit.
 */
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <ultra64.h>
#include "game/bondview.h"
#include "game/bg.h"
#include "game/dyn.h"
#include "game/player.h"
#include "game/lv.h"
#include "pccg.h"
#include "xblarooms.h"

/* the N64 headers shadow <math.h>/<stdio.h> */
extern float fmaxf(float, float);
extern float fminf(float, float);
extern float fabsf(float);
extern long lrintf(float);
extern int snprintf(char *, size_t, const char *, ...);
extern void osSyncPrintf(const char *, ...);
extern Gfx *skyRender(Gfx *gdl);
extern void guMtxF2L(float mf[4][4], Mtx *m);
extern void viGetZRange(f32 *zrange);
extern char *getenv(const char *);

struct bdVert { float x, y, z; int16_t s, t; uint8_t r, g, b, a; };

static const uint8_t *s_blob;
static uint32_t       s_size;
static int            s_stage = -2;

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static Gfx *backdropDraw(Gfx *gdl, const uint8_t *blob, uint32_t size)
{
    uint32_t ntri = rd32(blob + 4), tw0 = rd32(blob + 8), texnum = rd32(blob + 12), nw = rd32(blob + 16);
    const uint8_t *words = blob + 20;
    const uint8_t *vp = words + 8 * nw;
    f32 zr[2], mf[4][4], maxabs = 1.0f, ks, kv, scale = get_room_data_float2();
    f32 cx, cy, cz;
    uint32_t i, j, nv = ntri * 3;
    struct bdVert v;
    Vtx *vtx;
    Mtx *mtx, *proj;
    Mtxf *view, *projf;

    if (!ntri || 20 + 8 * nw + (size_t)nv * sizeof(struct bdVert) > size || g_CurrentPlayer == NULL)
        return gdl;

    /* camera position in file units (the vertices are file units; the matrix
     * brings them to model space by `scale`) */
    cx = g_CurrentPlayer->current_model_pos.f[0] / scale;
    cy = g_CurrentPlayer->current_model_pos.f[1] / scale;
    cz = g_CurrentPlayer->current_model_pos.f[2] / scale;

    for (i = 0; i < nv; i++) {
        memcpy(&v, vp + (size_t)i * sizeof(v), sizeof(v));
        maxabs = fmaxf(maxabs, fmaxf(fabsf(v.x - cx), fmaxf(fabsf(v.y - cy), fabsf(v.z - cz))));
    }
    /* s16 range for the vertices, and the far plane for the picture: scaling
     * about the eye moves nothing on screen when nothing is depth tested */
    ks = fminf(1.0f, 30000.0f / maxabs);
    viGetZRange(zr);
    /* D910: D909 raises the far plane to the XBLA mesh diagonal every tick,
     * and that push makes kv hit its 1.0 clamp and fling the dome ~9x farther
     * (into the mountain-room depth band, where it renders over the level's
     * 3D). Scale the dome against the level's OWN far (pre-D909, captured by
     * D909's TickFar) so it stays at its rounds-1-2 position: behind the
     * level's near geometry and clear of the far rooms. Non-XBLA stages and
     * the pre-raise first frame keep zr[1] (the own far, no change). */
    f32 domeFar = zr[1];
    f32 farOwn = portXblaRoomsFarOwn();
    if (farOwn > 0.0f)
        domeFar = farOwn;
    kv = fminf(1.0f, 0.9f * domeFar / (maxabs * 1.75f * scale));

    /* D910 probe (GE_XBDBG): where the dome's farthest vertex lands, and the
     * far plane it was scaled against (domeFar), vs the live zfar the level's
     * projection is built under (zr[1], pre-TickFar). */
    if (portXbdbgOn())
        osSyncPrintf("XBDBG: backdrop znear=%.1f zfar=%.1f plane=%.1f kv=%.4f "
                     "ks=%.4f scale=%.4f maxabs=%.1f dome_far=%.1f dome/zfar=%.3f\n",
                     zr[0], zr[1], domeFar, kv, ks, scale, maxabs,
                     maxabs * scale * kv,
                     (zr[1] > 0.0f) ? (maxabs * scale * kv) / zr[1] : -1.0f);

    vtx = dynAllocateVertices(nv);
    mtx = dynAllocateMatrix();
    proj = dynAllocateMatrix();
    view = camGetWorldToScreenMtxf();
    projf = currentPlayerGetProjectionMatrixF();
    if (!vtx || !mtx || !proj || !view || !projf)
        return gdl;

    for (i = 0; i < nv; i++) {
        memcpy(&v, vp + (size_t)i * sizeof(v), sizeof(v));
        vtx[i].v.ob[0] = (int16_t)lrintf((v.x - cx) * ks);
        vtx[i].v.ob[1] = (int16_t)lrintf((v.y - cy) * ks);
        vtx[i].v.ob[2] = (int16_t)lrintf((v.z - cz) * ks);
        vtx[i].v.flag = 0;
        vtx[i].v.tc[0] = v.s;
        vtx[i].v.tc[1] = v.t;
        vtx[i].v.cn[0] = v.r;
        vtx[i].v.cn[1] = v.g;
        vtx[i].v.cn[2] = v.b;
        vtx[i].v.cn[3] = v.a;
    }

    /* Dab gebeanStageRenderBackdrop(): the camera's turn and nothing of its
     * position (the vertices are already eye-relative), with the bare
     * projection. get_BONDdata_field_10E0() is projection x lookat(eye) and
     * would apply the eye a second time. */
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            mf[i][j] = (i < 3 && j < 3) ? view->m[i][j] * (scale * kv / ks) : 0.0f;
    mf[3][3] = 1.0f;
    guMtxF2L(mf, mtx);
    guMtxF2L(projf->m, proj);

    gdl = bgScissorCurrentPlayerViewDefault(gdl);
    gSPMatrix(gdl++, osVirtualToPhysical(proj), G_MTX_NOPUSH | G_MTX_LOAD | G_MTX_PROJECTION);
    gSPMatrix(gdl++, osVirtualToPhysical(mtx), G_MTX_NOPUSH | G_MTX_LOAD | G_MTX_MODELVIEW);
    gSPClearGeometryMode(gdl++, G_ZBUFFER | G_LIGHTING | G_FOG | G_CULL_BOTH | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR);
    gSPSetGeometryMode(gdl++, G_SHADE | G_SHADING_SMOOTH);

    for (i = 0; i < nw; i++) {
        gdl->words.w0 = rd32(words + 8 * i);
        gdl->words.w1 = rd32(words + 8 * i + 4);
        gdl++;
    }
    gdl->words.w0 = tw0;            /* the rooms' texture word: tile type, slot texnum */
    gdl->words.w1 = texnum;
    gdl++;

    for (i = 0; i < ntri; i += 10) {
        uint32_t n = ntri - i < 10 ? ntri - i : 10, k;

        gSPVertex(gdl++, osVirtualToPhysical(vtx + i * 3), n * 3, 0);
        for (k = 0; k < n; k++)
            gSP1Triangle(gdl++, k * 3, k * 3 + 1, k * 3 + 2, 0);
    }
    /* the frame turned the depth test on before the sky and nothing after
     * turns it back on: put back what was cleared (Dab's pattern) */
    gSPClearGeometryMode(gdl++, G_FOG | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR);
    gSPSetGeometryMode(gdl++, G_ZBUFFER);
    gDPPipeSync(gdl++);
    return gdl;
}

Gfx *portSkyRenderHook(Gfx *gdl)
{
    int stage = (int)lvlGetCurrentStageToLoad();

    gdl = skyRender(gdl);
    if (stage != s_stage) {
        char name[32];

        s_stage = stage;
        snprintf(name, sizeof(name), "xbla-backdrop-%d", stage);
        s_blob = (const uint8_t *)pccgFindBlob(name, &s_size);
        if (s_blob && memcmp(s_blob, "XBD1", 4) != 0)
            s_blob = NULL;
    }
    /* Off by default (2026-10-12): on Dam the XBLA rooms already draw every
     * mountain; the backdrop pass only added mis-textured bands over the sky
     * and showed over level 3D in play.  GE_XBBD=1 draws it (to revisit). */
    if (s_blob && getenv("GE_XBBD") && *getenv("GE_XBBD") == '1')
        gdl = backdropDraw(gdl, s_blob, s_size);
    return gdl;
}
