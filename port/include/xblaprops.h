/*
 * XBLA HD props (plan Phase 2.1, gap rows #35/#36): Dab's whole-model
 * replacement for rigid props, built at runtime from the player's own XBLA
 * dump. One fitted row per GoldenEye prop file (port/src/xblaproptable.h,
 * from Dab's geproptable.h) places the XBLA mesh in the model's first
 * display-list node's matrix space:
 *     n64 = (sign * bean[perm] - beancentre) * scale + n64centre
 * The HD mesh is emitted as a GoldenEye-style display list (that node's own
 * G_MTX, then 32x32 stand-in tiles bound to the decoded pictures through
 * texpack host images, G_VTX/G_TRI4 batches with s/t centred per batch,
 * like the offline room emit) and drawn in place of the node's own list.
 */
#ifndef XBLAPROPS_H
#define XBLAPROPS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Row index in xblaproptable.h for a GoldenEye prop file name
 * (e.g. "PdamgatedoorZ"), or -1. */
int xblapropsRow(const char *filename);

/* Host-testable core: the fitted HD triangles of a row, read from
 * <files>/new/<source>/default.bin. Positions are model space (first list's
 * matrix), UVs in repeats, colours RGBA with Dab's opaque-black = no-colour
 * rule applied. Returns triangle count, or -1 (no file / bad CAFF). */
struct XbDraw;
struct XbPropMesh {
    uint32_t n;
    float (*pos)[3][3];
    float (*uv)[3][2];
    uint8_t (*col)[3][4];
    int32_t *tex;      /* picture ordinal, -1 none */
    uint8_t *refl;     /* D1018 (C1): a triangle of the gas tank's reflecting material (XbMesh.refl) */
    float (*nrm)[3][3];   /* and its vertices' unit normals through the row's fit (sign * bean[perm], no centre or scale) */
    uint8_t *blend;
    double uvscale;    /* from the model's vertex-shader literal (Dab beanShaderUvScale) */
    int uv20;          /* stride 20 vertices carry a UV, not a colour (Dab beanShaderUv20) */
    struct XbDraw *draws;   /* D933: the walker's draw list (XbMesh.draws), for the placeholders */
    uint32_t ndraws;
    uint8_t *glass;         /* D934: XbMesh.glass (per picture ordinal), nglass of them */
    uint32_t nglass;
    int16_t (*bone)[3];     /* D937: each vertex's bone (XbMesh.bone), -1 none */
    uint32_t *draw;         /* D940: each tri's draw record (XbMesh.draw), vertex buffer and */
    uint32_t *vbo;          /*       vertex indices (XbMesh.vbo / vi): what joins a draw's */
    uint32_t (*vi)[3];      /*       triangles (Dab beanScreenFit) */
    int nbones;
    float bind[32][3];      /* D937: the bones' bind positions in the N64 model's space (the row's fit) */
    char bonename[32][32];  /* D1006: XbMesh.bonename (the pose record's SKEL_ names), nbonenames of them */
    int nbonenames;
};
int xblapropsBuildMesh(const char *files, int row, struct XbPropMesh *out);
void xblapropsFreeMesh(struct XbPropMesh *m);

/* D1002: 1 when the row is one of GoldenEye's first-person models (G*Z). */
int xblapropsRowIsGun(int row);

/* D1002, first-person guns (xblapropsdraw.c): for a gun model's DL node
 * (opcode DL, model.c modelRenderNodeGundl) the list to draw instead, or
 * NULL to keep the N64 list. */
void *xblagunNodeGdl(const void *model, const void *node, const void *orig, const void *base);
/* D1006 A4: 1 when the HD gun built for this hand model carries the launcher's round */
int xblagunHasRound(const void *model);

/* The row's XBLA source ("prop/damgatedoor"), or NULL. */
const char *xblapropsSource(int row);

/* Draw hook (port/src/xblapropsdraw.c): for model header `obj` and its
 * display-list node `node` whose own list is `orig` (Gfx *), the list to draw
 * instead -- the HD mesh on the model's first DL node, an empty list on its
 * other DL nodes -- or NULL to keep the N64 list. Inert unless GE_XBPROPS=1
 * and an XBLA dump is present. */
/* orig may be a segment-5 address (0x05xxxxxx, the model file); base is that
 * segment's host base (the node's BaseAddr), used to resolve it. */
void *xblapropsNodeGdl(const void *obj, const void *node, const void *orig, const void *base);

/* 1 when model header `obj` draws its HD mesh: its nodes' N64 translucent
 * (Secondary) lists are then skipped too -- the HD mesh carries its own
 * translucent leaf. Call after xblapropsNodeGdl for the node. */
int xblapropsModelIsHd(const void *obj);

/* D940 (Dab xblaMeshScreenQuad): a monitor's four screen corners, as the
 * programme code has just copied them from the node (`vertices`, GE Vertex),
 * moved onto the HD model's own screen when its pane is not GoldenEye's quad
 * (Facility's wall console, Silo's banks of four). No-op otherwise. */
void xblapropsScreenQuad(const void *obj, const void *node, void *vertices);

/* D1255: render-only vertices for Facility's wall-mounted status screens. */
void *xblapropsScreenDrawVertices(const void *obj, void *vertices);

/* Root of the player's XBLA dump ("<dump>/files"), or NULL (port/src/xbla.c). */
const char *xblaDumpFiles(void);

#ifdef __cplusplus
}
#endif

#endif
