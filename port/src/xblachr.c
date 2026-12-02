/*
 * XBLA HD characters (parity map section 5; plan docs/dev/notes/PLAN-XBLA-CHARACTERS.md):
 * Dab's character path (gebean.c) ported onto GoldenEye's model tree.
 *
 * D942 - the rig (Dab beanRigFromModel, gebean.c:4895): the model's joints named
 * as Bean's bones from their rest positions. The header node (GoldenEye's
 * character root, Dab's chrinfo) is SKEL_BASE; a group node within 30 units of
 * the middle line is the back below y 200 and the neck above; the rest are
 * three to a limb - an arm above y 200, a leg below, left where x is positive -
 * in order outwards. That is GoldenEye's star rest pose (the limbs along x). A
 * joint's rest is the sum of the group origins above it (Dab
 * xblaMeshNodeRestOffset; the root's own position is the instance's).
 * GE_XBCHRRIG=1 logs each character's rig once (Natalya, Dab's notes: chrinfo
 * matrix 4, back 1, neck 0, limbs 2/11/12, 3/13/14, 5/6/7, 8/9/10).
 */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <ultra64.h>
#include "bondtypes.h"
#include "bondconstants.h"
#include "game/chrobjdata.h"
#include "system.h"
#include "envflag.h"
#include "xblachr.h"
#include "xblacaff.h"
#include "xblamesh.h"
#include "xblaprops.h"
#include "game/player.h"
#include "xblapics.h"
#include "xbla.h"
#include "game/model.h"
#include "game/chr.h"
#include "port/fast3d/gbiex.h"

extern float fabsf(float);
extern int snprintf(char *, size_t, const char *, ...);
static void fitCheck(const char *filename, struct XbcRig *rig);

static const char *const kSkel[XBC_SK_COUNT] = {
    "SKEL_BASE", "SKEL_BACK", "SKEL_NECK", "SKEL_POSITION",
    "SKEL_LF_SHOULDER", "SKEL_LF_ELBOW", "SKEL_LF_WRIST",
    "SKEL_RT_SHOULDER", "SKEL_RT_ELBOW", "SKEL_RT_WRIST",
    "SKEL_LF_HIP", "SKEL_LF_KNEE", "SKEL_LF_ANKLE",
    "SKEL_RT_HIP", "SKEL_RT_KNEE", "SKEL_RT_ANKLE",
};

const char *xblaChrSkelName(int sk)
{
    return sk >= 0 && sk < XBC_SK_COUNT ? kSkel[sk] : "?";
}

static ModelNode *nextNode(ModelNode *n)
{
    if (n->Child)
        return n->Child;
    while (n && !n->Next)
        n = n->Parent;
    return n ? n->Next : NULL;
}

static void restOffset(const ModelNode *n, float out[3])
{
    out[0] = out[1] = out[2] = 0.0f;
    for (; n; n = n->Parent)
        if ((n->Opcode & 0xff) == MODELNODE_OPCODE_GROUP) {
            out[0] += n->Data->Group.Origin.x;
            out[1] += n->Data->Group.Origin.y;
            out[2] += n->Data->Group.Origin.z;
        }
}

int xblaChrRig(const void *obj, struct XbcRig *rig)
{
    static const int8_t order[4][3] = {
        { XBC_SK_LF_SHOULDER, XBC_SK_LF_ELBOW, XBC_SK_LF_WRIST },
        { XBC_SK_LF_HIP, XBC_SK_LF_KNEE, XBC_SK_LF_ANKLE },
        { XBC_SK_RT_SHOULDER, XBC_SK_RT_ELBOW, XBC_SK_RT_WRIST },
        { XBC_SK_RT_HIP, XBC_SK_RT_KNEE, XBC_SK_RT_ANKLE },
    };
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    struct { float ax; ModelNode *node; } limbs[4][8];
    int numlimb[4] = { 0, 0, 0, 0 }, walked = 0, limb, i, j, s, hips = 0;
    ModelNode *node;

    memset(rig, 0, sizeof(*rig));
    for (node = hdr ? hdr->RootNode : NULL; node && walked < 4096; node = nextNode(node), walked++) {
        const int type = node->Opcode & 0xff;
        float rest[3];
        int mtx, skel = -1;

        if (type == MODELNODE_OPCODE_HEADER) {
            mtx = node->Data->Header.MatrixIndex;
            rest[0] = rest[1] = rest[2] = 0.0f;
        } else if (type == MODELNODE_OPCODE_GROUP) {
            mtx = node->Data->Group.MatrixID0;
            restOffset(node, rest);
        } else
            continue;
        if (mtx >= 0 && mtx < XBC_MAXMTX) {
            rig->hasrest[mtx] = 1;
            memcpy(rig->rest[mtx], rest, sizeof(rest));
        }
        if (type == MODELNODE_OPCODE_HEADER)
            skel = rig->have[XBC_SK_BASE] ? -1 : XBC_SK_BASE;
        else if (!hips && node->Parent && (node->Parent->Opcode & 0xff) == MODELNODE_OPCODE_HEADER
                 && fabsf(rest[0]) < 1.0f && fabsf(rest[1]) < 1.0f && fabsf(rest[2]) < 1.0f) {
            /* D1001: GoldenEye's header applies no joint turn; its own child at
             * (0,0,0) is the hips (animation part 1) and turns them. Dab's
             * converter folds that group into the chrinfo (written as
             * POSITIONHELD, which his rig skips; ge-bean.md "The hips were
             * turned twice"), so his SK_BASE is the hips and his SK_BACK the
             * torso. Here the hips took SK_BACK and the torso (the joint the
             * arms and the neck hang from, which leans) had no role: the HD
             * chest stood upright while the head and arms leaned away. */
            hips = 1;
            skel = XBC_SK_BASE;
        } else if (fabsf(rest[0]) < 30.0f) {
            skel = rest[1] < 200.0f ? XBC_SK_BACK : XBC_SK_NECK;
            if (rig->have[skel])
                skel = -1;
        } else {
            limb = (rest[0] > 0.0f ? 0 : 1) * 2 + (rest[1] > 200.0f ? 0 : 1);
            if (numlimb[limb] < 8) {
                limbs[limb][numlimb[limb]].ax = fabsf(rest[0]);
                limbs[limb][numlimb[limb]].node = node;
                numlimb[limb]++;
            }
        }
        if (skel >= 0) {
            rig->have[skel] = 1;
            rig->mtx[skel] = mtx;
            memcpy(rig->joint[skel], rest, sizeof(rest));
        }
        if (GE_ENVFLAG("GE_XBCHRRIG")) {   /* D1001 probe: every joint, its parent's matrix and role */
            const ModelNode *up;
            int pm = -1;
            for (up = node->Parent; up; up = up->Parent)
                if ((up->Opcode & 0xff) == MODELNODE_OPCODE_GROUP) {
                    pm = up->Data->Group.MatrixID0;
                    break;
                } else if ((up->Opcode & 0xff) == MODELNODE_OPCODE_HEADER) {
                    pm = up->Data->Header.MatrixIndex;
                    break;
                }
            sysLogPrintf(LOG_NOTE, "xblachr: rig node mtx %d parent %d rest (%.0f %.0f %.0f) skel %d", mtx, pm, rest[0], rest[1], rest[2], skel);
        }
    }
    /* limb 0 left arm, 1 left leg, 2 right arm, 3 right leg */
    for (limb = 0; limb < 4; limb++) {
        if (numlimb[limb] != 3) {
            rig->badlimb = limb + 1;
            rig->badcount = numlimb[limb];
            return 0;
        }
        for (i = 0; i < 3; i++)
            for (j = i + 1; j < 3; j++)
                if (limbs[limb][j].ax < limbs[limb][i].ax) {
                    const float ta = limbs[limb][i].ax;
                    ModelNode *tn = limbs[limb][i].node;
                    limbs[limb][i] = limbs[limb][j];
                    limbs[limb][j].ax = ta;
                    limbs[limb][j].node = tn;
                }
        for (i = 0; i < 3; i++) {
            const int skel = order[limb][i];
            rig->have[skel] = 1;
            rig->mtx[skel] = limbs[limb][i].node->Data->Group.MatrixID0;
            restOffset(limbs[limb][i].node, rig->joint[skel]);
        }
    }
    for (s = 0; s < XBC_SK_COUNT; s++)
        if (s != XBC_SK_POSITION && !rig->have[s]) {
            rig->missing = s + 1;
            return 0;
        }
    rig->have[XBC_SK_POSITION] = 1;
    rig->mtx[XBC_SK_POSITION] = rig->mtx[XBC_SK_BASE];
    memcpy(rig->joint[XBC_SK_POSITION], rig->joint[XBC_SK_BASE], sizeof(rig->joint[0]));
    return 1;
}

void xblaChrDebugNode(const void *obj)
{
    static uint8_t logged[BODIES_MAX];
    struct XbcRig rig;
    int i, s;

    if (!obj || !GE_ENVFLAG("GE_XBCHRRIG"))
        return;
    for (i = 0; i < BODIES_MAX; i++)
        if ((const void *)c_item_entries[i].header == obj)
            break;
    if (i == BODIES_MAX || logged[i])
        return;
    logged[i] = 1;
    if (!xblaChrRig(obj, &rig)) {
        sysLogPrintf(LOG_NOTE, "xblachr: %s: no rig (limb %d has %d joints; missing %s)", c_item_entries[i].filename,
                     rig.badlimb - 1, rig.badcount, rig.missing ? kSkel[rig.missing - 1] : "-");
        return;
    }
    for (s = 0; s < XBC_SK_COUNT; s++)
        sysLogPrintf(LOG_NOTE, "xblachr: %s: %-16s matrix %2d at (%.0f %.0f %.0f)", c_item_entries[i].filename, kSkel[s],
                     rig.mtx[s], (double)rig.joint[s][0], (double)rig.joint[s][1], (double)rig.joint[s][2]);
    fitCheck(c_item_entries[i].filename, &rig);   /* D943 */
}

/* ------------------------------------------------------------------------- *
 * D943 - the fit (Dab gebean.c beanFitRig / beanFitBranch / beanFitPalette,
 * :5170-5496), f32 as his C. The watch's hands (his first-person arm) are
 * not here.
 * ------------------------------------------------------------------------- */
extern float sqrtf(float);

#define XBC_HEAD_SCALE 0.213f   /* Dab GEBEAN_HEAD_SCALE: a head file has no skeleton to measure */

/* D1013: vertex positions are N64 s16 and were cast (truncated) to whole model units - a face's eyes and
 * lips are a few units across, so every HD face and torso was quantised to a coarse grid. They are now
 * written at XBC_UNIT times finer units, rounded, and a pushed 1/XBC_UNIT scale matrix (float, multiplied
 * onto the node's own matrix, so that matrix and its interpolation tracking are untouched) divides it out;
 * popped at the list's end. s16 reaches +-32767/XBC_UNIT model units (a body is about 1000 across). */
#define XBC_UNIT 16.0f
extern void *xblaArenaAlloc(size_t n);
extern float roundf(float);
static float *xbcUnitMtx(void)
{
    static float *m;
    if (!m && (m = (float *)xblaArenaAlloc(sizeof(float) * 16)) != NULL) {
        memset(m, 0, sizeof(float) * 16);
        m[0] = m[5] = m[10] = 1.0f / XBC_UNIT;
        m[15] = 1.0f;
    }
    return m;
}
static int16_t xbcFine(float v)
{
    v = roundf(v * XBC_UNIT);
    return (int16_t)(v < -32768.0f ? -32768.0f : v > 32767.0f ? 32767.0f : v);
}

static int16_t xbcAtlasCoord(float uv)
{
    return (int16_t)roundf(uv * 16384.0f);
}

static void xbcAtlasMode(Gfx *cmd, int enabled)
{
    cmd->words.w0 = ((uintptr_t)G_EXTRAGEOMETRYMODE_EXT << 24) |
                    (enabled ? 0x00ffffffu : (0x00ffffffu & ~G_XBLA_ATLAS_UV_EXT));
    cmd->words.w1 = enabled ? G_XBLA_ATLAS_UV_EXT : 0;
}

static void xbcCombine(Gfx **gdl, int fading)
{
    Gfx *g = *gdl;
    gDPPipeSync(g++);
    if (fading) {
        /* The translucent character pass supplies its opacity in ENVIRONMENT alpha. */
        gDPSetCombineLERP(g++, TEXEL0, 0, SHADE, 0, TEXEL0, 0, ENVIRONMENT, 0,
                           0, 0, 0, COMBINED, 0, 0, 0, COMBINED);
    } else {
        gDPSetCombineMode(g++, G_CC_MODULATERGBA, G_CC_PASS2);
    }
    *gdl = g;
}

/* the joint each bone's segment runs to; -1 for the ends of the chains */
static const int8_t kChild[XBC_SK_COUNT] = {
    XBC_SK_BACK, XBC_SK_NECK, -1, -1,
    XBC_SK_LF_ELBOW, XBC_SK_LF_WRIST, -1,
    XBC_SK_RT_ELBOW, XBC_SK_RT_WRIST, -1,
    XBC_SK_LF_KNEE, XBC_SK_LF_ANKLE, -1,
    XBC_SK_RT_KNEE, XBC_SK_RT_ANKLE, -1,
};
/* and the bone an end turns with */
static const int8_t kInherit[XBC_SK_COUNT] = {
    -1, -1, XBC_SK_BACK, XBC_SK_BASE,
    -1, -1, XBC_SK_LF_ELBOW,
    -1, -1, XBC_SK_RT_ELBOW,
    -1, -1, XBC_SK_LF_KNEE,
    -1, -1, XBC_SK_RT_KNEE,
};

int xblaChrSkelOf(const char *name)
{
    int s;
    for (s = 0; s < XBC_SK_COUNT; s++) {
        const size_t len = strlen(kSkel[s]);
        const char *c;
        int ok = 1;
        if (strncmp(name, kSkel[s], len) != 0)
            continue;
        if (name[len] == '\0')
            return s;
        if (name[len] != '_')
            continue;
        for (c = name + len; *c; c++)
            if (*c != '_' && *c != 'W' && *c != 'P' && *c != 'R' && *c != 'E')
                ok = 0;
        if (ok)
            return s;
    }
    return -1;
}

static float vlen(const float *a) { return sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

static void vcross(const float *a, const float *b, float *o)
{
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}

static void m3mul(const float a[3][3], const float b[3][3], float o[3][3])
{
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            o[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
}

static float m3det(const float m[3][3])
{
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
         + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

static int m3inv(const float m[3][3], float o[3][3])
{
    const float det = m3det(m);
    if (fabsf(det) < 1e-12f)
        return 0;
    o[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
    o[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
    o[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
    o[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
    o[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
    o[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
    o[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
    o[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
    o[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
    return 1;
}

static void rotApply(const float r[3][3], const float *p, float *o)
{
    int i;
    for (i = 0; i < 3; i++)
        o[i] = r[i][0] * p[0] + r[i][1] * p[1] + r[i][2] * p[2];
}

/* Dab rotationBetween: the shortest rotation taking direction a to b (Rodrigues), rows */
static void rotBetween(const float *a0, const float *b0, float r[3][3])
{
    const float la = vlen(a0), lb = vlen(b0);
    float a[3], b[3], v[3], vx[3][3], c, k;
    int i, j, m;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            r[i][j] = i == j ? 1.0f : 0.0f;
    if (la < 1e-6f || lb < 1e-6f)
        return;
    for (i = 0; i < 3; i++) {
        a[i] = a0[i] / la;
        b[i] = b0[i] / lb;
    }
    vcross(a, b, v);
    c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    if (vlen(v) < 1e-9f) {
        if (c < 0.0f)
            for (i = 0; i < 3; i++)
                r[i][i] = -1.0f;
        return;
    }
    vx[0][0] = 0.0f;  vx[0][1] = -v[2]; vx[0][2] = v[1];
    vx[1][0] = v[2];  vx[1][1] = 0.0f;  vx[1][2] = -v[0];
    vx[2][0] = -v[1]; vx[2][1] = v[0];  vx[2][2] = 0.0f;
    k = 1.0f / (1.0f + c);
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) {
            float sq = 0.0f;
            for (m = 0; m < 3; m++)
                sq += vx[i][m] * vx[m][j];
            r[i][j] += vx[i][j] + sq * k;
        }
}

/* Dab beanFitBranch: a bone with three children (the base: back and hips; the
 * back: neck and shoulders) as the least-squares linear map of Bean's three
 * segments onto the model's, the depth added as a fourth pair */
static int fitBranch(struct XbcRig *rig, const float bind[XBC_SK_COUNT][3], int a, const int8_t children[3])
{
    float db[4][3], dj[4][3], cj[3], sjb[3][3], sbb[3][3], inv[3][3], lin[3][3], lb, lj;
    int c, k, p, i, j;
    for (c = 0; c < 3; c++)
        for (k = 0; k < 3; k++) {
            db[c][k] = (bind[(int)children[c]][k] - bind[a][k]) * rig->scale;
            dj[c][k] = rig->joint[(int)children[c]][k] - rig->joint[a][k];
        }
    vcross(db[1], db[2], db[3]);
    vcross(dj[1], dj[2], cj);
    lb = vlen(db[3]);
    lj = vlen(cj);
    if (lb < 1e-6f || lj < 1e-6f)
        return 0;
    for (k = 0; k < 3; k++)
        dj[3][k] = cj[k] * lb / lj;
    memset(sjb, 0, sizeof(sjb));
    memset(sbb, 0, sizeof(sbb));
    for (p = 0; p < 4; p++)
        for (i = 0; i < 3; i++)
            for (j = 0; j < 3; j++) {
                sjb[i][j] += dj[p][i] * db[p][j];
                sbb[i][j] += db[p][i] * db[p][j];
            }
    if (!m3inv((const float (*)[3])sbb, inv))
        return 0;
    m3mul((const float (*)[3])sjb, (const float (*)[3])inv, lin);
    if (m3det((const float (*)[3])lin) <= 0.0f)
        return 0;
    memcpy(rig->lin[a], lin, sizeof(lin));
    return 1;
}

/* Dab beanFitPalette */
static void fitPalette(struct XbcRig *rig, const float bind[XBC_SK_COUNT][3])
{
    static const int8_t basechildren[3] = { XBC_SK_BACK, XBC_SK_LF_HIP, XBC_SK_RT_HIP };
    static const int8_t backchildren[3] = { XBC_SK_NECK, XBC_SK_LF_SHOULDER, XBC_SK_RT_SHOULDER };
    int a, i, j, k, r, c;

    for (a = 0; a < XBC_SK_COUNT; a++) {
        const int b = kChild[a];
        memcpy(rig->lin[a], rig->rot[a], sizeof(rig->lin[a]));
        if ((a == XBC_SK_BASE && fitBranch(rig, bind, a, basechildren))
            || (a == XBC_SK_BACK && fitBranch(rig, bind, a, backchildren)))
            continue;
        if (b >= 0) {
            float db[3], dj[3], u[3], stretch[3][3], lb, lj, kk;
            for (i = 0; i < 3; i++) {
                db[i] = bind[b][i] - bind[a][i];
                dj[i] = rig->joint[b][i] - rig->joint[a][i];
            }
            lb = vlen(db) * rig->scale;
            lj = vlen(dj);
            if (lb < 1e-6f)
                continue;
            kk = lj / lb;
            for (i = 0; i < 3; i++)
                u[i] = db[i] * rig->scale / lb;
            for (i = 0; i < 3; i++)
                for (j = 0; j < 3; j++)
                    stretch[i][j] = (i == j ? 1.0f : 0.0f) + (kk - 1.0f) * u[i] * u[j];
            m3mul((const float (*)[3])rig->rot[a], (const float (*)[3])stretch, rig->lin[a]);
        }
    }
    /* an end takes its parent's turn, not its parent's fit */
    for (a = 0; a < XBC_SK_COUNT; a++)
        if (kInherit[a] >= 0 && a != XBC_SK_POSITION)
            memcpy(rig->lin[a], rig->rot[a], sizeof(rig->lin[a]));
    /* the position bone shares the base's matrix and takes the base's fit */
    memcpy(rig->lin[XBC_SK_POSITION], rig->lin[XBC_SK_BASE], sizeof(rig->lin[0]));
    memset(rig->haspal, 0, sizeof(rig->haspal));
    /* palette entry m, for the first bone that moves matrix m: out of Bean's
     * bind about the bone's joint, through its fit, onto the joint, less the
     * rest the game's matrix for it already carries */
    for (a = 0; a < XBC_SK_COUNT; a++) {
        const int m = rig->mtx[a];
        float sb[3], turned[3], target[3];
        if (!rig->have[a] || m < 0 || m >= XBC_MAXMTX || rig->haspal[m])
            continue;
        for (k = 0; k < 3; k++)
            sb[k] = bind[a][k] * rig->scale;
        rotApply((const float (*)[3])rig->lin[a], sb, turned);
        memcpy(target, rig->joint[a], sizeof(target));
        if (a == XBC_SK_NECK) {
            /* the neck where the back's fit carries Bean's, not onto the
             * model's joint (otherwise the collar swallowed the neck) */
            float d[3], fitted[3];
            for (k = 0; k < 3; k++)
                d[k] = (bind[XBC_SK_NECK][k] - bind[XBC_SK_BACK][k]) * rig->scale;
            rotApply((const float (*)[3])rig->lin[XBC_SK_BACK], d, fitted);
            for (k = 0; k < 3; k++)
                target[k] = rig->joint[XBC_SK_BACK][k] + fitted[k];
        }
        for (r = 0; r < 3; r++) {
            const float rest = rig->hasrest[m] ? rig->rest[m][r] : rig->joint[a][r];
            for (c = 0; c < 3; c++)
                rig->pal[m][r * 4 + c] = rig->lin[a][r][c];
            rig->pal[m][r * 4 + 3] = target[r] - rest - turned[r];
        }
        rig->haspal[m] = 1;
    }
}

int xblaChrFit(struct XbcRig *rig, const float bind[XBC_SK_COUNT][3], const int *havebind)
{
    float num = 0.0f, den = 0.0f;
    int a, k;
    for (a = 0; a < XBC_SK_COUNT; a++) {
        const int b = kChild[a];
        float dj[3], db[3];
        if (b < 0)
            continue;
        if (!havebind[a] || !havebind[b])
            return 0;
        for (k = 0; k < 3; k++) {
            dj[k] = rig->joint[b][k] - rig->joint[a][k];
            db[k] = bind[b][k] - bind[a][k];
        }
        if (a != XBC_SK_BASE) {
            num += vlen(dj);
            den += vlen(db);
        }
        rotBetween(db, dj, rig->rot[a]);
    }
    for (a = 0; a < XBC_SK_COUNT; a++)
        if (kInherit[a] >= 0)
            memcpy(rig->rot[a], rig->rot[(int)kInherit[a]], sizeof(rig->rot[a]));
    rig->scale = den > 0.0f ? num / den : XBC_HEAD_SCALE;
    fitPalette(rig, bind);
    return 1;
}

/* D943 check (GE_XBCHRRIG): the paired Bean file through its own fit into the
 * N64 model's rest pose (each vertex: palette of its matrices, weighted, plus
 * the matrix's rest) - its extent should be the rig's star pose */
static void fitCheck(const char *filename, struct XbcRig *rig)
{
    const char *files = xblaDumpFiles();
    char dir[64], path[512];
    struct XbCaff c;
    struct XbMesh m;
    float bind[XBC_SK_COUNT][3], lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    int havebind[XBC_SK_COUNT], b, k, n = 0, unskinned = 0;
    size_t len;
    uint32_t t;

    if (!files || !filename || filename[0] != 'C' || (len = strlen(filename)) < 3 || len - 2 >= sizeof(dir))
        return;
    for (k = 0; k < (int)len - 2; k++)
        dir[k] = (char)((filename[1 + k] >= 'A' && filename[1 + k] <= 'Z') ? filename[1 + k] + 32 : filename[1 + k]);
    dir[len - 2] = 0;
    snprintf(path, sizeof(path), "%s/new/char/%s/default.bin", files, dir);
    memset(&c, 0, sizeof(c));
    memset(&m, 0, sizeof(m));
    if (!xbcaffOpen(&c, path)) {
        sysLogPrintf(LOG_NOTE, "xblachr: %s: no Bean char/%s", filename, dir);
        return;
    }
    if (!xbmeshBuild(&m, &c, 16384.0, XBMESH_MODEL)) {
        xbcaffFree(&c);
        return;
    }
    memset(havebind, 0, sizeof(havebind));
    for (b = 0; b < m.nbones && b < m.nbonenames; b++) {
        const int s = xblaChrSkelOf(m.bonename[b]);
        if (s >= 0) {
            memcpy(bind[s], m.bind[b], sizeof(bind[s]));
            havebind[s] = 1;
        }
    }
    if (!xblaChrFit(rig, (const float (*)[3])bind, havebind)) {
        sysLogPrintf(LOG_NOTE, "xblachr: %s: char/%s has no full skeleton: not fitted", filename, dir);
        xbmeshFree(&m);
        xbcaffFree(&c);
        return;
    }
    for (t = 0; t < m.n; t++) {
        int v;
        for (v = 0; v < 3; v++) {
            float p[3] = { 0, 0, 0 }, sb[3], sum = 0.0f;
            int j;
            for (k = 0; k < 3; k++)
                sb[k] = m.pos[t][v][k] * rig->scale;
            for (j = 0; j < 4; j++) {
                const int bone = m.bone4[t][v][j], w = m.weight4[t][v][j];
                int s, mx, r;
                if (bone < 0 || bone >= m.nbonenames || w == 0 || (s = xblaChrSkelOf(m.bonename[bone])) < 0)
                    continue;
                mx = rig->mtx[s];
                if (mx < 0 || mx >= XBC_MAXMTX || !rig->haspal[mx])
                    continue;
                for (r = 0; r < 3; r++)
                    p[r] += (float)w * (rig->pal[mx][r * 4] * sb[0] + rig->pal[mx][r * 4 + 1] * sb[1]
                                        + rig->pal[mx][r * 4 + 2] * sb[2] + rig->pal[mx][r * 4 + 3]
                                        + (rig->hasrest[mx] ? rig->rest[mx][r] : 0.0f));
                sum += (float)w;
            }
            if (sum <= 0.0f) {
                unskinned++;
                continue;
            }
            for (k = 0; k < 3; k++) {
                p[k] /= sum;
                lo[k] = p[k] < lo[k] ? p[k] : lo[k];
                hi[k] = p[k] > hi[k] ? p[k] : hi[k];
            }
            n++;
        }
    }
    sysLogPrintf(LOG_NOTE, "xblachr: %s <- char/%s: scale %.4f, %d vertices fitted into the rest pose: x %.0f..%.0f y %.0f..%.0f z %.0f..%.0f (%d with no joint)",
                 filename, dir, (double)rig->scale, n, (double)lo[0], (double)hi[0], (double)lo[1], (double)hi[1],
                 (double)lo[2], (double)hi[2], unskinned);
    xbmeshFree(&m);
    xbcaffFree(&c);
}

/* ------------------------------------------------------------------------- *
 * D944 - HD character bodies drawn skinned (section 5 step 5; Dab gebeanBuild
 * :9701 for bodies + his xblamesh.c skinning). Bean's mesh, fitted onto the
 * rig (D943), is skinned on the CPU each time the body is drawn: a vertex
 * keeps up to three of its bones that name a rig joint, merged where two share
 * a matrix, renormalised (Dab :10410-10470); per matrix m, Q_m = RP[m] x
 * inverse(RP[base]) from the model's own pose (render_pos: still Mtxf floats
 * while the lists are built - D998 corrected 'fixed-point by then'), and a
 * vertex v_base = sum w (pal_m . v) Q_m, in the base joint's own space - which
 * keeps it within s16 - under the base matrix, loaded the way the model's own
 * lists load theirs (segment 3). A body GoldenEye draws with a separate head
 * (hasHead 0, Dab GEBEAN_BODY) leaves Bean's head out (triangles whose
 * dominant joint is the neck) and keeps its N64 neck lists; one with its head
 * built in (GEBEAN_BODY_WITH_HEAD) draws Bean's and its N64 neck lists go.
 * Every other list node of the body draws nothing. Off unless GE_XBCHARS=1
 * (unseen by eye).
 * ------------------------------------------------------------------------- */
extern void guMtxL2F(float mf[4][4], Mtx *m);
extern void *xblaArenaAlloc(size_t n);
extern void *malloc(size_t);
extern void *calloc(size_t, size_t);
extern void free(void *);
extern u8 g_GfxActiveBufferIndex;

#define XBC_MAXBODIES 96
#define XBC_RING (24u << 20)   /* a few frames of skinned bodies, reused round */
#define XBC_BATCH 15           /* vertices a load: five triangles */

struct XbcBody {
    const void *obj;
    int state;                 /* 0 unbuilt, 1 built, -1 none */
    int hashead, basemtx, neckmtx;
    const void *live;   /* D1003: the header last drawn (obj may be the original a copy stands for) */
    struct XbcRig rig;
    int nv;                    /* 3 per triangle */
    float (*sb)[3];            /* Bean position at the rig's scale */
    uint8_t (*vm)[3];          /* matrices */
    float (*vw)[3];            /* weights */
    Vtx *tmpl;                 /* uv + colour; positions written per draw */
    Gfx *list;                 /* G_VTX words point into tmpl (rebased per draw) */
    int ncmd;
    int nmtx;
    int mtxused[XBC_MAXMTX];
    const char *name;
    int logged;
    int fillOn;                /* D1016: the neck's fill is in the list and the N64 neck is blanked */
    int *neckSkinCmds;
    int nNeckSkinCmds;
    int ishead;                /* D945: a separate head, rigid */
    int nu;                    /* D948: unique vertices (skinned once a draw) */
    int32_t *bsrc;             /* each batch vertex's unique vertex */
    float (*skinned)[3];
    Gfx *headlist;
    float diag0;               /* D998 probe: the first draw's skinned box */
    /* D1000, Dab neckback: a head file's lowest neck ring is weighted to the
     * back; each vertex keeps that share and follows the body's back by it */
    Vtx *hvtx;                 /* the head list's vertices (arena) */
    float *hwb;                /* per vertex: the back's share, 0..1 */
    int hnv, hncmd, hback, hmtx;
};

static struct XbcBody s_bodies[XBC_MAXBODIES];
static int s_nbodies;
static uint8_t *s_ring;
static size_t s_ringAt;
static int s_charsOn = -1;

/* The body and grafted head can be visited in either order. Only suppress
 * the overlapping skin in this draw's list once the HD head is drawn. */
static struct {
    const Model *model;
    uintptr_t key;
    const struct XbcBody *body;
    Gfx *list;
    int headHasNeckRing;
} s_neckDraw;

static void xbcHideNeckSkin(void)
{
    if (s_neckDraw.list && s_neckDraw.headHasNeckRing) {
        for (int i = 0; i < s_neckDraw.body->nNeckSkinCmds; i++)
            gDPNoOp(&s_neckDraw.list[s_neckDraw.body->neckSkinCmds[i]]);
    }
}

static int charsWanted(void)
{
    if (s_charsOn < 0)
        s_charsOn = xblaHdCharsWanted();   /* D949: Mod.XblaChars; GE_XBCHARS overrides */
    return s_charsOn;
}

static void *ringAlloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!s_ring && (s_ring = (uint8_t *)xblaArenaAlloc(XBC_RING)) == NULL)
        return NULL;
    if (n > XBC_RING)
        return NULL;
    if (s_ringAt + n > XBC_RING)
        s_ringAt = 0;
    s_ringAt += n;
    return s_ring + s_ringAt - n;
}

/* D1003: model headers GoldenEye loads as copies (the intro's Bond: the body
 * into the hand's header, the head into the gun buffer, bondview2.c) stand
 * for their originals, which the HD build is keyed by. A copy counts only
 * while it still holds what was loaded into it - the hand's header takes
 * every gun afterwards */
#define XBC_MAXCOPIES 8
static struct { const void *copy, *orig; ModelFileHeader snap; } s_copies[XBC_MAXCOPIES];
static int s_copyAt;

void xblaChrNoteCopy(const void *copy, const void *orig)
{
    int i;
    if (!copy || !orig)
        return;
    for (i = 0; i < XBC_MAXCOPIES && s_copies[i].copy != copy; i++) {}
    if (i == XBC_MAXCOPIES)
        i = s_copyAt++ % XBC_MAXCOPIES;
    s_copies[i].copy = copy;
    s_copies[i].orig = orig;
    memcpy(&s_copies[i].snap, copy, sizeof(ModelFileHeader));
    sysLogPrintf(LOG_NOTE, "xblachr: header %p loaded as a copy of %p (D1003)", copy, orig);
}

/* the fields that name the file in a header (numRecords and the rest change
 * at runtime) */
static int xbcSameFile(const ModelFileHeader *a, const ModelFileHeader *b)
{
    return a->RootNode == b->RootNode && a->Skeleton == b->Skeleton && a->Switches == b->Switches
        && a->numSwitches == b->numSwitches && a->numMatrices == b->numMatrices && a->Textures == b->Textures;
}

const void *xblaChrCanon(const void *obj);
static const void *xbcCanon(const void *obj)
{
    int i;
    for (i = 0; obj && i < XBC_MAXCOPIES; i++)
        if (s_copies[i].copy == obj && xbcSameFile((const ModelFileHeader *)obj, &s_copies[i].snap))
            return s_copies[i].orig;
    return obj;
}

static int bodyIndexOf(const void *obj)
{
    int i;
    for (i = 0; i < BODIES_MAX; i++)
        if ((const void *)c_item_entries[i].header == obj)
            return i;
    return -1;
}

/* the matrix a list loads first, before its first G_VTX; -1 none (as D937) */
static int listMtx(const Gfx *o, Gfx *cmd)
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

static const Gfx *resolveList(const void *gv, const void *base)
{
    const uintptr_t v = (uintptr_t)gv;
    return (v >> 24) == 0x05 && v < 0x10000000u && base ? (const Gfx *)((const uint8_t *)base + (v & 0x00FFFFFEu))
                                                         : (const Gfx *)gv;
}

/* D1003, Dab ge-bean.md "Bond's HD head": the release's head/headbrosnan is a
 * static N64-style figure; the HD Brosnan is on every Bond body's neck. The
 * five Brosnan heads are cut off their own outfit's body (the plain one takes
 * the tuxedo's, by elimination: GoldenEye has five Bond bodies with a headspot
 * and five Brosnan heads). NULL for any other head. */
static const char *xbcBondHeadSource(const char *dir)
{
    static const struct { const char *head, *body; } k[] = {
        { "headbrosnanboiler", "boilerbond" }, { "headbrosnansuit", "suitbond" },
        { "headbrosnantimber", "timberbond" }, { "headbrosnansnow", "snowbond" },
        { "headbrosnan", "djbond" },
    };
    size_t i;
    for (i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (!strcmp(dir, k[i].head))
            return k[i].body;
    return NULL;
}

/* 1 for a Bond body some Brosnan head is cut off */
static int xbcIsBondBody(const char *dir)
{
    return !strcmp(dir, "boilerbond") || !strcmp(dir, "suitbond") || !strcmp(dir, "timberbond")
        || !strcmp(dir, "snowbond") || !strcmp(dir, "djbond");
}

/* each triangle's dominant joint over the bones that name one (-1 none), and
 * the face picture: the one most of the neck's triangles use (Dab hoodsplit
 * `headtex` - the parka's hood is on the body's picture and stays the body's) */
static int xbcHeadTex(const struct XbMesh *m, const int *sk, int *dom)
{
    int count[64], t, best = -1;
    memset(count, 0, sizeof(count));
    for (t = 0; t < (int)m->n; t++) {
        float total[XBC_SK_COUNT];
        int v, j, d = -1;
        memset(total, 0, sizeof(total));
        for (v = 0; v < 3; v++)
            for (j = 0; j < 4; j++) {
                const int bn = m->bone4[t][v][j];
                if (bn >= 0 && bn < 32 && sk[bn] >= 0 && m->weight4[t][v][j])
                    total[sk[bn]] += m->weight4[t][v][j];
            }
        for (j = 0; j < XBC_SK_COUNT; j++)
            if (total[j] > 0.0f && (d < 0 || total[j] > total[d]))
                d = j;
        dom[t] = d;
        if (d == XBC_SK_NECK && m->tex[t] >= 0 && m->tex[t] < 64)
            count[m->tex[t]]++;
    }
    for (t = 0; t < 64; t++)
        if (count[t] && (best < 0 || count[t] > count[best]))
            best = t;
    return best;
}

/* a Bean bone that skins: it names a joint whose matrix has a palette entry
 * (drawBody skips the rest without renormalising: spikes) */
static int xbcUsable(const struct XbcRig *rig, const int *sk, int bn, int w)
{
    int mx;
    if (bn < 0 || bn >= 32 || sk[bn] < 0 || !w)
        return 0;
    mx = rig->mtx[sk[bn]];
    return mx >= 0 && mx < XBC_MAXMTX && rig->haspal[mx];
}

/* D1013 (Dab xblamesh.c XBLAMESH_SPAN_FADE): a soft picture (under 1% of its texels opaque: a glow, a
 * tinted lens, a shadow) is blended in the translucent pass, never alpha-tested - a cut-out of it is a
 * solid slab wherever its alpha clears the threshold. Cycle 2's blender and the mode flags switch to
 * AA_ZB_XLU_SURF as the HD prop leaves do (xblaleaf.c renderMode, propModes), so the node's cycle-1 fog
 * blender stays as the game set it. */
#define XBC_RM_XLU 0x0c184dd8u
static void xbcXluMode(Gfx *g, int *ncmd)
{
    static const struct { int shift, len; uint32_t mask; } f[5] = {
        { 3, 13, 0xfff8u }, { 16, 2, 3u << 16 }, { 20, 2, 3u << 20 }, { 24, 2, 3u << 24 }, { 28, 2, 3u << 28 }
    };
    int i;
    gDPPipeSync(&g[(*ncmd)++]);
    for (i = 0; i < 5; i++) {
        g[*ncmd].words.w0 = ((uintptr_t)0xBAu << 24) | ((uintptr_t)f[i].shift << 8) | (uintptr_t)f[i].len;
        g[*ncmd].words.w1 = XBC_RM_XLU & f[i].mask;
        (*ncmd)++;
    }
}

/* ------------------------------------------------------------------------- *
 * D1016 (B1) - the neck under a head GoldenEye grafts on. Dab headfit.c (headfitMeasureBodyAt, headfitSector,
 * headfitNeckTopToward / headfitNeckRadiusToward), gebean.c:9925-10050 and :10387-10410 (the filler: the neck's
 * triangles at the collar, drawn in place of GoldenEye's N64 neck stub, clamped under its top) and :5793
 * beanSmoothNeckWeights. Under such a head nothing filled the collar but the N64 neck stub: low, flat, wider than an HD
 * neck and short of it, so it showed as a tan block at the back and a dark line under the chin (Dab: Boris's head on the
 * suited Bond). GE_XBNOFILL=1 puts the stub back; GE_XBNOSMOOTH=1 leaves the weights as Bean painted them.
 * ------------------------------------------------------------------------- */
#define XBC_NECKFILL_TUCK 0.0f   /* Dab BEAN_NECKFILL_TUCK */
#define XBC_NECK_MAXV 8192

struct XbcNeck {
    float necktop;
    float top[16];      /* the neck's top by direction round its joint: sector k covers atan2(x, z) from -pi + k*2pi/16; -1e9 empty */
    float radius[16];   /* how far out from the joint the neck is there, near that top */
    int ok, nverts;
};

extern double atan2(double, double);
extern double floor(double);

static int neckSector(float dx, float dz)
{
    /* libm's atan2, -pi..pi (Dab: the game's own atan2f() answers 0..tau and folded every direction into one half) */
    const int k = (int)floor((atan2((double)dx, (double)dz) + 3.14159265358979323846) / (2.0 * 3.14159265358979323846) * 16.0);
    return k < 0 ? 0 : k > 15 ? 15 : k;
}

static float neckRadiusToward(const struct XbcNeck *n, float dx, float dz)
{
    const int k = neckSector(dx, dz);
    if (n->radius[k] > 0.0f)
        return n->radius[k];
    {
        const float a = n->radius[(k + 15) % 16], b = n->radius[(k + 1) % 16];
        return a > 0.0f && b > 0.0f ? (a < b ? a : b) : a > b ? a : b > 0.0f ? b : 1e9f;
    }
}

static float neckTopToward(const struct XbcNeck *n, float dx, float dz)
{
    const int k = neckSector(dx, dz);
    /* an empty sector (a low-poly ring has twelve or so vertices) takes its neighbours', the lower of the two */
    if (n->top[k] > -1e8f)
        return n->top[k];
    {
        const float a = n->top[(k + 15) % 16], b = n->top[(k + 1) % 16];
        if (a > -1e8f && b > -1e8f)
            return a < b ? a : b;
        return a > -1e8f ? a : b > -1e8f ? b : n->necktop;
    }
}

/* the matrix a node's lists are drawn under: its nearest group's */
static int nodeJointMtx(const ModelNode *node)
{
    for (node = node ? node->Parent : NULL; node; node = node->Parent) {
        const int t = node->Opcode & 0xff;
        if (t == MODELNODE_OPCODE_GROUP)
            return node->Data->Group.MatrixID0;
        if (t == MODELNODE_OPCODE_HEADER)
            return node->Data->Header.MatrixIndex;
    }
    return 0;
}

/* Dab headfitEachVertex (walkmatrices): a list's vertices are in the space of the matrix loaded when they were, which
 * is not always the node's - a body's neck list holds its lower ring in the back's space and its upper in the neck's,
 * which put "the top of the neck" 400 units up until it was walked that way. vm[i] = that matrix, -1 before any. */
static void listVertexMatrices(const Gfx *list, int *vm, int nv)
{
    int i, cur = -1;
    for (i = 0; i < nv; i++)
        vm[i] = -1;
    for (i = 0; list && i < 4096; i++) {
        const uint32_t op = (uint32_t)(list[i].words.w0 >> 24);
        if (op == 0x01) {   /* G_MTX: the slot */
            cur = (int)(((uint32_t)list[i].words.w1 & 0xffffffu) / 64u);
        } else if (op == 0x04) {   /* G_VTX: n vertices from the node's array */
            const int n = (int)(((uint32_t)list[i].words.w0 >> 20) & 0xf) + 1;
            const int first = (int)(((uint32_t)list[i].words.w1 & 0xffffffu) / 16u);
            int k;
            for (k = 0; k < n; k++)
                if (first + k >= 0 && first + k < nv)
                    vm[first + k] = cur;
        } else if (op == 0xB8)   /* G_ENDDL */
            break;
    }
}

/* Dab headfitMeasureBodyAt: the top of a body's N64 neck by direction round its joint, and how far out the neck is near
 * that top, over the vertices of the lists under the neck's joint, each in the space of the matrix it was loaded under.
 * 0 when the body has no neck list to measure. */
static int measureNeck(const void *obj, const struct XbcRig *rig, struct XbcNeck *out)
{
    const ModelFileHeader *hdr = (const ModelFileHeader *)obj;
    const int neckmtx = rig->mtx[XBC_SK_NECK];
    float *ys = NULL, *xs = NULL, *zs = NULL, origin[3];
    ModelNode *node;
    int walked = 0, n = 0, i, k;

    memset(out, 0, sizeof(*out));
    if (!hdr || neckmtx < 0 || neckmtx >= XBC_MAXMTX || !rig->hasrest[neckmtx])
        return 0;
    memcpy(origin, rig->rest[neckmtx], sizeof(origin));
    ys = (float *)malloc(sizeof(float) * XBC_NECK_MAXV);
    xs = (float *)malloc(sizeof(float) * XBC_NECK_MAXV);
    zs = (float *)malloc(sizeof(float) * XBC_NECK_MAXV);
    if (!ys || !xs || !zs) {
        free(ys);
        free(xs);
        free(zs);
        return 0;
    }
    for (k = 0; k < 16; k++) {
        out->top[k] = -1e9f;
        out->radius[k] = 0.0f;
    }
    for (node = hdr->RootNode; node && walked < 4096; node = nextNode(node), walked++) {
        const union ModelRoData *rd;
        const Vertex *vx;
        const Gfx *list;
        int nv, own, *vm;
        float nrest[3];

        if ((node->Opcode & 0xff) == MODELNODE_OPCODE_DLCOLLISION && GE_ENVFLAG("GE_XBCHRRIG")) {   /* D1016 probe */
            Gfx first;
            sysLogPrintf(LOG_NOTE, "xblachr: neck probe: list node under joint matrix %d (neck %d), its first list loads matrix %d, %d vertices",
                         nodeJointMtx(node), neckmtx,
                         listMtx(resolveList(node->Data->DisplayListCollisions.Primary, node->Data->DisplayListCollisions.BaseAddr), &first),
                         (int)node->Data->DisplayListCollisions.numVertices);
        }
        if ((node->Opcode & 0xff) != MODELNODE_OPCODE_DLCOLLISION || (own = nodeJointMtx(node)) != neckmtx)
            continue;
        rd = node->Data;
        vx = (const Vertex *)resolveList(rd->DisplayListCollisions.Vertices, rd->DisplayListCollisions.BaseAddr);
        list = resolveList(rd->DisplayListCollisions.Primary, rd->DisplayListCollisions.BaseAddr);
        nv = (int)rd->DisplayListCollisions.numVertices;
        if (!vx || !list || nv <= 0)
            continue;
        vm = (int *)malloc(sizeof(int) * (size_t)nv);
        if (!vm)
            continue;
        listVertexMatrices(list, vm, nv);
        restOffset(node, nrest);
        for (i = 0; i < nv && n < XBC_NECK_MAXV; i++) {
            const int mx = vm[i] >= 0 ? vm[i] : own;
            const float *r = mx >= 0 && mx < XBC_MAXMTX && rig->hasrest[mx] ? rig->rest[mx] : nrest;
            const float dx = (float)vx[i].coord.x + r[0] - origin[0];
            const float y = (float)vx[i].coord.y + r[1] - origin[1];
            const float dz = (float)vx[i].coord.z + r[2] - origin[2];
            const int sec = neckSector(dx, dz);
            xs[n] = dx;
            ys[n] = y;
            zs[n] = dz;
            if (y > out->top[sec])
                out->top[sec] = y;
            n++;
        }
        free(vm);
    }
    /* each direction's radius: the widest of its vertices within 20 of its top */
    for (i = 0; i < n; i++) {
        const int sec = neckSector(xs[i], zs[i]);
        const float r = sqrtf(xs[i] * xs[i] + zs[i] * zs[i]);
        if (ys[i] >= out->top[sec] - 20.0f && r > out->radius[sec])
            out->radius[sec] = r;
    }
    out->necktop = -1e9f;
    for (i = 0; i < n; i++)
        out->necktop = ys[i] > out->necktop ? ys[i] : out->necktop;
    out->nverts = n;
    out->ok = n > 0;
    free(ys);
    free(xs);
    free(zs);
    return out->ok;
}

/* Dab beanSmoothNeckWeights (gebean.c:5793): a vertex whose share between the neck and the back is far from its
 * neighbours' takes theirs. Natalya's mouth has one two thirds on her back among neighbours on it by a thirtieth: Bean's
 * own bind hid it, but the game turns the head against the torso, and that vertex went with the torso and drew a spike
 * through her upper lip. keep[v] vertices (the parka hood's rim and lining, painted with the share jumping on purpose)
 * are left. Returns how many vertices took their neighbours' share. */
static int smoothNeckWeights(struct XbcBody *e, const int32_t (*tu)[3], int nt, const uint8_t *keep, int neck, int back)
{
    float *share, *sum;
    int *count, v, t, i, k, changed = 0;

    if (neck < 0 || back < 0 || neck == back || e->nu <= 0)
        return 0;
    share = (float *)malloc(sizeof(float) * (size_t)e->nu);
    sum = (float *)calloc((size_t)e->nu, sizeof(float));
    count = (int *)calloc((size_t)e->nu, sizeof(int));
    if (!share || !sum || !count) {
        free(share);
        free(sum);
        free(count);
        return 0;
    }
    for (v = 0; v < e->nu; v++) {
        float nn = 0.0f, bb = 0.0f, other = 0.0f;
        for (k = 0; k < 3; k++) {
            const float w = e->vw[v][k];
            if (w <= 0.0f)
                continue;
            if (e->vm[v][k] == neck)
                nn += w;
            else if (e->vm[v][k] == back)
                bb += w;
            else
                other += w;
        }
        share[v] = nn > 0.0f && other <= 0.0f ? bb / (nn + bb) : -1.0f;
    }
    for (t = 0; t < nt; t++)
        for (i = 0; i < 3; i++) {
            const int a = tu[t][i], c = tu[t][(i + 1) % 3];
            if (a == c || share[a] < 0.0f || share[c] < 0.0f)
                continue;
            sum[a] += share[c];
            count[a]++;
            sum[c] += share[a];
            count[c]++;
        }
    for (v = 0; v < e->nu; v++) {
        float mean, d;
        if (share[v] < 0.0f || count[v] < 4 || (keep && keep[v]))
            continue;
        mean = sum[v] / (float)count[v];
        d = share[v] - mean;
        if ((d < 0.0f ? -d : d) <= 0.3f)
            continue;
        for (k = 0; k < 3; k++) {
            e->vm[v][k] = (uint8_t)(k == 1 ? back : neck);
            e->vw[v][k] = k == 0 ? 1.0f - mean : k == 1 ? mean : 0.0f;
        }
        changed++;
    }
    free(share);
    free(sum);
    free(count);
    return changed;
}

static int buildBody(struct XbcBody *e, const char *filename, Gfx mtxcmd)
{
    const char *files = xblaDumpFiles();
    char dir[64], path[512];
    struct XbCaff c;
    struct XbMesh m;
    float bind[XBC_SK_COUNT][3];
    int havebind[XBC_SK_COUNT], b, k, ntri = 0, keep, *tsk = NULL, sk[64];
    int bondhead = -1, overlapTex = -1, nseam = 0, npinned = 0, pass, xluOn = 0;
    int dropPic = 0, dropNeck = 0, dropBone = 0, dropNoDom = 0, nPh = 0, nBlend = 0;   /* D1013 audit */
    float (*seam)[3] = NULL;
    uint32_t t;
    size_t len;
    double uvs;
    float maxuv = 0.0f;
    void *stand[64];
    int pcls[64];
    struct XbTex texs[64];
    int ntex = 0, alphaOn = 0;
    struct XbcNeck neck;   /* D1016 */
    enum { NECK_FILL = 1, NECK_SKIN = 2 };
    int fillOn = 0, nfill = 0, nClash = 0, nclamped = 0, nsmooth = 0, npins = 0;
    uint8_t *tfill = NULL, *vkeep = NULL;
    int *pins = NULL;

    memset(&neck, 0, sizeof(neck));
    if (!files || !filename || filename[0] != 'C' || (len = strlen(filename)) < 3 || len - 2 >= sizeof(dir))
        return 0;
    for (k = 0; k < (int)len - 2; k++)
        dir[k] = (char)((filename[1 + k] >= 'A' && filename[1 + k] <= 'Z') ? filename[1 + k] + 32 : filename[1 + k]);
    dir[len - 2] = 0;
    /* Dab leaves out Bean's broken bodies (blueman, bluewoman, greyman: the release's own) */
    if (!strcmp(dir, "blueman") || !strcmp(dir, "bluewoman") || !strcmp(dir, "greyman"))
        return 0;
    snprintf(path, sizeof(path), "%s/new/char/%s/default.bin", files, dir);
    memset(&c, 0, sizeof(c));
    memset(&m, 0, sizeof(m));
    if (!xbcaffOpen(&c, path))
        return 0;
    if (!xbmeshBuild(&m, &c, 1.0, XBMESH_MODEL) || m.n == 0 || !xblaChrRig(e->live ? e->live : e->obj, &e->rig))
        goto fail;
    memset(havebind, 0, sizeof(havebind));
    for (b = 0; b < m.nbones && b < 32; b++)
        sk[b] = b < m.nbonenames ? xblaChrSkelOf(m.bonename[b]) : -1;
    for (b = 0; b < m.nbones && b < 32; b++)
        if (sk[b] >= 0) {
            memcpy(bind[sk[b]], m.bind[b], sizeof(bind[0]));
            havebind[sk[b]] = 1;
        }
    if (!xblaChrFit(&e->rig, (const float (*)[3])bind, havebind))
        goto fail;
    e->basemtx = e->rig.mtx[XBC_SK_BASE];
    e->neckmtx = e->rig.mtx[XBC_SK_NECK];
    /* Dab: the UV scale is not in the file - 1/16384 when the largest UV is at
     * most ~16404, else 1/32768 (ge-bean.md "Two traps") */
    for (t = 0; t < m.n; t++)
        for (k = 0; k < 3; k++) {
            const float a0 = m.uv[t][k][0] < 0 ? -m.uv[t][k][0] : m.uv[t][k][0];
            const float a1 = m.uv[t][k][1] < 0 ? -m.uv[t][k][1] : m.uv[t][k][1];
            maxuv = a0 > maxuv ? a0 : maxuv;
            maxuv = a1 > maxuv ? a1 : maxuv;
        }
    uvs = maxuv <= 16500.0f ? 16384.0 : 32768.0;
    /* pictures as the props bind them (top row first, v as is) */
    {
        struct XbTex tx;
        uint32_t cur = 0;
        while (ntex < 64 && xbtexNext(&c, &cur, &tx)) {
            struct XblaPic pic;
            texs[ntex] = tx;
            stand[ntex] = xblaPicFromTex(&tx, 0, 0, &pic) ? pic.stand : NULL;
            pcls[ntex] = stand[ntex] ? pic.cls : XBLAPIC_OPAQUE;
            ntex++;
        }
    }
    /* each triangle's dominant joint (Dab :10096-10140) and the ones kept */
    tsk = (int *)malloc(sizeof(int) * (m.n + 1));
    if (!tsk)
        goto fail;
    /* These bodies' own neck skin overlaps a grafted HD head. Use the
     * face picture to distinguish it from the clothing at the collar. */
    if (!strcmp(dir, "oliveguard") || !strcmp(dir, "techman"))
        overlapTex = xbcHeadTex(&m, sk, tsk);
    /* D1003, Dab hoodsplit + the neck seam: a Bond body's Brosnan head is cut
     * off this file (its neck triangles on the face picture), so the neck's
     * triangles on any other picture - the parka's hood - stay the body's, and
     * a body vertex standing exactly where one of the face's does is pinned
     * wholly to the neck, which the face is rigid on */
    if (!e->hashead && xbcIsBondBody(dir) && (bondhead = xbcHeadTex(&m, sk, tsk)) >= 0
        && (seam = (float (*)[3])malloc(sizeof(*seam) * ((size_t)m.n * 3 + 1))) != NULL)
        for (t = 0; t < m.n; t++)
            if (tsk[t] == XBC_SK_NECK && m.tex[t] == bondhead) {
                int v;
                for (v = 0; v < 3; v++)
                    memcpy(seam[nseam++], m.pos[t][v], sizeof(seam[0]));
            }
    /* D1016: a body that names no head of its own (GoldenEye grafts one on) takes Bean's neck at the collar in place of
     * the N64 stub, clamped under the stub's top; Bond's Brosnan heads are cut off the body (D1003) and keep that way */
    if (!e->hashead && bondhead < 0 && !GE_ENVFLAG("GE_XBNOFILL"))
        fillOn = measureNeck(e->live ? e->live : e->obj, &e->rig, &neck);
    e->fillOn = fillOn;
    tfill = (uint8_t *)calloc(m.n + 1, 1);
    for (t = 0; t < m.n; t++) {
        float total[XBC_SK_COUNT];
        int v, j, dom = -1, collar = 0;
        memset(total, 0, sizeof(total));
        for (v = 0; v < 3; v++)
            for (j = 0; j < 4; j++) {
                const int bn = m.bone4[t][v][j];
                if (bn >= 0 && bn < 32 && sk[bn] >= 0 && m.weight4[t][v][j])
                    total[sk[bn]] += m.weight4[t][v][j];
            }
        for (j = 0; j < XBC_SK_COUNT; j++)
            if (total[j] > 0.0f && (dom < 0 || total[j] > total[dom]))
                dom = j;
        /* Dab :10270-10290: a neck triangle with a corner the back still moves is the neck where it meets the collar */
        for (v = 0; fillOn && dom == XBC_SK_NECK && v < 3 && !collar; v++)
            for (j = 0; j < 4; j++) {
                const int bn = m.bone4[t][v][j];
                if (bn >= 0 && bn < 32 && sk[bn] == XBC_SK_BACK && m.weight4[t][v][j] > 0) {
                    collar = 1;
                    break;
                }
            }
        keep = dom >= 0 && m.tex[t] >= 0 && m.tex[t] < ntex && stand[m.tex[t]]
               && (e->hashead || dom != XBC_SK_NECK || (bondhead >= 0 && m.tex[t] != bondhead) || collar);
        if (dom < 0)
            dropNoDom++;
        else if (!(m.tex[t] >= 0 && m.tex[t] < ntex && stand[m.tex[t]]))
            dropPic++;
        else if (!keep)
            dropNeck++;
        /* Dab :10112-10125/:10437: a vertex with no bone onto a matrix that has a
         * palette entry drops its triangle (it would skin to the base joint's origin) */
        for (v = 0; v < 3 && keep; v++) {
            int any = 0;
            for (j = 0; j < 4; j++)
                any |= xbcUsable(&e->rig, sk, m.bone4[t][v][j], m.weight4[t][v][j]);
            if (keep && !any)
                dropBone++;
            keep = any;
        }
        tsk[t] = keep ? dom : -1;
        if (keep && tfill) {
            if (collar) {
                tfill[t] |= NECK_FILL;
                nfill++;
            }
            if (overlapTex == m.tex[t] && total[XBC_SK_NECK] > 0.0f) {
                tfill[t] |= NECK_SKIN;
                nClash++;
            }
        }
        ntri += keep;
    }
    /* D948: each vertex of a Bean draw once (its draw + index, D935), skinned
     * once a draw; triangles packed greedily into loads of up to 16 of them */
    {
        const uint32_t hcap = 1u << 15;
        uint32_t *hkey = (uint32_t *)malloc(sizeof(uint32_t) * hcap * 2);
        int32_t *hval = (int32_t *)malloc(sizeof(int32_t) * hcap);
        float (*uvU)[2] = (float (*)[2])malloc(sizeof(*uvU) * ((size_t)ntri * 3 + 1));
        int32_t (*tu)[3] = (int32_t (*)[3])malloc(sizeof(*tu) * ((size_t)ntri + 1));
        struct { int pic, neckSkin; } *tmat = malloc(sizeof(*tmat) * ((size_t)ntri + 1));
        int nt = 0;
        e->sb = (float (*)[3])malloc(sizeof(*e->sb) * ((size_t)ntri * 3 + 1));
        e->vm = (uint8_t (*)[3])malloc(sizeof(*e->vm) * ((size_t)ntri * 3 + 1));
        e->vw = (float (*)[3])malloc(sizeof(*e->vw) * ((size_t)ntri * 3 + 1));
        e->bsrc = (int32_t *)malloc(sizeof(int32_t) * ((size_t)ntri * 3 + 1));
        vkeep = (uint8_t *)calloc((size_t)ntri * 3 + 1, 1);
        pins = (int *)malloc(sizeof(int) * ((size_t)ntri * 3 + 1));
        if (!hkey || !hval || !uvU || !tu || !tmat || !e->sb || !e->vm || !e->vw || !e->bsrc || !vkeep || !pins) {
            free(hkey); free(hval); free(uvU); free(tu); free(tmat);
            goto fail;
        }
        memset(hval, 0xff, sizeof(int32_t) * hcap);
        e->nu = 0;
        if ((uint32_t)ntri * 3 >= hcap / 2) {
            free(hkey); free(hval); free(uvU); free(tu); free(tmat);
            goto fail;
        }
        for (t = 0; t < m.n; t++) {
            int v;
            if (tsk[t] < 0)
                continue;
            for (v = 0; v < 3; v++) {
                /* a vertex once per DRAW, not per buffer: draws with different palettes share
                 * a buffer (Dab ge-bean.md "Two traps") */
                const uint32_t kb = m.draw[t], ki = m.vi[t][v];
                uint32_t h = ((kb * 2654435761u) ^ (ki * 40503u)) & (hcap - 1);
                while (hval[h] >= 0 && !(hkey[h * 2] == kb && hkey[h * 2 + 1] == ki))
                    h = (h + 1) & (hcap - 1);
                if (hval[h] < 0) {
                    const int n = e->nu++;
                    float mw[4], sum = 0.0f;
                    int mm[4], nm = 0, j, q;
                    hkey[h * 2] = kb;
                    hkey[h * 2 + 1] = ki;
                    hval[h] = n;
                    int clamped = 0;
                    for (k = 0; k < 3; k++)
                        e->sb[n][k] = m.pos[t][v][k] * e->rig.scale;
                    /* Dab :10387-10410: only the front half - under the jaw is where a taller neck shows; behind, the
                     * head's hair covers it, and bringing the nape down folded its triangles into a flap that stood out
                     * over the collar when the head looked down ("hump back"). A vertex above the N64 neck's top (read by
                     * direction, a little under it so the edge tucks under a jaw resting on it) is brought down to it
                     * rather than its triangle dropped, which opened a hole in the throat, and drawn in to the N64
                     * neck's width there, or a neck wider than the head's flares round its jaw. */
                    if (tfill && (tfill[t] & NECK_FILL) && neck.ok && havebind[XBC_SK_NECK]) {
                        const float bx = bind[XBC_SK_NECK][0] * e->rig.scale, by = bind[XBC_SK_NECK][1] * e->rig.scale,
                                    bz = bind[XBC_SK_NECK][2] * e->rig.scale;
                        if (e->sb[n][2] - bz > 0.0f) {
                            const float top = neckTopToward(&neck, e->sb[n][0] - bx, e->sb[n][2] - bz) - XBC_NECKFILL_TUCK;
                            if (e->sb[n][1] - by > top) {
                                const float dx = e->sb[n][0] - bx, dz = e->sb[n][2] - bz;
                                const float dist = sqrtf(dx * dx + dz * dz), radius = neckRadiusToward(&neck, dx, dz);
                                clamped = 1;
                                e->sb[n][1] = by + top;
                                if (dist > radius && dist > 0.0f) {
                                    e->sb[n][0] = bx + dx * radius / dist;
                                    e->sb[n][2] = bz + dz * radius / dist;
                                }
                            }
                        }
                    }
                    uvU[n][0] = (float)(m.uv[t][v][0] / uvs);
                    uvU[n][1] = (float)(m.uv[t][v][1] / uvs);
                    /* Dab :10410-10470: bones naming a joint, merged by matrix,
                     * the three heaviest, renormalised */
                    for (j = 0; j < 4; j++) {
                        const int bn = m.bone4[t][v][j], w = m.weight4[t][v][j];
                        int mx, at = -1;
                        if (!xbcUsable(&e->rig, sk, bn, w))
                            continue;
                        mx = e->rig.mtx[sk[bn]];
                        for (q = 0; q < nm; q++)
                            if (mm[q] == mx)
                                at = q;
                        if (at >= 0)
                            mw[at] += (float)w;
                        else {
                            mm[nm] = mx;
                            mw[nm++] = (float)w;
                        }
                    }
                    for (j = 0; j < nseam; j++)
                        if (seam[j][0] == m.pos[t][v][0] && seam[j][1] == m.pos[t][v][1] && seam[j][2] == m.pos[t][v][2]) {
                            mm[0] = e->rig.mtx[XBC_SK_NECK];
                            mw[0] = 1.0f;
                            nm = 1;
                            npinned++;
                            pins[npins++] = n;   /* D1016: re-pinned after the weights are smoothed (Dab) */
                            break;
                        }
                    if (clamped) {   /* a filler vertex brought down to the N64 neck's top stands where the head's underside does: it turns with the head */
                        mm[0] = e->rig.mtx[XBC_SK_NECK];
                        mw[0] = 1.0f;
                        nm = 1;
                        nclamped++;
                        pins[npins++] = n;
                    }
                    for (j = 0; j < nm; j++)
                        for (q = j + 1; q < nm; q++)
                            if (mw[q] > mw[j]) {
                                const float tw = mw[j];
                                const int tm = mm[j];
                                mw[j] = mw[q]; mm[j] = mm[q];
                                mw[q] = tw; mm[q] = tm;
                            }
                    if (nm > 3)
                        nm = 3;
                    for (j = 0; j < nm; j++)
                        sum += mw[j];
                    for (j = 0; j < 3; j++) {
                        e->vm[n][j] = (uint8_t)(j < nm ? mm[j] : (nm ? mm[0] : e->basemtx));
                        e->vw[n][j] = j < nm && sum > 0.0f ? mw[j] / sum : (j == 0 && nm == 0 ? 1.0f : 0.0f);
                        if (j < nm && mm[j] >= 0 && mm[j] < XBC_MAXMTX)
                            e->mtxused[mm[j]] = 1;
                    }
                }
                tu[nt][v] = hval[h];
                /* the parka hood's rim and lining (a neck triangle off the face's picture, D1003) keep Bean's weights */
                if (bondhead >= 0 && tsk[t] == XBC_SK_NECK && m.tex[t] != bondhead)
                    vkeep[hval[h]] = 1;
            }
            tmat[nt].pic = m.tex[t];
            tmat[nt++].neckSkin = tfill && (tfill[t] & NECK_SKIN);
        }
        /* D1016, Dab :10629: the neck/back share, smoothed; then the seam's and the filler's pins again */
        if (!GE_ENVFLAG("GE_XBNOSMOOTH") && e->rig.have[XBC_SK_NECK] && e->rig.have[XBC_SK_BACK]) {
            const int nk = e->rig.mtx[XBC_SK_NECK], bk = e->rig.mtx[XBC_SK_BACK];
            int pi;
            nsmooth = smoothNeckWeights(e, (const int32_t (*)[3])tu, nt, vkeep, nk, bk);
            for (pi = 0; pi < npins; pi++) {
                e->vm[pins[pi]][0] = e->vm[pins[pi]][1] = e->vm[pins[pi]][2] = (uint8_t)nk;
                e->vw[pins[pi]][0] = 1.0f;
                e->vw[pins[pi]][1] = e->vw[pins[pi]][2] = 0.0f;
            }
            if (nk >= 0 && nk < XBC_MAXMTX)
                e->mtxused[nk] = 1;
            if (bk >= 0 && bk < XBC_MAXMTX && nsmooth)
                e->mtxused[bk] = 1;
        }
        {
            int nb = 0, pic, ncmd = 0, cap = 32 + ntri * 2 + ntex * 12, i2;
            Gfx *g = (Gfx *)malloc(sizeof(Gfx) * (size_t)cap);
            if (!g) {
                free(hkey); free(hval); free(uvU); free(tu); free(tmat);
                goto fail;
            }
            if (nClash)
                e->neckSkinCmds = malloc(sizeof(*e->neckSkinCmds) * (size_t)nClash);
            g[ncmd++] = mtxcmd;
            /* the base matrix: the node's own G_MTX with the base's slot */
            g[0].words.w1 = (g[0].words.w1 & ~(uintptr_t)0xffffff) | (uintptr_t)(e->basemtx * 64);
            if (!xbcUnitMtx()) {
                free(hkey); free(hval); free(uvU); free(tu); free(tmat);
                free(g);
                goto fail;
            }
            gSPMatrix(&g[ncmd++], xbcUnitMtx(), G_MTX_MODELVIEW | G_MTX_MUL | G_MTX_PUSH | G_MTX_FLOATS);   /* D1013 */
            gDPSetTextureLOD(&g[ncmd++], G_TL_TILE);
            gSPTexture(&g[ncmd++], 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);
            xbcAtlasMode(&g[ncmd++], 1);
            for (pass = 0; pass < 2; pass++)
            for (pic = 0; pic < ntex; pic++) {
                int any = 0, i;
                if ((pcls[pic] == XBLAPIC_BLEND) != pass)   /* D1013: the soft pictures last, blended */
                    continue;
                for (i = 0; i < nt && !any; i++)
                    any = tmat[i].pic == pic;
                if (!any)
                    continue;
                if (pass && !xluOn) {
                    xluOn = 1;
                    if (alphaOn) {
                        gDPSetAlphaCompare(&g[ncmd++], G_AC_NONE);
                        alphaOn = 0;
                    }
                    xbcXluMode(g, &ncmd);
                }
                gDPPipeSync(&g[ncmd++]);
                /* D947: a cut-out (or translucent) picture alpha-tested, the node's
                 * render mode being opaque (hair cards). No G_SETBLENDCOLOR: the
                 * software RSP has no such case (D146 ended the list there, D997)
                 * and its threshold does not read the blend alpha */
                if ((pcls[pic] == XBLAPIC_CUTOUT) != alphaOn) {
                    alphaOn = pcls[pic] == XBLAPIC_CUTOUT;
                    gDPSetAlphaCompare(&g[ncmd++], alphaOn ? G_AC_THRESHOLD : G_AC_NONE);
                }
                {
                    /* gDPLoadTextureBlock is a statement macro writing several commands */
                    Gfx tmp[8], *tg = tmp, *qq;
                    gDPLoadTextureBlock(tg++, stand[pic], G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                                        G_TX_WRAP, G_TX_WRAP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
                    for (qq = tmp; qq < tg; qq++)
                        g[ncmd++] = *qq;
                }
                /* greedy loads: a batch's own vertices (up to 16), then its triangles */
                i = 0;
                while (i < nt) {
                    int slot[16], nslot = 0, start = nb, ntt = 0, v;
                    struct { int v[3], neckSkin; } ttri[64];
                    for (; i < nt; i++) {
                        int need = 0, at[3];
                        if (tmat[i].pic != pic)
                            continue;
                        for (v = 0; v < 3; v++) {
                            int s2;
                            at[v] = -1;
                            for (s2 = 0; s2 < nslot; s2++)
                                if (slot[s2] == tu[i][v])
                                    at[v] = s2;
                            if (at[v] < 0) {
                                int dup = 0, w2;
                                for (w2 = 0; w2 < v; w2++)
                                    dup |= tu[i][w2] == tu[i][v] && at[w2] < 0;
                                need += !dup;
                            }
                        }
                        if (nslot + need > 16 || ntt == 64)
                            break;
                        for (v = 0; v < 3; v++) {
                            int s2;
                            for (s2 = 0, at[v] = -1; s2 < nslot; s2++)
                                if (slot[s2] == tu[i][v])
                                    at[v] = s2;
                            if (at[v] < 0) {
                                slot[nslot] = tu[i][v];
                                e->bsrc[nb++] = tu[i][v];
                                at[v] = nslot++;
                            }
                        }
                        for (v = 0; v < 3; v++)
                            ttri[ntt].v[v] = at[v];
                        ttri[ntt].neckSkin = tmat[i].neckSkin;
                        ntt++;
                    }
                    if (!ntt)
                        break;
                    /* w1 is the batch's first vertex here; rebased onto the draw's buffer */
                    gSPVertex(&g[ncmd], (uintptr_t)start, nslot, 0);
                    g[ncmd].words.w1 = (uintptr_t)start;
                    ncmd++;
                    for (i2 = 0; i2 < ntt; i2++) {
                        if (ttri[i2].neckSkin && e->neckSkinCmds)
                            e->neckSkinCmds[e->nNeckSkinCmds++] = ncmd;
                        gSP1Triangle(&g[ncmd++], ttri[i2].v[0], ttri[i2].v[1], ttri[i2].v[2], 0);
                    }
                }
            }
            if (alphaOn)
                gDPSetAlphaCompare(&g[ncmd++], G_AC_NONE);
            xbcAtlasMode(&g[ncmd++], 0);
            gSPPopMatrix(&g[ncmd++], G_MTX_MODELVIEW);   /* D1013 */
            gSPEndDisplayList(&g[ncmd++]);
            e->list = g;
            e->ncmd = ncmd;
            e->nv = nb;
            e->tmpl = (Vtx *)calloc((size_t)nb + 1, sizeof(Vtx));
            e->skinned = (float (*)[3])malloc(sizeof(*e->skinned) * ((size_t)e->nu + 1));
            if (!e->tmpl || !e->skinned) {
                free(hkey); free(hval); free(uvU); free(tu); free(tmat);
                goto fail;
            }
            for (i2 = 0; i2 < nb; i2++) {
                Vtx *o = &e->tmpl[i2];
                o->v.tc[0] = xbcAtlasCoord(uvU[e->bsrc[i2]][0]);
                o->v.tc[1] = xbcAtlasCoord(uvU[e->bsrc[i2]][1]);
                o->v.cn[0] = o->v.cn[1] = o->v.cn[2] = o->v.cn[3] = 0xff;   /* white: the pictures carry the colour */
            }
        }
        free(hkey); free(hval); free(uvU); free(tu); free(tmat);
    }
    {
        int pi;
        for (pi = 0; pi < ntex; pi++) {
            int sub;
            uint32_t paint;
            nBlend += stand[pi] && pcls[pi] == XBLAPIC_BLEND;
            nPh += xblaPicPlaceholder(m.draws, m.ndraws, texs, ntex, pi, &sub, &paint);
        }
    }
    sysLogPrintf(LOG_NOTE, "xblachr: AUDIT %s <- char/%s: %u source tris, kept %d; dropped: %d no-bone-dominant, %d no picture (of %d pictures), %d neck (no head), %d unusable bones; %d soft pictures drawn blended (D1013), %d placeholder pictures",
                 filename, dir, (unsigned)m.n, ntri, dropNoDom, dropPic, ntex, dropNeck, dropBone, nBlend, nPh);
    sysLogPrintf(LOG_NOTE, "xblachr: %s <- char/%s: %d triangles skinned (%s), scale %.4f, uv 1/%.0f, %d unique vertices in %d loaded, %d list commands (D944, D948)",
                 filename, dir, ntri, e->hashead ? "Bean's head drawn" : "Bean's head left out, N64 neck kept",
                 (double)e->rig.scale, uvs, e->nu, e->nv, e->ncmd);
    if (!e->hashead || nsmooth)
        sysLogPrintf(LOG_NOTE, "xblachr: %s: neck (D1016): %s; %d collar triangles kept as the fill, %d fill vertices clamped under the N64 neck top (%.0f, %d vertices measured), %d neck/back weights smoothed",
                     filename, fillOn ? "N64 stub blanked, Bean's fill drawn" : "N64 stub kept", nfill, nclamped,
                     (double)(neck.ok ? neck.necktop : 0.0f), neck.nverts, nsmooth);
    if (bondhead >= 0)
        sysLogPrintf(LOG_NOTE, "xblachr: %s: Bond body, face picture %d cut off for the Brosnan head, %d seam vertices pinned to the neck (D1003)",
                     filename, bondhead, npinned);
    free(seam);
    free(tsk);
    free(tfill);
    free(vkeep);
    free(pins);
    xbmeshFree(&m);
    xbcaffFree(&c);
    return 1;
fail:
    free(e->neckSkinCmds);
    e->neckSkinCmds = NULL;
    free(seam);
    free(tsk);
    free(tfill);
    free(vkeep);
    free(pins);
    xbmeshFree(&m);
    xbcaffFree(&c);
    return 0;
}

static int inv4(const float a[4][4], float o[4][4])
{
    float inv[16], det;
    const float *m = &a[0][0];
    int i;
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det > -1e-20f && det < 1e-20f)
        return 0;
    for (i = 0; i < 16; i++)
        (&o[0][0])[i] = inv[i] / det;
    return 1;
}

/* D998: the matrices GoldenEye computed this frame. modelUpdateMatrices walks
 * the live Child links, which an out-of-range LOD (or a switch) has cut, so a
 * matrix under a cut branch is whatever the frame's fresh render_pos memory
 * held. Same walk, marking each node's matrix slot. */
static void reachedMtx(const Model *model, uint8_t *reached, int nm)
{
    ModelNode *node;
    int walked = 0, mtx;
    memset(reached, 0, (size_t)nm);
    for (node = model->obj->RootNode; node && walked < 4096; node = nextNode(node), walked++) {
        const int type = node->Opcode & 0xff;
        if (type == MODELNODE_OPCODE_HEADER)
            mtx = node->Data->Header.MatrixIndex;
        else if (type == MODELNODE_OPCODE_GROUP)
            mtx = node->Data->Group.MatrixID0;
        else if (type == MODELNODE_OPCODE_GROUPSIMPLE)
            mtx = node->Data->GroupSimple.Group1;
        else
            continue;
        if (mtx >= 0 && mtx < nm)
            reached[mtx] = 1;
    }
}

/* D998: a model matrix as floats. GoldenEye converts render_pos to the
 * fixed-point Mtx in place only after both of the chr's passes (chr.c, the
 * withalpha pass: bondviewTransformManyPosToViewMatrix) - the RSP reads them
 * later - so while the lists are being built (when the body is skinned) they
 * are still Mtxf floats. A float pose matrix's m[3][3] is 1.0f (0x3f800000);
 * the fixed layout keeps fractions there, never that pattern. */
static void poseMtx(const Model *model, int i, float out[4][4])
{
    const RenderPosView *rp = &model->render_pos[i];
    if (rp->pos.m[3][3] == 1.0f)
        memcpy(out, rp->pos.m, sizeof(float) * 16);
    else
        guMtxL2F(out, (Mtx *)rp);
}

/* the body's list for this draw: its vertices skinned to the instance's pose */
static Gfx *drawBody(struct XbcBody *e, const Model *model)
{
    static float q[XBC_MAXMTX][4][4];
    float rb[4][4], ib[4][4], rm[4][4];
    const int nm = model->obj->numMatrices < XBC_MAXMTX ? model->obj->numMatrices : XBC_MAXMTX;
    Vtx *vtx;
    Gfx *list;
    int i, j, k, r;
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };

    if (!model->render_pos || e->basemtx < 0 || e->basemtx >= nm)
        return NULL;
    poseMtx(model, e->basemtx, rb);
    if (!inv4((const float (*)[4])rb, ib))
        return NULL;
    for (i = 0; i < nm; i++) {
        if (!e->mtxused[i] || !e->rig.haspal[i])
            continue;
        poseMtx(model, i, rm);
        for (r = 0; r < 4; r++)
            for (j = 0; j < 4; j++)
                q[i][r][j] = rm[r][0] * ib[0][j] + rm[r][1] * ib[1][j] + rm[r][2] * ib[2][j] + rm[r][3] * ib[3][j];
    }
    vtx = (Vtx *)ringAlloc(sizeof(Vtx) * (size_t)e->nv);
    list = (Gfx *)ringAlloc(sizeof(Gfx) * (size_t)e->ncmd);
    if (!vtx || !list)
        return NULL;
    memcpy(vtx, e->tmpl, sizeof(Vtx) * (size_t)e->nv);
    for (i = 0; i < e->nu; i++) {
        float out[3] = { 0, 0, 0 };
        for (j = 0; j < 3; j++) {
            const int mx = e->vm[i][j];
            const float w = e->vw[i][j];
            const float *pal;
            float loc[3];
            if (w <= 0.0f || mx >= nm || !e->rig.haspal[mx])
                continue;
            pal = e->rig.pal[mx];
            for (r = 0; r < 3; r++)
                loc[r] = pal[r * 4] * e->sb[i][0] + pal[r * 4 + 1] * e->sb[i][1] + pal[r * 4 + 2] * e->sb[i][2] + pal[r * 4 + 3];
            for (k = 0; k < 3; k++)
                out[k] += w * (loc[0] * q[mx][0][k] + loc[1] * q[mx][1][k] + loc[2] * q[mx][2][k] + q[mx][3][k]);
        }
        for (k = 0; k < 3; k++) {
            e->skinned[i][k] = out[k];
            lo[k] = out[k] < lo[k] ? out[k] : lo[k];
            hi[k] = out[k] > hi[k] ? out[k] : hi[k];
        }
    }
    /* D948: each batch vertex from its unique vertex */
    for (i = 0; i < e->nv; i++)
        for (k = 0; k < 3; k++) {
            const float o2 = e->skinned[e->bsrc[i]][k];
            vtx[i].v.ob[k] = xbcFine(o2);   /* D1013: finer units, rounded */
        }
    if (!e->logged && GE_ENVFLAG("GE_XBCHRRIG")) {
        e->logged = 1;
        sysLogPrintf(LOG_NOTE, "xblachr: %s: first skinned draw, in the base joint's space: x %.0f..%.0f y %.0f..%.0f z %.0f..%.0f (D944)",
                     e->name, (double)lo[0], (double)hi[0], (double)lo[1], (double)hi[1], (double)lo[2], (double)hi[2]);
    }
    /* D998 probe: a draw whose skinned box outgrows the first one names the
     * farthest vertex's matrices (explosion hunt) */
    if (GE_ENVFLAG("GE_XBCHRRIG")) {
        static int nbad;
        const float dg = sqrtf((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2]));
        if (e->diag0 <= 0.0f)
            e->diag0 = dg;
        else if (dg > e->diag0 * 1.6f && nbad < 40) {
            float c[3], best = -1.0f;
            int bi = 0;
            for (k = 0; k < 3; k++)
                c[k] = (lo[k] + hi[k]) * 0.5f;
            for (i = 0; i < e->nu; i++) {
                const float dx = e->skinned[i][0] - c[0], dy = e->skinned[i][1] - c[1], dz = e->skinned[i][2] - c[2];
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 > best) { best = d2; bi = i; }
            }
            uint8_t rch[XBC_MAXMTX];
            char miss[160];
            int mlen = 0, mi;
            reachedMtx(model, rch, nm);
            miss[0] = 0;
            for (mi = 0; mi < nm && mlen < (int)sizeof(miss) - 8; mi++)
                if (e->mtxused[mi] && !rch[mi])
                    mlen += snprintf(miss + mlen, sizeof(miss) - (size_t)mlen, " %d", mi);
            nbad++;
            sysLogPrintf(LOG_NOTE, "xblachr: %s: used matrices not computed this frame:%s", e->name, mlen ? miss : " none");
            sysLogPrintf(LOG_NOTE, "xblachr: %s: draw box %.0f (first %.0f); farthest vertex %d at (%.0f %.0f %.0f) mtx %d/%d/%d w %.2f/%.2f/%.2f, nm %d (D998)",
                         e->name, (double)dg, (double)e->diag0, bi, (double)e->skinned[bi][0], (double)e->skinned[bi][1],
                         (double)e->skinned[bi][2], e->vm[bi][0], e->vm[bi][1], e->vm[bi][2], (double)e->vw[bi][0],
                         (double)e->vw[bi][1], (double)e->vw[bi][2], nm);
        }
    }
    memcpy(list, e->list, sizeof(Gfx) * (size_t)e->ncmd);
    for (i = 0; i < e->ncmd; i++)
        if ((uint32_t)(list[i].words.w0 >> 24) == 0x04)   /* G_VTX: index -> this draw's buffer */
            list[i].words.w1 = (uintptr_t)(vtx + (size_t)list[i].words.w1);
    return list;
}


/* D945, Dab GEBEAN_HEAD (ge-bean.md "The mesh", "Heads"): a separate head is
 * rigid - one matrix (the head model's own), vertices in the Bean head file's
 * own space (origin at the neck joint, the file standing as it is) at Dab's
 * head scale 0.213; drawn on the head model's first list node, its other
 * nodes (glasses, hats, a second hair: Bean's head has them) nothing. Built
 * once into the arena (a static list). Bond's heads are cut off his own
 * outfit's body file (D1003). */
static Gfx *buildHead(const char *filename, Gfx mtxcmd, int *outtris, struct XbcBody *he)
{
    const char *files = xblaDumpFiles();
    char dir[64], path[512];
    struct XbCaff c;
    struct XbMesh m;
    uint32_t t;
    size_t len;
    int k, ntex = 0, ntri = 0, pic, ncmd = 0, n = 0;
    float maxuv = 0.0f;
    double uvs;
    void *stand[64];
    int pcls[64], alphaOn = 0, nPh = 0, nBlend = 0, dropPic = 0, pass, xluOn = 0;   /* D1013 audit */
    struct XbTex texs[64];
    Gfx *g = NULL;
    Vtx *vtx = NULL;
    float neck[3] = { 0.0f, 0.0f, 0.0f };
    float *wb = NULL;
    int bsk[32], nback = 0, headtex = -1;
    int *tdom = NULL;
    const char *bondsrc;

    *outtris = 0;
    if (!files || !filename || filename[0] != 'C' || (len = strlen(filename)) < 3 || len - 2 >= sizeof(dir))
        return NULL;
    for (k = 0; k < (int)len - 2; k++)
        dir[k] = (char)((filename[1 + k] >= 'A' && filename[1 + k] <= 'Z') ? filename[1 + k] + 32 : filename[1 + k]);
    dir[len - 2] = 0;
    if ((bondsrc = xbcBondHeadSource(dir)) != NULL)
        snprintf(path, sizeof(path), "%s/new/char/%s/default.bin", files, bondsrc);
    else
        snprintf(path, sizeof(path), "%s/new/head/%s/default.bin", files, dir);
    memset(&c, 0, sizeof(c));
    memset(&m, 0, sizeof(m));
    if (!xbcaffOpen(&c, path))
        return NULL;
    if (!xbmeshBuild(&m, &c, 1.0, XBMESH_MODEL) || m.n == 0)
        goto out;
    /* D998, Dab gebean.c:9849-9872 / :10325-10335: a head is rigid on the neck,
     * in the head file's own space with its origin moved to the file's neck
     * joint (rel = pos - bind[SK_NECK]); a head file of Bean's stands as it
     * is. Without the move every grafted head floated above the collar. No
     * neck: no head (Dab "has no neck"). */
    {
        int b2, found = 0;
        for (b2 = 0; b2 < m.nbones && b2 < 32 && b2 < m.nbonenames; b2++)
            if (xblaChrSkelOf(m.bonename[b2]) == XBC_SK_NECK) {
                memcpy(neck, m.bind[b2], sizeof(neck));
                found = 1;
                break;
            }
        if (!found) {
            sysLogPrintf(LOG_WARNING, "xblachr: head/%s has no neck joint; N64 head kept (D998)", dir);
            goto out;
        }
        for (b2 = 0; b2 < 32; b2++)
            bsk[b2] = b2 < m.nbones && b2 < m.nbonenames ? xblaChrSkelOf(m.bonename[b2]) : -1;
    }
    /* D1003: a Brosnan head is the body file's neck triangles on the face
     * picture, rigid on the neck (Dab: pinned at the seam, no neckback) */
    if (bondsrc) {
        tdom = (int *)malloc(sizeof(int) * (m.n + 1));
        if (!tdom || (headtex = xbcHeadTex(&m, bsk, tdom)) < 0)
            goto out;
    }
#define XBC_HEADTRI(t) (!bondsrc || (tdom[t] == XBC_SK_NECK && m.tex[t] == headtex))
    for (t = 0; t < m.n; t++)
        for (k = 0; k < 3; k++) {
            const float a0 = m.uv[t][k][0] < 0 ? -m.uv[t][k][0] : m.uv[t][k][0];
            const float a1 = m.uv[t][k][1] < 0 ? -m.uv[t][k][1] : m.uv[t][k][1];
            maxuv = a0 > maxuv ? a0 : maxuv;
            maxuv = a1 > maxuv ? a1 : maxuv;
        }
    uvs = maxuv <= 16500.0f ? 16384.0 : 32768.0;
    {
        struct XbTex tx;
        uint32_t cur = 0;
        while (ntex < 64 && xbtexNext(&c, &cur, &tx)) {
            struct XblaPic pic2;
            texs[ntex] = tx;
            stand[ntex] = xblaPicFromTex(&tx, 0, 0, &pic2) ? pic2.stand : NULL;
            pcls[ntex] = stand[ntex] ? pic2.cls : XBLAPIC_OPAQUE;
            ntex++;
        }
    }
    for (t = 0; t < m.n; t++) {
        const int has = m.tex[t] >= 0 && m.tex[t] < ntex && stand[m.tex[t]] != NULL;
        ntri += has && XBC_HEADTRI(t);
        dropPic += !has && XBC_HEADTRI(t);
    }
    for (k = 0; k < ntex; k++) {
        int sub;
        uint32_t paint;
        nBlend += stand[k] && pcls[k] == XBLAPIC_BLEND;
        nPh += xblaPicPlaceholder(m.draws, m.ndraws, texs, ntex, k, &sub, &paint);
    }
    sysLogPrintf(LOG_NOTE, "xblachr: AUDIT head %s: %u source tris, kept %d, %d dropped for no picture (of %d pictures); %d soft pictures drawn blended (D1013), %d placeholder pictures",
                 dir, (unsigned)m.n, ntri, dropPic, ntex, nBlend, nPh);
    vtx = (Vtx *)xblaArenaAlloc(sizeof(Vtx) * ((size_t)ntri * 3 + 1));
    g = (Gfx *)xblaArenaAlloc(sizeof(Gfx) * ((size_t)ntri * 2 + (size_t)ntex * 12 + 40));
    wb = (float *)calloc((size_t)ntri * 3 + 1, sizeof(float));
    if (!vtx || !g || !wb) {
        g = NULL;
        goto out;
    }
    if (!xbcUnitMtx()) {
        g = NULL;
        goto out;
    }
    g[ncmd++] = mtxcmd;
    gSPMatrix(&g[ncmd++], xbcUnitMtx(), G_MTX_MODELVIEW | G_MTX_MUL | G_MTX_PUSH | G_MTX_FLOATS);   /* D1013 */
    gDPSetTextureLOD(&g[ncmd++], G_TL_TILE);
    gSPTexture(&g[ncmd++], 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);
    xbcAtlasMode(&g[ncmd++], 1);
    for (pass = 0; pass < 2; pass++)
    for (pic = 0; pic < ntex; pic++) {
        int first = n, s;
        if (stand[pic] && (pcls[pic] == XBLAPIC_BLEND) != pass)   /* D1013: the soft pictures last, blended */
            continue;
        for (t = 0; t < m.n; t++) {
            int v;
            if (m.tex[t] != pic || !stand[pic] || !XBC_HEADTRI(t))
                continue;
            for (v = 0; v < 3; v++, n++) {
                Vtx *o = &vtx[n];
                for (k = 0; k < 3; k++)
                    o->v.ob[k] = xbcFine((m.pos[t][v][k] - neck[k]) * XBC_HEAD_SCALE);
                {
                    /* Dab gebean.c:10340-10360: the back's share over the bones that
                     * name a joint (a stray bone stays on the neck) */
                    float back = 0.0f, sum = 0.0f;
                    int j;
                    for (j = 0; j < 4; j++) {
                        const int bn = m.bone4[t][v][j];
                        if (bn < 0 || bn >= 32 || bsk[bn] < 0 || !m.weight4[t][v][j])
                            continue;
                        sum += (float)m.weight4[t][v][j];
                        if (bsk[bn] == XBC_SK_BACK)
                            back += (float)m.weight4[t][v][j];
                    }
                    wb[n] = sum > 0.0f && !bondsrc ? back / sum : 0.0f;
                    nback += wb[n] > 0.0f;
                }
                o->v.flag = 0;
                o->v.tc[0] = xbcAtlasCoord((float)(m.uv[t][v][0] / uvs));
                o->v.tc[1] = xbcAtlasCoord((float)(m.uv[t][v][1] / uvs));
                o->v.cn[0] = o->v.cn[1] = o->v.cn[2] = o->v.cn[3] = 0xff;
            }
        }
        if (n == first)
            continue;
        if (pass && !xluOn) {
            xluOn = 1;
            if (alphaOn) {
                gDPSetAlphaCompare(&g[ncmd++], G_AC_NONE);
                alphaOn = 0;
            }
            xbcXluMode(g, &ncmd);
        }
        gDPPipeSync(&g[ncmd++]);
        if ((pcls[pic] == XBLAPIC_CUTOUT) != alphaOn) {   /* D947; D1013: only a cut-out is alpha-tested */
            alphaOn = pcls[pic] == XBLAPIC_CUTOUT;
            gDPSetAlphaCompare(&g[ncmd++], alphaOn ? G_AC_THRESHOLD : G_AC_NONE);
        }
        {
            Gfx tmp[8], *tg = tmp, *qq;
            gDPLoadTextureBlock(tg++, stand[pic], G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                                G_TX_WRAP, G_TX_WRAP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
            for (qq = tmp; qq < tg; qq++)
                g[ncmd++] = *qq;
        }
        for (s = first; s < n; s += XBC_BATCH) {
            const int cnt = n - s < XBC_BATCH ? n - s : XBC_BATCH;
            int tt;
            gSPVertex(&g[ncmd++], &vtx[s], cnt, 0);   /* arena: the raw pointer (D946) */
            for (tt = 0; tt + 3 <= cnt; tt += 3)
                gSP1Triangle(&g[ncmd++], tt, tt + 1, tt + 2, 0);
        }
    }
    if (alphaOn)
        gDPSetAlphaCompare(&g[ncmd++], G_AC_NONE);
    xbcAtlasMode(&g[ncmd++], 0);
    gSPPopMatrix(&g[ncmd++], G_MTX_MODELVIEW);   /* D1013 */
    gSPEndDisplayList(&g[ncmd++]);
    *outtris = ntri;
    he->hvtx = vtx;
    he->hnv = n;
    he->hncmd = ncmd;
    he->hmtx = (int)(((uint32_t)mtxcmd.words.w1 & 0xffffffu) / 64u);
    he->hback = nback > 0;
    he->hwb = wb;
    wb = NULL;
    sysLogPrintf(LOG_NOTE, "xblachr: %s <- %s/%s: %d triangles, rigid at scale %.3f, uv 1/%.0f, %d vertices partly on the back (D945, D1000%s)",
                 filename, bondsrc ? "char" : "head", bondsrc ? bondsrc : dir, ntri, (double)XBC_HEAD_SCALE, uvs, nback,
                 bondsrc ? "; D1003 Brosnan face cut off the Bond body" : "");
#undef XBC_HEADTRI
out:
    free(tdom);
    free(wb);
    xbmeshFree(&m);
    xbcaffFree(&c);
    return g;
}

static void mul4(const float a[4][4], const float b[4][4], float o[4][4])
{
    int r, c;
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            o[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + a[r][3] * b[3][c];
}

/* D1000, Dab neckback (gebean.c:10340, xblamesh.c xblaMeshNeckBack): this
 * draw's head with each vertex blended between the head's matrix H and the
 * body's back B by its back share w: p' = (1-w) p + w p X, X = T(o) T(d) B
 * inv(H), where T(o) = H inv(N) is the head's seat on the neck N and d the
 * neck's rest offset from the back (row vectors, as GoldenEye's Mtxf). At
 * rest N = T(d) B, so X is the identity and the head is unchanged; posed, the
 * lowest neck ring follows the back as Bean skins it instead of swinging out
 * of the collar with the head (leaning, deaths). NULL: draw the rigid list. */
/* Dab xblaMeshNeckBack (xblamesh.c:7323-7390): the neck is the body's
 * position node on the head's matrix (not into a grafted head); the back is
 * its nearest position ancestor - NOT the rig's SKEL_BACK, which on
 * GoldenEye's bodies sits at the base with joints between (D1000 first cut:
 * the ring was bound there and stretched on every lean); d = the origins from
 * the neck up to, not including, the back. 0 when there is none. */
static int neckBack(const Model *model, int neckmtx, int *outback, float d[3])
{
    ModelNode *node, *neck = NULL, *back;
    int walked = 0;
    for (node = model->obj->RootNode; node && walked < 4096; walked++) {
        const int type = node->Opcode & 0xff;
        if (type == MODELNODE_OPCODE_GROUP && node->Data->Group.MatrixID0 == neckmtx) {
            neck = node;
            break;
        }
        if (node->Child && type != MODELNODE_OPCODE_HEAD) {
            node = node->Child;
            continue;
        }
        while (node && !node->Next)
            node = node->Parent;
        node = node ? node->Next : NULL;
    }
    for (back = neck ? neck->Parent : NULL; back; back = back->Parent)
        if ((back->Opcode & 0xff) == MODELNODE_OPCODE_GROUP)
            break;
    if (!back || back->Data->Group.MatrixID0 <= 0 || back->Data->Group.MatrixID0 >= model->obj->numMatrices)
        return 0;
    *outback = back->Data->Group.MatrixID0;
    d[0] = d[1] = d[2] = 0.0f;
    for (node = neck; node && node != back; node = node->Parent)
        if ((node->Opcode & 0xff) == MODELNODE_OPCODE_GROUP) {
            d[0] += node->Data->Group.Origin.x;
            d[1] += node->Data->Group.Origin.y;
            d[2] += node->Data->Group.Origin.z;
        }
    return 1;
}

static Gfx *drawHeadBack(const struct XbcBody *e, const Model *model)
{
    const struct XbcBody *body = NULL;
    float H[4][4], N[4][4], B[4][4], iH[4][4], iN[4][4], To[4][4], Td[4][4], t1[4][4], t2[4][4], X[4][4];
    int i, k, nm, nk, bk;
    Vtx *vtx;
    Gfx *list;

    for (i = 0; i < s_nbodies; i++)
        if (s_bodies[i].obj == xbcCanon(model->obj) && s_bodies[i].state == 1 && !s_bodies[i].ishead) {
            body = &s_bodies[i];
            break;
        }
    if (!body || !model->render_pos)
        return NULL;
    float dn[3];
    nm = model->obj->numMatrices;
    nk = e->hmtx;   /* the head is drawn on the neck's matrix (Dab: matrix 0) */
    if (!neckBack(model, nk, &bk, dn))
        return NULL;
    {
        static int told;
        if (told < 8) {
            told++;
            sysLogPrintf(LOG_NOTE, "xblachr: %s on %s: head matrix %d, neck %d, back %d of %d (D1000)", e->name, body->name,
                         e->hmtx, nk, bk, nm);
        }
    }
    if (nk < 0 || bk < 0 || nk >= nm || bk >= nm)
        return NULL;
    poseMtx(model, e->hmtx, H);
    poseMtx(model, nk, N);
    poseMtx(model, bk, B);
    if (!inv4((const float (*)[4])H, iH) || !inv4((const float (*)[4])N, iN))
        return NULL;
    mul4((const float (*)[4])H, (const float (*)[4])iN, To);
    memset(Td, 0, sizeof(Td));
    for (k = 0; k < 4; k++)
        Td[k][k] = 1.0f;
    for (k = 0; k < 3; k++)
        Td[3][k] = dn[k];
    mul4((const float (*)[4])To, (const float (*)[4])Td, t1);
    mul4((const float (*)[4])t1, (const float (*)[4])B, t2);
    mul4((const float (*)[4])t2, (const float (*)[4])iH, X);
    vtx = (Vtx *)ringAlloc(sizeof(Vtx) * (size_t)e->hnv);
    list = (Gfx *)ringAlloc(sizeof(Gfx) * (size_t)e->hncmd);
    if (!vtx || !list)
        return NULL;
    memcpy(vtx, e->hvtx, sizeof(Vtx) * (size_t)e->hnv);
    for (i = 0; i < e->hnv; i++) {
        const float w = e->hwb[i];
        float p[3], q;
        if (w <= 0.0f)
            continue;
        for (k = 0; k < 3; k++)
            p[k] = vtx[i].v.ob[k];   /* in 1/XBC_UNIT units: the translation is scaled to match (D1013) */
        for (k = 0; k < 3; k++) {
            q = p[0] * X[0][k] + p[1] * X[1][k] + p[2] * X[2][k] + X[3][k] * XBC_UNIT;
            q = roundf((1.0f - w) * p[k] + w * q);
            vtx[i].v.ob[k] = (int16_t)(q < -32768.0f ? -32768.0f : q > 32767.0f ? 32767.0f : q);
        }
    }
    memcpy(list, e->headlist, sizeof(Gfx) * (size_t)e->hncmd);
    for (i = 0; i < e->hncmd; i++)
        if ((uint32_t)(list[i].words.w0 >> 24) == 0x04) {
            const uintptr_t w1 = (uintptr_t)list[i].words.w1, lo = (uintptr_t)e->hvtx;
            if (w1 >= lo && w1 < lo + sizeof(Vtx) * (size_t)e->hnv)
                list[i].words.w1 = (uintptr_t)vtx + (w1 - lo);
        }
    return list;
}

/* D945: a grafted head's node - Bean's head (rigid) on the first head node
 * drawn of each draw, nothing on the head's others; NULL (GoldenEye's own
 * head) when the head has no Bean file */
static void *headNodeGdl(const Model *model, const void *hh, const void *origv, const void *base,
                         Gfx *empty, Gfx **gdl, int fading)
{
    struct XbcBody *e = NULL;
    static const void *lastHead;
    static uintptr_t lastHeadKey;
    uintptr_t key;
    int i, bi;
    Gfx cmd;

    if (!hh)
        return NULL;
    hh = xbcCanon(hh);
    for (i = 0; i < s_nbodies; i++)
        if (s_bodies[i].obj == hh) {
            e = &s_bodies[i];
            break;
        }
    if (!e) {
        if ((bi = bodyIndexOf(hh)) < 0 || s_nbodies >= XBC_MAXBODIES)
            return NULL;
        e = &s_bodies[s_nbodies++];
        memset(e, 0, sizeof(*e));
        e->obj = hh;
        e->name = c_item_entries[bi].filename;
        e->ishead = 1;
    }
    if (e->state == 0) {
        int nt = 0;
        e->state = -1;
        if (listMtx(resolveList(origv, base), &cmd) >= 0 && (e->headlist = buildHead(e->name, cmd, &nt, e)) != NULL) {
            gSPEndDisplayList(&empty[0]);
            e->state = 1;
        }
    }
    if (e->state != 1)
        return NULL;
    key = ((uintptr_t)g_GfxActiveBufferIndex << 1) ^ (uintptr_t)g_CurrentPlayer;
    if (model != lastHead || key != lastHeadKey) {
        Gfx *g = NULL;
        lastHead = model;
        lastHeadKey = key;
        if (e->hback) {
            g = drawHeadBack(e, model);
            s_neckDraw.headHasNeckRing = 1;
            xbcHideNeckSkin();
        }
        xbcCombine(gdl, fading);
        return g ? g : e->headlist;
    }
    return empty;
}

/* D1003 (GE_XBCHRRIG=1): build every live character's body once at the first
 * draw of a stage, so the log names each one that gets no HD body - one
 * standing where a headless run never goes (Dam's commandant past the
 * middle gate) included */
static void xbcBuildAllOnce(void)
{
    static int lastStage = -1;
    extern s32 lvlGetCurrentStageToLoad(void);
    const int stage = (int)lvlGetCurrentStageToLoad();
    int c, i;
    if (stage == lastStage || !GE_ENVFLAG("GE_XBCHRRIG") || !g_ChrSlots)
        return;
    lastStage = stage;
    for (c = 0; c < g_NumChrSlots; c++) {
        const Model *mdl = g_ChrSlots[c].model;
        const ModelFileHeader *hdr;
        const ModelNode *n;
        struct XbcBody *e = NULL;
        int bi, walked = 0, nomtx = 0;
        Gfx cmd;
        if (g_ChrSlots[c].chrnum < 0 || !mdl || !(hdr = mdl->obj))
            continue;
        for (i = 0; i < s_nbodies; i++)
            if (s_bodies[i].obj == xbcCanon(hdr))
                e = &s_bodies[i];
        if (e || (bi = bodyIndexOf(xbcCanon(hdr))) < 0 || s_nbodies >= XBC_MAXBODIES)
            continue;
        for (n = hdr->RootNode; n && walked < 4096; walked++) {
            if ((n->Opcode & 0xff) == MODELNODE_OPCODE_DLCOLLISION) {
                if (listMtx(resolveList(n->Data->DisplayListCollisions.Primary, n->Data->DisplayListCollisions.BaseAddr), &cmd) >= 0)
                    break;
                nomtx++;
            }
            if (n->Child)
                n = n->Child;
            else {
                while (n && !n->Next)
                    n = n->Parent;
                if (n)
                    n = n->Next;
            }
        }
        if (!n)
            continue;
        e = &s_bodies[s_nbodies++];
        memset(e, 0, sizeof(*e));
        e->obj = xbcCanon(hdr);
        e->live = hdr;
        e->name = c_item_entries[bi].filename;
        e->hashead = c_item_entries[bi].hasHead;
        e->state = -1;
        if (nomtx)
            sysLogPrintf(LOG_NOTE, "xblachr: %s: its first %d lists load no matrix (D1003 self-test)", e->name, nomtx);
        if (buildBody(e, e->name, cmd))
            e->state = 1;
        else
            sysLogPrintf(LOG_NOTE, "xblachr: %s: no HD body (no Bean file, rig or fit; chr %d) (D1003 self-test)", e->name, c);
    }
}

/* D1014 probe (GE_XBCHRCENSUS=1): every 120 frames, how many live characters the level has and how many drew in the
 * previous frame - a guard that exists but never reaches the draw is a visibility problem, not an HD one. A model is
 * counted once a frame the first time any of its nodes asks for a list. */
extern unsigned videoGetFrameCount(void);
static void xbcCensus(const Model *model)
{
    static unsigned curFrame = ~0u;
    static const Model *seen[128];
    static int nseen;
    const unsigned f = videoGetFrameCount();
    int i, c;
    if (f != curFrame) {
        if (curFrame != ~0u && curFrame % 120 == 0) {
            int live = 0;
            for (c = 0; g_ChrSlots && c < g_NumChrSlots; c++)
                live += g_ChrSlots[c].chrnum >= 0 && g_ChrSlots[c].model != NULL;
            char names[160];
            int nl2 = 0, bi2;
            names[0] = 0;
            for (i = 0; i < nseen && nl2 < (int)sizeof(names) - 24; i++)
                if (seen[i]->obj && (bi2 = bodyIndexOf(xbcCanon(seen[i]->obj))) >= 0)
                    nl2 += snprintf(names + nl2, sizeof(names) - (size_t)nl2, " %s", c_item_entries[bi2].filename);
                else
                    nl2 += snprintf(names + nl2, sizeof(names) - (size_t)nl2, " ?");
            sysLogPrintf(LOG_NOTE, "xblachr: CENSUS frame %u: %d character models asked for a list, %d live character slots:%s", curFrame, nseen, live, names);
            {
                int onscr = 0, onscrDrawn = 0, offscrDrawn = 0, noProp = 0, ex = -1;
                for (c = 0; g_ChrSlots && c < g_NumChrSlots; c++) {
                    int drawn = 0;
                    if (g_ChrSlots[c].chrnum < 0 || !g_ChrSlots[c].model)
                        continue;
                    for (i = 0; i < nseen; i++)
                        drawn |= seen[i] == g_ChrSlots[c].model;
                    if (!g_ChrSlots[c].prop) {
                        noProp++;
                        continue;
                    }
                    if (g_ChrSlots[c].prop->flags & PROPFLAG_ONSCREEN) {
                        onscr++;
                        onscrDrawn += drawn;
                        if (!drawn && ex < 0)
                            ex = c;
                    } else
                        offscrDrawn += drawn;
                }
                sysLogPrintf(LOG_NOTE, "xblachr: CENSUS   on screen by the game's own test: %d (of them drawn %d), drawn though not on screen: %d, no prop: %d, example on screen but not drawn: slot %d", onscr, onscrDrawn, offscrDrawn, noProp, ex);
            }
        }
        curFrame = f;
        nseen = 0;
    }
    for (c = 0; g_ChrSlots && c < g_NumChrSlots; c++)
        if (g_ChrSlots[c].chrnum >= 0 && g_ChrSlots[c].model == model) {
            for (i = 0; i < nseen && seen[i] != model; i++) {}
            if (i == nseen && nseen < 128)
                seen[nseen++] = model;
            break;
        }
}

void *xblaChrNodeGdl(const void *modelv, const void *nodev, const void *origv, const void *base,
                     Gfx **gdl, int fading)
{
    const Model *model = (const Model *)modelv;
    const ModelNode *node = (const ModelNode *)nodev;
    struct XbcBody *e = NULL;
    static Gfx empty[1];
    const Gfx *orig;
    const void *key;
    Gfx cmd;
    int i, bi, mtx;
    const uintptr_t drawKey = ((uintptr_t)g_GfxActiveBufferIndex << 1) ^ (uintptr_t)g_CurrentPlayer;

    if (model && model->obj && GE_ENVFLAG("GE_XBCHRCENSUS"))   /* counts in every mode, HD or not */
        xbcCensus(model);
    if (!model || !model->obj || !charsWanted())
        return NULL;
    if (model != s_neckDraw.model || drawKey != s_neckDraw.key) {
        memset(&s_neckDraw, 0, sizeof(s_neckDraw));
        s_neckDraw.model = model;
        s_neckDraw.key = drawKey;
    }
    key = xbcCanon(model->obj);
    gSPEndDisplayList(&empty[0]);   /* always the same command; a body the self-test built never passed the build below */
    xbcBuildAllOnce();
    /* D945: a node under the head placeholder (opcode HEAD) belongs to the
     * head GoldenEye grafts onto the body (modelAttachHead): the head's own
     * header is in the placeholder's rwdata */
    {
        const ModelNode *up;
        for (up = node ? node->Parent : NULL; up; up = up->Parent)
            if ((up->Opcode & 0xff) == MODELNODE_OPCODE_HEAD)
                break;
        if (up)
            return headNodeGdl(model, (const void *)((union ModelRwData *)modelGetNodeRwData((Model *)model, (ModelNode *)up))->HeadPlaceholder.ModelFileHeader,
                               origv, base, empty, gdl, fading);
    }
    for (i = 0; i < s_nbodies; i++)
        if (s_bodies[i].obj == key) {
            e = &s_bodies[i];
            break;
        }
    if (!e) {
        if ((bi = bodyIndexOf(key)) < 0 || s_nbodies >= XBC_MAXBODIES)
            return NULL;
        e = &s_bodies[s_nbodies++];
        memset(e, 0, sizeof(*e));
        e->obj = key;
        e->name = c_item_entries[bi].filename;
        e->hashead = c_item_entries[bi].hasHead;
    }
    orig = resolveList(origv, base);
    mtx = listMtx(orig, &cmd);
    e->live = model->obj;   /* D1003: the header drawn (a copy's tree is the original's) */
    if (e->state == 0) {
        int nt = 0;
        e->state = -1;
        (void)nt;
        if (mtx >= 0 && buildBody(e, e->name, cmd)) {
            gSPEndDisplayList(&empty[0]);
            e->state = 1;
        } else
            sysLogPrintf(LOG_NOTE, "xblachr: %s: no HD body (%s); N64 drawn", e->name,
                         mtx < 0 ? "no G_MTX in its first list" : "no Bean file, rig or fit");
    }
    if (e->state != 1)
        return NULL;

    /* the neck's own lists stay where Bean's head is left out */
    if (!e->hashead && mtx == e->neckmtx)
        return e->fillOn ? (void *)empty : (void *)origv;   /* D1016: Bean's fill replaces the N64 stub (Dab neckblank) */
    /* the whole body on the first list node drawn of each draw of the model:
     * a new draw is another model, another master list half (every frame) or
     * another player (split screen) */
    {
        static const void *lastModel;
        static uintptr_t lastKey;
        if (model != lastModel || drawKey != lastKey) {
            Gfx *g;
            lastModel = model;
            lastKey = drawKey;
            if (GE_ENVFLAG("GE_XBCHRRIG")) {
                /* D944 cost: microseconds a skinned draw takes, every 600 draws */
                static uint64_t total;
                static uint32_t draws, verts;
                const uint64_t t0 = sysGetMicroseconds();
                g = drawBody(e, model);
                total += sysGetMicroseconds() - t0;
                verts += (uint32_t)e->nu;
                if (++draws == 600) {
                    sysLogPrintf(LOG_NOTE, "xblachr: skinning: %u draws, %.1f us a draw, %.2f us per 1000 vertices",
                                 draws, (double)total / draws, (double)total * 1000.0 / (verts ? verts : 1));
                    total = 0;
                    draws = verts = 0;
                }
            } else
                g = drawBody(e, model);
            if (g) {
                if (e->nNeckSkinCmds) {
                    s_neckDraw.body = e;
                    s_neckDraw.list = g;
                    xbcHideNeckSkin();
                }
                xbcCombine(gdl, fading);
            }
            return g ? (void *)g : (void *)origv;
        }
    }
    (void)node;
    return empty;
}

int xblaChrModelIsHd(const void *obj)
{
    int i;
    if (!obj || s_charsOn != 1)
        return 0;
    obj = xbcCanon(obj);
    for (i = 0; i < s_nbodies; i++)
        if (s_bodies[i].obj == obj)
            return s_bodies[i].state == 1;
    return 0;
}

/* D1003: the original header a copy stands for (else obj); the HD props
 * name the intro's held gun by it */
const void *xblaChrCanon(const void *obj)
{
    return xbcCanon(obj);
}
