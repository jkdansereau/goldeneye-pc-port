/* D615: HD texture packs (first stage: PNG pack, see port/include/texpack.h).
 *
 * The registry maps a texture-pool DRAM address (tex->data, registered by
 * src/game/image.c texLoad) to the texture number the game wrote for that
 * allocation. The renderer (port/fast3d/gfx_pc.cpp import_texture) resolves
 * the address it is about to import, and if a pack image exists for that
 * number, uploads that instead of the ROM's texels.
 *
 * Concurrency: texpackRegister runs on the game thread,
 * texpackTexNumFor/texpackReplacement on the render thread. One mutex guards
 * everything; a PNG decode happens under the lock, so a register call may
 * briefly wait mid-decode. That is deliberate: the renderer asks for pixels
 * only on a GL texture-cache miss (D630, texpackLookup first), so a file
 * decodes once per upload, and holding the lock keeps the LRU simple. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <dirent.h>

#include "portaddr.h"
#include "system.h"
#include "texpack.h"
#include "pngread.h"

/* The N64 include/stdlib.h shadows the host one in this TU and leaks no
 * CRT prototypes here (cf. port/shim/stdlib.h D324): an implicit
 * `int realloc()` would truncate the pointer on LP64/Win64. Full prototypes
 * (matching the C standard) keep argument type checking. */
extern void *realloc(void *ptr, size_t size);
extern void free(void *ptr);
extern void *malloc(size_t size);
extern char *getenv(const char *name);
extern int atoi(const char *s);
extern void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));

/* --- registry ------------------------------------------------------------
 * Open-addressing, insert/update only (no deletes): the texture pool is a
 * ring, so a stale address gets RE-REGISTERED with the new texture number
 * -- updating on hit is the whole staleness story (cf. the D75 cache-key
 * content hash, which is what actually protects the GL texture cache). */

#define TEXPACK_SLOTS      (1u << 17)   /* 131072; pool addresses recycle far fewer */
#define TEXPACK_SLOTMASK   (TEXPACK_SLOTS - 1)

struct texpack_reg {
    const void *key;      /* NULL = empty */
    int         texnum;
};

static struct texpack_reg g_reg[TEXPACK_SLOTS];
static pthread_mutex_t    g_lock = PTHREAD_MUTEX_INITIALIZER;
static int                g_enabled;

/* K0/V1 normalisation: the game's C pointers use the V1 view
 * (PORT_DRAM_V1_BASE, 0x70000000 by default) and the RDP address of the same
 * allocation is the K0 view (PORT_DRAM_K0_BASE) -- same 8 MB, one shift.
 * Map K0 -> V1 direction-independently (the high-arena test override inverts
 * the numeric order, cf. CMakeLists' GE_HIGHARENA_BASE). */
static uintptr_t regNormalise(const void *p)
{
    uintptr_t a = (uintptr_t)p;
    if (a >= PORT_DRAM_K0_BASE && a < PORT_DRAM_K0_BASE + PORT_DRAM_SIZE)
        a = PORT_DRAM_V1_BASE + (a - PORT_DRAM_K0_BASE);
    return a;
}

static uint32_t regHash(uintptr_t a)
{
    return (uint32_t)(a >> 4) ^ (uint32_t)(a >> 20);
}

void texpackRegister(const void *data, int texnum)
{
    size_t i;
    uintptr_t a;

    if (data == NULL)
        return;

    /* The registry is always on (a hash probe + one mutex, called from
     * texLoad) so the GE_TEXDUMP texnum naming and the GE_TEXNUMDUMP
     * authoring workflow work even when no pack is selected. */
    a = regNormalise(data);
    i = regHash(a) & TEXPACK_SLOTMASK;
    pthread_mutex_lock(&g_lock);
    while (g_reg[i].key != NULL && g_reg[i].key != data)
        i = (i + 1) & TEXPACK_SLOTMASK;
    g_reg[i].key = data;
    g_reg[i].texnum = texnum;
    pthread_mutex_unlock(&g_lock);

    /* GE_TEXNUMDUMP: pack-authoring log -- every (address, texnum) pair as
     * it is registered, so a GE_TEXDUMP run can be mapped back to texture
     * numbers offline (the dumper half of ROADMAP #100). */
    {
        static int ge_tndump = -1;
        if (ge_tndump < 0) ge_tndump = getenv("GE_TEXNUMDUMP") != NULL;
        if (ge_tndump) {
            static FILE* f = NULL;
            if (!f && (f = fopen("texdump/texnumd.log", "a")) != NULL) {}
            if (f) {
                fprintf(f, "%08lx  tn=%d\n", (unsigned long)regNormalise(data), texnum);
                /* Flush per line: dump runs are force-killed (no clean
                 * exit), so unflushed stdio would be lost with it. */
                fflush(f);
            }
        }
    }
}

int texpackTexNumFor(const void *addr)
{
    size_t i;
    uintptr_t raw, a;
    int tn = -1;

    if (addr == NULL)
        return -1;

    raw = (uintptr_t)addr;
    a = regNormalise(addr);
    i = regHash(a) & TEXPACK_SLOTMASK;
    pthread_mutex_lock(&g_lock);
    while (g_reg[i].key != NULL) {
        /* keys are stored in whichever view the caller passed (K0 or V1);
         * compare both forms of the lookup address. */
        if (g_reg[i].key == (const void *)raw || g_reg[i].key == (const void *)a) {
            tn = g_reg[i].texnum;
            break;
        }
        i = (i + 1) & TEXPACK_SLOTMASK;
    }
    pthread_mutex_unlock(&g_lock);
    return tn;
}

int texpackEnabled(void)
{
    return g_enabled;
}

/* --- import context (texnum naming of GE_TEXDUMP PPMs) ------------------
 * import_texture (gfx_pc.cpp) calls texpackBeginImport() with the address
 * it is about to import; the GL upload layer (gfx_opengl.cpp) reads it back
 * to name its PPM dumps <texnum>.ppm instead of sequence numbers. Same
 * render thread, strictly synchronous -- no locking. */

static int s_import_tn = -1;

void texpackBeginImport(const void *addr)
{
    s_import_tn = texpackTexNumFor(addr);
}

int texpackCurrentTexNum(void)
{
    return s_import_tn;
}

/* --- pack directory + decode cache --------------------------------------- */

#define TEXPACK_MAX_TEXNUM 4096         /* texnum is 12-bit */
#define TEXPACK_CACHE_BYTES ((size_t)512 * 1024 * 1024)
#define TEXPACK_MAXDIM_DEFAULT 2048

/* Fix 2 (D615 addendum): a file is either flat (stage = -1:
 * <pack>/<texnum>.png) or a per-level override (stage >= 0:
 * <pack>/<SS>/<texnum>.png, SS = the stage number as digits, e.g. 33 =
 * Dam). Sorted by (stage, texnum).
 *
 * D630: the decoded image lives on its file record (binary-search lookup,
 * no slot scan) and is evicted least-recently-used, only when the byte
 * budget is exceeded. The old 128-slot FIFO dropped a level's hot textures
 * in arrival order. */
struct texpack_file {
    int         stage;
    int         texnum;
    char        path[512];
    uint8_t    *px;         /* decoded RGBA32, NULL = not resident */
    int         w, h;
    int         opaque;     /* Fix 1: every pixel alpha == 255 (computed once at decode) */
    size_t      bytes;
    uint64_t    used;       /* D630 LRU stamp (g_use_clock) */
};

static struct texpack_file *g_files;
static int                  g_nfiles;
static int                  g_noverrides;   /* count of stage >= 0 entries */

static size_t               g_cache_bytes;
static uint64_t             g_use_clock;
static int                  g_maxdim;       /* D630 decode-side cap; 0 = off */

/* Fix 1: per-texnum "use the vanilla texture" marks (the original has real
 * transparency the opaque replacement would destroy). Cleared on a level
 * change (the replacement source may differ per level). */
static uint8_t              g_vanilla[TEXPACK_MAX_TEXNUM];
static int                  g_cur_stage = -2;

extern s32 lvlGetCurrentStageToLoad(void);   /* src/game/lv.c, declared ad hoc like src/fr.c does */

/* A5 (D625): first-use stall metering. The PNG decode is synchronous on
 * the render thread (under g_lock, see the file header), so what a frame
 * pays for a first-use import is exactly the time spent in texpackDecode.
 * All counters are render-thread only (texpackFrameStart + decode, both on
 * the render thread) and need no lock of their own. */
static double   g_stat_total_ms;      /* cumulative decode time, all files  */
static double   g_stat_worst_file_ms; /* single slowest file decode         */
static double   g_stat_frame_ms;      /* decode time accrued this frame     */
static double   g_stat_worst_frame_ms;/* largest per-frame accumulation     */
static unsigned g_stat_n_decode;
static unsigned g_stat_n_evict;

static int texpackFindFile(int stage, int texnum)
{
    int lo = 0, hi = g_nfiles - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const struct texpack_file *f = &g_files[mid];
        int c = (f->stage > stage) - (f->stage < stage);
        if (c == 0)
            c = (f->texnum > texnum) - (f->texnum < texnum);
        if (c == 0)
            return mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

static int cmpFiles(const void *pa, const void *pb)
{
    const struct texpack_file *fa = (const struct texpack_file *)pa;
    const struct texpack_file *fb = (const struct texpack_file *)pb;
    int c = (fa->stage > fb->stage) - (fa->stage < fb->stage);
    if (c == 0)
        c = (fa->texnum > fb->texnum) - (fa->texnum < fb->texnum);
    if (c == 0)   /* stable: readdir order, first wins (dup handling) */
        c = (pa > pb) - (pa < pb);
    return c;
}

/* Caller holds g_lock. D630: drops the least-recently-used resident image
 * other than `keep`; 0 when nothing else is resident. The O(files) scan
 * only runs on eviction, which a level's working set should not reach. */
static int texpackCacheEvictOne(const struct texpack_file *keep)
{
    struct texpack_file *lru = NULL;
    for (int i = 0; i < g_nfiles; i++) {
        struct texpack_file *f = &g_files[i];
        if (f->px && f != keep && (!lru || f->used < lru->used))
            lru = f;
    }
    if (!lru)
        return 0;
    free(lru->px);
    lru->px = NULL;
    g_cache_bytes -= lru->bytes;
    lru->bytes = 0;
    g_stat_n_evict++;   /* A5 (D625): cache pressure */
    return 1;
}

/* D630: halve an RGBA32 image with a 2x2 alpha-weighted box filter -- the
 * same reduction a mip level is, so it is exact for the pack's power-of-two
 * art. Alpha-weighted so a cutout's transparent texels (often black RGB)
 * don't darken the edge. Odd sizes clamp the last row/column. Returns a new
 * buffer and frees src; NULL on OOM (src kept). */
static uint8_t *texpackHalve(uint8_t *src, int w, int h, int *ow, int *oh)
{
    const int dw = w > 1 ? w / 2 : 1;
    const int dh = h > 1 ? h / 2 : 1;
    uint8_t *dst = (uint8_t *)malloc((size_t)dw * (size_t)dh * 4);
    if (!dst)
        return NULL;
    for (int y = 0; y < dh; y++) {
        const int y0 = y * 2 < h ? y * 2 : h - 1;
        const int y1 = y * 2 + 1 < h ? y * 2 + 1 : h - 1;
        for (int x = 0; x < dw; x++) {
            const int x0 = x * 2 < w ? x * 2 : w - 1;
            const int x1 = x * 2 + 1 < w ? x * 2 + 1 : w - 1;
            const uint8_t *p0 = src + ((size_t)y0 * w + x0) * 4;
            const uint8_t *p1 = src + ((size_t)y0 * w + x1) * 4;
            const uint8_t *p2 = src + ((size_t)y1 * w + x0) * 4;
            const uint8_t *p3 = src + ((size_t)y1 * w + x1) * 4;
            const unsigned asum = p0[3] + p1[3] + p2[3] + p3[3];
            uint8_t *o = dst + ((size_t)y * dw + x) * 4;
            for (int c = 0; c < 3; c++) {
                if (asum)
                    o[c] = (uint8_t)((p0[c] * p0[3] + p1[c] * p1[3] +
                                      p2[c] * p2[3] + p3[c] * p3[3] + asum / 2) / asum);
                else
                    o[c] = (uint8_t)((p0[c] + p1[c] + p2[c] + p3[c] + 2) / 4);
            }
            o[3] = (uint8_t)((asum + 2) / 4);
        }
    }
    free(src);
    *ow = dw;
    *oh = dh;
    return dst;
}

/* Caller holds g_lock. Decodes f into its record (f->px) and returns it. */
static const uint8_t *texpackDecodeLocked(struct texpack_file *f)
{
    s32 w, h;
    int sw, sh;
    uint8_t *px;
    size_t bytes;

    /* A5 (D625): time the synchronous decode -- this is the frame stall. */
    const uint64_t t0 = sysGetMicroseconds();
    px = pngRead(f->path, &w, &h);
    if (!px)
        return NULL;
    sw = w;
    sh = h;

    /* D630: decode-side dimension cap. The community pack ships 4096^2 art
     * for N64 textures of 32..64 texels; capping at 2048 (still a 32-64x
     * linear upscale) quarters the resident size, so a level's working set
     * fits the byte budget, and the GPU upload + mip build shrink with it.
     * Once per decode, before caching -- not per import. */
    while (g_maxdim > 0 && (w > g_maxdim || h > g_maxdim)) {
        int nw, nh;
        uint8_t *half = texpackHalve(px, w, h, &nw, &nh);
        if (!half)
            break;      /* OOM: keep the larger image */
        px = half;
        w = nw;
        h = nh;
    }

    {   /* Fix 1: once per decode, never per frame */
        const size_t npx = (size_t)w * (size_t)h;
        size_t k = 0;
        while (k < npx && px[4 * k + 3] == 255)
            k++;
        f->opaque = (k == npx);
    }
    const double ms = (double)(sysGetMicroseconds() - t0) / 1000.0;

    /* Make room, least-recently-used first. A single image over the whole
     * budget is still kept (alone) rather than refused. */
    bytes = (size_t)w * (size_t)h * 4;
    while (g_cache_bytes + bytes > TEXPACK_CACHE_BYTES && texpackCacheEvictOne(f))
        ;

    f->px = px;
    f->w = w;
    f->h = h;
    f->bytes = bytes;
    f->used = ++g_use_clock;
    g_cache_bytes += bytes;

    /* A5 (D625): stall counters + a flushed summary line (force-killed
     * measurement runs must not lose it to stdio buffering, D622 class).
     * Every 16th decode, plus every decode over 5 ms. */
    g_stat_total_ms += ms;
    g_stat_n_decode++;
    g_stat_frame_ms += ms;
    if (ms > g_stat_worst_file_ms)
        g_stat_worst_file_ms = ms;
    /* D625: also track the worst frame live so a mid-frame log line shows the
     * current frame's stall (texpackFrameStart re-commits it, harmlessly). */
    if (g_stat_frame_ms > g_stat_worst_frame_ms)
        g_stat_worst_frame_ms = g_stat_frame_ms;
    if (g_stat_n_decode % 16 == 1 || ms >= 5.0) {
        sysLogPrintf(LOG_INFO, "texpack: decoded %s (%dx%d -> %dx%d) in %.1f ms; %u decodes, %.1f ms total, worst file %.1f ms, worst frame %.1f ms, %u evictions, %.0f MiB resident",
                     f->path, sw, sh, w, h, ms, g_stat_n_decode, g_stat_total_ms,
                     g_stat_worst_file_ms, g_stat_worst_frame_ms, g_stat_n_evict,
                     (double)g_cache_bytes / (1024.0 * 1024.0));
        fflush(NULL);
    }
    return px;
}

/* A5 (D625): frame boundary hook, called once per rendered frame from
 * gfx_start_frame (gfx_pc.cpp) so the worst-frame stall is attributable.
 * Render thread only; the counters are render-thread-owned. Inert (and
 * skipped) when no pack is selected. */
void texpackFrameStart(void)
{
    if (!g_enabled)
        return;
    if (g_stat_frame_ms > g_stat_worst_frame_ms)
        g_stat_worst_frame_ms = g_stat_frame_ms;
    g_stat_frame_ms = 0.0;
}

void texpackMarkVanilla(int texnum)
{
    if (texnum >= 0 && texnum < TEXPACK_MAX_TEXNUM)
        g_vanilla[texnum] = 1;   /* render thread only (also the only reader) */
}

/* Render thread only (g_vanilla / g_cur_stage are render-thread-owned; the
 * file table is immutable after texpackInit). The file that serves texnum
 * right now -- the current level's override, else the flat file -- or -1
 * (no file, packs off, or marked vanilla). */
static int texpackResolve(int texnum)
{
    int stage, fi = -1;

    if (!g_enabled || texnum < 0 || texnum >= TEXPACK_MAX_TEXNUM)
        return -1;

    /* Fix 2: the level key is the stage the game is loading/running
     * (lvlGetCurrentStageToLoad, the value the D416 log prints as stage=).
     * Only consulted when the pack ships any override directory. */
    stage = g_noverrides ? (int)lvlGetCurrentStageToLoad() : -1;
    if (stage != g_cur_stage) {
        g_cur_stage = stage;
        memset(g_vanilla, 0, sizeof(g_vanilla));
    }
    if (g_vanilla[texnum])
        return -1;

    if (stage >= 0)
        fi = texpackFindFile(stage, texnum);
    if (fi < 0)
        fi = texpackFindFile(-1, texnum);
    return fi;
}

int texpackLookup(int texnum, uint32_t *outSrcTag)
{
    const int fi = texpackResolve(texnum);

    *outSrcTag = 0;
    if (fi < 0)
        return 0;
    *outSrcTag = (uint32_t)(g_files[fi].stage + 1);
    return 1;
}

const uint8_t *texpackReplacement(int texnum, int *outWidth, int *outHeight,
                                  int *outOpaque, uint32_t *outSrcTag)
{
    const uint8_t *px;
    struct texpack_file *f;
    const int fi = texpackResolve(texnum);

    *outWidth = *outHeight = 0;
    *outOpaque = 0;
    *outSrcTag = 0;

    if (fi < 0)
        return NULL;
    f = &g_files[fi];

    pthread_mutex_lock(&g_lock);
    if (f->px) {
        f->used = ++g_use_clock;
        px = f->px;
    } else {
        px = texpackDecodeLocked(f);
    }
    if (px) {
        *outWidth = f->w;
        *outHeight = f->h;
        *outOpaque = f->opaque;
        *outSrcTag = (uint32_t)(f->stage + 1);
    }
    pthread_mutex_unlock(&g_lock);
    return px;
}

/* Append every <digits>.png in sd (already opened) to g_files as stage
 * `stage`. Returns the new total count. */
static int texpackScanDirInto(DIR *sd, const char *dirpath, int stage, int n, int *cap)
{
    struct dirent *de;

    while ((de = readdir(sd)) != NULL) {
        const char *fn = de->d_name;
        const char *dot = strchr(fn, '.');
        char *end;
        long tn;

        /* <digits>.png (case-insensitive suffix) within the 12-bit
         * texture-number space. */
        if (!dot || dot == fn)
            continue;
        if (!((dot[1] == 'p' || dot[1] == 'P') &&
              (dot[2] == 'n' || dot[2] == 'N') &&
              (dot[3] == 'g' || dot[3] == 'G') && !dot[4]))
            continue;
        tn = strtol(fn, &end, 10);
        if (end != dot || tn < 0 || tn >= TEXPACK_MAX_TEXNUM)
            continue;

        if (n >= *cap) {
            int ncap = *cap ? *cap * 2 : 1024;
            struct texpack_file *bigger = (struct texpack_file *)realloc(g_files, (size_t)ncap * sizeof(*g_files));
            if (!bigger)
                break;
            g_files = bigger;
            *cap = ncap;
        }
        memset(&g_files[n], 0, sizeof(g_files[n]));
        g_files[n].stage = stage;
        g_files[n].texnum = (int)tn;
        snprintf(g_files[n].path, sizeof(g_files[n].path), "%s/%s", dirpath, fn);
        n++;
    }
    return n;
}

static int texpackScanDir(DIR *d, const char *dirpath, int stage, int *cap)
{
    return texpackScanDirInto(d, dirpath, stage, 0, cap);
}

/* --- init ---------------------------------------------------------------- */

void texpackInit(const char *packName)
{
    const char *p;
    size_t len;
    DIR *d;
    struct dirent *de;
    int n = 0, cap = 0;
    char dirpath[600];

    g_enabled = 0;

    if (!packName || !packName[0]) {
        sysLogPrintf(LOG_INFO, "texpack: no pack selected (Video.TexturePack empty)");
        return;
    }

    /* Sanity: it is a sub-directory name under data/texpacks/, at most 64
     * plain characters -- nothing path-y at all. */
    len = strlen(packName);
    if (len > 64) {
        sysLogPrintf(LOG_WARNING, "texpack: pack name too long; ignored");
        return;
    }
    for (p = packName; *p; p++) {
        if (*p == '/' || *p == '\\' || *p == ':') {
            sysLogPrintf(LOG_WARNING, "texpack: pack name '%s' contains a path separator; ignored", packName);
            return;
        }
    }
    if (strstr(packName, "..")) {
        sysLogPrintf(LOG_WARNING, "texpack: pack name '%s' is not allowed; ignored", packName);
        return;
    }

    snprintf(dirpath, sizeof(dirpath), "data/texpacks/%s", packName);
    d = opendir(dirpath);
    if (!d) {
        sysLogPrintf(LOG_WARNING, "texpack: pack directory '%s' not found; no replacements", dirpath);
        return;
    }

    g_nfiles = 0;
    g_noverrides = 0;
    free(g_files);
    g_files = NULL;
    cap = 0;
    n = texpackScanDir(d, dirpath, -1, &cap);
    closedir(d);

    /* Fix 2: optional per-level override sub-directories <SS>/ (SS = the
     * stage number, 1-3 digits), scanned now like the flat files. */
    d = opendir(dirpath);
    if (d) {
        while ((de = readdir(d)) != NULL) {
            const char *fn = de->d_name;
            char sub[700];
            DIR *sd;
            char *end;
            long st;
            int before;

            if (!fn[0] || strlen(fn) > 3)
                continue;
            st = strtol(fn, &end, 10);
            if (*end || st < 0 || st > 255)
                continue;
            snprintf(sub, sizeof(sub), "%s/%s", dirpath, fn);
            sd = opendir(sub);
            if (!sd)
                continue;
            before = n;
            n = texpackScanDirInto(sd, sub, (int)st, n, &cap);
            closedir(sd);
            g_noverrides += n - before;
        }
        closedir(d);
    }
    if (n == 0) {
        sysLogPrintf(LOG_WARNING, "texpack: pack '%s' has no <texture-number>.png files; no replacements", dirpath);
        return;
    }
    qsort(g_files, n, sizeof(g_files[0]), cmpFiles);
    /* drop duplicates (same stage+texnum): first in readdir order wins */
    {
        int w = 0, warned_dup = 0;
        for (int r = 0; r < n; r++) {
            if (w > 0 && g_files[w - 1].stage == g_files[r].stage &&
                g_files[w - 1].texnum == g_files[r].texnum) {
                if (g_files[r].stage >= 0)
                    g_noverrides--;
                if (warned_dup++ < 8)
                    sysLogPrintf(LOG_WARNING, "texpack: duplicate file for texture %d (stage %d) in '%s'; first wins",
                                 g_files[r].texnum, g_files[r].stage, dirpath);
                continue;
            }
            g_files[w++] = g_files[r];
        }
        n = w;
    }
    g_nfiles = n;
    g_cur_stage = -2;
    memset(g_vanilla, 0, sizeof(g_vanilla));

    g_cache_bytes = 0;
    g_use_clock = 0;

    /* D630: GE_TEXPACK_MAXDIM=<n> overrides the decode-side cap (0 = off:
     * full-size art, still downscaled to the GL max at upload, D625). */
    {
        const char *e = getenv("GE_TEXPACK_MAXDIM");
        g_maxdim = e ? atoi(e) : TEXPACK_MAXDIM_DEFAULT;
        if (g_maxdim < 0)
            g_maxdim = 0;
    }

    g_enabled = 1;
    sysLogPrintf(LOG_INFO, "texpack: pack '%s' selected (%d replacement%s under %s, %d per-level override%s, decode cap %d)",
                 packName, n, n == 1 ? "" : "s", dirpath, g_noverrides, g_noverrides == 1 ? "" : "s", g_maxdim);
}
