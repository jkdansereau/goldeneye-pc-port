/*
 * GoldenEye XBLA HD texture importer (see port/include/xbla.h).
 *
 * Decodes the XBLA "new" textures named by the generated table xblamap.h
 * (tools_pc/xbla/gen_xblamap.py) into mods/xbla/textures/<texnum>.png. The
 * CAFF container and Xenos texture layouts are a C port of our own
 * tools_pc/xbla/caff.py + x360tex.py; the format knowledge originates from
 * Dab's perfect-dark-dabs-mod notes (MIT; see NOTICE). No game data is
 * embedded: only the texnum -> (asset, ordinal, orientation) table.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#define XB_MKDIR(p) _mkdir(p)
#else
#define XB_MKDIR(p) mkdir(p, 0777)
#endif

#include "realzlib.h"  /* host zlib; src/game/zlib.h is the N64 stub */
#include "system.h"
#include "config.h"
#include "xbla.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);
extern unsigned long strtoul(const char *s, char **end, int base);

#include "xblamap.h"

#define XB_ADDED "added-content"
#define XB_PACK "xbla"
#define XB_OUT "mods/xbla/textures"
#define XB_STAMP "mods/xbla/textures/.xbla-stamp"
#define XB_MAXDIM 4096

/* ------------------------------------------------------------------ CAFF */

struct XbSect { char name[32]; size_t off, size; };
struct XbFile { uint32_t name, start, size; uint8_t sect; };
struct XbCaff {
    uint8_t *d;
    size_t len;
    uint32_t na, nf, nsect;
    uint32_t namesTab, labels, labelsLen;
    struct XbSect sects[64];
    struct XbFile *files;
};

static int u32at(const struct XbCaff *c, size_t o, uint32_t *out)
{
    if (o + 4 > c->len || o + 4 < o)
        return 0;
    *out = ((uint32_t)c->d[o] << 24) | ((uint32_t)c->d[o + 1] << 16) | ((uint32_t)c->d[o + 2] << 8) | c->d[o + 3];
    return 1;
}

static void caffFree(struct XbCaff *c)
{
    free(c->d);
    free(c->files);
    memset(c, 0, sizeof(*c));
}

static int caffOpen(struct XbCaff *c, const char *path)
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
        caffFree(c);
        return 0;
    }
    fclose(f);
    c->len = (size_t)sz;
    if (memcmp(c->d, "CAFF", 4) != 0 || c->d[0x4a] != 0 || c->d[0x48] != 1)
        goto bad;
    if (!u32at(c, 0x14, &hsize) || !u32at(c, 0x1c, &c->na) || !u32at(c, 0x20, &c->nf) ||
        !u32at(c, 0x4c, &namelen) || !u32at(c, 0x50, &sectsize) || !u32at(c, 0x64, &filesize))
        goto bad;
    c->nsect = c->d[0x49];
    if (c->nsect > 64 || c->nf > 4000000 || c->na > 4000000)
        goto bad;
    pos = hsize;
    for (i = 0; i < c->nsect; i++) {
        if (!u32at(c, pos, &so[i]) || !u32at(c, pos + 9, &ss[i]))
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
    if (!u32at(c, pos, &total))
        goto bad;
    c->namesTab = (uint32_t)(pos + 4);
    c->labels = (uint32_t)(pos + 4 + 4 * (size_t)c->na);
    c->labelsLen = total;
    pos = (size_t)c->labels + total;
    if (!u32at(c, pos, &v))
        goto bad;
    pos += 4 + (size_t)v;
    c->files = (struct XbFile *)calloc(c->nf ? c->nf : 1, sizeof(struct XbFile));
    if (!c->files)
        goto bad;
    for (i = 0; i < c->nf; i++) {
        if (pos + 14 > c->len)
            goto bad;
        u32at(c, pos, &c->files[i].name);
        u32at(c, pos + 4, &c->files[i].start);
        u32at(c, pos + 8, &c->files[i].size);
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
    caffFree(c);
    return 0;
}

static const char *caffSectName(const struct XbCaff *c, uint32_t fi)
{
    uint8_t s = c->files[fi].sect;
    return (s >= 1 && s <= c->nsect) ? c->sects[s - 1].name : "";
}

/* Bounds-checked blob of file fi (NULL if outside the CAFF). */
static const uint8_t *caffBlob(const struct XbCaff *c, uint32_t fi, size_t *len)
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
static const char *caffName(const struct XbCaff *c, uint32_t a)
{
    uint32_t off;
    size_t p, e;
    if (a >= c->na || !u32at(c, (size_t)c->namesTab + 4 * (size_t)a, &off))
        return NULL;
    p = (size_t)c->labels + off;
    if (p >= c->len)
        return NULL;
    for (e = p; e < c->len && c->d[e]; e++)
        ;
    return e < c->len ? (const char *)c->d + p : NULL;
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

#define XB_FMT_8888 6
#define XB_FMT_DXT1 0x12
#define XB_FMT_DXT3 0x13
#define XB_FMT_DXT5 0x14

/* Returns malloc'd RGBA (w*h*4, top row first as stored) or NULL. */
static uint8_t *xbDecode(const uint8_t *gpu, size_t glen, int fmt, int w, int h, int swap, int mips)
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

/* orient: transform of the XBLA image giving the N64 image -- bit2 transpose
 * first, then bit0 flip vertical, bit1 flip horizontal. Returns a new image
 * (malloc'd) and its size. */
static uint8_t *xbOrient(const uint8_t *src, int w, int h, int orient, int *ow, int *oh)
{
    int nw = (orient & 4) ? h : w, nh = (orient & 4) ? w : h, x, y;
    uint8_t *dst = (uint8_t *)malloc((size_t)nw * nh * 4);
    if (!dst)
        return NULL;
    for (y = 0; y < nh; y++)
        for (x = 0; x < nw; x++) {
            int sx = x, sy = y;
            if (orient & 2)
                sx = nw - 1 - sx;
            if (orient & 1)
                sy = nh - 1 - sy;
            if (orient & 4) {
                int tmp = sx;
                sx = sy;
                sy = tmp;
            }
            memcpy(dst + ((size_t)y * nw + x) * 4, src + ((size_t)sy * w + sx) * 4, 4);
        }
    *ow = nw;
    *oh = nh;
    return dst;
}

/* ------------------------------------------------------------------ PNG out */

static void pngU32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static int pngChunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
    uint8_t hdr[8], crc[4];
    uint32_t c;
    pngU32(hdr, len);
    memcpy(hdr + 4, type, 4);
    c = (uint32_t)crc32(0L, (const Bytef *)type, 4);
    if (len)
        c = (uint32_t)crc32(c, data, len);
    pngU32(crc, c);
    return fwrite(hdr, 1, 8, f) == 8 && (!len || fwrite(data, 1, len, f) == len) && fwrite(crc, 1, 4, f) == 4;
}

/* RGBA -> PNG (RGB colour type when fully opaque). Writes to tmp then renames. */
static int xbWritePng(const char *path, const uint8_t *rgba, int w, int h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    size_t n = (size_t)w * h, i, bpp, rowb;
    int opaque = 1, y, ok = 0;
    uint8_t ihdr[13], *raw = NULL, *z = NULL;
    uLongf zlen;
    FILE *f;
    char tmp[700];

    for (i = 0; i < n; i++)
        if (rgba[i * 4 + 3] != 255) {
            opaque = 0;
            break;
        }
    bpp = opaque ? 3 : 4;
    rowb = 1 + (size_t)w * bpp;
    raw = (uint8_t *)malloc(rowb * h);
    zlen = compressBound((uLong)(rowb * h));
    z = (uint8_t *)malloc(zlen);
    if (!raw || !z)
        goto done;
    for (y = 0; y < h; y++) {
        uint8_t *r = raw + rowb * y;
        const uint8_t *s = rgba + (size_t)y * w * 4;
        int x;
        *r++ = 0;
        for (x = 0; x < w; x++, s += 4) {
            *r++ = s[0]; *r++ = s[1]; *r++ = s[2];
            if (!opaque)
                *r++ = s[3];
        }
    }
    if (compress2(z, &zlen, raw, (uLong)(rowb * h), 6) != Z_OK)
        goto done;
    pngU32(ihdr, (uint32_t)w);
    pngU32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8; ihdr[9] = opaque ? 2 : 6; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f)
        goto done;
    ok = fwrite(sig, 1, 8, f) == 8 && pngChunk(f, "IHDR", ihdr, 13) && pngChunk(f, "IDAT", z, (uint32_t)zlen) &&
         pngChunk(f, "IEND", NULL, 0);
    if (fclose(f) != 0)
        ok = 0;
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
    } else
        remove(tmp);
done:
    free(raw);
    free(z);
    return ok;
}

/* ------------------------------------------------------------ folder logic */

static char g_added[300];   /* chosen added-content dir */
static char g_files[700];   /* <dump>/files */

static int isDir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && (st.st_mode & S_IFDIR);
}

static int dumpAt(const char *base)
{
    char a[760], b[760];
    size_t n = strlen(base);
    snprintf(a, sizeof(a), "%s/files/new", base);
    snprintf(b, sizeof(b), "%s/files/original", base);
    if (isDir(a) && isDir(b)) {
        snprintf(g_files, sizeof(g_files), "%s/files", base);
        return 1;
    }
    snprintf(a, sizeof(a), "%s/new", base);
    snprintf(b, sizeof(b), "%s/original", base);
    if (n >= 5 && !strcmp(base + n - 5, "files") && isDir(a) && isDir(b)) {
        snprintf(g_files, sizeof(g_files), "%s", base);
        return 1;
    }
    return 0;
}

/* Search base and up to two directory levels below it. */
static int findDump(const char *base, int depth, int *archives)
{
    DIR *d;
    struct dirent *de;
    if (dumpAt(base))
        return 1;
    d = opendir(base);
    if (!d)
        return 0;
    while ((de = readdir(d)) != NULL) {
        const char *fn = de->d_name, *dot;
        char sub[760];
        if (fn[0] == '.')
            continue;
        dot = strrchr(fn, '.');
        if (dot && (!strcmp(dot, ".7z") || !strcmp(dot, ".zip") || !strcmp(dot, ".rar") || !strcmp(dot, ".gz")))
            (*archives)++;
        if (depth >= 2)
            continue;
        snprintf(sub, sizeof(sub), "%s/%s", base, fn);
        if (isDir(sub) && findDump(sub, depth + 1, archives)) {
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
}

static int ensureDir(const char *p)
{
    if (isDir(p))
        return 1;
    return XB_MKDIR(p) == 0 || isDir(p);
}

static void writeReadme(const char *dir)
{
    char p[400];
    FILE *f;
    snprintf(p, sizeof(p), "%s/WHAT GOES HERE.txt", dir);
    f = fopen(p, "rb");
    if (f) {
        fclose(f);
        return;
    }
    f = fopen(p, "wb");
    if (!f)
        return;
    fputs("Optional HD textures from your own copy of GoldenEye 007 (Xbox Live Arcade).\r\n\r\n"
          "Put the UNPACKED game folder (the one named \"Bean\", containing default.xex and a\r\n"
          "files folder with \"new\" and \"original\" inside) here. It is found up to two folders\r\n"
          "deep, so added-content\\Bean and added-content\\something\\Bean both work.\r\n"
          "Archives (.7z, .zip, .rar) are not read: unpack them first.\r\n\r\n"
          "Then set Video.TexturePack = xbla in ge007.ini and start the game. The first start\r\n"
          "converts the textures into mods\\xbla\\textures (a few seconds); later starts reuse\r\n"
          "that cache until the files change. Nothing is uploaded or shipped, and nothing\r\n"
          "happens at all unless you select the xbla pack.\r\n", f);
    fclose(f);
}

struct PackProbe { char val[128]; };

static void probeCb(const char *key, int type, void *ptr, double min, double max, double step,
                    const char *label, const char *const *enumNames, void *ctx)
{
    (void)min; (void)max; (void)step; (void)label; (void)enumNames;
    if (type == CONFIG_OPT_STR && ptr && !strcmp(key, "Video.TexturePack")) {
        struct PackProbe *pp = (struct PackProbe *)ctx;
        snprintf(pp->val, sizeof(pp->val), "%.127s", (const char *)ptr);
    }
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    while (n--) {
        h ^= *b++;
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t dumpSignature(int *missing)
{
    uint64_t h = 1469598103934665603ULL;
    int i;
    *missing = 0;
    for (i = 0; i < XBLA_MAP_PATHS; i++) {
        char p[900];
        struct stat st;
        long long sz = -1;
        snprintf(p, sizeof(p), "%s/new/%s/default.bin", g_files, xblaMapPaths[i]);
        if (stat(p, &st) == 0)
            sz = (long long)st.st_size;
        else
            (*missing)++;
        h = fnv(h, &sz, sizeof(sz));
    }
    return h;
}

static void clearCache(void)
{
    DIR *d = opendir(XB_OUT);
    struct dirent *de;
    if (!d)
        return;
    while ((de = readdir(d)) != NULL) {
        const char *fn = de->d_name;
        size_t n = strlen(fn);
        char p[400];
        if (n >= 8 && !strcmp(fn + n - 4, ".png") && fn[0] >= '0' && fn[0] <= '9') {
            snprintf(p, sizeof(p), "%s/%s", XB_OUT, fn);
            remove(p);
        }
    }
    closedir(d);
}

struct XbStats { int converted, nofile, badcaff, noord, badhash, nodata, badfmt, baddim, werr, alpha, notlarger; };

static void convertPath(int pi, int r0, int r1, struct XbStats *st)
{
    char p[900];
    struct XbCaff c;
    uint32_t *texFile = NULL;
    int ntex = 0, r;
    uint32_t i, pool = 0xffffffffu;

    snprintf(p, sizeof(p), "%s/new/%s/default.bin", g_files, xblaMapPaths[pi]);
    if (!caffOpen(&c, p)) {
        FILE *f = fopen(p, "rb");
        if (f) {
            fclose(f);
            st->badcaff += r1 - r0;
        } else
            st->nofile += r1 - r0;
        return;
    }
    texFile = (uint32_t *)malloc((c.nf ? c.nf : 1) * sizeof(uint32_t));
    if (!texFile) {
        caffFree(&c);
        st->badcaff += r1 - r0;
        return;
    }
    for (i = 0; i < c.nf; i++) {
        const uint8_t *b;
        size_t bl;
        if (!strcmp(caffSectName(&c, i), ".gpu"))
            pool = i;
        if (c.files[i].size == 112 && (b = caffBlob(&c, i, &bl)) != NULL && bl == 112 && !memcmp(b, "texture\0", 8))
            texFile[ntex++] = i;
    }
    for (r = r0; r < r1; r++) {
        const struct XblaMapRow *row = &xblaMap[r];
        const uint8_t *h, *gpu = NULL;
        size_t hl, gl = 0;
        uint32_t fi, j, start, end;
        int w, hh, fmt, mips, swap, ow, oh, k;
        uint8_t *img, *out;
        const char *nm, *us;
        char fn[400], anm[24];
        if (row->ord >= ntex) { st->noord++; continue; }
        fi = texFile[row->ord];
        h = caffBlob(&c, fi, &hl);
        nm = caffName(&c, c.files[fi].name);
        /* nameless pool entries: the tools label them "asset<name index>" (x360tex.read_textures) */
        if (!nm) {
            snprintf(anm, sizeof(anm), "asset%u", (unsigned)c.files[fi].name);
            nm = anm;
        }
        /* Dump-build guard: most texture names are "_0x<hash>"; the few plain
         * names ("asset4", "texture pairs") are guarded by the CRC32 of the
         * name instead (gen_xblamap.py emits the same value). */
        us = nm ? strstr(nm, "_0x") : NULL;
        if (!nm || (us ? (uint32_t)strtoul(us + 3, NULL, 16)
                       : (uint32_t)crc32(0L, (const Bytef *)nm, (uInt)strlen(nm))) != row->hash) {
            st->badhash++;
            continue;
        }
        w = (h[0x24] << 8) | h[0x25];
        hh = (h[0x26] << 8) | h[0x27];
        fmt = h[0x1b] & 0x3f;
        mips = h[0x30];
        swap = h[0x1a] & 1;
        for (j = fi + 1; j < c.nf && j <= fi + 2; j++)
            if (c.files[j].name == c.files[fi].name && !strcmp(caffSectName(&c, j), ".gpu")) {
                gpu = caffBlob(&c, j, &gl);
                break;
            }
        if (!gpu && pool != 0xffffffffu) {
            size_t pl;
            const uint8_t *pg = caffBlob(&c, pool, &pl);
            start = ((uint32_t)h[0x28] << 24) | (h[0x29] << 16) | (h[0x2a] << 8) | h[0x2b];
            end = ((uint32_t)h[0x2c] << 24) | (h[0x2d] << 16) | (h[0x2e] << 8) | h[0x2f];
            if (pg && end > start && end <= pl) {
                gpu = pg + start;
                gl = end - start;
            }
        }
        if (!gpu) { st->nodata++; continue; }
        /* safety net: only genuine HD replacements (strictly larger than the N64 original) */
        if ((long)w * hh <= (long)row->n64w * row->n64h) { st->notlarger++; continue; }
        if (w < 1 || hh < 1 || w > XB_MAXDIM || hh > XB_MAXDIM) { st->baddim++; continue; }
        if (fmt != XB_FMT_8888 && fmt != XB_FMT_DXT1 && fmt != XB_FMT_DXT3 && fmt != XB_FMT_DXT5) { st->badfmt++; continue; }
        img = xbDecode(gpu, gl, fmt, w, hh, swap, mips);
        if (!img) { st->badfmt++; continue; }
        out = xbOrient(img, w, hh, row->orient, &ow, &oh);
        free(img);
        if (!out) { st->badfmt++; continue; }
        for (k = 0; k < ow * oh; k++)
            if (out[k * 4 + 3] != 255) { st->alpha++; break; }
        snprintf(fn, sizeof(fn), XB_OUT "/%04d.png", row->texnum);
        if (xbWritePng(fn, out, ow, oh))
            st->converted++;
        else
            st->werr++;
        free(out);
    }
    free(texFile);
    caffFree(&c);
}

void xblaInit(void)
{
    struct PackProbe pp;
    int archives = 0, found = 0, missing = 0;
    uint64_t sig;
    char want[160], have[160];
    FILE *f;

    pp.val[0] = 0;
    configForEachOption(probeCb, &pp);

    /* Experimental (parked 2026-10-13): nothing happens, not even the
     * added-content/ folder, unless the ini selects the xbla pack. */
    if (strcmp(pp.val, XB_PACK) != 0) {
        sysLogPrintf(LOG_INFO, "xbla: experimental importer off (Video.TexturePack=xbla in the ini turns it on)");
        return;
    }

    /* added-content/ beside the exe (the working dir); data/ as the fallback
     * when that is not writable. */
    snprintf(g_added, sizeof(g_added), "%s", XB_ADDED);
    if (!ensureDir(g_added)) {
        snprintf(g_added, sizeof(g_added), "data/%s", XB_ADDED);
        if (!ensureDir(g_added)) {
            sysLogPrintf(LOG_WARNING, "xbla: cannot create '%s'; importer off", XB_ADDED);
            return;
        }
        sysLogPrintf(LOG_INFO, "xbla: using fallback folder '%s'", g_added);
    }
    writeReadme(g_added);

    found = findDump(g_added, 0, &archives);
    if (!found) {
        if (!strcmp(pp.val, XB_PACK))
            sysLogPrintf(LOG_WARNING, "xbla: Video.TexturePack=xbla but no XBLA dump (files/new + files/original) found in '%s'%s",
                         g_added, archives ? "; archives found there must be unpacked first" : "");
        else if (archives)
            sysLogPrintf(LOG_INFO, "xbla: archive(s) in '%s' are not read; unpack them first", g_added);
        return;
    }
    if (strcmp(pp.val, XB_PACK) != 0) {
        sysLogPrintf(LOG_INFO, "xbla: dump found at '%s'; set Video.TexturePack=xbla to use it", g_files);
        return;
    }

    sig = dumpSignature(&missing);
    snprintf(want, sizeof(want), "xbla-import 1 map=%08x dump=%016llx", XBLA_MAP_HASH, (unsigned long long)sig);
    have[0] = 0;
    f = fopen(XB_STAMP, "rb");
    if (f) {
        size_t n = fread(have, 1, sizeof(have) - 1, f);
        have[n] = 0;
        fclose(f);
        while (n && (have[n - 1] == '\n' || have[n - 1] == '\r'))
            have[--n] = 0;
    }
    if (!strcmp(have, want)) {
        sysLogPrintf(LOG_INFO, "xbla: dump at '%s', cache hit (%d mapped rows, %d CAFF files missing)",
                     g_files, XBLA_MAP_ROWS, missing);
        return;
    }

    {
        struct XbStats st;
        int r = 0, pi;
        clock_t t0 = clock();
        memset(&st, 0, sizeof(st));
        if (!ensureDir("mods") || !ensureDir("mods/xbla") || !ensureDir(XB_OUT)) {
            sysLogPrintf(LOG_WARNING, "xbla: cannot create '%s'", XB_OUT);
            return;
        }
        remove(XB_STAMP);
        clearCache();
        while (r < XBLA_MAP_ROWS) {
            int r1 = r;
            pi = xblaMap[r].path;
            while (r1 < XBLA_MAP_ROWS && xblaMap[r1].path == pi)
                r1++;
            convertPath(pi, r, r1, &st);
            r = r1;
        }
        f = fopen(XB_STAMP, "wb");
        if (f) {
            fprintf(f, "%s\n", want);
            fclose(f);
        }
        sysLogPrintf(LOG_INFO,
                     "xbla: dump at '%s': %d mapped rows, converted %d (%d with alpha), skipped %d "
                     "(no file %d, bad caff %d, no ordinal %d, hash mismatch %d, no texel data %d, "
                     "format/decode %d, size %d, write %d, not larger %d) in %d ms -> %s",
                     g_files, XBLA_MAP_ROWS, st.converted, st.alpha, XBLA_MAP_ROWS - st.converted,
                     st.nofile, st.badcaff, st.noord, st.badhash, st.nodata, st.badfmt, st.baddim, st.werr, st.notlarger,
                     (int)((clock() - t0) * 1000 / CLOCKS_PER_SEC), XB_OUT);
    }
}
