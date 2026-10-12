/*
 * XBLA pictures for the renderer: see port/include/xblapics.h.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "texpack.h"
#include "xblapics.h"
#include "xblatexfix.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void free(void *ptr);
extern void *xblaArenaAlloc(size_t n);   /* xblaarena.c: >= 4 GiB, GBI-safe */

int xblaPicFromTex(const struct XbTex *t, int blendedOnly, int flip, struct XblaPic *out)
{
    uint8_t *px;
    uint16_t *standin;
    size_t n, opq = 0, q;
    uint32_t first = 0, last = 0;
    int tn, k, x, y;

    memset(out, 0, sizeof(*out));
    if (!t->gpu)
        return 0;
    px = xbtexDecode(t->gpu, t->gpulen, t->fmt, t->w, t->h, t->swap, t->mips);
    if (!px)
        return 0;
    out->w = t->w;
    out->h = t->h;

    /* Dab gebean.c: the bleed at decode (:4299), then the key at bind (:4754) */
    xbtfBleedCutout(px, (uint32_t)t->w, (uint32_t)t->h);
    if (blendedOnly)
        out->keyed = xbtfKeyStencil(px, (int32_t)t->w, (int32_t)t->h);
    if (flip) {
        /* gebean.c:4301: bottom row first */
        size_t row = (size_t)t->w * 4;
        for (y = 0; y < t->h / 2; y++) {
            uint8_t *ra = px + (size_t)y * row, *rb = px + (size_t)(t->h - 1 - y) * row;
            for (x = 0; x < (int)row; x++) {
                const uint8_t tmp = ra[x];
                ra[x] = rb[x];
                rb[x] = tmp;
            }
        }
    }

    n = (size_t)t->w * (size_t)t->h;
    for (q = 0; q < n; q++)
        opq += px[4 * q + 3] >= 0xF0;
    out->cls = opq == n ? XBLAPIC_OPAQUE : opq * 100 < n ? XBLAPIC_BLEND : XBLAPIC_CUTOUT;
    for (x = 0; x < t->w; x++) {
        first += px[x * 4 + 3];
        last += px[((size_t)(t->h - 1) * t->w + x) * 4 + 3];
    }
    out->edgeFirst = (int)(first / (uint32_t)t->w);
    out->edgeLast = (int)(last / (uint32_t)t->w);

    tn = texpackHostAdd(px, t->w, t->h);   /* px is owned by the host table from here */
    standin = tn >= 0 ? (uint16_t *)xblaArenaAlloc(32 * 32 * 2) : NULL;
    if (!standin) {
        if (tn < 0)
            free(px);
        return 0;
    }
    for (k = 0; k < 32 * 32; k++)
        standin[k] = 0xFFFF;                 /* opaque RGBA16: no Fix-1 vanilla fallback */
    texpackRegister(standin, tn);
    out->stand = standin;
    return 1;
}

int xblaPicLoad(const struct XbCaff *c, int ord, int blendedOnly, int flip, struct XblaPic *out)
{
    struct XbTex t;
    uint32_t cur = 0;
    int at = 0;

    memset(out, 0, sizeof(*out));
    /* ordinals count textures in enumeration order (xblamesh.c), not the
     * CAFF file index in t.index */
    while (xbtexNext(c, &cur, &t))
        if (at++ == ord)
            return xblaPicFromTex(&t, blendedOnly, flip, out);
    return 0;
}
