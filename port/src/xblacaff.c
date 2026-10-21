/*
 * Shared XBLA CAFF container reader + Xenos texture decoder (see
 * port/include/xblacaff.h). Extracted unchanged from xbla.c; oracle is
 * tools_pc/xbla/caff.py + x360tex.py.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xblacaff.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);

int xbcaffU32(const struct XbCaff *c, size_t o, uint32_t *out)
{
    if (o + 4 > c->len || o + 4 < o)
        return 0;
    *out = ((uint32_t)c->d[o] << 24) | ((uint32_t)c->d[o + 1] << 16) | ((uint32_t)c->d[o + 2] << 8) | c->d[o + 3];
    return 1;
}

void xbcaffFree(struct XbCaff *c)
{
    free(c->d);
    free(c->files);
    memset(c, 0, sizeof(*c));
}

int xbcaffOpen(struct XbCaff *c, const char *path)
{
    FILE *f;
    long sz;
    uint32_t hsize, namelen, sectsize, filesize, total, v, so[64], ss[64];
    size_t pos, data;
    uint32_t i;

    memset(c, 0, sizeof(*c));
    f = fopen(path, "rb");
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0x80 || sz > 0x40000000) {
        fclose(f);
        return 0;
    }
    c->d = (uint8_t *)malloc((size_t)sz);
    if (!c->d || fread(c->d, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        xbcaffFree(c);
        return 0;
    }
    fclose(f);
    c->len = (size_t)sz;
    if (memcmp(c->d, "CAFF", 4) != 0 || c->d[0x4a] != 0 || c->d[0x48] != 1)
        goto bad;
    if (!xbcaffU32(c, 0x14, &hsize) || !xbcaffU32(c, 0x1c, &c->na) || !xbcaffU32(c, 0x20, &c->nf) ||
        !xbcaffU32(c, 0x4c, &namelen) || !xbcaffU32(c, 0x50, &sectsize) || !xbcaffU32(c, 0x64, &filesize))
        goto bad;
    c->nsect = c->d[0x49];
    if (c->nsect > 64 || c->nf > 4000000 || c->na > 4000000)
        goto bad;
    pos = hsize;
    for (i = 0; i < c->nsect; i++) {
        if (!xbcaffU32(c, pos, &so[i]) || !xbcaffU32(c, pos + 9, &ss[i]))
            goto bad;
        pos += 0x21;
    }
    for (i = 0; i < c->nsect; i++) {
        size_t a = pos + so[i], e = a;
        while (e < c->len && c->d[e])
            e++;
        if (e >= c->len)
            goto bad;
        snprintf(c->sects[i].name, sizeof(c->sects[i].name), "%.31s", (const char *)c->d + a);
        c->sects[i].size = ss[i];
    }
    pos += namelen;
    if (!xbcaffU32(c, pos, &total))
        goto bad;
    c->namesTab = (uint32_t)(pos + 4);
    c->labels = (uint32_t)(pos + 4 + 4 * (size_t)c->na);
    c->labelsLen = total;
    pos = (size_t)c->labels + total;
    if (!xbcaffU32(c, pos, &v))
        goto bad;
    pos += 4 + (size_t)v;
    c->files = (struct XbFile *)calloc(c->nf ? c->nf : 1, sizeof(struct XbFile));
    if (!c->files)
        goto bad;
    for (i = 0; i < c->nf; i++) {
        if (pos + 14 > c->len)
            goto bad;
        xbcaffU32(c, pos, &c->files[i].name);
        xbcaffU32(c, pos + 4, &c->files[i].start);
        xbcaffU32(c, pos + 8, &c->files[i].size);
        c->files[i].sect = c->d[pos + 12];
        pos += 14;
    }
    data = (size_t)hsize + sectsize + filesize;
    for (i = 0; i < c->nsect; i++) {
        c->sects[i].off = data;
        data += c->sects[i].size;
    }
    return 1;
bad:
    xbcaffFree(c);
    return 0;
}

const char *xbcaffSectName(const struct XbCaff *c, uint32_t fi)
{
    uint8_t s = c->files[fi].sect;
    return (s >= 1 && s <= c->nsect) ? c->sects[s - 1].name : "";
}

/* Bounds-checked blob of file fi (NULL if outside the CAFF). */
const uint8_t *xbcaffBlob(const struct XbCaff *c, uint32_t fi, size_t *len)
{
    const struct XbFile *f = &c->files[fi];
    size_t o;
    if (f->sect < 1 || f->sect > c->nsect)
        return NULL;
    o = c->sects[f->sect - 1].off + f->start;
    if (o > c->len || (size_t)f->size > c->len - o)
        return NULL;
    *len = f->size;
    return c->d + o;
}

/* Asset name string for name index a, or NULL. */
const char *xbcaffName(const struct XbCaff *c, uint32_t a)
{
    uint32_t off;
    size_t p, e;
    if (a >= c->na || !xbcaffU32(c, (size_t)c->namesTab + 4 * (size_t)a, &off))
        return NULL;
    p = (size_t)c->labels + off;
    if (p >= c->len)
        return NULL;
    for (e = p; e < c->len && c->d[e]; e++)
        ;
    return e < c->len ? (const char *)c->d + p : NULL;
}


const uint8_t *xbcaffPool(const struct XbCaff *c, const char *sect, size_t *len)
{
    uint32_t i;
    for (i = 0; i < c->nf; i++)
        if (!strcmp(xbcaffSectName(c, i), sect))
            return xbcaffBlob(c, i, len);
    *len = 0;
    return NULL;
}

int xbtexNext(const struct XbCaff *c, uint32_t *cursor, struct XbTex *t)
{
    uint32_t i, j, pool = 0xffffffffu, k;
    for (i = 0; i < c->nf; i++)
        if (!strcmp(xbcaffSectName(c, i), ".gpu"))
            pool = i; /* the file's last .gpu entry */
    for (i = *cursor; i < c->nf; i++) {
        const uint8_t *h;
        size_t hl;
        const char *nm, *s;
        if (c->files[i].size != 112 || (h = xbcaffBlob(c, i, &hl)) == NULL || hl != 112 || memcmp(h, "texture\0", 8))
            continue;
        memset(t, 0, sizeof(*t));
        t->index = i;
        t->w = (h[0x24] << 8) | h[0x25];
        t->h = (h[0x26] << 8) | h[0x27];
        t->fmt = h[0x1b] & 0x3f;
        t->mips = h[0x30];
        t->swap = h[0x1a] & 1;
        for (j = i + 1; j < c->nf && j <= i + 2; j++)
            if (c->files[j].name == c->files[i].name && !strcmp(xbcaffSectName(c, j), ".gpu")) {
                t->gpu = xbcaffBlob(c, j, &t->gpulen);
                break;
            }
        if (!t->gpu && pool != 0xffffffffu) {
            size_t pl;
            const uint8_t *pg = xbcaffBlob(c, pool, &pl);
            uint32_t st = ((uint32_t)h[0x28] << 24) | (h[0x29] << 16) | (h[0x2a] << 8) | h[0x2b];
            uint32_t en = ((uint32_t)h[0x2c] << 24) | (h[0x2d] << 16) | (h[0x2e] << 8) | h[0x2f];
            if (pg && en > st && en <= pl) {
                t->gpu = pg + st;
                t->gpulen = en - st;
            }
        }
        nm = xbcaffName(c, c->files[i].name);
        if (!nm)
            snprintf(t->name, sizeof(t->name), "asset%u", (unsigned)c->files[i].name);
        else {
            s = nm;
            for (k = 0; nm[k]; k++)
                if (nm[k] == '/' || nm[k] == '\\')
                    s = nm + k + 1;
            snprintf(t->name, sizeof(t->name), "%s", s);
        }
        t->aname[0] = 0;
        if (c->files[i].name && (nm = xbcaffName(c, c->files[i].name - 1)) != NULL) {
            s = nm;
            for (k = 0; nm[k]; k++)
                if (nm[k] == '/' || nm[k] == '\\')
                    s = nm + k + 1;
            snprintf(t->aname, sizeof(t->aname), "%s", s);
        }
        *cursor = i + 1;
        return 1;
    }
    *cursor = c->nf;
    return 0;
}

/* ------------------------------------------------------------ Xenos decode */

static uint32_t xbToff(uint32_t x, uint32_t y, uint32_t w, uint32_t lb)
{
    uint32_t aw = (w + 31) & ~31u;
    uint32_t macro = (((y >> 5) * (aw >> 5) + (x >> 5)) << (lb + 7));
    uint32_t micro = ((x & 7) + ((y & 6) << 2)) << lb;
    uint32_t off = macro + ((micro & ~0xFu) << 1) + (micro & 0xF) + ((y & 8) << (3 + lb)) + ((y & 1) << 4);
    return ((off & ~0x1FFu) << 3) + ((y & 16) << 7) + ((off & 0x1C0) << 2) +
           (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (off & 0x3F);
}

/* Linearise a tiled surface of wb x hb elements of bpb bytes (zero-padded
 * when the source is short). out = wb*hb*bpb. */
static void xbUntile(const uint8_t *raw, size_t rawlen, int wb, int hb, int bpb, int dx, int dy, uint8_t *out)
{
    uint32_t lb = bpb == 4 ? 2 : bpb == 8 ? 3 : 4;
    int x, y;
    for (y = 0; y < hb; y++)
        for (x = 0; x < wb; x++) {
            size_t o = xbToff((uint32_t)(x + dx), (uint32_t)(y + dy), (uint32_t)(wb + dx), lb);
            uint8_t *dst = out + ((size_t)y * wb + x) * bpb;
            if (o + bpb <= rawlen)
                memcpy(dst, raw + o, bpb);
            else
                memset(dst, 0, bpb);
        }
}

static void xbC565(unsigned c, int *rgb)
{
    rgb[0] = (int)((c >> 11 & 31) * 255 / 31);
    rgb[1] = (int)((c >> 5 & 63) * 255 / 63);
    rgb[2] = (int)((c & 31) * 255 / 31);
}

/* One 8-byte colour block -> 16 RGBA texels (row-major 4x4). force4 = DXT3/5. */
static void xbDxtColor(const uint8_t *b, int force4, uint8_t *px /* 16*4 */)
{
    unsigned c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    uint32_t bits = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
    int pal[4][3], four = force4 || c0 > c1, i, k;
    xbC565(c0, pal[0]);
    xbC565(c1, pal[1]);
    for (k = 0; k < 3; k++) {
        if (four) {
            pal[2][k] = (2 * pal[0][k] + pal[1][k]) / 3;
            pal[3][k] = (pal[0][k] + 2 * pal[1][k]) / 3;
        } else {
            pal[2][k] = (pal[0][k] + pal[1][k]) / 2;
            pal[3][k] = 0;
        }
    }
    for (i = 0; i < 16; i++) {
        int s = (int)(bits >> (2 * i) & 3);
        px[i * 4 + 0] = (uint8_t)pal[s][0];
        px[i * 4 + 1] = (uint8_t)pal[s][1];
        px[i * 4 + 2] = (uint8_t)pal[s][2];
        px[i * 4 + 3] = (!four && s == 3) ? 0 : 255;
    }
}

static void xbDxt5Alpha(const uint8_t *al, uint8_t *out16)
{
    int a0 = al[0], a1 = al[1], tab[8], i;
    uint64_t bits = 0;
    tab[0] = a0;
    tab[1] = a1;
    for (i = 0; i < 6; i++)
        bits |= (uint64_t)al[2 + i] << (8 * i);
    if (a0 > a1) {
        for (i = 1; i < 7; i++)
            tab[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    } else {
        for (i = 1; i < 5; i++)
            tab[i + 1] = ((6 - i) * a0 + i * a1) / 5;
        tab[6] = 0;
        tab[7] = 255;
    }
    for (i = 0; i < 16; i++)
        out16[i] = (uint8_t)tab[(bits >> (3 * i)) & 7];
}

/* Returns malloc'd RGBA (w*h*4, top row first as stored) or NULL. */
uint8_t *xbtexDecode(const uint8_t *gpu, size_t glen, int fmt, int w, int h, int swap, int mips)
{
    uint8_t *raw = NULL, *rgba = NULL, *t = NULL;
    int dx = 0, dy = 0, bx, by, x, y;
    size_t i;

    raw = (uint8_t *)malloc(glen ? glen : 1);
    rgba = (uint8_t *)malloc((size_t)w * h * 4);
    if (!raw || !rgba)
        goto fail;
    memcpy(raw, gpu, glen);
    if (swap)
        for (i = 0; i + 1 < glen; i += 2) {
            uint8_t a = raw[i];
            raw[i] = raw[i + 1];
            raw[i + 1] = a;
        }
    if (mips > 1 && (w < h ? w : h) <= 16) {
        int step = fmt != XB_FMT_8888 ? 4 : 16;
        if (w > h)
            dy = step;
        else
            dx = step;
    }
    if (fmt == XB_FMT_8888) {
        t = (uint8_t *)malloc((size_t)w * h * 4);
        if (!t)
            goto fail;
        xbUntile(raw, glen, w, h, 4, dx, dy, t);
        for (i = 0; i < (size_t)w * h; i++) {
            const uint8_t *s = t + i * 4;
            uint8_t *d = rgba + i * 4;
            if (!swap) {
                d[0] = s[1]; d[1] = s[2]; d[2] = s[3]; d[3] = s[0];
            } else {
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
            }
        }
    } else if (fmt == XB_FMT_DXT1 || fmt == XB_FMT_DXT3 || fmt == XB_FMT_DXT5) {
        int bpb = fmt == XB_FMT_DXT1 ? 8 : 16;
        bx = (w + 3) / 4;
        by = (h + 3) / 4;
        t = (uint8_t *)malloc((size_t)bx * by * bpb);
        if (!t)
            goto fail;
        xbUntile(raw, glen, bx, by, bpb, dx, dy, t);
        for (y = 0; y < by; y++)
            for (x = 0; x < bx; x++) {
                const uint8_t *b = t + ((size_t)y * bx + x) * bpb;
                uint8_t px[64], al[16];
                int k;
                if (fmt == XB_FMT_DXT1) {
                    xbDxtColor(b, 0, px);
                } else {
                    xbDxtColor(b + 8, 1, px);
                    if (fmt == XB_FMT_DXT3)
                        for (k = 0; k < 16; k++)
                            al[k] = (uint8_t)(((b[k / 2] >> (4 * (k % 2))) & 15) * 17);
                    else
                        xbDxt5Alpha(b, al);
                    for (k = 0; k < 16; k++)
                        px[k * 4 + 3] = al[k];
                }
                for (k = 0; k < 16; k++) {
                    int ox = x * 4 + (k & 3), oy = y * 4 + (k >> 2);
                    if (ox < w && oy < h)
                        memcpy(rgba + ((size_t)oy * w + ox) * 4, px + k * 4, 4);
                }
            }
    } else
        goto fail;
    free(raw);
    free(t);
    return rgba;
fail:
    free(raw);
    free(t);
    free(rgba);
    return NULL;
}

