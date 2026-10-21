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
    uint16_t *atest;       /* alpha test: 0 off, else 0x100 | reference (0x0c 0x60/0x64) */
    /* D925 (Dab gebean.c:11020): a level's alpha-tested stride-32 draw whose
     * material holds a second picture in slot 1: that picture, read with the
     * second UV set (+20), alpha from the blend word (+24); -1 none. The
     * caller swaps to it when the picture is solid and the mask cut out. */
    int32_t *mask;
    float (*maskuv)[3][2];
    uint8_t (*maskalpha)[3];
    uint32_t bufend;       /* .gpu offset past every draw's vertex + index buffer (Dab beanBuffersEnd) */
    /* D933: every draw record in stream order, as Dab's walk keeps them
     * (bm->draws: a level all, a model pieces 0 and 1), triangles or not -
     * the placeholder pictures look along it for their neighbours */
    struct XbDraw *draws;
    uint32_t ndraws, capdraws;
    /* D934, Dab gebean.c:3479-3489: per picture ordinal (nglass = every
     * picture), bit 0 a glass pane - a blended-pass material's picture with
     * one of the shared glass-overlay maps among its entries; bit 1 that map
     * is the window's reflection map (a tinted pane) */
    uint8_t *glass;
    uint32_t nglass;
    /* D935: each triangle's vertex buffer (its .gpu offset) and its three
     * vertices' indices in it - what Dab's per-file vertex fixes are keyed by
     * (gebean.c beanVertexColourFixes / UvFixes / Drops :6255-6380) */
    uint32_t *vbo;
    uint32_t (*vi)[3];
    /* D936: 1 = a sphere-mapped model draw's triangle; its uv is Dab's sphere
     * lookup in picture units (not divided by uvscale) */
    uint8_t *sphere;
    /* D1018 (C1, Dab gebean.c:3430-3510 reflform): 1 = a triangle of the gas tank's material shape (the spot map in
     * sampler slot 0, the landscape in 1, the picture in 2), with its three vertices' unit normals in Bean's frame */
    uint8_t *refl;
    float (*nrm)[3][3];
    /* D937: each vertex's bone (Dab gebean.c:7823-7827): its first palette
     * slot (strides 28/32/36) through the draw's bone palette (record 0x13)
     * and the file's remap (0x12, the last one); -1 none. And the skeleton's
     * bind positions (Dab beanReadPose: the 'pose' record's 52-byte entries,
     * the absolute bind at +12), nbones of them. */
    int16_t (*bone)[3];
    /* D941: every vertex's four palette slots as remapped bones (-1 none) and
     * their weights (Dab beanVertex: stride 36 weights at +23..+20; else 255
     * on slot 0) - the skinned characters */
    int16_t (*bone4)[3][4];
    uint8_t (*weight4)[3][4];
    int nbones;
    float bind[32][3];
    /* D942: the pose bones' names in pose order (Dab beanLoad: asset 2's .data
     * string pool, its SKEL_ and BEAN_ strings), nbonenames of them */
    char bonename[32][32];
    int nbonenames;
};

struct XbDraw {
    uint32_t pc;           /* stream offset of the draw record (= XbMesh.draw) */
    int32_t tex;           /* picture ordinal, -1 none */
    uint32_t vs;           /* the vertex shader record's word (0x02 +4): draws of one kind share it */
    uint8_t blend;         /* 1 = blended pass */
    uint16_t atest;        /* 0 off, else 0x100 | reference */
    uint8_t prim;          /* D1013: the draw's primitive (4 triangle list, 13 quad list, 5 strip) */
    int32_t reflspot, reflenv;   /* D1018 (C1): the gas tank's spot map and landscape (picture ordinals), -1 when the material is not its shape */
    uint8_t reflamount;          /* and the share of them added over its picture (c_constant0, 0.56 on the tank) */
};

/* Walk the rendergraph of an opened CAFF. uvscale divides the s16 UVs.
 * Returns 1 on success (m may hold 0 triangles), 0 on allocation failure
 * or a missing .data/.gpu/.stream pool. Free with xbmeshFree. */
/* flags: XBMESH_WATER also decodes stride-36 level water; XBMESH_MODEL reads
 * Dab's model vertex layouts (strides 16-36, beanVertex) instead of the level's. */
#define XBMESH_WATER 1
#define XBMESH_MODEL 2
/* with XBMESH_MODEL: stride 20 carries a UV at +16, not a colour (the file's
 * shaders fetch one there: Dab gebean.c beanShaderUv20, xblaprops.c) */
#define XBMESH_UV20 4
int xbmeshBuild(struct XbMesh *m, const struct XbCaff *c, double uvscale, int flags);
/* Dab gebean.c beanShaderUv20 (:3052): 1 when the file's own vertex shaders
 * (the .gpu past `end`, XbMesh.bufend) fetch a UV, and no colour, at dword 4
 * of a stride 20 vertex; then walk again with XBMESH_UV20 */
int xbmeshShaderUv20(const struct XbCaff *c, uint32_t end);
void xbmeshFree(struct XbMesh *m);

#endif
