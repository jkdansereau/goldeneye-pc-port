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

extern float fabsf(float);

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
}
