/*
 * XBLA shared material layer, part 2: one leaf's display list from its
 * triangles. A port of perfect-dark-dabs-mod's gebeanstage.c writeLeaf() +
 * batch (MIT, Dab), gebeanstage.c:925-1030 and 1289-1560, with three
 * GoldenEye changes: colours inline in each Vtx (GE has no G_COL palette),
 * the combiner and the picture binding supplied by the caller (rooms keep
 * the TEXEL0-only combiner and their texture word; props a stand-in tile),
 * and an optional render-mode style that touches only the bits fast3d reads
 * so a prop node's fog survives.
 *
 * The leaf is an intermediate list: command words plus native Vtx records.
 * G_VTX's w1 holds a byte offset into the leaf's Vtx array until a writer
 * resolves it (xblLeafToRoom: big-endian room blob, segment 0x0E;
 * xblLeafToGfx: native Gfx with real pointers). Host-testable: no game headers.
 */
#ifndef XBLALEAF_H
#define XBLALEAF_H

#include <stdint.h>
#include "xblamat.h"

/* GE Vtx layout (Vtx_t): ob, flag, tc, cn */
struct XblVtx {
    int16_t ob[3];
    uint16_t flag;
    int16_t tc[2];
    uint8_t cn[4];
};

struct XblLeaf {
    uintptr_t (*cmd)[2];   /* w0, w1 */
    int32_t ncmd, capcmd;
    struct XblVtx *vtx;
    int32_t nvtx, capvtx;
    int32_t ntris;         /* triangles written (both sides of a fight count twice) */
    int32_t oom;           /* an allocation failed: the leaf is incomplete */
};

struct XblLeafParams {
    const struct XbmPics *pics;
    const float *origin;     /* subtracted from every corner (the room's position); NULL = 0 */
    float vscale;            /* D1009: corners are written times this (a power of two; the room matrix divides it out); 0 = 1 */
    int xlu;                 /* the translucent leaf (Dab's xlu) */
    int flipv;               /* v turned over (Dab rooms: pictures decoded bottom row first) */
    int propModes;           /* render mode as separate fast3d-read fields (keeps the node's fog) */
    uint32_t cc[2];          /* combiner for opaque pictures */
    uint32_t ccAlpha[2];     /* combiner for pictures with alpha and the whole xlu leaf */
    /* Bind picture tex (<0 none) for the triangles that follow: append the
     * commands with xblLeafEmit. clampV: t is clamped (xbmClampCutouts). */
    /* returns nonzero when it also set its own combiner (the leaf re-emits
     * its own before the next picture; D922 water) */
    int (*bind)(void *ctx, struct XblLeaf *l, int32_t tex, int clampV, int alpha);
    /* s/t units per UV of one for picture tex; NULL = XBL_TILE_SCALE both */
    void (*scale)(void *ctx, int32_t tex, float *ss, float *ts);
    void *ctx;
    /* Render-mode words for the five cases, indexed XBL_RM_*; NULL = Dab's
     * (gebeanstage.c:1376-1385). GE rooms pass the keys of GoldenEye's own
     * fog LUT (bgApplyDynamicCCRMLUT matches whole words), so the game fogs
     * them as it does its own rooms. */
    const uint32_t *rmodes;
};

enum { XBL_RM_SOLID, XBL_RM_CUTOUT, XBL_RM_XLU, XBL_RM_DECAL_OPA, XBL_RM_DECAL_XLU, XBL_RM_COUNT };

#define XBL_TILE_SCALE 1024.0f      /* a 32-texel stand-in tile, s10.5 (Dab XBLATEX_TILE_SCALE) */
#define XBL_DECAL_LIFT 2.0f         /* gebeanstage.c:60 */
#define XBL_FIGHT_DEPTH_BIAS 8      /* gebeanstage.c:65 */
#define XBL_BATCHVERTS 16           /* gebeanstage.c:68; G_TRI4 indices are 4 bits */

void xblLeafInit(struct XblLeaf *l);
void xblLeafFree(struct XblLeaf *l);
void xblLeafEmit(struct XblLeaf *l, uintptr_t w0, uintptr_t w1);

/* writeLeaf: sorts list[0..num) (xbmSort) and appends the leaf's commands,
 * ending in G_ENDDL. *dropped counts triangles that fit no Vtx (logged by the
 * caller). Returns 0 when num == 0 (nothing written), else 1. */
int xblLeafWrite(struct XblLeaf *l, const struct XbmTri *tris, int32_t *list, int32_t num,
                 const struct XblLeafParams *p, int32_t *dropped);

/* Big-endian room words: the leaf's Vtx appended to vbuf (16 bytes each, at
 * byte offset vbase0 = vbuf's length before), G_VTX w1 = 0x0E000000 + offset.
 * Every w1 must fit 32 bits (the room callbacks emit texnums, not pointers).
 * Both buffers are realloc'd; returns 0 on failure. */
int xblLeafToRoom(const struct XblLeaf *l, uint8_t **dl, uint32_t *dllen, uint8_t **vbuf, uint32_t *vlen);

/* Native room words (runtime rooms, served to bg.c already in the PC
 * layout): the leaf's commands appended to *gfx (two uintptr_t each) and its
 * Vtx to *vtx, G_VTX w1 = 0x0E000000 + byte offset into the room's Vtx table
 * (the room's vertices, segment 0x0E), every other word as built (host
 * pointers kept). Both arrays are realloc'd; returns 0 on failure. */
int xblLeafToRoomNative(const struct XblLeaf *l, uintptr_t (**gfx)[2], uint32_t *ngfx,
                        struct XblVtx **vtx, uint32_t *nvtx);

/* Native Gfx/Vtx (layout-compatible arrays the caller allocates GBI-safe:
 * gfx >= l->ncmd entries of two uintptr_t, vtx >= l->nvtx XblVtx). */
void xblLeafToGfx(const struct XblLeaf *l, uintptr_t (*gfx)[2], struct XblVtx *vtx);

#endif
