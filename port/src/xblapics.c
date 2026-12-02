/*
 * XBLA pictures for the renderer: see port/include/xblapics.h.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

extern char *getenv(const char *name);   /* the N64 stdlib.h shadows the host one (see pngread.c) */
#include "envflag.h"
#include "texpack.h"
#include "system.h"
#include "xblapics.h"
#include "xblatexfix.h"
#include "xblamesh.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void free(void *ptr);
extern void *calloc(size_t n, size_t sz);
extern void *malloc(size_t n);
extern float sqrtf(float);
extern void *xblaArenaAlloc(size_t n);   /* xblaarena.c: >= 4 GiB, GBI-safe */

static int picFrom(const struct XbTex *t, const struct XbTex *src, int32_t paint, int blendedOnly, int flip,
                   int glass, struct XblaPic *out);
static int standFromPixels(uint8_t *px, int w, int h, int native_uv, struct XblaPic *out);

int xblaPicFromTex(const struct XbTex *t, int blendedOnly, int flip, struct XblaPic *out)
{
    return picFrom(t, NULL, -1, blendedOnly, flip, 0, out);
}

int xblaPicFromTexEx(const struct XbTex *t, const struct XbTex *src, int32_t paint, int blendedOnly, int flip,
                     int glass, struct XblaPic *out)
{
    return picFrom(t, src, paint, blendedOnly, flip, glass, out);
}

/* D933: picture t's pixels, or src's in its place (a placeholder's stand-in);
 * paint >= 0 paints every texel's RGB 0xRRGGBB, alpha kept (Dab
 * beanBindTexture :4727-4752: replaced, then painted, then keyed) */
static int picFrom(const struct XbTex *t, const struct XbTex *src, int32_t paint, int blendedOnly, int flip,
                   int glass, struct XblaPic *out)
{
    uint8_t *px;
    size_t n, opq = 0, q;
    uint32_t first = 0, last = 0;
    int x, y;

    memset(out, 0, sizeof(*out));
    if (src)
        t = src;
    if (!t->gpu)
        return 0;
    px = xbtexDecode(t->gpu, t->gpulen, t->fmt, t->w, t->h, t->swap, t->mips);
    if (!px)
        return 0;
    out->w = t->w;
    out->h = t->h;

    /* D934, Dab gebean.c:4256-4273: every glass pane that kept its alpha has
     * it at a flat 119; one that went to DXT1 lost it (Frigate's speedboat
     * windscreen drew as a solid sheet) and takes 119 */
    if (glass) {
        int opaque = 1, ga = 119;
        const char *gs = GE_ENVSTR("GE_XBGLASSA");   /* dev: the pane's flat alpha, to see whether it blends */
        if (gs && *gs) {
            for (ga = 0; *gs >= '0' && *gs <= '9'; gs++)
                ga = ga * 10 + (*gs - '0');
        }
        for (q = 0; opaque && q < (size_t)t->w * (size_t)t->h; q++)
            opaque = px[4 * q + 3] == 0xff;
        for (q = 0; opaque && q < (size_t)t->w * (size_t)t->h; q++)
            px[4 * q + 3] = (uint8_t)ga;
    }
    /* Dab gebean.c: the bleed at decode (:4299), then the key at bind (:4754) */
    xbtfBleedCutout(px, (uint32_t)t->w, (uint32_t)t->h);
    if (paint >= 0)
        for (q = 0; q < (size_t)t->w * (size_t)t->h; q++) {
            px[4 * q + 0] = (uint8_t)(paint >> 16);
            px[4 * q + 1] = (uint8_t)(paint >> 8);
            px[4 * q + 2] = (uint8_t)paint;
        }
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
    if (glass && GE_ENVFLAG("GE_XBPROPLOG")) {   /* a glass pane's alpha as drawn: how many texels are (nearly) opaque, the mean */
        unsigned long sum = 0;
        for (q = 0; q < n; q++)
            sum += px[4 * q + 3];
        sysLogPrintf(LOG_NOTE, "xblapics: glass pane %dx%d: %lu of %lu texels >= 0xF0, mean alpha %lu", t->w, t->h,
                     (unsigned long)opq, (unsigned long)n, sum / (unsigned long)n);
    }
    out->cls = opq == n ? XBLAPIC_OPAQUE : opq * 100 < n ? XBLAPIC_BLEND : XBLAPIC_CUTOUT;
    for (x = 0; x < t->w; x++) {
        first += px[x * 4 + 3];
        last += px[((size_t)(t->h - 1) * t->w + x) * 4 + 3];
    }
    out->edgeFirst = (int)(first / (uint32_t)t->w);
    out->edgeLast = (int)(last / (uint32_t)t->w);

    return standFromPixels(px, t->w, t->h, 1, out);
}

/* px (w x h RGBA, owned from here) as a stand-in tile texpack serves it against; out->w, h, cls set by the caller where known */
static int standFromPixels(uint8_t *px, int w, int h, int native_uv, struct XblaPic *out)
{
    uint16_t *standin;
    int tn, k;

    tn = texpackHostAdd(px, w, h, native_uv);   /* px is owned by the host table from here */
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

/* Dab beanReflectSample: a bilinear sample of one channel, texels centred */
static float reflSample(const uint8_t *rgba, int w, int h, float u, float v, int c)
{
    const float x = u * (float)w - 0.5f, y = v * (float)h - 0.5f;
    const int x0 = x < 0.0f ? 0 : (int)x, y0 = y < 0.0f ? 0 : (int)y;
    const int x1 = x0 + 1 < w ? x0 + 1 : w - 1, y1 = y0 + 1 < h ? y0 + 1 : h - 1;
    const float fx = x < 0.0f ? 0.0f : x - (float)x0, fy = y < 0.0f ? 0.0f : y - (float)y0;
    const float top = rgba[(y0 * w + x0) * 4 + c] * (1.0f - fx) + rgba[(y0 * w + x1) * 4 + c] * fx;
    const float bottom = rgba[(y1 * w + x0) * 4 + c] * (1.0f - fx) + rgba[(y1 * w + x1) * 4 + c] * fx;
    return top * (1.0f - fy) + bottom * fy;
}

#define XBLA_REFL_CELL 256   /* Dab GEBEAN_ENV_CELL */

int xblaPicReflection(const struct XbTex *spot, const struct XbTex *land, struct XblaPic *out)
{
    uint8_t *s, *l, *o;
    int x, y, c;

    memset(out, 0, sizeof(*out));
    if (!spot->gpu || !land->gpu)
        return 0;
    s = xbtexDecode(spot->gpu, spot->gpulen, spot->fmt, spot->w, spot->h, spot->swap, spot->mips);
    l = s ? xbtexDecode(land->gpu, land->gpulen, land->fmt, land->w, land->h, land->swap, land->mips) : NULL;
    o = l ? (uint8_t *)malloc((size_t)XBLA_REFL_CELL * XBLA_REFL_CELL * 4) : NULL;
    if (!o || spot->w <= 0 || spot->h <= 0 || land->w <= 0 || land->h <= 0) {
        free(s);
        free(l);
        free(o);
        return 0;
    }
    /* the product of the two maps as one sphere map; the spot map's alpha lets its colour through where it is opaque and
     * white where it is clear (opaque everywhere on the release's copy); texels past the rim take the rim's */
    for (y = 0; y < XBLA_REFL_CELL; y++)
        for (x = 0; x < XBLA_REFL_CELL; x++) {
            /* row y of the picture is the surface whose normal's y is (2 (y + 1/2)/N - 1): upwards, which the RSP's texture
             * generation takes as (ny + 1) / 4 down the texture */
            uint8_t *px = &o[((size_t)y * XBLA_REFL_CELL + x) * 4];
            float a = ((x + 0.5f) / XBLA_REFL_CELL) * 2.0f - 1.0f;
            float b = ((y + 0.5f) / XBLA_REFL_CELL) * 2.0f - 1.0f;
            const float d = a * a + b * b;
            float u, v, clear;

            if (d > 0.999f) {
                const float k = sqrtf(0.999f / d);
                a *= k;
                b *= k;
            }
            u = a * 0.5f + 0.5f;
            v = 0.5f - b * 0.5f;   /* Dab's lookup is 1/2 - ny / 2 */
            clear = 1.0f - reflSample(s, spot->w, spot->h, u, v, 3) / 255.0f;
            for (c = 0; c < 3; c++) {
                const float sp = reflSample(s, spot->w, spot->h, u, v, c) * (1.0f - clear) + 255.0f * clear;
                const float ld = reflSample(l, land->w, land->h, u, v, c);
                px[c] = (uint8_t)(sp * ld / 255.0f + 0.5f);
            }
            px[3] = 0xff;
        }
    free(s);
    free(l);
    /* a check by numbers: the spot map is black in the middle, so the centre should be dark and the rim the landscape's */
    sysLogPrintf(LOG_NOTE, "xblapics: reflection map baked (%dx%d spot x %dx%d landscape): centre rgb %d %d %d, top rim %d %d %d, bottom rim %d %d %d (D1018)",
                 spot->w, spot->h, land->w, land->h,
                 o[((size_t)128 * XBLA_REFL_CELL + 128) * 4], o[((size_t)128 * XBLA_REFL_CELL + 128) * 4 + 1], o[((size_t)128 * XBLA_REFL_CELL + 128) * 4 + 2],
                 o[((size_t)8 * XBLA_REFL_CELL + 128) * 4], o[((size_t)8 * XBLA_REFL_CELL + 128) * 4 + 1], o[((size_t)8 * XBLA_REFL_CELL + 128) * 4 + 2],
                 o[((size_t)247 * XBLA_REFL_CELL + 128) * 4], o[((size_t)247 * XBLA_REFL_CELL + 128) * 4 + 1], o[((size_t)247 * XBLA_REFL_CELL + 128) * 4 + 2]);
    out->w = out->h = XBLA_REFL_CELL;
    out->cls = XBLAPIC_OPAQUE;
    /* This generated image uses the RSP's texture coordinates, not mesh UVs. */
    return standFromPixels(o, XBLA_REFL_CELL, XBLA_REFL_CELL, 0, out);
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

/* ---------------------------------------------------------------------------
 * D933, Dab gebean.c:4321-4498: Rare's stand-in for art that was never made -
 * a flat magenta square of 16 texels or fewer a side, which the unfinished
 * release draws as it is (Jungle's fronds, five of Aztec's pictures, two of
 * Depot's). A cut-out one takes a real cut-out neighbour's picture; anything
 * else is painted the mean colour of its neighbours' pictures (grey with
 * none). A neighbour is a draw before or after one of its own under the same
 * vertex shader (the same kind of surface).
 * ------------------------------------------------------------------------- */
struct PicFacts { uint8_t done, ph, clear, ok; uint64_t sum[3], cnt; };

static const struct PicFacts *facts(struct PicFacts *f, const struct XbTex *texs, int ord)
{
    struct PicFacts *x = &f[ord];
    const struct XbTex *t = &texs[ord];
    uint8_t *px;
    size_t n, i, mag = 0;

    if (x->done)
        return x;
    x->done = 1;
    if (!t->gpu || (px = xbtexDecode(t->gpu, t->gpulen, t->fmt, t->w, t->h, t->swap, t->mips)) == NULL)
        return x;
    x->ok = 1;
    xbtfBleedCutout(px, (uint32_t)t->w, (uint32_t)t->h);   /* as Dab's beanDecodeTexture */
    n = (size_t)t->w * (size_t)t->h;
    for (i = 0; i < n; i++) {
        const int r = px[i * 4], g = px[i * 4 + 1], b = px[i * 4 + 2], a = px[i * 4 + 3];
        mag += r >= g + 0x40 && b >= g + 0x40 && (r > b ? r - b : b - r) < 0x30;
        x->clear |= a < 0x80;
        if (a >= 0x80) {
            x->sum[0] += (uint64_t)r;
            x->sum[1] += (uint64_t)g;
            x->sum[2] += (uint64_t)b;
            x->cnt++;
        }
    }
    x->ph = t->w > 0 && t->h > 0 && t->w <= 16 && t->h <= 16 && mag * 10 >= n * 9;
    free(px);
    return x;
}

/* Dab beanPlaceholderStandIn */
static int standIn(const struct XbDraw *d, uint32_t nd, const struct XbTex *texs, int ntex,
                   struct PicFacts *f, int t, int borrow)
{
    int best = -1, tested = 1, blended = 1, dir;
    int64_t bestdist = INT64_MAX, di, k;

    for (di = 0; di < (int64_t)nd; di++)
        if (d[di].tex == t) {
            tested &= d[di].atest != 0;
            blended &= d[di].blend != 0;
        }
    /* a blended placeholder takes the stand-in of the placeholder drawn
     * nearest it (Aztec's 53 by its 47) */
    if (!tested && blended && borrow) {
        for (di = 0; di < (int64_t)nd; di++) {
            if (d[di].tex != t)
                continue;
            for (k = 0; k < (int64_t)nd; k++) {
                const int ot = d[k].tex;
                const int64_t dist = k > di ? k - di : di - k;
                int st;
                if (ot == t || ot < 0 || ot >= ntex || dist >= bestdist || !d[k].atest)
                    continue;
                if (facts(f, texs, ot)->ph && (st = standIn(d, nd, texs, ntex, f, ot, 0)) >= 0) {
                    best = st;
                    bestdist = dist;
                }
            }
        }
        return best;
    }
    if (!tested)
        return -1;
    for (di = 0; di < (int64_t)nd; di++) {
        if (d[di].tex != t)
            continue;
        for (dir = -1; dir <= 1; dir += 2) {
            for (k = di + dir; k >= 0 && k < (int64_t)nd && d[k].vs == d[di].vs; k += dir) {
                const int nt = d[k].tex;
                const int64_t dist = k > di ? k - di : di - k;
                const struct PicFacts *x;
                if (nt == t || nt < 0 || nt >= ntex || !d[k].atest || dist >= bestdist)
                    continue;
                x = facts(f, texs, nt);
                if (x->ok && !x->ph && x->clear) {
                    best = nt;
                    bestdist = dist;
                    break;
                }
            }
        }
    }
    return best;
}

/* Dab beanPlaceholderColour */
static uint32_t paintOf(const struct XbDraw *d, uint32_t nd, const struct XbTex *texs, int ntex,
                        struct PicFacts *f, int t)
{
    uint64_t sum[3] = { 0, 0, 0 }, cnt = 0;
    uint8_t *used = (uint8_t *)calloc((size_t)ntex + 1, 1);
    int64_t di, k;
    int dir;

    if (!used)
        return 0x808080;
    for (di = 0; di < (int64_t)nd; di++) {
        if (d[di].tex != t)
            continue;
        for (dir = -1; dir <= 1; dir += 2) {
            for (k = di + dir; k >= 0 && k < (int64_t)nd && d[k].vs == d[di].vs; k += dir) {
                const int nt = d[k].tex;
                const struct PicFacts *x;
                if (nt == t || nt < 0 || nt >= ntex || used[nt])
                    continue;
                used[nt] = 1;
                x = facts(f, texs, nt);
                if (x->ok && !x->ph) {
                    sum[0] += x->sum[0];
                    sum[1] += x->sum[1];
                    sum[2] += x->sum[2];
                    cnt += x->cnt;
                    break;
                }
            }
        }
    }
    free(used);
    if (!cnt)
        return 0x808080;
    return (uint32_t)(sum[0] / cnt) << 16 | (uint32_t)(sum[1] / cnt) << 8 | (uint32_t)(sum[2] / cnt);
}

int xblaPicPlaceholder(const struct XbDraw *d, uint32_t nd, const struct XbTex *texs, int ntex, int ord,
                       int *standin, uint32_t *paint)
{
    struct PicFacts *f;
    int ph;

    *standin = -1;
    *paint = 0;
    if (ord < 0 || ord >= ntex || texs[ord].w > 16 || texs[ord].h > 16)
        return 0;
    f = (struct PicFacts *)calloc((size_t)ntex, sizeof(*f));
    if (!f)
        return 0;
    ph = facts(f, texs, ord)->ph;
    if (ph) {
        *standin = standIn(d, nd, texs, ntex, f, ord, 1);
        if (*standin < 0)
            *paint = paintOf(d, nd, texs, ntex, f, ord);
    }
    free(f);
    return ph;
}
