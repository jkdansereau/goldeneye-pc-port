/*
 * XBLA shared material layer, part 1: the per-triangle passes (decal / backed /
 * fights marking, cut-out clamping, leaf ordering). A faithful port of
 * perfect-dark-dabs-mod's port/src/gebeanstage.c (MIT, Dab). Host-testable: no
 * game headers. Oracle for the decals: tools_pc/xbla/xbmatcheck.py.
 */
#ifndef XBLAMAT_H
#define XBLAMAT_H

#include <stdint.h>

/* gebeanstage.c:87 struct stri */
struct XbmTri {
    float pos[3][3];
    float uv[3][2];
    uint32_t argb[3];
    int16_t tex;       /* picture index into XbmPics, <0 none */
    uint16_t room;
    uint8_t decal;
    uint8_t nofog;     /* GoldenEye draws it without fog */
    uint8_t backed;    /* one face of a two-faced sheet, drawn culled (xbmMarkBacked) */
    uint8_t fights;    /* a face with another back to back over part of it (xbmMarkFights) */
    uint8_t blend;     /* drawn in the release's blended pass (xbmTriFades) */
};

/* gebeanstage.c:112-117 texAlpha/texSoft/texClampV/texClampShift (+ texTile's
 * edge alpha, xblaTexImageEdgeAlpha). The caller owns the arrays (n entries). */
struct XbmPics {
    int32_t n;
    uint8_t *alpha;       /* has alpha (not all texels >= 0xF0) */
    uint8_t *soft;        /* translucent: under 1% of texels opaque */
    uint8_t *clampV;      /* out of xbmClampCutouts */
    int16_t *clampShift;  /* out of xbmClampCutouts */
    uint8_t *edgeOk;      /* in: xblaTexImageEdgeAlpha() succeeded for the picture */
    int32_t *edgeFirst;   /* in: mean alpha of the first row */
    int32_t *edgeLast;    /* in: mean alpha of the last row */
    uint8_t *clampU;      /* D938, optional (NULL none): u sampled clamped too - a prop's clamp
                           * card (Dab beanClampCards); its batches keep u unshifted */
};

#define XBM_FADE_ALPHA 0xf0

/* gebeanstage.c:152 struct tgrid (opaque to callers) */
struct XbmGrid {
    float cell;
    int32_t *head;
    int32_t *entnext;
    int32_t *enttri;
    int32_t nument, capent;
    float *tri;
    int32_t *room;     /* the index of the XbmTri filed */
    int32_t numtri, captri;
};

int xbmGridInit(struct XbmGrid *g, float cell);       /* tgridInit; 1 on success */
void xbmGridFree(struct XbmGrid *g);                  /* tgridFree */
void xbmGridAdd(struct XbmGrid *g, const float v[3][3], int32_t index); /* tgridAdd */
/* gebeanstage.c:3105: BEAN_CELL grid of all tris[0..n), filed by index */
int xbmGridBuild(struct XbmGrid *g, const struct XbmTri *tris, int32_t n);
int32_t xbmGridNearest(const struct XbmGrid *g, const float *p, int32_t rings, float *outd); /* tgridNearest */

#define XBM_BEAN_CELL 64.0f

int xbmTexIsXlu(const struct XbmPics *p, int32_t tex);
int xbmTexHasAlpha(const struct XbmPics *p, int32_t tex);
int xbmTriCulled(const struct XbmTri *t);
int xbmTriFades(const struct XbmPics *p, const struct XbmTri *t);

/* Each returns the count marked; the flag is set in the tri. */
int32_t xbmMarkBacked(struct XbmTri *tris, int32_t num, const struct XbmGrid *g, const struct XbmPics *p);
int32_t xbmMarkFights(struct XbmTri *tris, int32_t num, const struct XbmGrid *g, const struct XbmPics *p);
int32_t xbmMarkDecals(struct XbmTri *tris, int32_t num, const struct XbmGrid *g, const struct XbmPics *p);

/* gebeanstage.c:2292: sets p->clampV / p->clampShift (it clears neither first;
 * zero them as build() does, gebeanstage.c:3021) */
void xbmClampCutouts(const struct XbmTri *tris, int32_t num, struct XbmPics *p);

/* compareTex as a sort of list[0..n) (indices into tris); stable total order */
void xbmSort(const struct XbmTri *tris, const struct XbmPics *p, int32_t *list, int n, int cutoutsLast);

#endif
