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

/* D1018 (C1), Dab gebean.c:6577 beanReflectPicture: the gas tank's spot map and landscape (256x256 and 256x128) multiplied into
 * one 256x256 sphere map - the texel at (su, sv) is what the surface whose view-space normal is (2su - 1, ...) looks up -
 * as a stand-in picture. The rows are turned over from Dab's (his lookup is 1/2 - ny / 2, the RSP's texture generation is
 * (ny + 1) / 4 upwards). 1 on success. */
int xblaPicReflection(const struct XbTex *spot, const struct XbTex *land, struct XblaPic *out);

/* The same for picture ordinal `ord` (enumeration order, as xblamesh numbers
 * them; not the CAFF file index). */
int xblaPicLoad(const struct XbCaff *c, int ord, int blendedOnly, int flip, struct XblaPic *out);

/* D933: picture t bound with src's pixels in its place (NULL: its own) and,
 * when paint >= 0, every texel's RGB painted 0xRRGGBB (alpha kept); the key
 * (blendedOnly) is t's own (Dab beanBindTexture :4727-4752). D934: glass = the
 * decoded picture is a glass pane (XbMesh.glass bit 0): all-opaque texels
 * take alpha 119 (Dab :4256-4273); the caller leaves blendedOnly off for it. */
int xblaPicFromTexEx(const struct XbTex *t, const struct XbTex *src, int32_t paint, int blendedOnly, int flip,
                     int glass, struct XblaPic *out);

/* D933, Dab beanTexIsPlaceholder / beanPlaceholderStandIn /
 * beanPlaceholderColour (gebean.c:4321-4498): 1 when picture ordinal `ord`
 * of `texs` (ntex, enumeration order) is Rare's flat magenta stand-in; then
 * *standin is the ordinal whose picture it takes, or -1 and *paint the colour
 * it is painted. `d` is the file's draw list (XbMesh.draws). */
struct XbDraw;
int xblaPicPlaceholder(const struct XbDraw *d, uint32_t nd, const struct XbTex *texs, int ntex, int ord,
                       int *standin, uint32_t *paint);

#endif
