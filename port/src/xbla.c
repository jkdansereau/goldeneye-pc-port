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
#include "platform.h"
#include "system.h"
#include "config.h"
#include "portaddr.h"
#include "xbla.h"
#include "xblaprops.h"
#include "xblacaff.h"
#include "xblaarchive.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);
extern unsigned long strtoul(const char *s, char **end, int base);
extern char *getenv(const char *name);

#include "xblamap.h"

#define XB_ADDED "added-content"
#define XB_PACK "xbla"
#define XB_OUT "mods/xbla/textures"
#define XB_STAMP "mods/xbla/textures/.xbla-stamp"
#define XB_MAXDIM 4096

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

static int  g_initRan;              /* xblaInit() has searched for the dump */
static int  cfgXblaHd = 0;          /* Mod.XblaHd (D914): HD level + props when a dump is found.
                                 * G1 / D1126: default OFF as of v0.7.0 -- both presets now leave it 0,
                                 * and the loader early-outs before it even searches for a dump (see
                                 * xblaInit). Opt in with Mod.XblaHd = 1 in ge007.ini. D1161 amended the
                                 * "ini-only, no options-overlay row" part: the F10 row now exists, but
                                 * only while the key is on, so a player who opted in can see it and turn
                                 * it off, and a default install still shows nothing. */
static int  cfgXblaChars = 0;       /* Mod.XblaChars: HD characters (D944-D949), off until seen by eye */
static int  cfgXblaGuns = 1;        /* Mod.XblaGuns: HD first-person guns (D1002), with the HD setting */
static char cfgXblaDump[512];       /* Mod.XblaDump: dump folder; empty = added-content/ */

PD_CONSTRUCTOR static void xblaConfigInit(void)
{
    configRegisterInt("Mod.XblaHd", &cfgXblaHd, 0, 1);
    configRegisterInt("Mod.XblaChars", &cfgXblaChars, 0, 1);
    configRegisterInt("Mod.XblaGuns", &cfgXblaGuns, 0, 1);
    configRegisterString("Mod.XblaDump", cfgXblaDump, sizeof(cfgXblaDump));
}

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

/* E1: .7z archives met while searching, to be looked into when no folder holds the dump */
#define XB_MAXARCHIVES 8
static char g_archive7z[XB_MAXARCHIVES][760];
static int g_nArchive7z;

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
        snprintf(sub, sizeof(sub), "%s/%s", base, fn);
        if (dot && (!strcmp(dot, ".7z") || !strcmp(dot, ".zip") || !strcmp(dot, ".rar") || !strcmp(dot, ".gz")))
            (*archives)++;
        if (dot && !strcmp(dot, ".7z") && g_nArchive7z < XB_MAXARCHIVES)   /* E1: looked into once the folders fail */
            snprintf(g_archive7z[g_nArchive7z++], sizeof(g_archive7z[0]), "%s", sub);
        if (depth >= 2)
            continue;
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

/* D1160: two claims in this text were false when it was checked against the tree --
 * ".7z ... are not read" (xblaArchiveIsSupported + unpackAndFind read it, and findDump
 * collects .7z candidates) and "Options > Video > XBLA HD level, on by default" (D1126
 * removed the overlay row and made both presets 0). The text is only written for new
 * installs: writeReadme bails out if the file already exists, so an existing added-content/
 * folder keeps whatever it was given. */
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
          "A .7z is read for you: it is unpacked once into data\\xbla-cache and reused.\r\n"
          ".zip and .rar are not read: unpack them first.\r\n\r\n"
          "Then set Video.TexturePack = xbla in ge007.ini and start the game. The first start\r\n"
          "converts the textures into mods\\xbla\\textures (a few seconds); later starts reuse\r\n"
          "that cache until the files change. Nothing is uploaded or shipped, and nothing\r\n"
          "happens at all unless you select the xbla pack.\r\n\r\n"
          "The HD levels and objects are a separate setting: Mod.XblaHd = 1 in ge007.ini. It is\r\n"
          "OFF by default; once it is on, an 'XBLA HD textures' row appears in the PC options\r\n"
          "(F10) so you can see it and switch it back off. Either way it\r\n"
          "applies on the next start. Mod.XblaDump in ge007.ini can point at a dump elsewhere.\r\n", f);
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
    if (!xbcaffOpen(&c, p)) {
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
        xbcaffFree(&c);
        st->badcaff += r1 - r0;
        return;
    }
    for (i = 0; i < c.nf; i++) {
        const uint8_t *b;
        size_t bl;
        if (!strcmp(xbcaffSectName(&c, i), ".gpu"))
            pool = i;
        if (c.files[i].size == 112 && (b = xbcaffBlob(&c, i, &bl)) != NULL && bl == 112 && !memcmp(b, "texture\0", 8))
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
        h = xbcaffBlob(&c, fi, &hl);
        nm = xbcaffName(&c, c.files[fi].name);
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
            if (c.files[j].name == c.files[fi].name && !strcmp(xbcaffSectName(&c, j), ".gpu")) {
                gpu = xbcaffBlob(&c, j, &gl);
                break;
            }
        if (!gpu && pool != 0xffffffffu) {
            size_t pl;
            const uint8_t *pg = xbcaffBlob(&c, pool, &pl);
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
        img = xbtexDecode(gpu, gl, fmt, w, hh, swap, mips);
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
    xbcaffFree(&c);
}

/* E1: the part of the release the HD layer and the importer read - files/new and files/original (not the hit
 * files), and default.xex, whose environment table the release fog reads. */
static int wantEntry(const char *name, void *arg)
{
    char lower[600];
    size_t i;
    (void)arg;
    for (i = 0; name[i] && i + 1 < sizeof(lower); i++)
        lower[i] = name[i] == '\\' ? '/' : (name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] + 32) : name[i]);
    lower[i] = 0;
    if (strstr(lower, "_hits/"))
        return 0;
    return strstr(lower, "files/new/") != NULL || strstr(lower, "files/original/") != NULL || strstr(lower, "default.xex") != NULL;
}

/* E1 (Dab gebean.c:1856-1930, the same shape): unpack the release's .7z once into data/xbla-cache/<name>/ and find the
 * dump there, so every loader reads the ordinary folder it always did. A marker stamped with the archive's size and
 * time says the cache is current; a changed archive unpacks again. The first start reads the whole archive (it is one
 * solid block, decoded in order; minutes for the 740MB release), later starts do not touch it. */
static int unpackAndFind(const char *archive)
{
    char cache[420], marker[460], want[160], have[160], name[200];
    const char *base = strrchr(archive, '/'), *bs = strrchr(archive, '\\'), *dot;
    struct stat st;
    FILE *f;
    int dummy = 0, written;
    clock_t t0;

    if (bs && (!base || bs > base))
        base = bs;
    base = base ? base + 1 : archive;
    snprintf(name, sizeof(name), "%s", base);
    dot = strrchr(name, '.');
    if (dot)
        name[dot - name] = 0;
    if (stat(archive, &st) != 0)
        return 0;
    snprintf(cache, sizeof(cache), "data/xbla-cache/%s", name);
    snprintf(marker, sizeof(marker), "%s/.unpacked", cache);
    snprintf(want, sizeof(want), "xbla-unpack 1 size=%lld mtime=%lld", (long long)st.st_size, (long long)st.st_mtime);
    have[0] = 0;
    f = fopen(marker, "rb");
    if (f) {
        size_t n = fread(have, 1, sizeof(have) - 1, f);
        have[n] = 0;
        fclose(f);
        while (n && (have[n - 1] == '\n' || have[n - 1] == '\r'))
            have[--n] = 0;
    }
    if (!strcmp(have, want) && findDump(cache, 0, &dummy)) {
        sysLogPrintf(LOG_INFO, "xbla: '%s' already unpacked in '%s'", archive, cache);
        return 1;
    }
    sysLogPrintf(LOG_INFO, "xbla: unpacking '%s' into '%s' (first start only; the archive is read once, in order)", archive, cache);
    remove(marker);
    t0 = clock();
    written = xblaArchiveExtractMatching(archive, cache, wantEntry, NULL);
    if (written <= 0) {
        sysLogPrintf(LOG_WARNING, "xbla: could not unpack '%s' (%d files written)", archive, written);
        return 0;
    }
    sysLogPrintf(LOG_INFO, "xbla: unpacked %d files from '%s' in %d s", written, archive, (int)((clock() - t0) / CLOCKS_PER_SEC));
    f = fopen(marker, "wb");
    if (f) {
        fprintf(f, "%s\n", want);
        fclose(f);
    }
    dummy = 0;
    return findDump(cache, 0, &dummy);
}

void xblaInit(void)
{
    struct PackProbe pp;
    int archives = 0, found = 0, missing = 0, importer, ai;
    uint64_t sig;
    char want[160], have[160];
    FILE *f;

    g_initRan = 1;
    pp.val[0] = 0;
    configForEachOption(probeCb, &pp);

    /* Experimental (parked 2026-10-13): nothing happens, not even the
     * added-content/ folder, unless the ini selects the xbla pack or the HD
     * layer (D997: the HD layer needs the dump search too; the early return
     * left Mod.XblaDump unread, so only GE_XBLADUMP found a dump). */
    importer = strcmp(pp.val, XB_PACK) == 0;
    if (!importer && !cfgXblaHd && !cfgXblaChars) {
        sysLogPrintf(LOG_INFO, "xbla: experimental importer off (Video.TexturePack=xbla in the ini turns it on)");
        return;
    }

    /* added-content/ beside the exe (the working dir); data/ as the fallback
     * when that is not writable. The HD layer alone only searches them. */
    snprintf(g_added, sizeof(g_added), "%s", XB_ADDED);
    if (!importer) {
        if (!isDir(g_added))
            snprintf(g_added, sizeof(g_added), "data/%s", XB_ADDED);
    } else if (!ensureDir(g_added)) {
        snprintf(g_added, sizeof(g_added), "data/%s", XB_ADDED);
        if (!ensureDir(g_added)) {
            sysLogPrintf(LOG_WARNING, "xbla: cannot create '%s'; importer off", XB_ADDED);
            return;
        }
        sysLogPrintf(LOG_INFO, "xbla: using fallback folder '%s'", g_added);
    }
    if (importer)
        writeReadme(g_added);

    /* Mod.XblaDump names the folder outright (the Bean folder or its files/);
     * a wrong path falls back to the added-content/ search. */
    if (cfgXblaDump[0] && xblaArchiveIsSupported(cfgXblaDump))   /* E1: the release's .7z itself */
        found = unpackAndFind(cfgXblaDump);
    else if (cfgXblaDump[0]) {
        found = dumpAt(cfgXblaDump);
        if (!found)
            sysLogPrintf(LOG_WARNING, "xbla: Mod.XblaDump '%s' holds no files/new + files/original; searching '%s'",
                         cfgXblaDump, g_added);
    }
    if (!found)
        found = findDump(g_added, 0, &archives);
    for (ai = 0; !found && ai < g_nArchive7z; ai++)   /* E1: an archive that holds the release */
        if (xblaArchiveFindEntry(g_archive7z[ai], "files/new/char/"))
            found = unpackAndFind(g_archive7z[ai]);
    if (!found) {
        if (!strcmp(pp.val, XB_PACK))
            sysLogPrintf(LOG_WARNING, "xbla: Video.TexturePack=xbla but no XBLA dump (files/new + files/original) found in '%s'%s",
                         g_added, archives ? "; archives found there must be unpacked first" : "");
        else if (archives)
            sysLogPrintf(LOG_INFO, "xbla: archive(s) in '%s' hold no GoldenEye release (.zip / .rar are not read; unpack them first)", g_added);
        else
            sysLogPrintf(LOG_INFO, "xbla: no XBLA dump in '%s'%s%s%s (Mod.XblaDump names one elsewhere)", g_added,
                         cfgXblaDump[0] ? "; Mod.XblaDump '" : "", cfgXblaDump, cfgXblaDump[0] ? "' neither" : "");
        return;
    }
    if (strcmp(pp.val, XB_PACK) != 0) {
        sysLogPrintf(LOG_INFO, "xbla: dump found at '%s' (texture importer off: Video.TexturePack=xbla turns it on)", g_files);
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

/* Root of the player's XBLA dump ("<dump>/files") once xblaInit() found one,
 * else NULL. GE_XBLADUMP=<dir> overrides (tests). Shared by the HD props. */
const char *xblaDumpFiles(void)
{
    const char *e = getenv("GE_XBLADUMP");
    if (e && *e)
        return e;
    return g_files[0] ? g_files : NULL;
}

/* -1 when the variable is unset or empty, else 0 for "0" and 1 otherwise. */
static int envForce(const char *name)
{
    const char *e = getenv(name);
    return (e && *e) ? (*e != '0') : -1;
}

int xblaHdOn(void)
{
    static int on = -1;
    if (on < 0 && !g_initRan) {
        sysLogPrintf(LOG_WARNING, "xbla: xblaHdOn() asked before xblaInit(); answering off, not cached");
        return 0;
    }
    if (on < 0) {
        const char *d = xblaDumpFiles();
        on = cfgXblaHd && d != NULL;
        sysLogPrintf(LOG_INFO, "xbla: HD level + props %s (Mod.XblaHd = %d, dump %s%s%s)", on ? "on" : "off",
                     cfgXblaHd, d ? "'" : "not found", d ? d : "", d ? "'" : "");
    }
    return on;
}

/* D949: HD characters - Mod.XblaChars with the HD setting on and a dump;
 * GE_XBCHARS overrides */
int xblaHdCharsWanted(void)
{
    const int f = envForce("GE_XBCHARS");
    return (f >= 0 ? f : (cfgXblaChars && xblaHdOn())) && xblaDumpFiles() != NULL;
}

/* D1002: HD first-person guns - Mod.XblaGuns with the HD setting on and a
 * dump; GE_XBGUNS overrides */
int xblaHdGunsWanted(void)
{
    const int f = envForce("GE_XBGUNS");
    return (f >= 0 ? f : (cfgXblaGuns && xblaHdOn())) && xblaDumpFiles() != NULL;
}

int xblaHdRoomsWanted(void)
{
    static int logged;
    const int f = envForce("GE_XBROOMS");
    if (!(f >= 0 ? f : xblaHdOn()) || !xblaDumpFiles())
        return 0;
    /* The runtime rooms need the big layout's stage bank (portBigDram, set
     * at boot); without it the stock rooms draw. */
    if (!portBigDram()) {
        if (!logged++)
            sysLogPrintf(LOG_WARNING, "xbla: HD level needs the big memory layout (restart with the setting on, "
                         "or unset GE_BIGDRAM=0); stock rooms drawn");
        return 0;
    }
    return 1;
}

int xblaHdPropsWanted(void)
{
    const int f = envForce("GE_XBPROPS");
    return (f >= 0 ? f : xblaHdOn()) && xblaDumpFiles() != NULL;
}
