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
#include "game/bgfog.h"
#include "fr.h"
#include "pccg.h"
#include "xblarooms.h"
#include "xblamat.h"
#include "system.h"
#include "envflag.h"

/* the N64 headers shadow <math.h>/<stdio.h>/<stdlib.h> */
extern void *malloc(size_t);
extern void free(void *);
extern void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
extern float floorf(float);
extern float fmaxf(float, float);
extern float fminf(float, float);
extern float fabsf(float);
extern float sqrtf(float);
extern float acosf(float);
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

/* GE_XBBD=1 draws the backdrop; read once (per-frame hook, D302 class). */
static int backdropWanted(void)
{
    const char *e = GE_ENVSTR("GE_XBBD");
    return e && *e == '1';
}

/* D931: the runtime route's backdrop is drawn by default (Dab's), GE_XBBD=0
 * turns it off */
static int backdropRtWanted(void)
{
    const char *e = GE_ENVSTR("GE_XBBD");
    return !(e && *e == '0');
}

/* The far-plane fit (D910) and the camera's turn as the modelview, for
 * vertices already eye-relative in file units scaled by ks. NULL when a
 * matrix cannot be had (nothing emitted). */
static Gfx *bdBegin(Gfx *gdl, f32 maxabs, f32 ks)
{
    f32 zr[2], mf[4][4], kv, scale = get_room_data_float2();
    Mtx *mtx, *proj;
    Mtxf *view, *projf;
    int i, j;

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

    mtx = dynAllocateMatrix();
    proj = dynAllocateMatrix();
    view = camGetWorldToScreenMtxf();
    projf = currentPlayerGetProjectionMatrixF();
    if (!mtx || !proj || !view || !projf)
        return NULL;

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

    return gdl;
}

static Gfx *backdropDraw(Gfx *gdl, const uint8_t *blob, uint32_t size)
{
    uint32_t ntri = rd32(blob + 4), tw0 = rd32(blob + 8), texnum = rd32(blob + 12), nw = rd32(blob + 16);
    const uint8_t *words = blob + 20;
    const uint8_t *vp = words + 8 * nw;
    f32 maxabs = 1.0f, ks, scale = get_room_data_float2();
    f32 cx, cy, cz;
    uint32_t i, nv = ntri * 3;
    struct bdVert v;
    Vtx *vtx;
    Gfx *g;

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
    vtx = dynAllocateVertices(nv);
    if (!vtx)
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
    if (!(g = bdBegin(gdl, maxabs, ks)))
        return gdl;
    gdl = g;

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

/* -------------------------------------------------------------------------
 * The runtime route (xblalevelgame.c, GE_XBROOMS=1): the triangles Dab's
 * takeBackdrop() took out of the rooms, each with its picture's stand-in,
 * drawn as gebeanStageRenderBackdrop() does (gebeanstage.c:3893): farthest
 * from the eye first, sorted every frame; a texture load where the picture
 * changes; TEXEL0 x SHADE, XLU, no depth; fogged by the level's fog line at
 * its real depth (D931, Dab :3999).
 * ------------------------------------------------------------------------- */

struct bdRt { float pos[3][3]; float uv[3][2]; uint32_t argb[3]; void *stand; };

static struct bdRt *s_rt;
static int32_t      s_nrt;
static int          s_rtStage = -1;
static int32_t     *s_rtOrd;
static float       *s_rtDist;

void xblaBackdropSetRuntime(int stage, const struct XbmTri *tris, int num, void *const *stand)
{
    int32_t i, n = 0;

    free(s_rt); free(s_rtOrd); free(s_rtDist);
    s_rt = NULL; s_rtOrd = NULL; s_rtDist = NULL;
    s_nrt = 0;
    s_rtStage = -1;
    if (num <= 0 || !tris || !stand)
        return;
    s_rt = (struct bdRt *)malloc(sizeof(*s_rt) * num);
    s_rtOrd = (int32_t *)malloc(sizeof(int32_t) * num);
    s_rtDist = (float *)malloc(sizeof(float) * num);
    if (!s_rt || !s_rtOrd || !s_rtDist) {
        xblaBackdropSetRuntime(-1, NULL, 0, NULL);
        return;
    }
    for (i = 0; i < num; i++) {
        if (tris[i].tex < 0 || !stand[tris[i].tex])
            continue;
        memcpy(s_rt[n].pos, tris[i].pos, sizeof(s_rt[n].pos));
        memcpy(s_rt[n].uv, tris[i].uv, sizeof(s_rt[n].uv));
        memcpy(s_rt[n].argb, tris[i].argb, sizeof(s_rt[n].argb));
        s_rt[n].stand = stand[tris[i].tex];
        n++;
    }
    s_nrt = n;
    s_rtStage = stage;
    sysLogPrintf(LOG_NOTE, "xblabackdrop: stage %d: runtime backdrop, %d of %d triangles kept%s",
                 stage, n, num, backdropRtWanted() ? ", drawn after the sky (GE_XBBD=0 turns it off)" : ", not drawn (GE_XBBD=0)");
}

static int bdRtFar(const void *a, const void *b)
{
    const float da = s_rtDist[*(const int32_t *)a], db = s_rtDist[*(const int32_t *)b];
    return da > db ? -1 : da < db ? 1 : *(const int32_t *)a - *(const int32_t *)b;
}

static int16_t bdS16(float x)
{
    return (int16_t)lrintf(fmaxf(-32768.0f, fminf(32767.0f, x)));
}

/* row vector p (w = 1) times a GoldenEye Mtxf: out[j] = sum_i p[i] m[i][j] + m[3][j] */
static void bdMul(const float p[3], const float m[4][4], float out[4])
{
    int j;
    for (j = 0; j < 4; j++)
        out[j] = p[0] * m[0][j] + p[1] * m[1][j] + p[2] * m[2][j] + m[3][j];
}

static void bdMul4(const float p[4], const float m[4][4], float out[4])
{
    int j;
    for (j = 0; j < 4; j++)
        out[j] = p[0] * m[0][j] + p[1] * m[1][j] + p[2] * m[2][j] + p[3] * m[3][j];
}

/* D931: the eye the view matrix was built at (bondview2.c: field_10CC is
 * matrix_4x4_set_lookat at cam_pos): p_eye = p M + T is 0 at p = -T M^-1;
 * the look-at's 3x3 is orthonormal, so M^-1 = M^T */
static void bdEye(const Mtxf *view, float eye[3])
{
    int k;
    for (k = 0; k < 3; k++)
        eye[k] = -(view->m[3][0] * view->m[k][0] + view->m[3][1] * view->m[k][1] + view->m[3][2] * view->m[k][2]);
}

/*
 * D931, Dab gebeanStageRenderBackdrop (gebeanstage.c:3893): drawn where it is
 * - camera-relative, so moving moves it against the peaks - but scaled
 * towards the eye so its farthest vertex sits at 0.45 of the far plane
 * (scaling about the eye moves nothing on screen); no depth test, farthest
 * triangle first; fogged by the level's fog at the depth it really stands at.
 * The eye is the view matrix's own (cam_pos): the first port took the
 * player's model position, which is not the eye, so every vertex was off by
 * the eye's offset and the band slid against the world. Vertices bounded for
 * s16 by the largest component, so none clamps.
 *
 * GE_XBBDCHECK=1 (plan A2): on the first frame drawn, each vertex projected
 * as emitted (s16, scaled rotation) against its world point under the full
 * view: max error in pixels and the s16 clamps, logged once.
 */
static Gfx *backdropDrawRt(Gfx *gdl)
{
    const f32 scale = get_room_data_float2();   /* bg-file units -> world */
    static int checked;
    f32 eye[3], c[3], zr[2], mf[4][4], maxabs = 1.0f, far2 = 0.0f, ks, kv, depth;
    int32_t t, i, clamps = 0;
    void *cur = NULL;
    Vtx *vtx;
    Mtx *mtx, *proj;
    Mtxf *view, *projf;
    int j, k;

    if (!s_nrt || g_CurrentPlayer == NULL)
        return gdl;
    view = camGetWorldToScreenMtxf();
    projf = currentPlayerGetProjectionMatrixF();
    if (!view || !projf || scale <= 0.0f)
        return gdl;
    bdEye(view, eye);
    for (k = 0; k < 3; k++)
        c[k] = eye[k] / scale;

    for (t = 0; t < s_nrt; t++) {
        f32 m[3] = { 0, 0, 0 };
        for (j = 0; j < 3; j++) {
            const f32 x = s_rt[t].pos[j][0] - c[0], y = s_rt[t].pos[j][1] - c[1], z = s_rt[t].pos[j][2] - c[2];
            maxabs = fmaxf(maxabs, fmaxf(fabsf(x), fmaxf(fabsf(y), fabsf(z))));
            far2 = fmaxf(far2, x * x + y * y + z * z);
            m[0] += x; m[1] += y; m[2] += z;
        }
        s_rtOrd[t] = t;
        s_rtDist[t] = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
    }
    qsort(s_rtOrd, s_nrt, sizeof(int32_t), bdRtFar);

    viGetZRange(zr);
    vtx = dynAllocateVertices(s_nrt * 3);
    mtx = dynAllocateMatrix();
    proj = dynAllocateMatrix();
    if (!vtx || !mtx || !proj || far2 <= 1.0f || zr[1] <= zr[0])
        return gdl;

    ks = 32000.0f / maxabs;                                 /* file units -> Vtx */
    kv = zr[1] * 0.45f / (sqrtf(far2) * ks);                /* Vtx -> eye: farthest at 0.45 far */
    depth = ks * kv / scale;                                /* drawn eye depth per world unit */

    for (t = 0; t < s_nrt; t++) {
        const struct bdRt *r = &s_rt[s_rtOrd[t]];
        /* a triangle's own window on the picture, which wraps; v turned over
         * as the rooms' are (the stand-in is bound bottom row first) */
        const f32 su = floorf(r->uv[0][0]), sv = floorf(r->uv[0][1]) + 1.0f;
        for (j = 0; j < 3; j++) {
            Vtx *v = &vtx[t * 3 + j];
            for (k = 0; k < 3; k++) {
                const f32 x = (r->pos[j][k] - c[k]) * ks;
                clamps += x < -32768.0f || x > 32767.0f;
                v->v.ob[k] = bdS16(x);
            }
            v->v.flag = 0;
            v->v.tc[0] = bdS16((r->uv[j][0] - su) * 1024.0f);   /* 32 texels x 32 */
            v->v.tc[1] = bdS16((sv - r->uv[j][1]) * 1024.0f);
            v->v.cn[0] = (r->argb[j] >> 16) & 0xff;
            v->v.cn[1] = (r->argb[j] >> 8) & 0xff;
            v->v.cn[2] = r->argb[j] & 0xff;
            v->v.cn[3] = r->argb[j] >> 24;
        }
    }

    /* the camera's turn and nothing of its position */
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            mf[i][j] = (i < 3 && j < 3) ? view->m[i][j] * kv : 0.0f;
    mf[3][3] = 1.0f;
    guMtxF2L(mf, mtx);
    guMtxF2L(projf->m, proj);

    if (!checked && GE_ENVFLAG("GE_XBBDCHECK")) {
        /* on-screen vertices (true |NDC| <= 2): the pixel error; every vertex:
         * the angle between its true and drawn eye-space directions (a vertex
         * beside the eye has w ~ 0, where NDC means nothing) */
        f32 err = 0.0f, ang = 0.0f;
        int32_t onscreen = 0;
        const f32 hw = viGetViewWidth() * 0.5f, hh = viGetViewHeight() * 0.5f;
        checked = 1;
        for (t = 0; t < s_nrt * 3; t++) {
            const struct bdRt *r = &s_rt[s_rtOrd[t / 3]];
            f32 pw[3], e1[4], c1[4], e2[4], c2[4], pv[3], l1, l2, d;
            for (k = 0; k < 3; k++) {
                pw[k] = r->pos[t % 3][k] * scale;
                pv[k] = vtx[t].v.ob[k];
            }
            bdMul(pw, view->m, e1);
            bdMul4(e1, projf->m, c1);
            bdMul(pv, mf, e2);
            bdMul4(e2, projf->m, c2);
            l1 = sqrtf(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
            l2 = sqrtf(e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2]);
            if (l1 > 0.0f && l2 > 0.0f) {
                d = (e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2]) / (l1 * l2);
                ang = fmaxf(ang, acosf(fminf(1.0f, fmaxf(-1.0f, d))) * 57.29578f);
            }
            if (c1[3] > 1e-3f && c2[3] > 1e-3f && fabsf(c1[0] / c1[3]) <= 2.0f && fabsf(c1[1] / c1[3]) <= 2.0f) {
                onscreen++;
                err = fmaxf(err, fmaxf(fabsf(c1[0] / c1[3] - c2[0] / c2[3]) * hw, fabsf(c1[1] / c1[3] - c2[1] / c2[3]) * hh));
            }
        }
        sysLogPrintf(LOG_NOTE, "xblabackdrop: A2 check: %d vertices (%d on screen), max reprojection error %.3f px, "
                     "max direction error %.4f deg, %d s16 clamps, "
                     "eye (%.0f %.0f %.0f), model (%.0f %.0f %.0f), farthest at %.0f of far %.0f",
                     s_nrt * 3, onscreen, (double)err, (double)ang, clamps, (double)eye[0], (double)eye[1], (double)eye[2],
                     (double)g_CurrentPlayer->current_model_pos.f[0], (double)g_CurrentPlayer->current_model_pos.f[1],
                     (double)g_CurrentPlayer->current_model_pos.f[2], (double)(sqrtf(far2) * ks * kv), (double)zr[1]);
    }

    gdl = bgScissorCurrentPlayerViewDefault(gdl);
    gSPMatrix(gdl++, osVirtualToPhysical(proj), G_MTX_NOPUSH | G_MTX_LOAD | G_MTX_PROJECTION);
    gSPMatrix(gdl++, osVirtualToPhysical(mtx), G_MTX_NOPUSH | G_MTX_LOAD | G_MTX_MODELVIEW);
    gDPPipeSync(gdl++);
    gDPSetCycleType(gdl++, G_CYC_1CYCLE);
    gDPSetTexturePersp(gdl++, G_TP_PERSP);
    gDPSetTextureLOD(gdl++, G_TL_TILE);
    gDPSetTextureConvert(gdl++, G_TC_FILT);
    gDPSetTextureFilter(gdl++, G_TF_BILERP);
    gDPSetAlphaCompare(gdl++, G_AC_NONE);
    gSPClearGeometryMode(gdl++, G_ZBUFFER | G_LIGHTING | G_FOG | G_CULL_BOTH | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR);
    gSPSetGeometryMode(gdl++, G_SHADE | G_SHADING_SMOOTH);
    /* fogged as the rooms are, by where it really stands (Dab :3999); the
     * rooms set their own fog line again (bg.c fogSetRenderFogColor) */
    if (g_FogSkyIsEnabled) {
        struct CurrentEnvironmentRecord *env = fogGetCurrentEnvironmentp();
        gDPSetRenderMode(gdl++, G_RM_FOG_SHADE_A, G_RM_XLU_SURF2);
        gDPSetFogColor(gdl++, env->Red, env->Green, env->Blue, 0xff);
        gSPFogPosition(gdl++, env->DifferenceFromFarIntensity, env->FarIntensity);
        gdl = (Gfx *)portXblaRoomsFogLineAt(gdl, env->DifferenceFromFarIntensity, env->FarIntensity, depth);
        {   /* D1006: the release's fog, by where the backdrop really stands */
            extern void *portXblaFogApplyAt(void *gdl, float depth);
            gdl = (Gfx *)portXblaFogApplyAt(gdl, depth);
        }
        gSPSetGeometryMode(gdl++, G_FOG);
    } else {
        gDPSetRenderMode(gdl++, G_RM_XLU_SURF, G_RM_XLU_SURF2);
    }
    gDPSetCombineLERP(gdl++, TEXEL0, 0, SHADE, 0, TEXEL0, 0, SHADE, 0, TEXEL0, 0, SHADE, 0, TEXEL0, 0, SHADE, 0);
    gSPTexture(gdl++, 0xffff, 0xffff, 0, G_TX_RENDERTILE, G_ON);

    /* a load is five whole triangles (GoldenEye's 16-vertex buffer); the
     * picture is bound where it changes */
    for (i = 0; i < s_nrt; i += 5) {
        const int32_t n = s_nrt - i < 5 ? s_nrt - i : 5;
        int32_t q;
        gSPVertex(gdl++, osVirtualToPhysical(vtx + i * 3), n * 3, 0);
        for (q = 0; q < n; q++) {
            void *st = s_rt[s_rtOrd[i + q]].stand;
            if (st != cur) {
                cur = st;
                gDPPipeSync(gdl++);
                gDPLoadTextureBlock(gdl++, st, G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                                    G_TX_WRAP, G_TX_WRAP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
            }
            gSP1Triangle(gdl++, q * 3, q * 3 + 1, q * 3 + 2, 0);
        }
    }
    gSPClearGeometryMode(gdl++, G_FOG | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR);
    gSPSetGeometryMode(gdl++, G_ZBUFFER);
    gDPPipeSync(gdl++);
    return gdl;
}

Gfx *portSkyRenderHook(Gfx *gdl)
{
    int stage = (int)lvlGetCurrentStageToLoad();

    /* D930: the release's own sky where Dab draws it (xblasky.c), else
     * GoldenEye's */
    {
        extern Gfx *xblaSkyRender(Gfx *gdl);
        Gfx *hd = xblaSkyRender(gdl);
        gdl = hd ? hd : skyRender(gdl);
    }
    if (stage != s_stage) {
        char name[32];

        s_stage = stage;
        snprintf(name, sizeof(name), "xbla-backdrop-%d", stage);
        s_blob = (const uint8_t *)pccgFindBlob(name, &s_size);
        if (s_blob && memcmp(s_blob, "XBD1", 4) != 0)
            s_blob = NULL;
    }
    /* The runtime route's backdrop: on by default since D931 (M2 2026-10-12's
     * broken polygons over the sky: it was placed about the player's model
     * position, not the eye), GE_XBBD=0 turns it off. No offline blob draws
     * for a runtime stage. */
    if (s_rtStage == stage) {
        if (backdropRtWanted())
            gdl = backdropDrawRt(gdl);
        return gdl;
    }
    /* Off by default (2026-10-12): on Dam the XBLA rooms already draw every
     * mountain; the backdrop pass only added mis-textured bands over the sky
     * and showed over level 3D in play.  GE_XBBD=1 draws it (to revisit). */
    if (s_blob && backdropWanted())
        gdl = backdropDraw(gdl, s_blob, s_size);
    return gdl;
}
