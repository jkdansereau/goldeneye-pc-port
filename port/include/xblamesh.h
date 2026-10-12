/*
 * XBLA rendergraph walker: C port of tools_pc/xbla/xbla_rooms/mesh.py
 * xbla_mesh() + material_texture(). Oracle: tools_pc/xbla/xbmeshcheck.py.
 * Built on the shared reader in xblacaff.h.
 */
#ifndef XBLAMESH_H
#define XBLAMESH_H

#include <stdint.h>
#include "xblacaff.h"

struct XbMesh {
    uint32_t n;            /* triangle count */
    uint32_t cap;
    float (*pos)[3][3];    /* big-endian f32 in file, native here */
    float (*uv)[3][2];     /* s16 / uvscale */
    uint8_t (*col)[3][4];  /* R,G,B,A (file bytes are A B G R) */
    int32_t *tex;          /* texture ordinal in xbtexNext order, -1 none */
    uint8_t *blend;        /* 1 = blended pass */
    uint32_t *draw;        /* stream offset (pc) of the draw record */
    uint8_t *water;        /* 1 = stride-36 vertex buffer */
};

/* Walk the rendergraph of an opened CAFF. uvscale divides the s16 UVs.
 * water != 0 also decodes stride-36 draws (flagged in m->water).
 * Returns 1 on success (m may hold 0 triangles), 0 on allocation failure
 * or a missing .data/.gpu/.stream pool. Free with xbmeshFree. */
int xbmeshBuild(struct XbMesh *m, const struct XbCaff *c, double uvscale, int water);
void xbmeshFree(struct XbMesh *m);

#endif
