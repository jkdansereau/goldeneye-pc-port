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
#include "game/dyn.h"
#include "game/player.h"
#include "envflag.h"
#include "system.h"
#include "texpack.h"
#include "xblacaff.h"
#include "xblaprops.h"
#include "xbla.h"
#include "xblamat.h"
#include "xblaleaf.h"
#include "xblalevelgame.h"
#include "xblamesh.h"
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
#define XBP_MAXPARTS 16     /* D937: moving parts with a list of their own */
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
    /* D1002: a first-person gun (xblagunNodeGdl): every triangle on a part,
     * the parts' lists test and write depth, and the first one drawn clears
     * it (GoldenEye draws its guns with no depth buffer, in a sorted order
     * the HD mesh does not have) */
    int gun;
    int clearpart;
    /* D1006 A2: the watch arm's HD list by cuff: [0..5] the base + that outfit's
     * sleeve (Switches[4+cuff]: boiler, tuxedo, Connery, blue suit, jungle, snow),
     * [6] the base alone; NULL on every other model */
    Gfx *armvar[7];
    /* D1006 A4: a part that carries the launcher's round: [0] the part's list with the round in the
     * tube, [1] without it (spent); NULL on every other part */
    Gfx *partvar[XBP_MAXPARTS][2];
    int hasround;
    /* D1017 (C2): the tinted panes alone, as a flat far grey the game's pane opacity fades in (Dab tintgdl) */
    Gfx *tintgdl;
    /* D1017 (C2): the glass panes alone, drawn with the primitive alpha laid over their own (Dab's fading span) */
    Gfx *glassgdl;
    /* D1018 (C1): the gas tank's reflection - its triangles again, lit and sphere-mapped the N64 way on the baked spot x landscape
     * map, added over the picture at the material's amount (Dab xblaMeshBuildEnvironment / the sheen pass) */
    Gfx *reflgdl;
};

static struct XbpModel s_models[XBP_MAXMODELS];
static int s_nmodels;
static int s_on = -1;
static int s_bindStage = -1;
extern s32 lvlGetCurrentStageToLoad(void);
extern void *modelGetNodeRwData(void *model, void *node);   /* src/game/model.c */
extern int portGunRocketLoaded(const void *model);        /* src/game/gunfire.c (D1006 A4) */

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
    obj = xblaChrCanon(obj);   /* D1003: a copy of a prop's header (the intro's held gun) */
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
static void xbpFindParts(const void *obj, int mtx, const struct XbPropMesh *m, struct XbpParts *P, int leaves)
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

    /* D1013, Dab gebeanBuildRigid :7618-7700: Caverns' eye and iris doors - every leaf a part of its own, and the
     * first list is a leaf's. The mesh was fitted in that leaf's space and laid whole on its matrix, so an open iris
     * drew as one closed iris swung out with leaf 0 and the doors never opened to the eye. Bean's rigs have a
     * bone on each leaf's hinge, which the two passes above only look for under the first list's matrix. Here a
     * hosted matrix's place is the sum of the group origins up to the root, the mesh is in the first list's
     * part's space, and a bone takes the hosted matrix standing nearest it within 100 (so the game's door code
     * turns each leaf on its own). */
    if (leaves && P->n == 0 && mtx != 0) {
        float places[XBP_MAXNODES][3], mtxplace[3] = { 0, 0, 0 };
        int hostmtx[XBP_MAXNODES], nh = 0, found = 0;
        for (k = 0; k < nn && nh < XBP_MAXNODES; k++) {
            ModelNode *dn = nodes[k], *up;
            const union ModelRoData *rd = dn->Data;
            float place[3] = { 0, 0, 0 };
            int pm, walked = 0;
            if ((dn->Opcode & 0xff) != MODELNODE_OPCODE_DLCOLLISION)
                continue;
            pm = xbpListMtx(xbpResolve(rd->DisplayListCollisions.Primary, rd->DisplayListCollisions.BaseAddr), NULL);
            if (pm <= 0 || pm >= hdr->numMatrices)
                continue;
            for (up = dn->Parent; up && walked < 64; up = up->Parent, walked++)
                if ((up->Opcode & 0xff) == MODELNODE_OPCODE_GROUP) {
                    place[0] += up->Data->Group.Origin.x;
                    place[1] += up->Data->Group.Origin.y;
                    place[2] += up->Data->Group.Origin.z;
                }
            memcpy(places[nh], place, sizeof(place));
            hostmtx[nh++] = pm;
            if (pm == mtx) {
                memcpy(mtxplace, place, sizeof(place));
                found = 1;
            }
        }
        for (b = 0; found && b < m->nbones && b < 32; b++) {
            float best = 100.0f * 100.0f, bo[3] = { 0, 0, 0 };
            int bpm = -1, h;
            for (h = 0; h < nh; h++) {
                const float dx = m->bind[b][0] + mtxplace[0] - places[h][0];
                const float dy = m->bind[b][1] + mtxplace[1] - places[h][1];
                const float dz = m->bind[b][2] + mtxplace[2] - places[h][2];
                const float dist = dx * dx + dy * dy + dz * dz;
                if (hostmtx[h] != mtx && dist < best) {
                    best = dist;
                    bpm = hostmtx[h];
                    bo[0] = places[h][0] - mtxplace[0];   /* relative to the part, in the first list's space */
                    bo[1] = places[h][1] - mtxplace[1];
                    bo[2] = places[h][2] - mtxplace[2];
                }
            }
            if (bpm >= 0) {
                if (GE_ENVFLAG("GE_XBROOMLOG"))   /* how far each bone is from the hinge it was matched to */
                    sysLogPrintf(LOG_NOTE, "xblaprops: leaf bone %d -> matrix %d, %.1f units from its hinge (D1013)", b, bpm,
                                 (double)sqrtf(best < 100.0f * 100.0f ? best : 0.0f));
                xbpTakeBone(P, nodes, nn, b, bpm, bo);
            }
        }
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
    xbpFindParts(obj, 0, m, &P, 0);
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

/* D1002, Dab fpTint / beanShadeTint (gebean.c:710, :8036): a gun whose metal
 * the release paints through a reflection map on a second sampler (the
 * Golden Gun's gold, the gold PP7's: their own pictures are near-white
 * scratch and shine maps) takes a colour lit by its normals from above and
 * in front of the eye (ambient 0.5, diffuse 0.45, a d^8 highlight). Bean's
 * axes are GoldenEye's here: y up, the barrel along +z, the eye towards -z. */
static const struct { const char *file; uint32_t argb; } kGunTint[] = {
    { "GgoldengunZ", 0xfff0c86eu },
    { "GgoldwppkZ", 0xfff0c86eu },
    { "PchrgoldenZ", 0xfff0c86eu },   /* D1006 A3: the Golden Gun's floor pickup, Dab gebean.c:7876 */
};

/* the light in the first-person gun's axes (y up, the barrel +z, the eye -z), and
 * in the floor pickup's (Dab gunLight, gebean.c:721: z up, the barrel along x) */
static const float kLightGun[3] = { 0.0f, 0.75f, -0.66f };
static const float kLightPickup[3] = { 0.0f, 0.5f, 0.87f };

static uint32_t xbpGunTintFor(const char *filename)
{
    size_t k;
    for (k = 0; filename && k < sizeof(kGunTint) / sizeof(kGunTint[0]); k++)
        if (!strcmp(kGunTint[k].file, filename))
            return kGunTint[k].argb;
    return 0;
}

static uint32_t xbpShadeTint(uint32_t argb, const float *nrm, const float *light)
{
    const float len = sqrtf(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
    float d = len > 0.0f ? (nrm[0] * light[0] + nrm[1] * light[1] + nrm[2] * light[2]) / len : 0.0f;
    float shade, d2;
    uint32_t out = argb & 0xff000000u;
    int shift;
    d = d < 0.0f ? 0.0f : d;
    d2 = d * d;
    shade = 0.5f + 0.45f * d + 0.4f * d2 * d2 * d2 * d2;
    for (shift = 16; shift >= 0; shift -= 8) {
        const float c = (float)((argb >> shift) & 0xff) * shade;
        out |= (uint32_t)(c > 255.0f ? 255.0f : c) << shift;
    }
    return out;
}

/* the tint on every triangle with tinted[] set: smooth normals (face normals
 * summed at each shared position), turned outwards by the mesh's own winding
 * (the sign that points most faces away from its centre) */
static void xbpGunTint(struct XbmTri *tris, int ntri, const uint8_t *tinted, uint32_t argb, const float *light)
{
    const uint32_t cap = 1u << 16;
    float (*acc)[3] = (float (*)[3])calloc(cap, sizeof(*acc));
    float (*key)[3] = (float (*)[3])calloc(cap, sizeof(*key));
    uint8_t *used = (uint8_t *)calloc(cap, 1);
    float centre[3] = { 0, 0, 0 }, wind = 0.0f;
    int i, v, q, n = 0;

    if (!acc || !key || !used) {
        free(acc); free(key); free(used);
        return;
    }
    for (i = 0; i < ntri; i++)
        if (tinted[i])
            for (v = 0; v < 3; v++, n++)
                for (q = 0; q < 3; q++)
                    centre[q] += tris[i].pos[v][q];
    for (q = 0; n && q < 3; q++)
        centre[q] /= (float)n;
    for (i = 0; i < ntri; i++) {
        const float *a = tris[i].pos[0], *b = tris[i].pos[1], *c = tris[i].pos[2];
        const float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
        const float fn[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
        if (!tinted[i])
            continue;
        wind += fn[0] * (a[0] - centre[0]) + fn[1] * (a[1] - centre[1]) + fn[2] * (a[2] - centre[2]) > 0.0f ? 1.0f : -1.0f;
        for (v = 0; v < 3; v++) {
            const float *p = tris[i].pos[v];
            uint32_t h = ((uint32_t)(int32_t)floorf(p[0] * 8.0f) * 73856093u) ^ ((uint32_t)(int32_t)floorf(p[1] * 8.0f) * 19349663u)
                       ^ ((uint32_t)(int32_t)floorf(p[2] * 8.0f) * 83492791u);
            int probes;
            for (probes = 0; probes < 64; probes++, h++) {
                const uint32_t s = h & (cap - 1);
                if (!used[s] || (key[s][0] == p[0] && key[s][1] == p[1] && key[s][2] == p[2])) {
                    used[s] = 1;
                    memcpy(key[s], p, sizeof(key[s]));
                    for (q = 0; q < 3; q++)
                        acc[s][q] += fn[q];
                    break;
                }
            }
        }
    }
    for (i = 0; i < ntri; i++) {
        if (!tinted[i])
            continue;
        for (v = 0; v < 3; v++) {
            const float *p = tris[i].pos[v];
            uint32_t h = ((uint32_t)(int32_t)floorf(p[0] * 8.0f) * 73856093u) ^ ((uint32_t)(int32_t)floorf(p[1] * 8.0f) * 19349663u)
                       ^ ((uint32_t)(int32_t)floorf(p[2] * 8.0f) * 83492791u);
            float nrm[3] = { 0, 0, 0 };
            int probes;
            for (probes = 0; probes < 64; probes++, h++) {
                const uint32_t s = h & (cap - 1);
                if (!used[s])
                    break;
                if (key[s][0] == p[0] && key[s][1] == p[1] && key[s][2] == p[2]) {
                    for (q = 0; q < 3; q++)
                        nrm[q] = wind < 0.0f ? -acc[s][q] : acc[s][q];
                    break;
                }
            }
            tris[i].argb[v] = xbpShadeTint(argb, nrm, light);
        }
    }
    free(acc); free(key); free(used);
}

/* D1002 first-person guns ---------------------------------------------------- */

static int xbpGunLog(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("GE_XBGUNLOG");
        on = v && *v && *v != '0';
    }
    return on;
}

/* 1 when a SWITCH node stands above `n`: a piece the game turns on and off
 * (the muzzle flash) */
static int xbpUnderSwitch(const ModelNode *n)
{
    int walked = 0;
    for (n = n ? n->Parent : NULL; n && walked < 64; n = n->Parent, walked++)
        if ((n->Opcode & 0xff) == MODELNODE_OPCODE_SWITCH)
            return 1;
    return 0;
}

/* a group's place in the model: its origin and every group's above it
 * (withRoot 0 leaves out the topmost group's). Bean's vertices and binds are
 * in the model's frame with the root group's origin in it, as GoldenEye's
 * root lists are: a part's triangles come off the whole place (checked on the
 * PP7: GoldenEye's DL vertex boxes against Bean's / 4.7, D1002) */
static void xbpGroupPlace(const ModelNode *g, float out[3], int withRoot)
{
    const ModelNode *n;
    const ModelNode *top = NULL;
    int walked = 0;
    out[0] = out[1] = out[2] = 0.0f;
    for (n = g; n && walked < 64; n = n->Parent, walked++)
        if ((n->Opcode & 0xff) == MODELNODE_OPCODE_GROUP)
            top = n;
    for (n = g, walked = 0; n && walked < 64; n = n->Parent, walked++)
        if ((n->Opcode & 0xff) == MODELNODE_OPCODE_GROUP && (withRoot || n != top)) {
            out[0] += n->Data->Group.Origin.x;
            out[1] += n->Data->Group.Origin.y;
            out[2] += n->Data->Group.Origin.z;
        }
}

/* the first gun DL node (opcode DL) whose list loads matrix `mtx`, one that
 * is always drawn (under no switch) before one that is not */
static ModelNode *xbpGunHostNode(ModelNode **nodes, int nn, int mtx, Gfx *cmd, int *at)
{
    int pass, k;
    for (pass = 0; pass < 2; pass++)
        for (k = 0; k < nn; k++)
            if ((nodes[k]->Opcode & 0xff) == MODELNODE_OPCODE_DL && (pass || !xbpUnderSwitch(nodes[k]))) {
                const ModelRoData_DisplayListRecord *rd = &nodes[k]->Data->DisplayList;
                if (rd->Primary && xbpListMtx(xbpResolve(rd->Primary, rd->BaseAddr), cmd) == mtx) {
                    if (at)
                        *at = k;
                    return nodes[k];
                }
            }
    return NULL;
}

static void xbpGunDump(const void *obj, const char *filename)
{
    static ModelNode *nodes[XBP_MAXNODES];
    const int nn = xbpNodes(obj, nodes, XBP_MAXNODES);
    int k, j, v;
    for (k = 0; k < nn; k++) {
        const ModelNode *n = nodes[k];
        const int op = n->Opcode & 0xff;
        int par = -1;
        for (j = 0; j < nn; j++)
            if (nodes[j] == n->Parent)
                par = j;
        if (op == MODELNODE_OPCODE_GROUP) {
            float pl[3];
            xbpGroupPlace(n, pl, 1);
            sysLogPrintf(LOG_NOTE, "xbgun: %s node %d (parent %d) GROUP origin %.1f %.1f %.1f place %.1f %.1f %.1f mtx %d joint %d",
                         filename, k, par, n->Data->Group.Origin.x, n->Data->Group.Origin.y, n->Data->Group.Origin.z,
                         pl[0], pl[1], pl[2], n->Data->Group.MatrixID0, n->Data->Group.JointID);
        } else if (op == MODELNODE_OPCODE_DL) {
            const ModelRoData_DisplayListRecord *rd = &n->Data->DisplayList;
            const Vertex *vx = (const Vertex *)xbpResolve(rd->Vertices, rd->BaseAddr);
            float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
            for (v = 0; vx && v < rd->numVertices; v++) {
                const float c[3] = { vx[v].coord.x, vx[v].coord.y, vx[v].coord.z };
                for (j = 0; j < 3; j++) {
                    if (c[j] < lo[j]) lo[j] = c[j];
                    if (c[j] > hi[j]) hi[j] = c[j];
                }
            }
            sysLogPrintf(LOG_NOTE, "xbgun: %s node %d (parent %d) DL mtx %d type %d verts %d%s box %.0f %.0f %.0f .. %.0f %.0f %.0f%s",
                         filename, k, par, rd->Primary ? xbpListMtx(xbpResolve(rd->Primary, rd->BaseAddr), NULL) : -2,
                         rd->ModelType, rd->numVertices, xbpUnderSwitch(n) ? " (switched)" : "",
                         lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], rd->Secondary ? " +secondary" : "");
        } else
            sysLogPrintf(LOG_NOTE, "xbgun: %s node %d (parent %d) opcode %d", filename, k, par, op);
    }
    {   /* D1006 A2: which node each Switches[] entry is, and the lists under it */
        const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
        int s;
        for (s = 0; hdr && hdr->Switches && s < hdr->numSwitches && s < 16; s++) {
            int at = -1, under[8], nu = 0;
            for (k = 0; k < nn; k++)
                if (nodes[k] == hdr->Switches[s])
                    at = k;
            for (k = 0; k < nn && nu < 8; k++) {
                const ModelNode *a;
                int walked = 0;
                if ((nodes[k]->Opcode & 0xff) != MODELNODE_OPCODE_DL)
                    continue;
                for (a = nodes[k]->Parent; a && walked < 64; a = a->Parent, walked++)
                    if (a == hdr->Switches[s]) {
                        under[nu++] = k;
                        break;
                    }
            }
            sysLogPrintf(LOG_NOTE, "xbgun: %s switch %d is node %d, lists under it: %d (first %d)", filename, s, at, nu, nu ? under[0] : -1);
        }
    }
}

/* Dab gebeanBuildFirstPerson (gebean.c; ge-bean.md "each Bean bone goes on
 * the host matrix with a visible list whose rest is nearest its joint"):
 * Bean's gun is GoldenEye's model at 4.7x with the same joints, so each bone
 * that carries vertices binds where one of the model's groups stands (bind /
 * 4.7 against the group's place), and goes on that group's matrix, drawn by
 * the first list that loads it. A triangle goes on its vertices' part (the
 * most of them), else on bone 0's (SKEL_TOP, the gun), and is moved into its
 * group's space. */
static void xbpGunParts(const void *obj, const char *filename, const struct XbPropMesh *m, struct XbmTri *tris,
                        const int32_t *tmi, int ntri, uint8_t *tp, struct XbpParts *P, int *clearpart)
{
    static ModelNode *nodes[XBP_MAXNODES];
    const int nn = xbpNodes(obj, nodes, XBP_MAXNODES);
    const int withRoot = 1;
    int used[32], partat[XBP_MAXPARTS], bonepart32 = 0, unboned = 0;
    int b, k, i, v, q, firstat = 1 << 30;

    memset(P, 0, sizeof(*P));
    memset(used, 0, sizeof(used));
    memset(partat, 0, sizeof(partat));
    *clearpart = -1;
    if (xbpGunLog())
        xbpGunDump(obj, filename);
    for (i = 0; i < ntri; i++)
        for (v = 0; v < 3; v++) {
            const int bn = m->bone[tmi[i]][v];
            if (bn >= 0 && bn < 32)
                used[bn]++;
        }
    if (xbpGunLog())
        for (b = 0; b < m->nbones && b < 32; b++)
            sysLogPrintf(LOG_NOTE, "xbgun: %s Bean bone %d '%s' bind %.1f %.1f %.1f, %d vertices", filename, b,
                         b < m->nbonenames ? m->bonename[b] : "?", m->bind[b][0], m->bind[b][1], m->bind[b][2], used[b]);
    /* vertices on no bone (the Klobb is all of them) are in the model's frame
     * like the rest: they go on the root group (bone index 32 here) */
    for (i = 0; i < ntri; i++)
        for (v = 0; v < 3; v++)
            if (m->bone[tmi[i]][v] < 0 || m->bone[tmi[i]][v] >= 32)
                unboned++;
    for (b = 0; b <= 32; b++) {
        float best = 12.0f * 12.0f, bo[3] = { 0, 0, 0 };
        ModelNode *bg = NULL;
        if (b == 32) {
            if (!unboned || nn == 0 || (nodes[0]->Opcode & 0xff) != MODELNODE_OPCODE_GROUP)
                break;
            bg = nodes[0];
            best = 0.0f;
        } else if (b >= m->nbones || !used[b])
            continue;
        for (k = 0; k < nn && b < 32; k++) {
            float pl[3], d = 0.0f;
            if ((nodes[k]->Opcode & 0xff) != MODELNODE_OPCODE_GROUP)
                continue;
            xbpGroupPlace(nodes[k], pl, 1);
            for (q = 0; q < 3; q++)
                d += (m->bind[b][q] - pl[q]) * (m->bind[b][q] - pl[q]);
            if (d < best) {
                best = d;
                bg = nodes[k];
            }
        }
        if (!bg) {
            P->unhosted++;
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: bone %d (%d vertices, bind %.1f %.1f %.1f) stands at no group (D1002)",
                         filename, b, used[b], m->bind[b][0], m->bind[b][1], m->bind[b][2]);
            continue;
        }
        xbpGroupPlace(bg, bo, withRoot);
        {
            const int pm = bg->Data->Group.MatrixID0;
            int at = 0;
            Gfx cmd;
            ModelNode *host;
            for (k = 0; k < P->n; k++)
                if (P->mtx[k] == pm) {
                    if (b < 32)
                        P->bonepart[b] = k + 1;
                    else
                        bonepart32 = k + 1;
                    break;
                }
            if (k < P->n)
                continue;
            if (P->n >= XBP_MAXPARTS || (host = xbpGunHostNode(nodes, nn, pm, &cmd, &at)) == NULL) {
                P->unhosted++;
                sysLogPrintf(LOG_NOTE, "xblaprops: %s: bone %d's group (matrix %d) has no list that loads it (D1002)", filename, b, pm);
                continue;
            }
            P->mtx[P->n] = pm;
            memcpy(P->origin[P->n], bo, sizeof(bo));
            P->node[P->n] = host;
            P->cmd[P->n] = cmd;
            partat[P->n] = at;
            if (at < firstat) {
                firstat = at;
                *clearpart = P->n;
            }
            if (b < 32)
                P->bonepart[b] = ++P->n;
            else
                bonepart32 = ++P->n;
            if (xbpGunLog())
                sysLogPrintf(LOG_NOTE, "xbgun: %s bone %d (%d verts) -> group matrix %d at %.1f units, host node %d",
                             filename, b, b < 32 ? used[b] : unboned, pm, sqrtf(best), at);
        }
    }
    {
        const int fallback = bonepart32 ? bonepart32 : m->nbones > 0 ? P->bonepart[0] : 0;
        float lo[XBP_MAXPARTS][3], hi[XBP_MAXPARTS][3];
        int cnt[XBP_MAXPARTS];
        memset(cnt, 0, sizeof(cnt));
        for (k = 0; k < XBP_MAXPARTS; k++)
            for (q = 0; q < 3; q++) { lo[k][q] = 1e9f; hi[k][q] = -1e9f; }
        for (i = 0; i < ntri; i++) {
            int pv[3], part;
            for (v = 0; v < 3; v++) {
                const int bn = m->bone[tmi[i]][v];
                pv[v] = bn >= 0 && bn < 32 ? P->bonepart[bn] : bonepart32;
            }
            part = pv[1] && pv[1] == pv[2] ? pv[1] : pv[0] ? pv[0] : pv[1] ? pv[1] : pv[2];
            if (!part)
                part = fallback;
            tp[i] = (uint8_t)part;
            if (!part)
                continue;
            cnt[part - 1]++;
            for (v = 0; v < 3; v++)
                for (q = 0; q < 3; q++) {
                    tris[i].pos[v][q] -= P->origin[part - 1][q];
                    if (tris[i].pos[v][q] < lo[part - 1][q]) lo[part - 1][q] = tris[i].pos[v][q];
                    if (tris[i].pos[v][q] > hi[part - 1][q]) hi[part - 1][q] = tris[i].pos[v][q];
                }
        }
        for (k = 0; k < P->n; k++)
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: part %d on matrix %d (host node %d%s): %d triangles, box %.0f %.0f %.0f .. %.0f %.0f %.0f (D1002)",
                         filename, k, P->mtx[k], partat[k], k == *clearpart ? ", clears depth" : "", cnt[k],
                         lo[k][0], lo[k][1], lo[k][2], hi[k][0], hi[k][1], hi[k][2]);
    }
}

/* one HD list: its own G_MTX, the opaque leaf, the translucent leaf */
static Gfx *xbpEmit(struct XbmTri *tris, int32_t *opa, int nopa, int32_t *xlu, int nxlu, struct XblLeafParams *lp,
                    const Gfx *mtxcmd, int32_t *dropped, int *nvtx, int zmode)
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
    if (zmode == 2) {   /* D1002: G_CLEAR_DEPTH_EXT (port/fast3d/gbiex.h) */
        h->words.w0 = (uintptr_t)0x44 << 24;
        h->words.w1 = 0;
        h++;
    }
    if (zmode)
        gSPSetGeometryMode(h++, G_ZBUFFER);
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

/* D1006 A2, the watch's arm (Csuit_lf_handZ, drawn through the gun path as
 * ITEM_SUIT_LF_HAND). Bean's copy is char/suitlfhand: a whole figure's skeleton
 * in its own frame and units, bone names carrying the exporter's flags
 * (SKEL_LF_WRIST_ER), with every vertex of the forearm, the hand and the watch
 * on the wrist bone (SKEL_HOUR/MINUTE/SECOND, at the wrist's case, are fitted
 * as the wrist: Dab gebean.c:3662). GoldenEye's model is the left arm and
 * nothing else: three chained groups, shoulder, elbow, wrist, along +x. As
 * Dab's beanRigArmFill, the upper arm gives the scale and the turn that lay
 * Bean's onto the model's (the forearm is checked against it); the mesh and
 * the binds move onto the model's wrist group by that. */
static int xbpBoneNameIs(const char *name, const char *joint)
{
    const size_t len = strlen(joint);
    const char *c;
    if (strncmp(name, joint, len) != 0)
        return 0;
    if (name[len] == '\0')
        return 1;
    if (name[len] != '_')
        return 0;
    for (c = name + len; *c; c++)
        if (*c != '_' && *c != 'W' && *c != 'P' && *c != 'R' && *c != 'E')
            return 0;
    return 1;
}

/* D1013, Dab beanGunFlashDraws (gebean.c:5920): a gun's own muzzle flash is geometry in the release's file - a quad
 * list lying flat across the barrel at one end of it (the RC-P90, AR33 and D5K; the Automatic Shotgun's two layers
 * quad by quad), or a small alpha-tested triangle sprite there (the Moonraker) - and nothing switches it off, so it
 * burned on the muzzle in every frame ("some guns like the M16 have a static muzzle flash"). Found by its plane, not
 * its picture's size. The barrel is the axis the whole gun is longest along (Dab's is Bean's y; the first-person
 * files are not in one fixed frame). flash[di] = 1 for a flash draw (ndraws entries). Returns how many. */
static int xbpFlashDraws(const struct XbPropMesh *m, uint8_t *flash)
{
    const int nd = (int)m->ndraws;
    float lo3[3] = { 1e18f, 1e18f, 1e18f }, hi3[3] = { -1e18f, -1e18f, -1e18f };
    float *dlo, *dhi;
    uint8_t *qflat;
    int *ntris, *seen, ax = 0, di, k, num = 0;
    uint32_t t;
    float lo, hi, end;

    if (nd <= 0 || !m->draw)
        return 0;
    dlo = (float *)malloc(sizeof(float) * (size_t)nd);
    dhi = (float *)malloc(sizeof(float) * (size_t)nd);
    qflat = (uint8_t *)malloc((size_t)nd);
    ntris = (int *)calloc((size_t)nd, sizeof(int));
    seen = (int *)calloc((size_t)nd, sizeof(int));
    if (!dlo || !dhi || !qflat || !ntris || !seen) {
        free(dlo); free(dhi); free(qflat); free(ntris); free(seen);
        return 0;
    }
    for (t = 0; t < m->n; t++)
        for (k = 0; k < 3; k++) {
            int v;
            for (v = 0; v < 3; v++) {
                lo3[k] = m->pos[t][v][k] < lo3[k] ? m->pos[t][v][k] : lo3[k];
                hi3[k] = m->pos[t][v][k] > hi3[k] ? m->pos[t][v][k] : hi3[k];
            }
        }
    for (k = 1; k < 3; k++)
        if (hi3[k] - lo3[k] > hi3[ax] - lo3[ax])
            ax = k;
    for (di = 0; di < nd; di++) {
        dlo[di] = 1e18f;
        dhi[di] = -1e18f;
        qflat[di] = m->draws[di].prim == 13;
        flash[di] = 0;
    }
    lo = 1e18f;
    hi = -1e18f;
    for (t = 0; t < m->n; t++) {
        int v;
        for (di = 0; di < nd && m->draws[di].pc != m->draw[t]; di++) {}
        if (di == nd)
            continue;
        ntris[di]++;
        /* a quad list's triangles come two to a quad: pair them in order within the draw */
        if (qflat[di] && (seen[di]++ & 1) == 1 && t > 0) {
            float qlo = 1e18f, qhi = -1e18f;
            uint32_t u;
            for (u = t - 1; u <= t; u++)
                for (v = 0; v < 3; v++) {
                    qlo = m->pos[u][v][ax] < qlo ? m->pos[u][v][ax] : qlo;
                    qhi = m->pos[u][v][ax] > qhi ? m->pos[u][v][ax] : qhi;
                }
            if (qhi - qlo >= 1.0f / 4.7f)   /* Dab's 1.0 in Bean's units; ours are Bean / 4.7 */
                qflat[di] = 0;
        }
        for (v = 0; v < 3; v++) {
            dlo[di] = m->pos[t][v][ax] < dlo[di] ? m->pos[t][v][ax] : dlo[di];
            dhi[di] = m->pos[t][v][ax] > dhi[di] ? m->pos[t][v][ax] : dhi[di];
        }
    }
    for (di = 0; di < nd; di++)
        if (dlo[di] <= dhi[di]) {
            lo = dlo[di] < lo ? dlo[di] : lo;
            hi = dhi[di] > hi ? dhi[di] : hi;
        }
    end = (hi - lo) * 0.15f;
    for (di = 0; hi > lo && di < nd; di++) {
        const float flat = 1.0f / 4.7f;
        if (m->draws[di].prim == 13 && dlo[di] <= dhi[di]
            && ((dhi[di] - dlo[di] < flat && (dlo[di] <= lo + end || dhi[di] >= hi - end))
                || (qflat[di] && (dhi[di] <= lo + end || dlo[di] >= hi - end))))
            flash[di] = 1;
        if (m->draws[di].prim == 4 && m->draws[di].atest && ntris[di] > 0 && ntris[di] <= 8 && dlo[di] <= dhi[di]
            && dhi[di] - dlo[di] < (hi - lo) * 0.01f && (dlo[di] <= lo + end || dhi[di] >= hi - end))
            flash[di] = 1;
        /* the first-person files: the flash is a small quad list in the blended pass with a picture of its own, lying
         * wholly in the muzzle end of the barrel with some depth (the M16's is 7 quads, 50 units deep on a 1160 gun),
         * which Dab's flat-plane test does not take */
        if (!flash[di] && m->draws[di].blend && ntris[di] > 0 && ntris[di] <= 32 && dlo[di] <= dhi[di]
            && (dlo[di] >= hi - end || dhi[di] <= lo + end))
            flash[di] = 1;
        num += flash[di];
    }
    if (GE_ENVFLAG("GE_XBFLASHLOG"))   /* every draw: its primitive, size and extent along the barrel (axis ax) */
        for (di = 0; di < nd; di++)
            if (ntris[di])
                sysLogPrintf(LOG_NOTE, "xblaprops: flash scan: draw %d prim %d tex %d %s%s%d tris, axis %d from %.1f to %.1f (gun %.1f..%.1f)%s",
                             di, (int)m->draws[di].prim, (int)m->draws[di].tex, m->draws[di].atest ? "alpha-tested " : "",
                             m->draws[di].blend ? "blended " : "", ntris[di],
                             ax, (double)dlo[di], (double)dhi[di], (double)lo, (double)hi, flash[di] ? "  <- FLASH" : "");
    free(dlo); free(dhi); free(qflat); free(ntris); free(seen);
    return num;
}

/* D1013: a weapon's pickup / held model (the guards' guns, the floor pickups): Pchr + a gun, as Dab's weaponnum >= 0 */
static int xbpWeaponPropIs(const char *filename)
{
    static const char *const kGuns[] = { "grenadelaunch", "laser", "m16", "mp5k", "ruger", "wppk", "shotgun", "skorpion",
                                         "spectre", "uzi", "fnp90", "wppksil", "tt33", "mp5ksil", "autoshot", "golden",
                                         "sniperrifle", "rocketlaunch", "silverwppk", "goldwppk", "ak47" };
    size_t k, len;
    if (!filename || strncmp(filename, "Pchr", 4))
        return 0;
    len = strlen(filename);
    if (len < 6 || filename[len - 1] != 'Z')
        return 0;
    for (k = 0; k < sizeof(kGuns) / sizeof(kGuns[0]); k++)
        if (strlen(kGuns[k]) == len - 5 && !strncmp(filename + 4, kGuns[k], len - 5))
            return 1;
    return 0;
}

static int xbpLauncherIs(const char *filename)
{
    return filename && !strcmp(filename, "GrocketlaunchZ");
}

static int xbpArmIs(const char *filename)
{
    return filename && !strcmp(filename, "Csuit_lf_handZ");
}

static void xbpArmMap(const float R[3][3], float kk, const float *wb, const float *wm, float *p)
{
    float d[3], r[3];
    int q, a;
    for (q = 0; q < 3; q++)
        d[q] = (p[q] - wb[q]) * kk;
    for (a = 0; a < 3; a++)
        r[a] = R[a][0] * d[0] + R[a][1] * d[1] + R[a][2] * d[2];
    for (q = 0; q < 3; q++)
        p[q] = wm[q] + r[q];
}

static int xbpArmFit(const void *obj, const char *filename, struct XbPropMesh *m)
{
    static ModelNode *nodes[XBP_MAXNODES];
    const int nn = xbpNodes(obj, nodes, XBP_MAXNODES);
    float limb[8][3];
    int nl = 0, k, q, i, v, a, b, bs = -1, be = -1, bw = -1;
    float sm[3], em[3], wm[3], wb[3], db[3], dj[3], ldb, ldj, kk, R[3][3], cr[3], c, f;

    for (k = 0; k < nn && nl < 8; k++) {
        const ModelNode *g = nodes[k];
        if ((g->Opcode & 0xff) != MODELNODE_OPCODE_GROUP)
            continue;
        if (fabsf(g->Data->Group.Origin.x) < 30.0f)
            continue;   /* the root and the hips; the limb's joints stand out along x */
        xbpGroupPlace(g, limb[nl], 1);
        nl++;
    }
    if (nl != 3) {
        sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d limb groups, not the arm's three (A2): kept N64", filename, nl);
        return 0;
    }
    for (a = 0; a < 3; a++)   /* shoulder, elbow, wrist by how far out along the arm */
        for (b = a + 1; b < 3; b++)
            if (limb[b][0] < limb[a][0])
                for (q = 0; q < 3; q++) {
                    const float t = limb[a][q];
                    limb[a][q] = limb[b][q];
                    limb[b][q] = t;
                }
    memcpy(sm, limb[0], sizeof(sm));
    memcpy(em, limb[1], sizeof(em));
    memcpy(wm, limb[2], sizeof(wm));
    for (b = 0; b < m->nbones && b < m->nbonenames && b < 32; b++) {
        if (xbpBoneNameIs(m->bonename[b], "SKEL_LF_SHOULDER"))
            bs = b;
        else if (xbpBoneNameIs(m->bonename[b], "SKEL_LF_ELBOW"))
            be = b;
        else if (xbpBoneNameIs(m->bonename[b], "SKEL_LF_WRIST"))
            bw = b;
    }
    if (bs < 0 || be < 0 || bw < 0) {
        sysLogPrintf(LOG_NOTE, "xblaprops: %s: Bean's arm bones not found (shoulder %d elbow %d wrist %d) (A2): kept N64", filename, bs, be, bw);
        return 0;
    }
    for (q = 0; q < 3; q++) {
        db[q] = m->bind[be][q] - m->bind[bs][q];
        dj[q] = em[q] - sm[q];
        wb[q] = m->bind[bw][q];
    }
    ldb = sqrtf(db[0] * db[0] + db[1] * db[1] + db[2] * db[2]);
    ldj = sqrtf(dj[0] * dj[0] + dj[1] * dj[1] + dj[2] * dj[2]);
    if (ldb < 1e-3f || ldj < 1e-3f)
        return 0;
    kk = ldj / ldb;
    for (q = 0; q < 3; q++) {
        db[q] /= ldb;
        dj[q] /= ldj;
    }
    /* the turn that takes db to dj (Rodrigues; never opposed on this file) */
    cr[0] = db[1] * dj[2] - db[2] * dj[1];
    cr[1] = db[2] * dj[0] - db[0] * dj[2];
    cr[2] = db[0] * dj[1] - db[1] * dj[0];
    c = db[0] * dj[0] + db[1] * dj[1] + db[2] * dj[2];
    if (c < -0.999f)
        return 0;
    f = 1.0f / (1.0f + c);
    R[0][0] = 1.0f + f * (-cr[2] * cr[2] - cr[1] * cr[1]);
    R[0][1] = -cr[2] + f * (cr[0] * cr[1]);
    R[0][2] = cr[1] + f * (cr[0] * cr[2]);
    R[1][0] = cr[2] + f * (cr[0] * cr[1]);
    R[1][1] = 1.0f + f * (-cr[2] * cr[2] - cr[0] * cr[0]);
    R[1][2] = -cr[0] + f * (cr[1] * cr[2]);
    R[2][0] = -cr[1] + f * (cr[0] * cr[2]);
    R[2][1] = cr[0] + f * (cr[1] * cr[2]);
    R[2][2] = 1.0f + f * (-cr[1] * cr[1] - cr[0] * cr[0]);
    {   /* the forearm against the model's: where Bean's wrist lands from the shoulder */
        float w[3], lw = 0.0f, lm = 0.0f;
        memcpy(w, m->bind[bw], sizeof(w));
        xbpArmMap(R, kk, m->bind[bs], sm, w);
        for (q = 0; q < 3; q++) {
            lw += (w[q] - wm[q]) * (w[q] - wm[q]);
            lm += (wm[q] - em[q]) * (wm[q] - em[q]);
        }
        sysLogPrintf(LOG_NOTE, "xblaprops: %s: arm fit scale %.4f, Bean's wrist lands %.1f units from the model's (its forearm is %.0f) (A2)",
                     filename, kk, sqrtf(lw), sqrtf(lm));
    }
    for (i = 0; i < (int)m->n; i++)
        for (v = 0; v < 3; v++)
            xbpArmMap(R, kk, wb, wm, m->pos[i][v]);
    for (b = 0; b < m->nbones && b < 32; b++)
        xbpArmMap(R, kk, wb, wm, m->bind[b]);
    /* the watch's three hands hang off the wrist and are drawn on it */
    for (i = 0; i < (int)m->n; i++)
        for (v = 0; v < 3; v++)
            for (b = 0; b < m->nbonenames && b < 32; b++)
                if (m->bone[i][v] == b && (!strcmp(m->bonename[b], "SKEL_HOUR") || !strcmp(m->bonename[b], "SKEL_MINUTE")
                                           || !strcmp(m->bonename[b], "SKEL_SECOND")))
                    m->bone[i][v] = (int16_t)bw;
    return 1;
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
    uint8_t glassPic[XBP_MAXPICS] = { 0 };    /* D1017: a glass pane's picture (XbMesh.glass bit 0) */
    uint8_t tintedPic[XBP_MAXPICS] = { 0 };   /* D1017: a GoldenEye tinted pane's picture (glass under the window's reflection map) */
    uint8_t *flashDraw = NULL;   /* D1013 */
    int nflash = 0, nflashTris = 0;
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

    const int gun = e && e->gun;
    int pickupTint;

    if (row < 0 || xblapropsBuildMesh(files, row, &m) <= 0)
        return NULL;
    if (gun && xbpArmIs(filename) && !xbpArmFit(obj, filename, &m)) {
        xblapropsFreeMesh(&m);
        return NULL;
    }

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
            if (got && m.tex[i] >= 0 && texs && m.tex[i] < ntexAll) {
                const int dec2 = ph && sub >= 0 ? sub : m.tex[i];
                tintedPic[npics] = m.glass && (uint32_t)dec2 < m.nglass && (m.glass[dec2] & 3) == 3;
                glassPic[npics] = m.glass && (uint32_t)dec2 < m.nglass && (m.glass[dec2] & 1);
            }
            if (got) {
                pstand[npics] = pic.stand;
                pcls[npics] = pic.cls;
                if (GE_ENVFLAG("GE_XBPROPLOG")) {   /* what each picture of a prop is: class, blended material, triangles */
                    uint32_t t, nt = 0, nb = 0, va = 0;
                    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
                    int c, v;
                    for (t = 0; t < m.n; t++)
                        if (m.tex[t] == m.tex[i]) {
                            nt++;
                            nb += m.blend[t] ? 1 : 0;
                            va += (uint32_t)m.col[t][0][3];
                            for (v = 0; v < 3; v++)
                                for (c = 0; c < 3; c++) {
                                    lo[c] = m.pos[t][v][c] < lo[c] ? m.pos[t][v][c] : lo[c];
                                    hi[c] = m.pos[t][v][c] > hi[c] ? m.pos[t][v][c] : hi[c];
                                }
                        }
                    if (m.tex[i] == 0) {   /* the opaque picture's triangles inside the pane's rectangle (|x| < 263, |y| < 876) */
                        uint32_t inr = 0;
                        float zl = 1e30f, zh = -1e30f;
                        for (t = 0; t < m.n; t++) {
                            int in = m.tex[t] == 0;
                            for (v = 0; v < 3 && in; v++)
                                in = m.pos[t][v][0] > -263.0f && m.pos[t][v][0] < 263.0f && m.pos[t][v][1] > -876.0f && m.pos[t][v][1] < 876.0f;
                            if (in) {
                                const float *a = m.pos[t][0], *b = m.pos[t][1], *c2 = m.pos[t][2];
                                const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], wx = c2[0] - a[0], wy = c2[1] - a[1], wz = c2[2] - a[2];
                                const float cx = uy * wz - uz * wy, cy = uz * wx - ux * wz, cz = ux * wy - uy * wx;
                                const float area = 0.5f * sqrtf(cx * cx + cy * cy + cz * cz);
                                if (area > 20000.0f)
                                    sysLogPrintf(LOG_NOTE, "xblaprops: %s:   big opaque tri %u: area %.0f, z %.2f %.2f %.2f, x %.0f..%.0f, y %.0f..%.0f", filename, t, area,
                                                 a[2], b[2], c2[2], a[0] < b[0] ? a[0] : b[0], a[0] > b[0] ? a[0] : b[0], a[1] < b[1] ? a[1] : b[1], a[1] > b[1] ? a[1] : b[1]);
                                inr++;
                                for (v = 0; v < 3; v++) {
                                    zl = m.pos[t][v][2] < zl ? m.pos[t][v][2] : zl;
                                    zh = m.pos[t][v][2] > zh ? m.pos[t][v][2] : zh;
                                }
                            }
                        }
                        sysLogPrintf(LOG_NOTE, "xblaprops: %s: %u opaque tris lie inside the pane's rectangle, z %.2f .. %.2f", filename, inr, zl, zh);
                    }
                    sysLogPrintf(LOG_NOTE, "xblaprops: %s: picture ord %d class %d, %u tris (%u in a blended material), glass %d, vertex alpha %u, box %.2f %.2f %.2f .. %.2f %.2f %.2f",
                                 filename, m.tex[i], (int)pic.cls, nt, nb, m.glass && (uint32_t)m.tex[i] < m.nglass ? m.glass[m.tex[i]] : -1, nt ? va / nt : 0,
                                 lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
                }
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
    {
        /* D1013: a gun's own flash draws, found by their plane */
        uint8_t *fd = ((gun && !xbpArmIs(filename)) || (!gun && xbpWeaponPropIs(filename))) && m.ndraws ? (uint8_t *)calloc((size_t)m.ndraws, 1) : NULL;
        nflash = fd ? xbpFlashDraws(&m, fd) : 0;
        flashDraw = nflash ? fd : NULL;
        if (!nflash)
            free(fd);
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
        /* D1002, Dab ge-bean.md: Bean's muzzle flashes are 32x32 sprites on
         * the muzzle bones that the release switches itself; GoldenEye keeps
         * its own flash (left drawing N64). Every gun picture of 64 or less. */
        if (gun && texs && m.tex[i] < ntexAll && texs[m.tex[i]].w <= 64 && texs[m.tex[i]].h <= 64 && !xbpArmIs(filename))
            continue;
        /* D1013: and the flash draws Dab finds by their plane (xbpFlashDraws) */
        if (flashDraw) {
            uint32_t fd;
            for (fd = 0; fd < m.ndraws && m.draws[fd].pc != m.draw[i]; fd++) {}
            if (fd < m.ndraws && flashDraw[fd]) {
                nflashTris++;
                continue;
            }
        }
        /* D1006 A2: the arm file's pictures are the watch's edge, frame and face (0-2), the hand (3), the
         * five outfits' sleeves (4-8, Dab beanArmSleeve) and the communicator's sliver and a stray pair of
         * Boris's (9-11, dropped as Dab does) */
        if (gun && xbpArmIs(filename) && m.tex[i] >= 9)
            continue;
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
    if (flashDraw)
        sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d flash draws (%d triangles) left out, found by their plane (D1013)", filename, nflash,
                     nflashTris);
    free(flashDraw);
    /* D1002: the gold guns' tint, on the gun's pictures (not the hand: the
     * one 512x511 picture, Dab ge-bean.md) */
    pickupTint = !gun && filename && !strcmp(filename, "PchrgoldenZ");
    if ((gun || pickupTint) && xbpGunTintFor(filename) && texs) {
        uint8_t *tinted = (uint8_t *)calloc((size_t)ntri + 1, 1);
        int nt = 0;
        for (i = 0; tinted && i < (uint32_t)ntri; i++) {
            const int ord = pord[tris[i].tex];
            tinted[i] = ord >= 0 && ord < ntexAll && !(texs[ord].w == 512 && texs[ord].h == 511);
            nt += tinted[i];
        }
        if (tinted) {
            xbpGunTint(tris, ntri, tinted, xbpGunTintFor(filename), pickupTint ? kLightPickup : kLightGun);
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d triangles tinted %08x (D1002, Dab fpTint)", filename, nt,
                         (unsigned)xbpGunTintFor(filename));
        }
        free(tinted);
    }
    /* D939: Bean's screen placeholder as the screens' backing */
    if (obj && !gun) {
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
        uint8_t *tp = (uint8_t *)calloc((size_t)ntri + 1, 1), *tcls = NULL;
        int32_t *so = (int32_t *)malloc(sizeof(int32_t) * ((size_t)ntri + 1));
        int32_t *sx = (int32_t *)malloc(sizeof(int32_t) * ((size_t)ntri + 1));
        int grp, nvtx = 0, mixed = 0, partTris = 0;
        int k;

        memset(&P, 0, sizeof(P));
        if (gun) {
            if (tp && so && sx && obj)
                xbpGunParts(obj, filename, &m, tris, tmi, ntri, tp, &P, &e->clearpart);
        } else if (bodymtx >= 0 && tp && so && sx && obj)
            xbpFindParts(obj, bodymtx, &m, &P,
                         !strcmp(filename, "Pdoor_eyelidZ") || !strcmp(filename, "Pdoor_irisZ"));   /* D1013 */
        for (i = 0; P.n && !gun && i < (uint32_t)ntri; i++) {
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
        if (P.n && !gun && GE_ENVFLAG("GE_XBROOMLOG") && (!strcmp(filename, "Pdoor_eyelidZ") || !strcmp(filename, "Pdoor_irisZ"))) {
            /* D1014: each leaf's GoldenEye geometry vs the HD leaf, both in the part's own space (the matrix the
             * game turns it by): where the boxes' centres and sizes differ, the leaf turns about the wrong point */
            int g2;
            for (g2 = 0; g2 <= P.n; g2++) {
                float glo[3] = { 1e30f, 1e30f, 1e30f }, ghi[3] = { -1e30f, -1e30f, -1e30f };
                float hlo[3] = { 1e30f, 1e30f, 1e30f }, hhi[3] = { -1e30f, -1e30f, -1e30f };
                const ModelNode *host = g2 ? (const ModelNode *)P.node[g2 - 1] : NULL;
                int nv2, nh = 0, k2, v2;
                if (g2) {
                    const union ModelRoData *rd = host->Data;
                    const Vertex *vx = (const Vertex *)xbpResolve(rd->DisplayListCollisions.Vertices, rd->DisplayListCollisions.BaseAddr);
                    for (nv2 = 0; vx && nv2 < (int)rd->DisplayListCollisions.numVertices; nv2++) {
                        const float c3[3] = { vx[nv2].coord.x, vx[nv2].coord.y, vx[nv2].coord.z };
                        for (k2 = 0; k2 < 3; k2++) {
                            glo[k2] = c3[k2] < glo[k2] ? c3[k2] : glo[k2];
                            ghi[k2] = c3[k2] > ghi[k2] ? c3[k2] : ghi[k2];
                        }
                    }
                }
                for (i = 0; i < (uint32_t)ntri; i++)
                    if (tp[i] == g2) {
                        nh++;
                        for (v2 = 0; v2 < 3; v2++)
                            for (k2 = 0; k2 < 3; k2++) {
                                hlo[k2] = tris[i].pos[v2][k2] < hlo[k2] ? tris[i].pos[v2][k2] : hlo[k2];
                                hhi[k2] = tris[i].pos[v2][k2] > hhi[k2] ? tris[i].pos[v2][k2] : hhi[k2];
                            }
                    }
                if (g2 && nh)
                    sysLogPrintf(LOG_NOTE, "xblaprops: %s part %d (matrix %d): GE box centre %.0f %.0f %.0f size %.0f %.0f %.0f; HD (%d tris) centre %.0f %.0f %.0f size %.0f %.0f %.0f (D1014)",
                                 filename, g2, P.mtx[g2 - 1], (double)((glo[0] + ghi[0]) * 0.5f), (double)((glo[1] + ghi[1]) * 0.5f),
                                 (double)((glo[2] + ghi[2]) * 0.5f), (double)(ghi[0] - glo[0]), (double)(ghi[1] - glo[1]),
                                 (double)(ghi[2] - glo[2]), nh, (double)((hlo[0] + hhi[0]) * 0.5f), (double)((hlo[1] + hhi[1]) * 0.5f),
                                 (double)((hlo[2] + hhi[2]) * 0.5f), (double)(hhi[0] - hlo[0]), (double)(hhi[1] - hlo[1]),
                                 (double)(hhi[2] - hlo[2]));
            }
        }
        if (gun && !P.n) {
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: no bone found a group of the model; kept N64 (D1002)", filename);
            gdl = NULL;
        } else if (bodymtx < 0 && !gun) {
            for (k = 0; orig && k < 4; k++)
                sysLogPrintf(LOG_NOTE, "xblaprops:   gdl[%d] %016llx %016llx", k,
                             (unsigned long long)orig[k].words.w0, (unsigned long long)orig[k].words.w1);
            sysLogPrintf(LOG_NOTE, "xblaprops: %s: no G_MTX before the first G_VTX; kept N64", filename);
            gdl = NULL;
        } else {
            gdl = NULL;
            /* D1006 A2: the arm's sleeve pictures (file order 4-8) are lists of their own, 1..5 */
            tcls = (uint8_t *)calloc((size_t)ntri + 1, 1);
            for (i = 0; tcls && gun && xbpArmIs(filename) && i < (uint32_t)ntri; i++) {
                const int ord = m.tex[tmi[i]];
                tcls[i] = ord >= 4 && ord <= 8 ? (uint8_t)(ord - 3) : 0;
            }
            /* D1006 A4 (Dab fpRound, gebean.c:766): the release's rocket launcher carries its rocket in
             * the tube: Bean's draws 1-6 and 21-22 (draw 2 only its triangles not wholly behind z 1000
             * of Bean's units: the back of the tube is the gun's); GoldenEye hangs its own rocket in the
             * mouth. The gun is built with and without the round, and drawn by whether one is loaded */
            for (i = 0; tcls && gun && xbpLauncherIs(filename) && i < (uint32_t)ntri; i++) {
                uint32_t di;
                for (di = 0; di < m.ndraws && m.draws[di].pc != m.draw[tmi[i]]; di++) {}
                if (di == 1 || di == 3 || di == 4 || di == 5 || di == 6 || di == 21 || di == 22)
                    tcls[i] = 1;
                else if (di == 2) {
                    int v2;
                    float zmax = -1e30f;
                    for (v2 = 0; v2 < 3; v2++)
                        zmax = m.pos[tmi[i]][v2][2] > zmax ? m.pos[tmi[i]][v2][2] : zmax;
                    tcls[i] = zmax >= 1000.0f / 4.7f ? 1 : 0;
                }
            }
            /* D1017, Dab's fading span (xblamesh.c:2906, :3051, :11000): a window pane (a tinted one, or a windowed door's) goes
             * opaque with distance, by the opacity the game gives it. The panes are their own list under Dab's combiner - texel
             * times vertex, then the primitive alpha laid over it, (1 - a) * prim + a - and model.c sets the primitive alpha (the
             * game's pane opacity under PropType 9, else 0) before drawing it. The body's main list leaves them out when this built. */
            if (!gun && e && tp && so && sx && tcls && !GE_ENVFLAG("GE_XBNOGLASSFADE")) {
                int nsg = 0;
                for (i = 0; i < (uint32_t)nxlu; i++)
                    if (tp[xlu[i]] == 0 && tcls[xlu[i]] == 0 && tris[xlu[i]].tex >= 0 && glassPic[tris[xlu[i]].tex])
                        sx[nsg++] = xlu[i];
                if (nsg) {
                    struct XblLeafParams lpg = lp;
                    Gfx ccg[2];
                    gDPSetCombineLERP(ccg, TEXEL0, 0, SHADE, 0, TEXEL0, 0, SHADE, 0, 0, 0, 0, COMBINED, 1, COMBINED, PRIMITIVE, COMBINED);
                    lpg.cc[0] = lpg.ccAlpha[0] = (uint32_t)ccg[0].words.w0;
                    lpg.cc[1] = lpg.ccAlpha[1] = (uint32_t)ccg[0].words.w1;
                    e->glassgdl = xbpEmit(tris, so, 0, sx, nsg, &lpg, &bodycmd, &dropped, &nvtx, 0);
                    if (e->glassgdl)
                        sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d glass pane triangles in a list of their own, fading with the game's pane opacity (D1017)", filename, nsg);
                }
            }
            /* D1018 (C1), Dab gebean.c:6526 (the gas tank as the release's pixel shader draws it): out = lit * (1 - R) + R, with R =
             * c_constant0 * spot * land looked up by the view-space normal. The release's shader sets ambient 1 and the light's colour 0,
             * so lit is the picture times the vertex colour (the main list); R is added over it as one sphere map, the product of the two
             * maps, at the material's amount: added rather than screened - the two differ by lit * R, which is nothing across the middle
             * of the tank, where the spot map is black, and brightens its rim a little over the release's (Dab). Lit and texture-generated
             * (G_LIGHTING | G_TEXTURE_GEN: the RSP looks the map up by the view-space normal, per vertex), the normals in the vertex colour
             * bytes, added by G_ADDITIVE_EXT (port/fast3d). */
            if (!gun && e && m.refl && so && npics + 1 <= XBP_MAXPICS && !GE_ENVFLAG("GE_XBNOREFL")) {
                int nref = 0, k0 = -1, di0;
                if (GE_ENVFLAG("GE_XBROOMLOG")) {   /* what the walker found for this model's draws */
                    uint32_t dd;
                    int nrt = 0;
                    for (i = 0; i < m.n; i++)
                        nrt += m.refl[i];
                    for (dd = 0; dd < m.ndraws; dd++)
                        if (m.draws[dd].reflspot >= 0)
                            sysLogPrintf(LOG_NOTE, "xblaprops: %s: draw %u has the tank's material shape (spot %d, landscape %d, amount %d); %d reflecting triangles in all (D1018)",
                                         filename, (unsigned)dd, (int)m.draws[dd].reflspot, (int)m.draws[dd].reflenv, (int)m.draws[dd].reflamount, nrt);
                }
                for (i = 0; i < (uint32_t)ntri; i++)
                    if (m.refl[tmi[i]]) {
                        nref++;
                        if (k0 < 0)
                            k0 = (int)i;
                    }
                for (di0 = 0; k0 >= 0 && (uint32_t)di0 < m.ndraws && m.draws[di0].pc != m.draw[tmi[k0]]; di0++) {}
                if (k0 >= 0 && (uint32_t)di0 < m.ndraws && m.draws[di0].reflspot >= 0 && m.draws[di0].reflenv >= 0
                    && m.draws[di0].reflspot < ntexAll && m.draws[di0].reflenv < ntexAll && texs) {
                    struct XblaPic rp;
                    if (xblaPicReflection(&texs[m.draws[di0].reflspot], &texs[m.draws[di0].reflenv], &rp) && rp.stand) {
                        struct XbmTri *rt = (struct XbmTri *)calloc((size_t)nref + 1, sizeof(*rt));
                        int32_t *ri = (int32_t *)malloc(sizeof(int32_t) * ((size_t)nref + 1));
                        const int pr = npics;
                        int nr = 0, v2, k2;
                        for (i = 0; rt && ri && i < (uint32_t)ntri; i++) {
                            if (!m.refl[tmi[i]])
                                continue;
                            rt[nr] = tris[i];
                            rt[nr].tex = (int16_t)pr;
                            rt[nr].decal = 1;   /* coplanar with the picture it lies over: the decal depth mode */
                            for (v2 = 0; v2 < 3; v2++) {
                                int8_t nb[3];
                                for (k2 = 0; k2 < 3; k2++) {
                                    const float f = m.nrm[tmi[i]][v2][k2] * 127.0f;
                                    nb[k2] = (int8_t)(f < -127.0f ? -127.0f : f > 127.0f ? 127.0f : (f < 0.0f ? f - 0.5f : f + 0.5f));
                                }
                                rt[nr].argb[v2] = 0xff000000u | ((uint32_t)(uint8_t)nb[0] << 16) | ((uint32_t)(uint8_t)nb[1] << 8) | (uint8_t)nb[2];
                            }
                            ri[nr] = nr;
                            nr++;
                        }
                        if (rt && ri && nr) {
                            struct XblLeafParams lpr = lp;
                            struct XbmPics pr2 = pics;
                            Gfx ccr[1], *tg;
                            void *saveStand = pstand[pr];
                            gDPSetCombineLERP(ccr, 0, 0, 0, TEXEL0, 0, 0, 0, PRIMITIVE, 0, 0, 0, COMBINED, 0, 0, 0, COMBINED);
                            lpr.cc[0] = lpr.ccAlpha[0] = (uint32_t)ccr[0].words.w0;
                            lpr.cc[1] = lpr.ccAlpha[1] = (uint32_t)ccr[0].words.w1;
                            pstand[pr] = rp.stand;
                            alpha[pr] = 1; soft[pr] = 0; clampV[pr] = 0; edgeOk[pr] = 0; edgeFirst[pr] = edgeLast[pr] = 0; clampShift[pr] = 0;
                            pord[pr] = -1; pcls[pr] = XBLAPIC_OPAQUE;
                            pr2.n = npics + 1;
                            lpr.pics = &pr2;
                            tg = xbpEmit(rt, so, 0, ri, nr, &lpr, &bodycmd, &dropped, &nvtx, 0);
                            pstand[pr] = saveStand;
                            if (tg) {
                                Gfx *wr = (Gfx *)xblaArenaAlloc(8 * sizeof(Gfx)), *w = wr;
                                int gi;
                                for (gi = 0; gi < 200000; gi++) {
                                    const uint32_t op = (uint32_t)(tg[gi].words.w0 >> 24);
                                    if (op == 0xBB)   /* G_TEXTURE: the texture generation maps (n + 1) / 4 over 1/2 of the scale: a 32 texel tile in s10.5 */
                                        tg[gi].words.w1 = 0x08000800u;
                                    else if (op == 0xB8)
                                        break;
                                }
                                if (wr) {
                                    gDPSetPrimColor(w++, 0, 0, 0, 0, 0, m.draws[di0].reflamount);   /* the leaf's alpha: the material's amount */
                                    gSPSetGeometryMode(w++, G_LIGHTING | G_TEXTURE_GEN);
                                    w->words.w0 = ((uintptr_t)0x3a << 24) | 0x00ffffffu;   /* G_EXTRAGEOMETRYMODE_EXT: keep all, set G_ADDITIVE_EXT */
                                    w->words.w1 = 0x00000400u;
                                    w++;
                                    gSPDisplayList(w++, tg);
                                    w->words.w0 = ((uintptr_t)0x3a << 24) | (0x00ffffffu & ~0x00000400u);   /* keep all but G_ADDITIVE_EXT */
                                    w->words.w1 = 0;
                                    w++;
                                    gSPClearGeometryMode(w++, G_LIGHTING | G_TEXTURE_GEN);
                                    gSPEndDisplayList(w);
                                    e->reflgdl = wr;
                                    sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d gas-tank triangles reflect (spot map %d x landscape %d, amount %d/255): lit and sphere-mapped, added over the picture (D1018)",
                                                 filename, nr, (int)m.draws[di0].reflspot, (int)m.draws[di0].reflenv, (int)m.draws[di0].reflamount);
                                }
                            }
                        }
                        free(rt);
                        free(ri);
                    }
                }
            }
            for (grp = 0; grp <= P.n && tp && so && sx && tcls; grp++) {
                int nso = 0, nsx = 0;
                Gfx *one;
                for (i = 0; i < (uint32_t)nopa; i++)
                    if (tp[opa[i]] == grp && tcls[opa[i]] == 0)
                        so[nso++] = opa[i];
                for (i = 0; i < (uint32_t)nxlu; i++)
                    if (tp[xlu[i]] == grp && tcls[xlu[i]] == 0
                        && !(grp == 0 && e && e->glassgdl && tris[xlu[i]].tex >= 0 && glassPic[tris[xlu[i]].tex]))   /* D1017: in the glass list */
                        sx[nsx++] = xlu[i];
                if (gun && grp == 0)
                    continue;
                one = xbpEmit(tris, so, nso, sx, nsx, &lp, grp ? &P.cmd[grp - 1] : &bodycmd, &dropped, &nvtx,
                              !gun ? 0 : grp - 1 == e->clearpart ? 2 : 1);
                if (grp == 0) {
                    gdl = one;
                    if (!gdl) {
                        sysLogPrintf(LOG_NOTE, "xblaprops: %s: leaf build failed; kept N64", filename);
                        break;
                    }
                    if (!gun && e && !GE_ENVFLAG("GE_XBNOTINT")) {
                        /* D1017, Dab xblaMeshTintCopy (xblamesh.c:5072): GoldenEye's tinted pane goes opaque in its own glass
                         * picture past opadist, a flat dark grey on screen; Bean's pane is a light blue that went opaque as it
                         * is. The tinted panes alone, under a combiner that is a flat colour and the primitive alpha and nothing
                         * else, drawn over the pane at the pane's own opacity: nothing up close, GoldenEye's grey past opadist.
                         * The primitive alpha is the game's own (model.c: PropType 9 sets it to the pane's calculated
                         * opacity before the node's list); the colour is Dab's XBLAMESH_TINT_R/G/B 22 21 20, in the
                         * environment colour so the primitive's alpha is left as the game set it. */
                        int32_t *st = (int32_t *)malloc(sizeof(int32_t) * ((size_t)nxlu + 1));
                        int nst = 0, nTintAll = 0, nTintOpa = 0;
                        for (i = 0; i < (uint32_t)ntri; i++)
                            nTintAll += tris[i].tex >= 0 && tintedPic[tris[i].tex];
                        for (i = 0; i < (uint32_t)nopa; i++)
                            nTintOpa += tris[opa[i]].tex >= 0 && tintedPic[tris[opa[i]].tex];
                        if (nTintAll)
                            sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d tinted-pane triangles (%d in the opaque leaf, %d translucent) (D1017)", filename, nTintAll, nTintOpa, nxlu);
                        for (i = 0; st && i < (uint32_t)nxlu; i++)
                            if (tp[xlu[i]] == 0 && tcls[xlu[i]] == 0 && tris[xlu[i]].tex >= 0 && tintedPic[tris[xlu[i]].tex])
                                st[nst++] = xlu[i];
                        if (nst) {
                            struct XblLeafParams lpt = lp;
                            Gfx cct[1], *tg;
                            gDPSetCombineLERP(cct, 0, 0, 0, ENVIRONMENT, 0, 0, 0, PRIMITIVE, 0, 0, 0, ENVIRONMENT, 0, 0, 0, PRIMITIVE);
                            lpt.cc[0] = lpt.ccAlpha[0] = (uint32_t)cct[0].words.w0;
                            lpt.cc[1] = lpt.ccAlpha[1] = (uint32_t)cct[0].words.w1;
                            tg = xbpEmit(tris, so, 0, st, nst, &lpt, &bodycmd, &dropped, &nvtx, 0);
                            if (tg) {
                                /* the prop leaf sets no environment colour (the game's mode did, white): this wrapper sets the tint,
                                 * then the list; the primitive alpha is left as the game set it */
                                Gfx *wr = (Gfx *)xblaArenaAlloc(3 * sizeof(Gfx));
                                int gi, ntri2 = 0;
                                for (gi = 0; gi < 200000; gi++) {
                                    const uint32_t op = (uint32_t)(tg[gi].words.w0 >> 24);
                                    if (op == 0xBF || op == 0xB1)   /* G_TRI1 / G_TRI2 */
                                        ntri2++;
                                    else if (op == 0xB8)
                                        break;
                                }
                                if (wr) {
                                    gDPSetEnvColor(&wr[0], 22, 21, 20, 255);   /* Dab XBLAMESH_TINT_R / G / B */
                                    gSPDisplayList(&wr[1], tg);
                                    gSPEndDisplayList(&wr[2]);
                                    e->tintgdl = wr;
                                    sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d tinted-pane triangles also drawn as the far grey: %d commands, %d triangle commands (D1017)", filename, nst, gi + 1, ntri2);
                                }
                            }
                        }
                        free(st);
                    }
                } else if (e && e->nparts < XBP_MAXPARTS) {
                    e->partmtx[e->nparts] = P.mtx[grp - 1];
                    e->partnode[e->nparts] = P.node[grp - 1];
                    e->partgdl[e->nparts] = one ? one : NULL;
                    if (gun && xbpLauncherIs(filename)) {
                        int nr = 0, nrx = 0;
                        Gfx *rl;
                        for (i = 0; i < (uint32_t)nopa; i++)
                            if (tp[opa[i]] == grp && tcls[opa[i]] == 1)
                                so[nr++] = opa[i];
                        for (i = 0; i < (uint32_t)nxlu; i++)
                            if (tp[xlu[i]] == grp && tcls[xlu[i]] == 1)
                                sx[nrx++] = xlu[i];
                        rl = nr + nrx ? xbpEmit(tris, so, nr, sx, nrx, &lp, &P.cmd[grp - 1], &dropped, &nvtx, 1) : NULL;
                        if (rl) {
                            Gfx *with = (Gfx *)xblaArenaAlloc(3 * sizeof(Gfx)), *w = with;
                            if (with) {
                                if (one)
                                    gSPDisplayList(w++, one);
                                gSPDisplayList(w++, rl);
                                gSPEndDisplayList(w);
                                e->partvar[e->nparts][0] = with;
                                e->partvar[e->nparts][1] = one ? one : e->empty;
                                e->hasround = 1;
                                sysLogPrintf(LOG_NOTE, "xblaprops: %s: part %d carries the round (%d opaque + %d translucent tris): built with and without it (A4)",
                                             filename, e->nparts, nr, nrx);
                            }
                        }
                    }
                    e->nparts++;
                    if (gun && one && xbpArmIs(filename)) {
                        /* D1006 A2 (Dab beanArmSleeve, :5083): a list per sleeve picture on the wrist part, then
                         * one chain per cuff (boiler 7, tuxedo 4, Connery 8, blue suit 8, jungle 5, snow 6) */
                        static const int8_t sleeveOf[6] = { 3, 0, 4, 4, 1, 2 };   /* cuff -> list (picture - 4) */
                        Gfx *slv[5] = { NULL, NULL, NULL, NULL, NULL };
                        int cls, cuff;
                        for (cls = 1; cls <= 5; cls++) {
                            int ns = 0, nx2 = 0;
                            for (i = 0; i < (uint32_t)nopa; i++)
                                if (tp[opa[i]] == grp && tcls[opa[i]] == cls)
                                    so[ns++] = opa[i];
                            for (i = 0; i < (uint32_t)nxlu; i++)
                                if (tp[xlu[i]] == grp && tcls[xlu[i]] == cls)
                                    sx[nx2++] = xlu[i];
                            if (ns + nx2)
                                slv[cls - 1] = xbpEmit(tris, so, ns, sx, nx2, &lp, &P.cmd[grp - 1], &dropped, &nvtx, 1);
                        }
                        for (cuff = 0; cuff < 7; cuff++) {
                            Gfx *chain = (Gfx *)xblaArenaAlloc(3 * sizeof(Gfx));
                            Gfx *sl = cuff < 6 ? slv[sleeveOf[cuff]] : NULL;
                            Gfx *w = chain;
                            if (!chain)
                                break;
                            gSPDisplayList(w++, one);
                            if (sl)
                                gSPDisplayList(w++, sl);
                            gSPEndDisplayList(w);
                            e->armvar[cuff] = chain;
                        }
                        sysLogPrintf(LOG_NOTE, "xblaprops: %s: HD sleeves %s %s %s %s %s, one chain per cuff (A2)", filename,
                                     slv[0] ? "tux" : "-", slv[1] ? "jungle" : "-", slv[2] ? "snow" : "-", slv[3] ? "boiler" : "-",
                                     slv[4] ? "blue" : "-");
                    }
                }
            }
            if (gun && e->nparts)
                gdl = e->empty;   /* D1002: everything is on the parts */
            if (ncards && gdl)
                sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d cut-out pictures laid once, sampled clamped (D938)", filename, ncards);
            if (P.n && gdl && !gun)
                sysLogPrintf(LOG_NOTE, "xblaprops: %s: %d moving parts (matrices %d %d %d %d...), %d triangles on them, %d across parts kept on the body, %d bones unhosted (D937)",
                             filename, P.n, P.mtx[0], P.n > 1 ? P.mtx[1] : -1, P.n > 2 ? P.mtx[2] : -1,
                             P.n > 3 ? P.mtx[3] : -1, partTris, mixed, P.unhosted);
        }
        free(tp); free(so); free(sx); free(tcls);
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

void *xblapropsScreenDrawVertices(const void *obj, void *verticesv)
{
    const Vertex *src = verticesv;
    Vertex *dst;
    float a[3], b[3], normal[3], len;
    s16 lift[3];
    int i, k;

    /* Room 48 is the HD corridor shared by both status-light doorways. */
    if (lvlGetCurrentStageToLoad() != LEVELID_FACILITY || xblaChrCanon(obj) != &tvscreen_header
            || !xblaLevelRoomNeed(48))
        return verticesv;

    for (k = 0; k < 3; k++) {
        a[k] = src[1].coord.AsArray[k] - src[0].coord.AsArray[k];
        b[k] = src[2].coord.AsArray[k] - src[0].coord.AsArray[k];
    }
    for (k = 0; k < 3; k++)
        normal[k] = a[(k + 1) % 3] * b[(k + 2) % 3] - a[(k + 2) % 3] * b[(k + 1) % 3];
    len = sqrtf(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (len <= 0.0f)
        return verticesv;

    /* Lift the display quad off the shifted wall, not out of the depth test. */
    for (k = 0; k < 3; k++)
        lift[k] = (s16)floorf(6.0f * normal[k] / len + 0.5f);
    dst = dynAllocateVertices(4);
    for (i = 0; i < 4; i++) {
        dst[i] = src[i];
        for (k = 0; k < 3; k++)
            dst[i].coord.AsArray[k] += lift[k];
    }
    return dst;
}

/* D1017: the node's far-grey list (a tinted-pane model's first node), NULL otherwise; model.c draws it after the HD list when
 * the game gives the pane an opacity (PropType 9, Dab xblamesh.c:11013). */
void *xblapropsNodeReflGdl(const void *obj, const void *node)
{
    int k;
    for (k = 0; obj && k < s_nmodels; k++)
        if (s_models[k].obj == obj)
            return s_models[k].state == 1 && s_models[k].reflgdl && node == s_models[k].firstnode ? (void *)s_models[k].reflgdl : NULL;
    return NULL;
}

void *xblapropsNodeGlassGdl(const void *obj, const void *node)
{
    int k;
    for (k = 0; obj && k < s_nmodels; k++)
        if (s_models[k].obj == obj)
            return s_models[k].state == 1 && s_models[k].glassgdl && node == s_models[k].firstnode ? (void *)s_models[k].glassgdl : NULL;
    return NULL;
}

void *xblapropsNodeTintGdl(const void *obj, const void *node)
{
    int k;
    for (k = 0; obj && k < s_nmodels; k++)
        if (s_models[k].obj == obj)
            return s_models[k].state == 1 && s_models[k].tintgdl && node == s_models[k].firstnode ? (void *)s_models[k].tintgdl : NULL;
    return NULL;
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

/* D1002: XBLA HD first-person guns ------------------------------------------ */

extern char *get_ptr_item_text_call_line(ITEM_IDS item);

#define XBG_MAXGUNS 80
#define XBG_MAXBIND 8

static struct XbpModel s_guns[XBG_MAXGUNS];
static int s_nguns;

/* a model header drawn with an HD gun: GoldenEye loads every gun into the
 * same per-hand header (copy_of_body_obj_header), so the binding is redone
 * whenever the file in it changes */
struct XbgBind {
    const void *obj;
    const void *root;
    const char *fn;
    struct XbpModel *e;   /* NULL: this file has no HD gun */
    const void *partnode[XBP_MAXPARTS];
};
static struct XbgBind s_gbind[XBG_MAXBIND];

static int xbgEnabled(void)
{
    static int on = -1;
    if (on < 0)
        on = xblaHdGunsWanted();
    return on;
}

/* the G<name>Z file in model header `obj`: one of the current player's hand
 * headers, named as the loader named it (gun.c
 * used_to_load_1st_person_model_on_demand) */
static const char *xbgFileName(const void *obj)
{
    int hand;
    if (!g_CurrentPlayer)
        return NULL;
    for (hand = 0; hand < 2; hand++)
        if (obj == (const void *)&g_CurrentPlayer->copy_of_body_obj_header[hand]
            && g_CurrentPlayer->hand_item[hand] != ITEM_UNARMED)
            return get_ptr_item_text_call_line(g_CurrentPlayer->hand_item[hand]);
    return NULL;
}

static struct XbpModel *xbgModel(const char *fn, const void *obj, const Gfx *orig)
{
    int k;
    struct XbpModel *e;
    for (k = 0; k < s_nguns; k++)
        if (!strcmp(s_guns[k].name, fn))
            return s_guns[k].state == 1 ? &s_guns[k] : NULL;
    if (s_nguns >= XBG_MAXGUNS)
        return NULL;
    e = &s_guns[s_nguns++];
    memset(e, 0, sizeof(*e));
    e->name = fn;
    e->state = -1;
    e->gun = 1;
    e->obj = obj;
    if (xblapropsRow(fn) >= 0 && xblapropsRowIsGun(xblapropsRow(fn))) {
        e->gdl = xbpBuild(fn, orig, obj, e);
        if (e->gdl) {
            gSPEndDisplayList(&e->empty[0]);
            e->state = 1;
        }
    }
    return e->state == 1 ? e : NULL;
}

static struct XbgBind *xbgBinding(const void *obj, const Gfx *orig)
{
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    struct XbgBind *b = NULL;
    const char *fn;
    int k;
    for (k = 0; k < XBG_MAXBIND; k++)
        if (s_gbind[k].obj == obj) {
            b = &s_gbind[k];
            break;
        }
    fn = xbgFileName(obj);
    if (b && b->root == hdr->RootNode && (fn == b->fn || (fn && b->fn && !strcmp(fn, b->fn))))
        return b;
    if (!b) {
        for (k = 0; k < XBG_MAXBIND && s_gbind[k].obj; k++) {}
        if (k == XBG_MAXBIND)
            k = 0;
        b = &s_gbind[k];
    }
    memset(b, 0, sizeof(*b));
    b->obj = obj;
    b->root = hdr->RootNode;
    b->fn = fn;
    if (xbpGunLog())
        sysLogPrintf(LOG_NOTE, "xbgun: bind %p -> %s", obj, fn ? fn : "(none)");
    if (fn && (b->e = xbgModel(fn, obj, orig)) != NULL) {
        static ModelNode *nodes[XBP_MAXNODES];
        const int nn = xbpNodes(obj, nodes, XBP_MAXNODES);
        for (k = 0; k < b->e->nparts; k++)
            b->partnode[k] = xbpGunHostNode(nodes, nn, b->e->partmtx[k], NULL, NULL);
    }
    return b;
}

static int xbgUnderFlash(const ModelFileHeader *hdr, const ModelNode *n)
{
    const ModelNode *flash = hdr->Switches && hdr->numSwitches > 1 ? hdr->Switches[1] : NULL;
    int walked = 0;
    for (; flash && n && walked < 64; n = n->Parent, walked++)
        if (n == flash)
            return 1;
    return 0;
}

void *xblagunNodeGdl(const void *modelv, const void *nodev, const void *orig, const void *base)
{
    const Model *model = (const Model *)modelv;
    const ModelNode *node = (const ModelNode *)nodev;
    struct XbgBind *b;
    int k;
    if (!model || !model->obj || !node)
        return NULL;
    if (!xbgEnabled())
        return xblapropsNodeGdl(model->obj, node, orig, base);
    b = xbgBinding(model->obj, xbpResolve(orig, base));   /* the list as the node holds it may be a segment address */
    if (!b->fn)   /* D1003: not a hand's first-person model: a prop drawn with plain DL nodes (the third-person guns) */
        return xblapropsNodeGdl(model->obj, node, orig, base);
    if (!b->e)
        return NULL;
    for (k = 0; k < b->e->nparts; k++)
        if (node == b->partnode[k]) {
            if (b->e->armvar[6]) {
                /* D1006 A2: the watch arm draws the sleeve of the cuff the game has switched on
                 * (bondviewSelectCuff sets Switches[4..9]'s flags: boiler, tuxedo, Connery, blue, jungle, snow) */
                const ModelFileHeader *hdr = (const ModelFileHeader *)model->obj;
                int c;
                for (c = 0; c < 6 && c + 4 < hdr->numSwitches && hdr->Switches[c + 4]; c++) {
                    const s32 *rw = (const s32 *)modelGetNodeRwData((void *)model, (void *)hdr->Switches[c + 4]);
                    if (rw && *rw && b->e->armvar[c])
                        return b->e->armvar[c];
                }
                return b->e->armvar[6];
            }
            if (b->e->partvar[k][0])   /* D1006 A4: the launcher's round, loaded or not */
                return portGunRocketLoaded(model) ? b->e->partvar[k][0] : b->e->partvar[k][1];
            return b->e->partgdl[k] ? b->e->partgdl[k] : b->e->empty;
        }
    /* a list Bean's gun does not take: the muzzle flash (under part 1, the
     * switch gunfire.c turns on for a shot) stays GoldenEye's; the rest -
     * the hand and its cuffs (parts 29 on, bondviewSelectCuff), the shells -
     * are the HD gun's, whose hand is part of it */
    return xbgUnderFlash((const ModelFileHeader *)model->obj, node) ? NULL : b->e->empty;
}

/* D1006 A4: the HD gun for this hand model has the launcher's round in its tube (built both ways) */
int xblagunHasRound(const void *modelv)
{
    const Model *model = (const Model *)modelv;
    const char *fn;
    int k;
    if (!model || !model->obj || !xbgEnabled())
        return 0;
    fn = xbgFileName(model->obj);
    for (k = 0; fn && k < s_nguns; k++)
        if (s_guns[k].name && !strcmp(s_guns[k].name, fn))
            return s_guns[k].state == 1 && s_guns[k].hasround;
    return 0;
}
