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
#include "xblachr.h"
#include "xblatexfix.h"

extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);
extern char *getenv(const char *name);
extern int snprintf(char *str, size_t size, const char *format, ...);
extern double floor(double);
extern float sqrtf(float);
extern float floorf(float);
extern float fabsf(float);
extern void *xblaArenaAlloc(size_t n);   /* xblaarena.c: >= 4 GiB, GBI-safe */

#define XBP_MAXMODELS 256   /* every xblaproptable.h row (184), kept across levels */
#define XBP_MAXPICS 32
#define XBP_MAXPARTS 8      /* D937: moving parts with a list of their own */
#define XBP_MAXNODES 1024
extern s32 modelFindNodeMtxIndex(ModelNode *node, s32 arg1);


struct XbpModel {
    const void *obj;          /* ModelFileHeader */
    const void *firstnode;    /* the DL node that draws the HD mesh */
    int state;                /* 0 unbuilt, 1 built, -1 none / failed */
    const char *name;
    int secondaryLogged;
    Gfx *gdl;
    Gfx empty[1];
    /* D937: the model's own moving parts - the DL node that loads each part's
     * matrix draws that part's HD triangles (found again by matrix on a new
     * level's header) */
    int nparts;
    int partmtx[XBP_MAXPARTS];
    const void *partnode[XBP_MAXPARTS];
    Gfx *partgdl[XBP_MAXPARTS];
    /* D939: the HD body and a live screen's programme on the same node */
    Gfx *wrap;
    int wrapAt;
    int screenLogged;
    /* D940: the programme's corners on the HD model's own screen, per part */
    int screenfit;
    float screenquad[4][4][3];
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
    const uint8_t *clampU;   /* D938: clamp cards sample s clamped too */
};

static int xbpBind(void *ctx, struct XblLeaf *l, int32_t tex, int clampV, int alpha)
{
    const struct XbpBindCtx *b = (const struct XbpBindCtx *)ctx;
    Gfx tmp[8], *g = tmp, *q;
    (void)alpha;
    if (tex < 0)
        return 0;
    gDPLoadTextureBlock(g++, b->stand[tex], G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                        b->clampU && b->clampU[tex] ? G_TX_CLAMP : G_TX_WRAP, clampV ? G_TX_CLAMP : G_TX_WRAP,
                        5, 5, G_TX_NOLOD, G_TX_NOLOD);
    for (q = tmp; q < g; q++)
        xblLeafEmit(l, (uintptr_t)q->words.w0, (uintptr_t)q->words.w1);
    return 0;
}


/* D937 helpers -------------------------------------------------------------- */

/* a model list address as the node holds it (segment 5 into the file) */
static const Gfx *xbpResolve(const void *gv, const void *base)
{
    const uintptr_t v = (uintptr_t)gv;
    return (v >> 24) == 0x05 && v < 0x10000000u && base ? (const Gfx *)((const uint8_t *)base + (v & 0x00FFFFFEu))
                                                         : (const Gfx *)gv;
}

/* the matrix a list loads first, before its first G_VTX (Dab
 * beanWalkListMatrices: the index is the G_MTX offset / one matrix); -1 none */
static int xbpListMtx(const Gfx *o, Gfx *cmd)
{
    int k;
    for (k = 0; o && k < 64; k++) {
        const uint32_t op = (uint32_t)(o[k].words.w0 >> 24);
        if (op == 0x01) {
            if (cmd)
                *cmd = o[k];
            return (int)(((uint32_t)o[k].words.w1 & 0xffffffu) / 64u);
        }
        if (op == 0x04 || op == 0xB8)
            break;
    }
    return -1;
}

static int xbpNodes(const void *obj, ModelNode **out, int max)
{
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    ModelNode *n = hdr ? hdr->RootNode : NULL;
    int c = 0;
    while (n && c < max) {
        out[c++] = n;
        if (n->Child)
            n = n->Child;
        else {
            while (n && !n->Next)
                n = n->Parent;
            if (n)
                n = n->Next;
        }
    }
    return c;
}

/* the first DL node whose list loads matrix `mtx` (and that command) */
static ModelNode *xbpHostNode(ModelNode **nodes, int nn, int mtx, Gfx *cmd)
{
    int k;
    for (k = 0; k < nn; k++)
        if ((nodes[k]->Opcode & 0xff) == MODELNODE_OPCODE_DLCOLLISION) {
            const union ModelRoData *rd = nodes[k]->Data;
            if (xbpListMtx(xbpResolve(rd->DisplayListCollisions.Primary, rd->DisplayListCollisions.BaseAddr), cmd) == mtx)
                return nodes[k];
        }
    return NULL;
}

struct XbpParts {
    int n, unhosted;
    int mtx[XBP_MAXPARTS];
    float origin[XBP_MAXPARTS][3];
    const void *node[XBP_MAXPARTS];
    Gfx cmd[XBP_MAXPARTS];
    int bonepart[32];   /* 0 the body, else part index + 1 */
};

static void xbpTakeBone(struct XbpParts *P, ModelNode **nodes, int nn, int b, int pm, const float at[3])
{
    int k;
    Gfx cmd;
    ModelNode *host;
    for (k = 0; k < P->n; k++)
        if (P->mtx[k] == pm) {
            P->bonepart[b] = k + 1;
            return;
        }
    if (P->n >= XBP_MAXPARTS || (host = xbpHostNode(nodes, nn, pm, &cmd)) == NULL) {
        P->unhosted++;
        return;
    }
    P->mtx[P->n] = pm;
    P->origin[P->n][0] = at[0];
    P->origin[P->n][1] = at[1];
    P->origin[P->n][2] = at[2];
    P->node[P->n] = host;
    P->cmd[P->n] = cmd;
    P->bonepart[b] = ++P->n;
}

/* Dab gebeanBuildRigid :7436-7600. A bone of Bean's mesh that stands where
 * the model has a group node of its own under the body's matrix is that
 * node's: the military truck's four wheels (bones 6-9, each wheel's centre)
 * are its parts 1-4, which the game rolls and steers by their matrices. On
 * the part's axle line (x within 350 - GoldenEye's rear wheel nodes stand a
 * third of the way in) and within 25 across it. And a part that hangs from a
 * part (the tank's barrel under its turret): the node's place is its origin
 * plus each parent group's up to the body's, and the nearest bone within 100
 * takes it. GoldenEye has no held-position nodes (Dab's helicopter rotors). */
static void xbpFindParts(const void *obj, int mtx, const struct XbPropMesh *m, struct XbpParts *P)
{
    static ModelNode *nodes[XBP_MAXNODES];
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    const int nn = xbpNodes(obj, nodes, XBP_MAXNODES);
    int b, k;

    memset(P, 0, sizeof(*P));
    for (b = 0; b < m->nbones && b < 32; b++) {
        const float *at = m->bind[b];
        for (k = 0; k < nn; k++) {
            ModelNode *g = nodes[k];
            const union ModelRoData *rd = g->Data;
            float d[3];
            int pm;
            if ((g->Opcode & 0xff) != MODELNODE_OPCODE_GROUP)
                continue;
            pm = rd->Group.MatrixID0;
            if (pm == mtx || pm < 0 || pm >= hdr->numMatrices || !g->Parent || modelFindNodeMtxIndex(g->Parent, 0) != mtx)
                continue;
            d[0] = at[0] - rd->Group.Origin.x;
            d[1] = at[1] - rd->Group.Origin.y;
            d[2] = at[2] - rd->Group.Origin.z;
            if (d[1] * d[1] + d[2] * d[2] < 25.0f * 25.0f && d[0] * d[0] < 350.0f * 350.0f) {
                float o[3];
                o[0] = rd->Group.Origin.x;
                o[1] = rd->Group.Origin.y;
                o[2] = rd->Group.Origin.z;
                xbpTakeBone(P, nodes, nn, b, pm, o);
                break;
            }
        }
    }
    for (b = 0; b < m->nbones && b < 32; b++) {
        const float *at = m->bind[b];
        float best = 100.0f * 100.0f, bo[3] = { 0, 0, 0 };
        int bpm = -1;
        if (P->bonepart[b])
            continue;
        for (k = 0; k < nn; k++) {
            ModelNode *g = nodes[k], *up;
            const union ModelRoData *rd = g->Data;
            float place[3], dist;
            int pm, walked = 0;
            if ((g->Opcode & 0xff) != MODELNODE_OPCODE_GROUP)
                continue;
            pm = rd->Group.MatrixID0;
            if (pm == mtx || pm < 0 || pm >= hdr->numMatrices || !g->Parent || modelFindNodeMtxIndex(g->Parent, 0) == mtx)
                continue;
            place[0] = rd->Group.Origin.x;
            place[1] = rd->Group.Origin.y;
            place[2] = rd->Group.Origin.z;
            for (up = g->Parent; up && walked < 64; up = up->Parent, walked++) {
                const int t = up->Opcode & 0xff;
                if (t == MODELNODE_OPCODE_GROUP) {
                    if (up->Data->Group.MatrixID0 == mtx)
                        break;
                    place[0] += up->Data->Group.Origin.x;
                    place[1] += up->Data->Group.Origin.y;
                    place[2] += up->Data->Group.Origin.z;
                } else if (t == MODELNODE_OPCODE_HEADER || t == MODELNODE_OPCODE_LOD || t == MODELNODE_OPCODE_SWITCH
                           || t == MODELNODE_OPCODE_HEAD) {
                    up = NULL;
                    break;
                }
            }
            if (!up || (up->Opcode & 0xff) != MODELNODE_OPCODE_GROUP || up->Data->Group.MatrixID0 != mtx)
                continue;
            dist = (at[0] - place[0]) * (at[0] - place[0]) + (at[1] - place[1]) * (at[1] - place[1])
                 + (at[2] - place[2]) * (at[2] - place[2]);
            if (dist < best) {
                best = dist;
                bpm = pm;
                bo[0] = place[0]; bo[1] = place[1]; bo[2] = place[2];
            }
        }
        if (bpm >= 0)
            xbpTakeBone(P, nodes, nn, b, bpm, bo);
    }
}


/* D939, Dab gebean.c beanFindScreens / beanScreenBacking (:6626-6760):
 * GoldenEye draws a monitor's programme on the list of model part 0 to 3
 * (propobj.c, the screen node's live list replaced each frame). Bean's mesh
 * marks the same screen with a placeholder picture, a black and white spiral
 * that lies on GoldenEye's quad to within a unit - the two fought. It stays
 * as the screen's backing: laid flat 2% of the screen's size behind the
 * quad, where the programme always wins, and black, which shows through a
 * programme that is not opaque. */
#define XBP_MAXSCREENS 4
static const char kScreenPlaceholder[] = "_0x008C4635";

struct XbpScreen { float origin[3], axis[3][3], lo[2], hi[2], size; int quad, corners, part, fit; float fitlo[2], fithi[2]; };

static int xbpFindScreens(const void *obj, int bodymtx, struct XbpScreen *out)
{
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    int part, num = 0;

    for (part = 0; hdr && part < 4 && part < hdr->numSwitches; part++) {
        ModelNode *node = hdr->Switches ? hdr->Switches[part] : NULL;
        const union ModelRoData *rd;
        const Vertex *vx;
        struct XbpScreen *sc = &out[num];
        float c[4][3], e[3], f[3], *n = sc->axis[2], len, size;
        int i, k, a;

        if (!node || (node->Opcode & 0xff) != MODELNODE_OPCODE_DLCOLLISION)
            continue;
        rd = node->Data;
        vx = (const Vertex *)xbpResolve(rd->DisplayListCollisions.Vertices, rd->DisplayListCollisions.BaseAddr);
        if (!vx || rd->DisplayListCollisions.numVertices < 4
            || xbpListMtx(xbpResolve(rd->DisplayListCollisions.Primary, rd->DisplayListCollisions.BaseAddr), NULL) != bodymtx)
            continue;
        for (i = 0; i < 4; i++) {
            c[i][0] = vx[i].coord.x;
            c[i][1] = vx[i].coord.y;
            c[i][2] = vx[i].coord.z;
        }
        for (k = 0; k < 3; k++) {
            e[k] = c[1][k] - c[0][k];
            f[k] = c[2][k] - c[0][k];
        }
        /* drawn (0 1 2) (0 2 3) with the back culled: the side it is seen from */
        n[0] = e[1] * f[2] - e[2] * f[1];
        n[1] = e[2] * f[0] - e[0] * f[2];
        n[2] = e[0] * f[1] - e[1] * f[0];
        len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        size = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        if (len < 1.0f || size < 1.0f)
            continue;
        for (k = 0; k < 3; k++) {
            n[k] /= len;
            sc->axis[0][k] = e[k] / size;
            sc->origin[k] = c[0][k];
        }
        sc->axis[1][0] = n[1] * sc->axis[0][2] - n[2] * sc->axis[0][1];
        sc->axis[1][1] = n[2] * sc->axis[0][0] - n[0] * sc->axis[0][2];
        sc->axis[1][2] = n[0] * sc->axis[0][1] - n[1] * sc->axis[0][0];
        for (a = 0; a < 2; a++) {
            sc->lo[a] = sc->hi[a] = 0.0f;
            for (i = 1; i < 4; i++) {
                const float at = (c[i][0] - c[0][0]) * sc->axis[a][0] + (c[i][1] - c[0][1]) * sc->axis[a][1]
                               + (c[i][2] - c[0][2]) * sc->axis[a][2];
                sc->lo[a] = at < sc->lo[a] ? at : sc->lo[a];
                sc->hi[a] = at > sc->hi[a] ? at : sc->hi[a];
            }
        }
        sc->size = sc->hi[0] - sc->lo[0] > sc->hi[1] - sc->lo[1] ? sc->hi[0] - sc->lo[0] : sc->hi[1] - sc->lo[1];
        sc->quad = rd->DisplayListCollisions.numVertices == 4;
        sc->corners = 0;
        sc->part = part;
        sc->fit = 0;
        num++;
    }
    return num;
}

/* Dab beanScreenBacking: a placeholder vertex on a screen (5% of its size
 * off the plane, 10% past its edges) goes onto the plane 2% behind it */
static int xbpScreenBacking(const struct XbpScreen *screens, int n, float *pos)
{
    int i, k;
    for (i = 0; i < n; i++) {
        const struct XbpScreen *sc = &screens[i];
        const float d[3] = { pos[0] - sc->origin[0], pos[1] - sc->origin[1], pos[2] - sc->origin[2] };
        const float u = d[0] * sc->axis[0][0] + d[1] * sc->axis[0][1] + d[2] * sc->axis[0][2];
        const float v = d[0] * sc->axis[1][0] + d[1] * sc->axis[1][1] + d[2] * sc->axis[1][2];
        const float w = d[0] * sc->axis[2][0] + d[1] * sc->axis[2][1] + d[2] * sc->axis[2][2];
        const float margin = sc->size * 0.1f;
        if (w >= -sc->size * 0.05f && w <= sc->size * 0.05f
            && u >= sc->lo[0] - margin && u <= sc->hi[0] + margin
            && v >= sc->lo[1] - margin && v <= sc->hi[1] + margin) {
            const float back = w + sc->size * 0.02f;
            for (k = 0; k < 3; k++)
                pos[k] -= sc->axis[2][k] * back;
            return 1;
        }
    }
    return 0;
}

/* Dab beanScreenRecesses (:7279): which corners of a screen a vertex of
 * Bean's own (not the placeholder) lies on, in its plane, within 1% */
static void xbpScreenCorners(struct XbpScreen *sc, const float *pos)
{
    const float d[3] = { pos[0] - sc->origin[0], pos[1] - sc->origin[1], pos[2] - sc->origin[2] };
    const float u = d[0] * sc->axis[0][0] + d[1] * sc->axis[0][1] + d[2] * sc->axis[0][2];
    const float v = d[0] * sc->axis[1][0] + d[1] * sc->axis[1][1] + d[2] * sc->axis[1][2];
    const float w = d[0] * sc->axis[2][0] + d[1] * sc->axis[2][1] + d[2] * sc->axis[2][2];
    const float margin = sc->size * 0.01f;
    int c;
    if (w < -margin || w > margin)
        return;
    for (c = 0; c < 4; c++) {
        const float cu = (c == 1 || c == 2) ? sc->hi[0] : sc->lo[0];
        const float cv = c >= 2 ? sc->hi[1] : sc->lo[1];
        if (fabsf(u - cu) <= margin && fabsf(v - cv) <= margin)
            sc->corners |= 1 << c;
    }
}

/* Dab beanScreenFace (:6797): on a screen whose node is the quad alone and
 * that Bean's model has a recess on all four corners of, a vertex of Bean's
 * own within 1% of the plane and of the edges is the recess's back - laid 2%
 * behind as the backing is (Dam's modem box's back quad fought the screen) */
static int xbpScreenFace(const struct XbpScreen *screens, int n, float *pos)
{
    int i, k;
    for (i = 0; i < n; i++) {
        const struct XbpScreen *sc = &screens[i];
        const float d[3] = { pos[0] - sc->origin[0], pos[1] - sc->origin[1], pos[2] - sc->origin[2] };
        const float u = d[0] * sc->axis[0][0] + d[1] * sc->axis[0][1] + d[2] * sc->axis[0][2];
        const float v = d[0] * sc->axis[1][0] + d[1] * sc->axis[1][1] + d[2] * sc->axis[1][2];
        const float w = d[0] * sc->axis[2][0] + d[1] * sc->axis[2][1] + d[2] * sc->axis[2][2];
        const float margin = sc->size * 0.01f;
        if (sc->quad && sc->corners == 0xf && w >= -margin && w <= margin
            && u >= sc->lo[0] - margin && u <= sc->hi[0] + margin && v >= sc->lo[1] - margin && v <= sc->hi[1] + margin) {
            const float back = w + sc->size * 0.02f;
            for (k = 0; k < 3; k++)
                pos[k] -= sc->axis[2][k] * back;
            return 1;
        }
    }
    return 0;
}


/* D940, Dab gebean.c beanScreenFitPicture (:6826): the screen painted on a
 * flat front - the dark patch of the picture under the quad's middle, flooded
 * out from the texel there, taken back through the triangle's own mapping to
 * the quad's plane. p = the triangle's plane coords, t = its UVs. */
static int xbpScreenFitPicture(const struct XbTex *tex, const float p[3][2], const float t[3][2],
                               float cu, float cv, float *lo, float *hi)
{
    float det, m[2][2], mi[2][2], cs, ct;
    int w, h, x0, y0, minx, maxx, miny, maxy, limit, start, ok = 1, head = 0, tail = 0, r, c, a;
    uint8_t *rgba, *seen;
    int32_t *queue;

    det = (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) - (p[2][0] - p[0][0]) * (p[1][1] - p[0][1]);
    if (fabsf(det) < 1e-6f)
        return 0;
    {
        const float a0 = (p[2][1] - p[0][1]) / det, b0 = -(p[2][0] - p[0][0]) / det;
        const float c0 = -(p[1][1] - p[0][1]) / det, e0 = (p[1][0] - p[0][0]) / det;
        for (r = 0; r < 2; r++) {
            const float d1 = t[1][r] - t[0][r], d2 = t[2][r] - t[0][r];
            m[r][0] = d1 * a0 + d2 * c0;
            m[r][1] = d1 * b0 + d2 * e0;
        }
    }
    det = m[0][0] * m[1][1] - m[0][1] * m[1][0];
    if (fabsf(det) < 1e-12f)
        return 0;
    mi[0][0] = m[1][1] / det;
    mi[0][1] = -m[0][1] / det;
    mi[1][0] = -m[1][0] / det;
    mi[1][1] = m[0][0] / det;
    cs = t[0][0] + m[0][0] * (cu - p[0][0]) + m[0][1] * (cv - p[0][1]);
    ct = t[0][1] + m[1][0] * (cu - p[0][0]) + m[1][1] * (cv - p[0][1]);

    if (!tex->gpu || (rgba = xbtexDecode(tex->gpu, tex->gpulen, tex->fmt, tex->w, tex->h, tex->swap, tex->mips)) == NULL)
        return 0;
    w = tex->w;
    h = tex->h;
    xbtfBleedCutout(rgba, (uint32_t)w, (uint32_t)h);
    /* Dab's rows are the picture's bottom first (beanDecodeTexture) */
    for (r = 0; r < h / 2; r++)
        for (c = 0; c < w * 4; c++) {
            const uint8_t tmp = rgba[(size_t)r * w * 4 + c];
            rgba[(size_t)r * w * 4 + c] = rgba[(size_t)(h - 1 - r) * w * 4 + c];
            rgba[(size_t)(h - 1 - r) * w * 4 + c] = tmp;
        }
    seen = (uint8_t *)calloc((size_t)w * h, 1);
    queue = (int32_t *)malloc((size_t)w * h * 2 * sizeof(int32_t));
    if (!seen || !queue) {
        free(rgba); free(seen); free(queue);
        return 0;
    }
    x0 = (int)floorf(cs * w);
    y0 = (int)floorf((1.0f - ct) * h);
    minx = maxx = x0;
    miny = maxy = y0;
    {
        const int wx = ((x0 % w) + w) % w, wy = ((y0 % h) + h) % h;
        const uint8_t *px = &rgba[((size_t)wy * w + wx) * 4];
        int dark = px[0] > px[1] ? px[0] : px[1];
        dark = px[2] > dark ? px[2] : dark;
        start = dark;
    }
    if (start > 96)   /* a screen is dark; the case round it is not */
        ok = 0;
    limit = start + 16;
    queue[tail++] = x0;
    queue[tail++] = y0;
    seen[(size_t)(((y0 % h) + h) % h) * w + ((x0 % w) + w) % w] = 1;
    while (ok && head < tail) {
        static const int step[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
        const int x = queue[head++], y = queue[head++];
        int k;
        minx = x < minx ? x : minx;
        maxx = x > maxx ? x : maxx;
        miny = y < miny ? y : miny;
        maxy = y > maxy ? y : maxy;
        if (maxx - minx >= w - 1 || maxy - miny >= h - 1) {
            ok = 0;
            break;
        }
        for (k = 0; k < 4; k++) {
            const int nx = x + step[k][0], ny = y + step[k][1];
            const int wx = ((nx % w) + w) % w, wy = ((ny % h) + h) % h;
            const uint8_t *px = &rgba[((size_t)wy * w + wx) * 4];
            int lum = px[0] > px[1] ? px[0] : px[1];
            lum = px[2] > lum ? px[2] : lum;
            if (!seen[(size_t)wy * w + wx] && lum <= limit && tail + 2 <= w * h * 2) {
                seen[(size_t)wy * w + wx] = 1;
                queue[tail++] = nx;
                queue[tail++] = ny;
            }
        }
    }
    free(rgba);
    free(seen);
    free(queue);
    if (!ok)
        return 0;
    lo[0] = lo[1] = 1e30f;
    hi[0] = hi[1] = -1e30f;
    for (c = 0; c < 4; c++) {
        const float s = (float)((c & 1) ? maxx + 1 : minx) / w - t[0][0];
        const float tt = (1.0f - (float)((c & 2) ? maxy + 1 : miny) / h) - t[0][1];
        for (a = 0; a < 2; a++) {
            const float at = p[0][a] + mi[a][0] * s + mi[a][1] * tt;
            lo[a] = at < lo[a] ? at : lo[a];
            hi[a] = at > hi[a] ? at : hi[a];
        }
    }
    return 1;
}

/* D940, Dab beanScreenFit (:7042): Bean's own screen on a monitor whose HD
 * case is not GoldenEye's shape - Facility's wall console (consolesev2b: 594
 * by 377 where GoldenEye's quad is 535 by 423, 20 higher) and Silo's banks of
 * four: the programme goes where the HD model has its screen. The pane is a
 * draw's flat triangles (within 1% of the quad's plane) joined by shared
 * vertices from the one over the quad's middle; the whole front when that is
 * more than 1.5 the quad (Silo's: the middle triangle's own extent), and the
 * screen painted in the picture when even that is. Fitted only when it is a
 * screen's size (0.5 to 1.5 the area, middle within a tenth of the size),
 * and not where the placeholder (D939) or a recess is. */
struct XbpFitVtx { uint32_t vbo, vi; float uvw[3], uv[2]; uint8_t pane; };

static int xbpFitVtx(struct XbpFitVtx *vt, int *nv, int cap, uint32_t vbo, uint32_t vi)
{
    int k;
    for (k = 0; k < *nv; k++)
        if (vt[k].vbo == vbo && vt[k].vi == vi)
            return k;
    if (*nv >= cap)
        return -1;
    vt[*nv].vbo = vbo;
    vt[*nv].vi = vi;
    vt[*nv].pane = 0;
    return (*nv)++;
}

static void xbpScreenFit(struct XbpScreen *sc, const char *filename, const struct XbmTri *tris, const int32_t *tmi,
                         int ntri, const struct XbPropMesh *m, const int *pord, const struct XbTex *texs, int ntexAll)
{
    const float cu = (sc->lo[0] + sc->hi[0]) * 0.5f, cv = (sc->lo[1] + sc->hi[1]) * 0.5f;
    const float area = (sc->hi[0] - sc->lo[0]) * (sc->hi[1] - sc->lo[1]), margin = sc->size * 0.01f;
    uint32_t draws[256];
    int ndraws = 0, pass, di, i, v, k, a;
    struct XbpFitVtx *vt = (struct XbpFitVtx *)malloc(sizeof(*vt) * ((size_t)ntri * 3 + 1));
    int32_t (*tv)[3] = (int32_t (*)[3])malloc(sizeof(*tv) * ((size_t)ntri + 1));
    int settled = 0, placeholder = 0;

    sc->fit = 0;
    if (!vt || !tv || !sc->quad || sc->corners == 0xf || area <= 0.0f) {
        free(vt); free(tv);
        return;
    }
    for (i = 0; i < ntri; i++) {
        const uint32_t d = m->draw[tmi[i]];
        for (k = 0; k < ndraws && draws[k] != d; k++) {}
        if (k == ndraws && ndraws < 256)
            draws[ndraws++] = d;
    }
    /* every draw twice: the placeholder's first, then the rest for the pane */
    for (pass = 0; pass < 2 && !settled && !placeholder; pass++)
        for (di = 0; di < ndraws && !settled && !placeholder; di++) {
            int nv = 0, nt = 0, seed = -1, isph = -1;
            for (i = 0; i < ntri; i++) {
                const int mi2 = tmi[i];
                const int ord = pord[tris[i].tex];
                if (m->draw[mi2] != draws[di])
                    continue;
                if (isph < 0)
                    isph = texs && ord >= 0 && ord < ntexAll
                           && !strncmp(texs[ord].aname, kScreenPlaceholder, sizeof(kScreenPlaceholder) - 1);
                for (v = 0; v < 3; v++) {
                    const int x = xbpFitVtx(vt, &nv, ntri * 3, m->vbo[mi2], m->vi[mi2][v]);
                    const float *pp = tris[i].pos[v];
                    tv[nt][v] = x;
                    if (x < 0)
                        continue;
                    for (a = 0; a < 3; a++)
                        vt[x].uvw[a] = (pp[0] - sc->origin[0]) * sc->axis[a][0] + (pp[1] - sc->origin[1]) * sc->axis[a][1]
                                     + (pp[2] - sc->origin[2]) * sc->axis[a][2];
                    vt[x].uv[0] = tris[i].uv[v][0];
                    vt[x].uv[1] = tris[i].uv[v][1];
                }
                nt++;
            }
            if (isph != (pass == 0) || nt == 0)
                continue;
            if (isph) {
                for (k = 0; k < nv && !placeholder; k++)
                    if (vt[k].uvw[2] >= -sc->size * 0.05f && vt[k].uvw[2] <= sc->size * 0.05f
                        && vt[k].uvw[0] >= sc->lo[0] - sc->size * 0.1f && vt[k].uvw[0] <= sc->hi[0] + sc->size * 0.1f
                        && vt[k].uvw[1] >= sc->lo[1] - sc->size * 0.1f && vt[k].uvw[1] <= sc->hi[1] + sc->size * 0.1f)
                        placeholder = 1;
                continue;
            }
            for (i = 0; i < nt && seed < 0; i++) {
                int flat = 1;
                float e0, e1, e2;
                const int *q = tv[i];
                for (v = 0; v < 3; v++)
                    if (q[v] < 0 || vt[q[v]].uvw[2] < -margin || vt[q[v]].uvw[2] > margin)
                        flat = 0;
                if (!flat)
                    continue;
                e0 = (vt[q[1]].uvw[0] - vt[q[0]].uvw[0]) * (cv - vt[q[0]].uvw[1]) - (vt[q[1]].uvw[1] - vt[q[0]].uvw[1]) * (cu - vt[q[0]].uvw[0]);
                e1 = (vt[q[2]].uvw[0] - vt[q[1]].uvw[0]) * (cv - vt[q[1]].uvw[1]) - (vt[q[2]].uvw[1] - vt[q[1]].uvw[1]) * (cu - vt[q[1]].uvw[0]);
                e2 = (vt[q[0]].uvw[0] - vt[q[2]].uvw[0]) * (cv - vt[q[2]].uvw[1]) - (vt[q[0]].uvw[1] - vt[q[2]].uvw[1]) * (cu - vt[q[2]].uvw[0]);
                if ((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0))
                    seed = i;
            }
            if (seed >= 0) {
                int grew = 1;
                float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f }, fitarea;
                for (v = 0; v < 3; v++)
                    vt[tv[seed][v]].pane = 1;
                while (grew) {   /* every flat triangle sharing a vertex with the pane is the pane */
                    grew = 0;
                    for (i = 0; i < nt; i++) {
                        int flat = 1, touches = 0, all = 1;
                        for (v = 0; v < 3; v++) {
                            const int x = tv[i][v];
                            if (x < 0 || vt[x].uvw[2] < -margin || vt[x].uvw[2] > margin) {
                                flat = 0;
                                break;
                            }
                            touches |= vt[x].pane;
                            all &= vt[x].pane;
                        }
                        if (flat && touches && !all) {
                            for (v = 0; v < 3; v++)
                                vt[tv[i][v]].pane = 1;
                            grew = 1;
                        }
                    }
                }
                for (k = 0; k < nv; k++)
                    if (vt[k].pane)
                        for (a = 0; a < 2; a++) {
                            lo[a] = vt[k].uvw[a] < lo[a] ? vt[k].uvw[a] : lo[a];
                            hi[a] = vt[k].uvw[a] > hi[a] ? vt[k].uvw[a] : hi[a];
                        }
                fitarea = (hi[0] - lo[0]) * (hi[1] - lo[1]);
                if (fitarea > area * 1.5f) {   /* the whole front: the middle triangle's own extent */
                    float slo[2] = { 1e30f, 1e30f }, shi[2] = { -1e30f, -1e30f };
                    for (v = 0; v < 3; v++)
                        for (a = 0; a < 2; a++) {
                            const float x = vt[tv[seed][v]].uvw[a];
                            slo[a] = x < slo[a] ? x : slo[a];
                            shi[a] = x > shi[a] ? x : shi[a];
                        }
                    lo[0] = slo[0]; lo[1] = slo[1]; hi[0] = shi[0]; hi[1] = shi[1];
                    fitarea = (hi[0] - lo[0]) * (hi[1] - lo[1]);
                }
                if (fitarea > area * 1.5f) {   /* the case's front with the screen painted on it */
                    float pp[3][2], tt[3][2];
                    int ok = 1;
                    const int ord = pord[tris[0].tex];
                    for (i = 0; i < ntri; i++)
                        if (m->draw[tmi[i]] == draws[di])
                            break;
                    for (v = 0; v < 3; v++) {
                        const int x = tv[seed][v];
                        pp[v][0] = vt[x].uvw[0]; pp[v][1] = vt[x].uvw[1];
                        tt[v][0] = vt[x].uv[0]; tt[v][1] = vt[x].uv[1];
                    }
                    (void)ord;
                    ok = i < ntri && texs && pord[tris[i].tex] >= 0 && pord[tris[i].tex] < ntexAll;
                    if (ok && xbpScreenFitPicture(&texs[pord[tris[i].tex]], (const float (*)[2])pp, (const float (*)[2])tt,
                                                  cu, cv, lo, hi))
                        fitarea = (hi[0] - lo[0]) * (hi[1] - lo[1]);
                }
                if (fitarea >= area * 0.5f && fitarea <= area * 1.5f
                    && fabsf((lo[0] + hi[0]) * 0.5f - cu) <= sc->size * 0.1f
                    && fabsf((lo[1] + hi[1]) * 0.5f - cv) <= sc->size * 0.1f) {
                    sc->fit = 1;
                    sc->fitlo[0] = lo[0]; sc->fitlo[1] = lo[1];
                    sc->fithi[0] = hi[0]; sc->fithi[1] = hi[1];
                }
                sysLogPrintf(LOG_NOTE, "xblaprops: %s screen %d: the HD pane is %.0f..%.0f x %.0f..%.0f, GoldenEye's quad %.0f..%.0f x %.0f..%.0f%s (D940)",
                             filename, sc->part, lo[0], hi[0], lo[1], hi[1], sc->lo[0], sc->hi[0], sc->lo[1], sc->hi[1],
                             sc->fit ? ", programme fitted to the pane" : ", not a screen's size: left alone");
                settled = 1;
            }
        }
    free(vt);
    free(tv);
}

/* D940: Dab beanScreenFit runs only on a rigid prop (no moving parts) */
static int xbpNoParts(const void *obj, const struct XbPropMesh *m)
{
    struct XbpParts P;
    xbpFindParts(obj, 0, m, &P);
    return P.n == 0;
}

/* Dab xblaMeshNodeIsLiveScreen: one of parts 0 to 3 whose live list is the
 * one the programme wrote this frame, not its own */
static int xbpLiveScreen(const void *obj, const void *nodev, const void *origv)
{
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    const ModelNode *node = (const ModelNode *)nodev;
    int part;
    for (part = 0; hdr && hdr->Switches && part < 4 && part < hdr->numSwitches; part++)
        if (hdr->Switches[part] == node)
            return (node->Opcode & 0xff) == MODELNODE_OPCODE_DLCOLLISION
                && origv && origv != (const void *)node->Data->DisplayListCollisions.Primary;
    return 0;
}

/* after a level change the header is another one: each part's DL node again,
 * by the matrix its list loads */
static void xbpBindPartNodes(struct XbpModel *e, const void *obj)
{
    static ModelNode *nodes[XBP_MAXNODES];
    const int nn = xbpNodes(obj, nodes, XBP_MAXNODES);
    int k;
    for (k = 0; k < e->nparts; k++)
        e->partnode[k] = xbpHostNode(nodes, nn, e->partmtx[k], NULL);
}

/* one HD list: its own G_MTX, the opaque leaf, the translucent leaf */
static Gfx *xbpEmit(struct XbmTri *tris, int32_t *opa, int nopa, int32_t *xlu, int nxlu, struct XblLeafParams *lp,
                    const Gfx *mtxcmd, int32_t *dropped, int *nvtx)
{
    struct XblLeaf lo, lx;
    Gfx head[8], *h = head, *gdl, *g;
    Vtx *vtx;

    xblLeafInit(&lo);
    xblLeafInit(&lx);
    lp->xlu = 0;
    xblLeafWrite(&lo, tris, opa, nopa, lp, dropped);
    lp->xlu = 1;
    xblLeafWrite(&lx, tris, xlu, nxlu, lp, dropped);
    if (lo.oom || lx.oom || lo.ncmd + lx.ncmd == 0) {
        xblLeafFree(&lo);
        xblLeafFree(&lx);
        return NULL;
    }
    *h++ = *mtxcmd;
    gDPPipeSync(h++);
    gDPSetTextureLOD(h++, G_TL_TILE);
    gSPTexture(h++, 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);
    gdl = (Gfx *)xblaArenaAlloc(((size_t)(h - head) + (size_t)lo.ncmd + (size_t)lx.ncmd + 1) * sizeof(Gfx));
    vtx = (Vtx *)xblaArenaAlloc(((size_t)lo.nvtx + (size_t)lx.nvtx + 1) * sizeof(Vtx));
    if (!gdl || !vtx) {
        xblLeafFree(&lo);
        xblLeafFree(&lx);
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
    *nvtx += lo.nvtx + lx.nvtx;
    xblLeafFree(&lo);
    xblLeafFree(&lx);
    return gdl;
}

static Gfx *xbpBuild(const char *filename, const Gfx *orig, const void *obj, struct XbpModel *e)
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
    uint8_t clampU[XBP_MAXPICS];
    int ncards = 0, nbacking = 0;
    struct XbTex *texs = NULL;
    int ntexAll = 0;
    struct XbmGrid grid;
    struct XbmTri *tris;
    int32_t *tmi = NULL;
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
    /* D997: the CAFF stays open until texs is freed - XbTex.gpu points into it
     * and D940's xbpScreenFit decodes it below (a use-after-free: Silo crashed) */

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
    tmi = (int32_t *)malloc(sizeof(int32_t) * (m.n + 1));
    if (!tris || !opa || !xlu || !tmi) {
        free(tris); free(opa); free(xlu); free(tmi); free(texs);
        xbcaffFree(&c);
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
        tmi[ntri] = (int32_t)i;
        ntri++;
    }
    /* D939: Bean's screen placeholder as the screens' backing */
    if (obj) {
        struct XbpScreen screens[XBP_MAXSCREENS];
        const int nsc = xbpFindScreens(obj, xbpListMtx(orig, NULL), screens);
        int v, sci, nrecess = 0;
        /* which screens have a recess of Bean's behind them */
        for (i = 0; nsc && i < (uint32_t)ntri; i++) {
            const int ord = pord[tris[i].tex];
            if (texs && ord >= 0 && ord < ntexAll && !strncmp(texs[ord].aname, kScreenPlaceholder, sizeof(kScreenPlaceholder) - 1))
                continue;
            for (v = 0; v < 3; v++)
                for (sci = 0; sci < nsc; sci++)
                    xbpScreenCorners(&screens[sci], tris[i].pos[v]);
        }
        for (i = 0; nsc && i < (uint32_t)ntri; i++) {
            const int ord = pord[tris[i].tex];
            int moved = 0;
            if (!texs || ord < 0 || ord >= ntexAll || strncmp(texs[ord].aname, kScreenPlaceholder, sizeof(kScreenPlaceholder) - 1)) {
                for (v = 0; v < 3; v++)
                    nrecess += xbpScreenFace(screens, nsc, tris[i].pos[v]);
                continue;
            }
            for (v = 0; v < 3; v++)
                if (xbpScreenBacking(screens, nsc, tris[i].pos[v])) {
                    tris[i].argb[v] = 0xff000000u;
                    moved++;
                }
            nbacking += moved;
        }
        if (nsc)
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d monitor screens, %d placeholder vertices laid behind them as black backing, %d recess vertices pushed back (D939)",
                         filename, nsc, nbacking, nrecess);
        /* D940: a rigid prop on the first matrix (Dab: numparts == 0 && mtx == 0) */
        if (nsc && e && xbpListMtx(orig, NULL) == 0 && xbpNoParts(obj, &m)) {
            const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
            for (sci = 0; sci < nsc; sci++) {
                struct XbpScreen *sc = &screens[sci];
                ModelNode *node;
                const Vertex *vx;
                int c, a2, k2;
                xbpScreenFit(sc, filename, tris, tmi, ntri, &m, pord, texs, ntexAll);
                if (!sc->fit || sc->part >= hdr->numSwitches || !(node = hdr->Switches[sc->part]))
                    continue;
                vx = (const Vertex *)xbpResolve(node->Data->DisplayListCollisions.Vertices, node->Data->DisplayListCollisions.BaseAddr);
                for (c = 0; vx && c < 4; c++) {
                    const float d[3] = { vx[c].coord.x - sc->origin[0], vx[c].coord.y - sc->origin[1], vx[c].coord.z - sc->origin[2] };
                    float at[2];
                    for (a2 = 0; a2 < 2; a2++) {
                        const float on = d[0] * sc->axis[a2][0] + d[1] * sc->axis[a2][1] + d[2] * sc->axis[a2][2];
                        const float frac = sc->hi[a2] > sc->lo[a2] ? (on - sc->lo[a2]) / (sc->hi[a2] - sc->lo[a2]) : 0.0f;
                        at[a2] = sc->fitlo[a2] + frac * (sc->fithi[a2] - sc->fitlo[a2]);
                    }
                    /* a hundredth of the size in front of the HD screen: the depth test is the programme's */
                    for (k2 = 0; k2 < 3; k2++)
                        e->screenquad[sc->part][c][k2] = sc->origin[k2] + at[0] * sc->axis[0][k2] + at[1] * sc->axis[1][k2]
                                                       + sc->size * 0.01f * sc->axis[2][k2];
                }
                if (vx)
                    e->screenfit |= 1 << sc->part;
            }
        }
    }
    if (xbmGridBuild(&grid, tris, ntri)) {
        nb = xbmMarkBacked(tris, ntri, &grid, &pics);
        nf = xbmMarkFights(tris, ntri, &grid, &pics);
        nd = xbmMarkDecals(tris, ntri, &grid, &pics);
        xbmGridFree(&grid);
    }
    xbmClampCutouts(tris, ntri, &pics);
    /* D938, Dab beanClampCards (gebean.c:7342): a cut-out picture laid once
     * across its triangles - every UV within 0 to 1, a 64th of slack - is
     * sampled clamped; repeating, the filter at a card's edge read the
     * opposite edge (Jungle's vine tree: a row of vine tops as dark dashes
     * under every card). Glass is left repeating. */
    {
        uint8_t inside[XBP_MAXPICS], used[XBP_MAXPICS];
        const float slack = 1.0f / 64.0f;
        int v, q;
        memset(inside, 1, sizeof(inside));
        memset(used, 0, sizeof(used));
        memset(clampU, 0, sizeof(clampU));
        for (i = 0; i < (uint32_t)ntri; i++) {
            const int t = tris[i].tex;
            if (t < 0 || t >= npics)
                continue;
            used[t] = 1;
            for (v = 0; v < 3; v++)
                for (q = 0; q < 2; q++)
                    if (tris[i].uv[v][q] < -slack || tris[i].uv[v][q] > 1.0f + slack)
                        inside[t] = 0;
        }
        for (p = 0; p < npics; p++) {
            const int ord = pord[p];
            const int glassp = m.glass && ord >= 0 && (uint32_t)ord < m.nglass && (m.glass[ord] & 1);
            if (used[p] && inside[p] && alpha[p] && !glassp) {
                clampU[p] = 1;
                clampV[p] = 1;
                clampShift[p] = 0;
                ncards++;
            }
        }
        pics.clampU = clampU;
    }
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
    bc.clampU = clampU;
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
    {
        /* D937: the body under the node's own G_MTX (the first one in its N64
         * list, before its first G_VTX - GE lists often open with the 0xC0
         * texture command; without it the HD mesh drew under the previous
         * object's matrix), each moving part under its own node's */
        Gfx bodycmd;
        const int bodymtx = xbpListMtx(orig, &bodycmd);
        struct XbpParts P;
        uint8_t *tp = (uint8_t *)calloc((size_t)ntri + 1, 1);
        int32_t *so = (int32_t *)malloc(sizeof(int32_t) * ((size_t)ntri + 1));
        int32_t *sx = (int32_t *)malloc(sizeof(int32_t) * ((size_t)ntri + 1));
        int grp, nvtx = 0, mixed = 0, partTris = 0;
        int k;

        memset(&P, 0, sizeof(P));
        if (bodymtx >= 0 && tp && so && sx && obj)
            xbpFindParts(obj, bodymtx, &m, &P);
        for (i = 0; P.n && i < (uint32_t)ntri; i++) {
            const int16_t *bn = m.bone[tmi[i]];
            int pv[3], v;
            for (v = 0; v < 3; v++)
                pv[v] = bn[v] >= 0 && bn[v] < 32 ? P.bonepart[bn[v]] : 0;
            if (pv[0] == pv[1] && pv[1] == pv[2] && pv[0]) {
                tp[i] = (uint8_t)pv[0];
                partTris++;
                /* in the part's node's own space, which its matrix carries */
                for (v = 0; v < 3; v++)
                    for (k = 0; k < 3; k++)
                        tris[i].pos[v][k] -= P.origin[pv[0] - 1][k];
            } else
                mixed += pv[0] || pv[1] || pv[2];
        }
        if (bodymtx < 0) {
            for (k = 0; orig && k < 4; k++)
                sysLogPrintf(LOG_NOTE, "xblaprops:   gdl[%d] %016llx %016llx", k,
                             (unsigned long long)orig[k].words.w0, (unsigned long long)orig[k].words.w1);
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: no G_MTX before the first G_VTX; kept N64", filename);
            gdl = NULL;
        } else {
            gdl = NULL;
            for (grp = 0; grp <= P.n && tp && so && sx; grp++) {
                int nso = 0, nsx = 0;
                Gfx *one;
                for (i = 0; i < (uint32_t)nopa; i++)
                    if (tp[opa[i]] == grp)
                        so[nso++] = opa[i];
                for (i = 0; i < (uint32_t)nxlu; i++)
                    if (tp[xlu[i]] == grp)
                        sx[nsx++] = xlu[i];
                one = xbpEmit(tris, so, nso, sx, nsx, &lp, grp ? &P.cmd[grp - 1] : &bodycmd, &dropped, &nvtx);
                if (grp == 0) {
                    gdl = one;
                    if (!gdl) {
                        sysLogPrintf(LOG_NOTE, "xblaprops: %s: leaf build failed; kept N64", filename);
                        break;
                    }
                } else if (e && e->nparts < XBP_MAXPARTS) {
                    e->partmtx[e->nparts] = P.mtx[grp - 1];
                    e->partnode[e->nparts] = P.node[grp - 1];
                    e->partgdl[e->nparts] = one ? one : NULL;
                    e->nparts++;
                }
            }
            if (ncards && gdl)
                sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d cut-out pictures laid once, sampled clamped (D938)", filename, ncards);
            if (P.n && gdl)
                sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d moving parts (matrices %d %d %d %d...), %d triangles on them, %d across parts kept on the body, %d bones unhosted (D937)",
                             filename, P.n, P.mtx[0], P.n > 1 ? P.mtx[1] : -1, P.n > 2 ? P.mtx[2] : -1,
                             P.n > 3 ? P.mtx[3] : -1, partTris, mixed, P.unhosted);
        }
        free(tp); free(so); free(sx);
        free(tris); free(opa); free(xlu); free(tmi); free(texs);
        xbcaffFree(&c);
        if (!gdl) {
            xblapropsFreeMesh(&m);
            return NULL;
        }
        {
            int k2, cls[3] = { 0, 0, 0 };
            for (k2 = 0; k2 < npics; k2++) cls[pcls[k2]]++;
            sysLogPrintf(LOG_NOTE, "xblaprops: %s -> HD (%d verts, uv 1/%.0f, %d pictures: %d opaque %d cut-out %d blended; "
                         "%d decal %d backed %d fights, %d opaque + %d translucent tris, %d dropped)",
                         filename, nvtx, m.uvscale, npics, cls[0], cls[1], cls[2], nd, nb, nf, nopa, nxlu, dropped);
        }
        xblapropsFreeMesh(&m);
        return gdl;
    }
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

    xblaChrDebugNode(obj);   /* D942: GE_XBCHRRIG=1 logs a character's rig once */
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
                xbpBindPartNodes(e, obj);   /* D937 */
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
            e->nparts = 0;
            e->gdl = xbpBuild(fn, orig, obj, e);
            if (e->gdl) {
                gSPEndDisplayList(&e->empty[0]);
                e->state = 1;
            }
        }
    }
    if (e->state != 1)
        return NULL;
    /* D939: a live screen draws the game's programme; on the body's node,
     * after the HD body (a small list per call, a ring of four so the render
     * worker never reads one being rewritten) */
    if (xbpLiveScreen(obj, node, origv)) {
        Gfx *w;
        if (!e->screenLogged) {
            e->screenLogged = 1;
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: a monitor programme drawn on its screen node%s (D939)",
                         e->name ? e->name : "?", node == e->firstnode ? ", after the HD body" : "");
        }
        if (node != e->firstnode)
            return NULL;
        if (!e->wrap && (e->wrap = (Gfx *)xblaArenaAlloc(4 * 3 * sizeof(Gfx))) == NULL)
            return e->gdl;
        w = e->wrap + 3 * (e->wrapAt++ & 3);
        gSPDisplayList(&w[0], e->gdl);
        gSPDisplayList(&w[1], origv);
        gSPEndDisplayList(&w[2]);
        return w;
    }
    if (node == e->firstnode)
        return e->gdl;
    for (k = 0; k < e->nparts; k++)   /* D937: a moving part's node draws its HD part */
        if (node == e->partnode[k] && e->partgdl[k])
            return e->partgdl[k];
    return e->empty;
}

void xblapropsScreenQuad(const void *obj, const void *node, void *verticesv)
{
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    Vertex *vertices = (Vertex *)verticesv;
    int k, part, c;
    if (!obj || !node || !vertices || s_on != 1)
        return;
    for (k = 0; k < s_nmodels; k++) {
        const struct XbpModel *e = &s_models[k];
        if (e->obj != obj || e->state != 1 || !e->screenfit)
            continue;
        for (part = 0; part < 4 && part < hdr->numSwitches; part++)
            if (hdr->Switches[part] == node && (e->screenfit & (1 << part)))
                for (c = 0; c < 4; c++) {
                    vertices[c].coord.x = (s16)floorf(e->screenquad[part][c][0] + 0.5f);
                    vertices[c].coord.y = (s16)floorf(e->screenquad[part][c][1] + 0.5f);
                    vertices[c].coord.z = (s16)floorf(e->screenquad[part][c][2] + 0.5f);
                }
        return;
    }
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
