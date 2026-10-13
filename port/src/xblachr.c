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
    int numlimb[4] = { 0, 0, 0, 0 }, walked = 0, limb, i, j, s;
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
        else if (fabsf(rest[0]) < 30.0f) {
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
