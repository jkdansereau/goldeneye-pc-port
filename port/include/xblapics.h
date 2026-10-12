/*
 * XBLA pictures as the renderer sees them, shared by the props and the
 * runtime rooms: decode (xblacaff), Dab's picture fixes (xblatexfix: the
 * cut-out bleed on every picture, the lettering key on blended-only ones),
 * Dab's picture class (xblatex.c), and a 32x32 stand-in tile that texpack
 * serves with the decoded image (texpackHostAdd + texpackRegister).
 */
#ifndef XBLAPICS_H
#define XBLAPICS_H

#include <stdint.h>
#include "xblacaff.h"

/* Dab xblatex.c: opaque = every texel alpha >= 0xF0; blended ("soft") = under
 * 1% of texels opaque; cut-out = the rest */
enum { XBLAPIC_OPAQUE, XBLAPIC_CUTOUT, XBLAPIC_BLEND };

struct XblaPic {
    void *stand;             /* the 32x32 RGBA16 stand-in, or NULL (no picture) */
    int cls;                 /* XBLAPIC_* */
    int w, h;
    int keyed;               /* the lettering key cleared its black */
    int edgeFirst, edgeLast; /* mean alpha of the bound image's first and last
                              * row (Dab xblaTexImageEdgeAlpha, for clampCutouts) */
};

/* Picture `t`. `blendedOnly`: every draw of it is in the release's blended
 * pass (Dab beanTexBlendedOnly), so the lettering key may apply. `flip`: bind
 * it bottom row first, as Dab's level pictures are (gebean.c:4301; the room
 * leaf then turns v over, XblLeafParams.flipv). 1 on success; on failure
 * out->stand is NULL. */
int xblaPicFromTex(const struct XbTex *t, int blendedOnly, int flip, struct XblaPic *out);

/* The same for picture ordinal `ord` (enumeration order, as xblamesh numbers
 * them; not the CAFF file index). */
int xblaPicLoad(const struct XbCaff *c, int ord, int blendedOnly, int flip, struct XblaPic *out);

#endif
