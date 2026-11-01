/*
 * XBLA level, runtime route (plan step 6b): GoldenEye's rooms served from the
 * XBLA level mesh at load time, the way Dab's gebeanstage.c build() serves
 * Perfect Dark's (perfect-dark-dabs-mod, MIT). Replaces the offline slot-pack
 * room emit for a level in the table below.
 *
 *   xblaLevelLoad()     load_bg_file(), after the room sizes are read and
 *                       before the room boxes are computed: builds once per
 *                       stage (kept for the session), then sets the served
 *                       rooms' sizes in g_BgRoomInfo.
 *   xblaLevelRoomData() bgLoadRoomVtxData/PrimaryGdl/SecondaryGdl: a served
 *                       room's vertices / display lists, already in the PC
 *                       layout (no decompress, swap or widen).
 *
 * The build (Dab build() order): every picture decoded with Dab's fixes and
 * bound as a 32x32 stand-in (xblapics, bottom row first, as his level
 * pictures are); the level file's own rooms read as their display lists draw
 * them (Dab readRoom + fileRoomTrianglesEach); takeBackdrop, clampCutouts,
 * the marks, the deal and the hidden rooms (xblalevel.c, xblamat.c); then per
 * dealt room Dab's writeRoom split into an opaque leaf (served as the primary
 * list) and a translucent one (the secondary), written by xblaleaf with
 * GoldenEye's fog-LUT render modes, so the game fogs them as its own rooms.
 * A room dealt nothing keeps the file's data; a hidden one draws nothing.
 *
 * Inert unless GE_XBROOMS=1 (prototype gate; becomes the HD-levels setting),
 * an XBLA dump is present and the stage has a row. Not yet ported (Dab line
 * refs in docs/dev/notes/PLAN-XBLA-MATERIAL-RUNTIME.md): closeDoorGaps, the
 * file's fog test (nofog), the camera-outside shell test, beanLevelCutTexture.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include <ultra64.h>
#include "envflag.h"
#include "bondtypes.h"
#include "game/bg.h"
#include "system.h"
#include "fs.h"
#include "xblacaff.h"
#include "xblamesh.h"
#include "xblamat.h"
#include "xblaleaf.h"
#include "xblalevel.h"
#include "xblapics.h"
#include "xblaprops.h"
#include "xbla.h"
#include "xblalevelgame.h"
#include "xblarooms.h"
#include "xbladoors.h"

/* The N64 include/stdlib.h and math.h shadow the host ones here. */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void *realloc(void *ptr, size_t size);
extern void free(void *ptr);
extern char *getenv(const char *name);
extern int snprintf(char *str, size_t size, const char *format, ...);
extern float sqrtf(float);
extern float fabsf(float);
extern double sqrt(double);
extern double fabs(double);
extern float fabsf(float);
extern void obLoadBGFileBytesAtOffset(u8 *bgname, u8 *target, s32 offset, s32 len);
extern s32 lvlGetCurrentStageToLoad(void);

/* The levels on the runtime route: stage, the release's level directory,
 * Bean -> bg-file scale/offset and Dab's per-level UV scale table (the
 * fallback and cross-check for uvScaleOf). Bean's files are GoldenEye's raw
 * bg coordinates at one scale per level with no translation (Dab's ge-bean.md
 * "Pairing"); his gebeanstagetable.h scale is to his conversion's units (raw
 * / levelscale, re-centred), so ours = his scale x the decomp's levelscale
 * (bg.c levelinfotable): Dam 4.280101153 x 0.23363999 = 1, Facility
 * 0.531318270 x 1.20648 = 0.6410249. Every row agrees with 1 / the offline
 * fit (tools_pc/xbla/xbla_levels.csv) to 0.07%; each passes xblevelcheck.py
 * --scale. Statue, Runway, Jungle, Multi-Temple and Caves have no offline fit
 * (D932): Dab's row x levelscale, which on every level equals the
 * levelinfotable's last column / 100. Stage = the decomp's LEVELID (Temple
 * is cryp = LEVELID_EGYPT; Multi-Temple dish = LEVELID_TEMPLE). */
static const struct {
    int stage;
    const char *dir;
    float scale;
    float offset[3];
    double uvscale;
} s_rows[] = {
    { 9, "bunker", 0.2314813f, { 0, 0, 0 }, 256.0 },
    { 20, "silo", 0.2906909f, { 0, 0, 0 }, 512.0 },
    { 22, "statuepark", 0.0008010045f, { 0, 0, 0 }, 256.0 },
    { 23, "control", 0.8064567f, { 0, 0, 0 }, 256.0 },
    { 24, "archives", 0.5434775f, { 0, 0, 0 }, 256.0 },
    { 25, "train", 0.1953121f, { 0, 0, 0 }, 128.0 },
    { 26, "frigate", 0.3676527f, { 0, 0, 0 }, 256.0 },
    { 27, "bunker2", 0.2314817f, { 0, 0, 0 }, 256.0 },
    { 28, "aztec", 0.5208272f, { 0, 0, 0 }, 1024.0 },
    { 29, "streets", 0.4237299f, { 0, 0, 0 }, 256.0 },
    { 30, "depot", 0.1760548f, { 0, 0, 0 }, 256.0 },
    { 31, "complex", 0.3787843f, { 0, 0, 0 }, 1024.0 },
    { 32, "temple", 0.2358523f, { 0, 0, 0 }, 1024.0 },
    { 33, "dam", 1.0f, { 0, 0, 0 }, 128.0 },
    { 34, "facility", 0.6410249f, { 0, 0, 0 }, 256.0 },
    { 35, "runway", 0.04553664f, { 0, 0, 0 }, 256.0 },
    { 36, "surface", 0.2260403f, { 0, 0, 0 }, 256.0 },    /* Surface, Surface 2: one bg (bg_sevx) */
    { 37, "jungle", 0.06684589f, { 0, 0, 0 }, 1024.0 },
    { 38, "multitemple", 1.470579f, { 0, 0, 0 }, 1024.0 }, /* Temple (MP), bg_dish */
    { 39, "cavern", 0.1344092f, { 0, 0, 0 }, 256.0 },
    { 41, "cradle", 0.4310432f, { 0, 0, 0 }, 256.0 },
    { 43, "surface", 0.2260403f, { 0, 0, 0 }, 256.0 },
    { 45, "library", 0.3787788f, { 0, 0, 0 }, 1024.0 },   /* Basement, Stack, Library: one bg (bg_ame) */
    { 46, "library", 0.3787788f, { 0, 0, 0 }, 1024.0 },
    { 48, "library", 0.3787788f, { 0, 0, 0 }, 1024.0 },
    { 50, "caves", 0.1012346f, { 0, 0, 0 }, 1024.0 },     /* Caves (MP), bg_oat */
};

/* A level's UVs are s16 in 1/N of a repeat. N is written only in the level's
 * shaders (.gpu): a big-endian float literal 1/128 (3c000000) or 1/256
 * (3b800000), 4-aligned. Dab's rule (gebean.c gebeanLevelOpen :10754-10783):
 * 1/128 when it occurs at least 3 times and more often than 1/256, else 1/256
 * when that occurs at least 3 times, else 1/1024 - except Silo, which carries
 * neither and is in 512ths (its signs run to half a repeat in 1024ths; his F3
 * 20260926-224957). The table is a cross-check only (logged when it differs);
 * tools_pc/xbla/xbla_rooms/seg.py level_uv_scale mirrors this. */
static double uvScaleOf(const struct XbCaff *c, double table, const char *dir)
{
    static const uint8_t lit[2][4] = { { 0x3C, 0, 0, 0 }, { 0x3B, 0x80, 0, 0 } };
    size_t len = 0, o;
    const uint8_t *gpu = xbcaffPool(c, ".gpu", &len);
    int hits[2] = { 0, 0 }, k;
    double n = 1024.0;

    for (o = 0; gpu && o + 4 <= len; o += 4)
        for (k = 0; k < 2; k++)
            hits[k] += memcmp(gpu + o, lit[k], 4) == 0;
    if (hits[0] >= 3 && hits[0] > hits[1])
        n = 128.0;
    else if (hits[1] >= 3)
        n = 256.0;
    else if (!strcmp(dir, "silo"))
        n = 512.0;
    sysLogPrintf(n == table ? LOG_NOTE : LOG_WARNING, "xblalevel: %s: uv scale 1/%d (shader literals 1/128 x%d, 1/256 x%d; table 1/%d)",
                 dir, (int)n, hits[0], hits[1], (int)table);
    return n;
}

#define XLG_SCRATCH (4u << 20)   /* one inflated room blob */

#define XLG_VS_MAX 256.0f      /* D1009: the finest corner unit written, relative to the level's room unit */

struct XlgRoom {
    uint8_t served;              /* 1: vtx + primary (+ secondary) are ours */
    uint8_t hidden;              /* Dab roomHidden: drawn as nothing */
    struct XblVtx *vtx;
    uint32_t nvtx;
    uintptr_t (*pri)[2];
    uint32_t npri;
    uintptr_t (*sec)[2];
    uint32_t nsec;
    float vs;                    /* D1009: the room's corners are written times this (power of two) */
};

static int s_stage = -2;         /* stage the build below is for */
static int s_built;              /* 1 built, -1 failed / not on the route */
static int s_nrooms;
static struct XlgRoom *s_rooms;
/* D919: the stand-in addresses of the cut-out and translucent pictures (Dab
 * texHasAlpha || texIsXlu), which bullets pass */
static uintptr_t *s_passTiles;
static int s_npass;
/* D921: GoldenEye's own level as a shell (Dab gebeanstage.c shellTri/
 * shellFirst/shellCount: each room's primary-list triangles, file units) and
 * the room boxes, kept past the build for the authored-camera cull test */
static float (*s_shellTri)[3][3];
static int32_t *s_shellFirst, *s_shellCount, s_shellRooms;
static float (*s_shellMin)[3], (*s_shellMax)[3];
static int s_cullOutside;
static int s_firstTickLogged = -1;
static uintptr_t s_end[2] = { (uintptr_t)(uint8_t)G_ENDDL << 24, 0 };   /* G_ENDDL is (s8)0xB8: no sign extension */

/* -------------------------------------------------------------------------
 * The level file's rooms, as their display lists draw them
 * ------------------------------------------------------------------------- */

struct XlgFileTris {
    float (*tri)[3][3];
    int32_t *room;
    int32_t n, cap;
    int32_t *pfirst, *pcount;   /* [g_MaxNumRooms] each room's primary-list tris (Dab's shell, xlutoo 0) */
};

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int16_t bes16(const uint8_t *p)
{
    return (int16_t)(((uint16_t)p[0] << 8) | p[1]);
}

/* An inflated room blob (vertices or a display list) of the stock file. */
static uint8_t *readBlob(u8 *bgname, u32 segoff, s32 csize, uint8_t *packed, uint8_t *out, uint32_t *len)
{
    const s32 aligned = (csize + 0xf) & ~0xf;
    if (csize <= 0 || aligned > (s32)XLG_SCRATCH)
        return NULL;
    obLoadBGFileBytesAtOffset(bgname, packed, (s32)(segoff + 0xf1000000u), aligned);
    *len = bgDecompress(packed, out);
    return *len > 0 && *len <= XLG_SCRATCH ? out : NULL;
}

/* xbla_spatial.walk / Dab fileRoomTrianglesEach for one GE display list:
 * G_VTX (0x04) loads n vertices at v0, G_TRI4 (0xB1) draws up to four. */
static void walkDl(const uint8_t *g, uint32_t glen, const uint8_t *vtx, uint32_t vlen, const float pos[3],
                   int32_t room, struct XblvFile *f, struct XlgFileTris *ft)
{
    float buf[64][3];
    uint8_t have[64];
    uint32_t c;

    memset(have, 0, sizeof(have));
    for (c = 0; c + 8 <= glen; c += 8) {
        const uint32_t w0 = be32(g + c), w1 = be32(g + c + 4);
        const uint32_t op = w0 >> 24;
        if (op == 0xB8)
            break;
        if (op == 0x04) {
            const uint32_t par = (w0 >> 16) & 0xff, n = (par >> 4) + 1, v0 = par & 15;
            const uint32_t o = w1 & 0xffffff;
            uint32_t j;
            for (j = 0; j < n && v0 + j < 64; j++) {
                if (o + 16 * j + 6 > vlen)
                    break;
                buf[v0 + j][0] = bes16(vtx + o + 16 * j) + pos[0];
                buf[v0 + j][1] = bes16(vtx + o + 16 * j + 2) + pos[1];
                buf[v0 + j][2] = bes16(vtx + o + 16 * j + 4) + pos[2];
                have[v0 + j] = 1;
            }
        } else if (op == 0xB1) {
            int k;
            for (k = 0; k < 4; k++) {
                const uint32_t a = (w1 >> (8 * k)) & 15, b = (w1 >> (8 * k + 4)) & 15, cc = (w0 >> (4 * k)) & 15;
                float v[3][3];
                if (a == 0 && b == 0 && cc == 0)
                    continue;
                if (!have[a] || !have[b] || !have[cc])
                    continue;
                memcpy(v[0], buf[a], sizeof(v[0]));
                memcpy(v[1], buf[b], sizeof(v[1]));
                memcpy(v[2], buf[cc], sizeof(v[2]));
                xblvFileAddTri(f, room, (const float (*)[3])v);
                if (ft->n == ft->cap) {
                    const int32_t cap = ft->cap ? ft->cap * 2 : 16384;
                    float (*t)[3][3] = (float (*)[3][3])realloc(ft->tri, sizeof(*t) * (size_t)cap);
                    int32_t *r = t ? (int32_t *)realloc(ft->room, sizeof(*r) * (size_t)cap) : NULL;
                    if (t)
                        ft->tri = t;
                    if (!r)
                        continue;
                    ft->room = r;
                    ft->cap = cap;
                }
                memcpy(ft->tri[ft->n], v, sizeof(v));
                ft->room[ft->n++] = room;
            }
        }
    }
}

static int readFileRooms(u8 *bgname, struct XblvFile *f, struct XlgFileTris *ft)
{
    uint8_t *packed = (uint8_t *)malloc(XLG_SCRATCH);
    uint8_t *vbuf = (uint8_t *)malloc(XLG_SCRATCH);
    uint8_t *gbuf = (uint8_t *)malloc(XLG_SCRATCH);
    int32_t r;

    if (!packed || !vbuf || !gbuf) {
        free(packed); free(vbuf); free(gbuf);
        return 0;
    }
    for (r = 1; r < g_MaxNumRooms; r++) {
        const bg_room_data *rd = &ptr_bgdata_room_fileposition_list[r];
        const float pos[3] = { rd->pos.f[0], rd->pos.f[1], rd->pos.f[2] };
        uint32_t vlen = 0, glen = 0;
        int pass;

        f->pos[r][0] = pos[0]; f->pos[r][1] = pos[1]; f->pos[r][2] = pos[2];
        if (!readBlob(bgname, rd->pPointTableBin, g_BgRoomInfo[r].csize_point_index_binary, packed, vbuf, &vlen)) {
            if (g_BgRoomInfo[r].csize_point_index_binary > 0)
                sysLogPrintf(LOG_WARNING, "xblalevel: room %d: vertex blob unread (csize %d, off 0x%x)", r,
                             (int)g_BgRoomInfo[r].csize_point_index_binary, (unsigned)rd->pPointTableBin);
            continue;
        }
        for (pass = 0; pass < 2; pass++) {
            const u32 off = pass ? rd->pSecMappingBin : rd->pPriMappingBin;
            const s32 cs = pass ? g_BgRoomInfo[r].csize_secondary_DL_binary : g_BgRoomInfo[r].csize_primary_DL_binary;
            const int32_t first = ft->n;
            if (readBlob(bgname, off, cs, packed, gbuf, &glen))
                walkDl(gbuf, glen, vbuf, vlen, pos, r, f, ft);
            if (pass == 0 && ft->pfirst) {
                ft->pfirst[r] = first;
                ft->pcount[r] = ft->n - first;
            }
        }
    }
    free(packed); free(vbuf); free(gbuf);
    xblvFileFinish(f);
    return 1;
}

/* xblvHidden's walk over a room's file triangles */
static void fileTrisOf(void *ctx, int32_t r, void (*fn)(void *arg, const float v[3][3]), void *arg)
{
    const struct XlgFileTris *ft = (const struct XlgFileTris *)ctx;
    int32_t i;
    for (i = 0; i < ft->n; i++)
        if (ft->room[i] == r)
            fn(arg, (const float (*)[3])ft->tri[i]);
}

/* -------------------------------------------------------------------------
 * Pictures and leaves
 * ------------------------------------------------------------------------- */

struct XlgBind { void **stand; const uint8_t *water; };

/* D922, Dab gewater.c: GoldenEye's moving water (1508 Caverns, 1511 Dam) on
 * the release's water pictures. GoldenEye's own tick (unk_092E50.c
 * sub_GAME_7F092E50) moves tile 0's origin in quarter texels (wrapping at 256
 * = two repeats of its 32-texel picture), keeps tile 1 at +90/+150 and swings
 * the LOD fraction round sin(phase); our stand-ins are 32x32, the same units,
 * so the motion is read from GoldenEye's own three floats, not re-simulated.
 * Only the motion is taken (Dab): the leaf's render mode and culling stay.
 * One list, in the arena (GBI-safe), rebuilt each tick and called by every
 * water picture's bind. */
extern f32 flt_CODE_bss_80079E80, flt_CODE_bss_80079E84, flt_CODE_bss_80079E88;
extern void *xblaArenaAlloc(size_t n);   /* xblaarena.c: >= 4 GiB, GBI-safe */
extern float sinf(float);
#define XLG_WATER_CMDS 16
static Gfx *s_waterGdl;

static void waterBuild(void)
{
    Gfx *gdl = s_waterGdl;
    const s32 s = (s32)flt_CODE_bss_80079E80, t = (s32)flt_CODE_bss_80079E84;
    const s32 s1 = (s + 90) & 0xff, t1 = (t + 150) & 0xff;
    const s32 lodfrac = (s32)(sinf(flt_CODE_bss_80079E88) * 127.0f + 128.0f);

    if (!gdl)
        return;
    /* the lower right keeps the tile its own size (GoldenEye leaves 0, which
     * only its RDP wraps; the renderer reads the size off it) */
    gDPSetTileSize(gdl++, 0, s, t, s + ((32 - 1) << 2), t + ((32 - 1) << 2));
    gDPSetTileSize(gdl++, 1, s1, t1, s1 + ((32 - 1) << 2), t1 + ((32 - 1) << 2));
    gDPSetPrimColor(gdl++, 0, lodfrac, 0xff, 0xff, 0xff, 0xff);
    gDPSetTextureDetail(gdl++, G_TD_CLAMP);
    gDPSetTextureFilter(gdl++, G_TF_BILERP);
    gDPSetCombineLERP(gdl++, TEXEL1, TEXEL0, PRIM_LOD_FRAC, TEXEL0, TEXEL1, TEXEL0, PRIM_LOD_FRAC, TEXEL0,
                      COMBINED, 0, SHADE, 0, COMBINED, 0, SHADE, 0);
    gDPSetTextureLOD(gdl++, G_TL_TILE);
    gDPSetCycleType(gdl++, G_CYC_2CYCLE);
    gSPEndDisplayList(gdl++);
}

/* bg.c, each tick on the route (Dab lv.c:2490 geWaterTick) */
void xblaLevelTickWater(void)
{
    if (s_built == 1 && (int)lvlGetCurrentStageToLoad() == s_stage)
        waterBuild();
}

static int bindStandin(void *ctx, struct XblLeaf *l, int32_t tex, int clampV, int alpha)
{
    const struct XlgBind *b = (const struct XlgBind *)ctx;
    Gfx tmp[8], *g = tmp, *q;
    if (tex < 0 || !b->stand[tex])
        return 0;
    /* Dab gebeanstage.c:1430: the tile on, full scale, per picture */
    xblLeafEmit(l, alpha ? 0xBB002801u : 0xBB003001u, 0xFFFFFFFFu);
    gDPLoadTextureBlock(g++, b->stand[tex], G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 32, 0,
                        G_TX_WRAP, clampV ? G_TX_CLAMP : G_TX_WRAP, 5, 5, G_TX_NOLOD, G_TX_NOLOD);
    for (q = tmp; q < g; q++)
        xblLeafEmit(l, (uintptr_t)q->words.w0, (uintptr_t)q->words.w1);
    if (!b->water || !b->water[tex] || !s_waterGdl)
        return 0;
    /* D922: tile 1 the same picture at the same place (Dab xblastage.c:661),
     * then the water's motion */
    g = tmp;
    gDPSetTile(g++, G_IM_FMT_RGBA, G_IM_SIZ_16b, ((32 * G_IM_SIZ_16b_LINE_BYTES) + 7) >> 3, 0, 1, 0,
               clampV ? G_TX_CLAMP : G_TX_WRAP, 5, G_TX_NOLOD, G_TX_WRAP, 5, G_TX_NOLOD);
    gDPSetTileSize(g++, 1, 0, 0, (32 - 1) << G_TEXTURE_IMAGE_FRAC, (32 - 1) << G_TEXTURE_IMAGE_FRAC);
    gSPDisplayList(g++, s_waterGdl);
    for (q = tmp; q < g; q++)
        xblLeafEmit(l, (uintptr_t)q->words.w0, (uintptr_t)q->words.w1);
    return 1;
}

/* GoldenEye's fog LUT keys (DL_LUT_PRIMARY_ADDFOG / _SECONDARY_ADDFOG):
 * G_RM_PASS | G_RM_AA_ZB_{OPA_SURF,TEX_EDGE,XLU_SURF,OPA_DECAL,XLU_DECAL}2 */
static const uint32_t s_geModes[XBL_RM_COUNT] = {
    G_RM_PASS | G_RM_AA_ZB_OPA_SURF2, G_RM_PASS | G_RM_AA_ZB_TEX_EDGE2, G_RM_PASS | G_RM_AA_ZB_XLU_SURF2,
    G_RM_PASS | G_RM_AA_ZB_OPA_DECAL2, G_RM_PASS | G_RM_AA_ZB_XLU_DECAL2,
};

/* -------------------------------------------------------------------------
 * The build
 * ------------------------------------------------------------------------- */

static int rowFor(int stage)
{
    int i;
    for (i = 0; i < (int)(sizeof(s_rows) / sizeof(s_rows[0])); i++)
        if (s_rows[i].stage == stage)
            return i;
    return -1;
}

static void freeRooms(void)
{
    int32_t r;
    xblaBackdropSetRuntime(-1, NULL, 0, NULL);
    free(s_passTiles);
    s_passTiles = NULL;
    s_npass = 0;
    free(s_shellTri); free(s_shellFirst); free(s_shellCount); free(s_shellMin); free(s_shellMax);
    s_shellTri = NULL; s_shellFirst = s_shellCount = NULL; s_shellMin = s_shellMax = NULL;
    s_shellRooms = 0;
    s_cullOutside = 0;
    if (!s_rooms)
        return;
    for (r = 0; r < s_nrooms; r++) {
        free(s_rooms[r].vtx);
        free(s_rooms[r].pri);
        free(s_rooms[r].sec);
    }
    free(s_rooms);
    s_rooms = NULL;
    s_nrooms = 0;
}

/* GE_XBROOMSDUMP=<file> (tooling, tools_pc/xbla/xbroomdiff.py): every served
 * room as built, for the differential check against the offline emit.
 *   'XBRD' u32 version(1) u32 nrooms u32 npics
 *   npics x { u64 stand-in address, i32 picture ordinal }
 *   per served room: i32 room, f32 pos[3], u32 nvtx, u32 npri, u32 nsec,
 *     nvtx x XblVtx (16 bytes, native), (npri + nsec) x { u64 w0, u64 w1 } */
static void dumpRooms(const char *path, const float (*pos)[3], void *const *stand, int32_t ntex)
{
    FSFile *f = fsOpen(path, "wb");
    uint32_t hdr[4] = { 0x44524258u, 1, 0, (uint32_t)ntex };
    int32_t r, t;

    if (!f)
        return;
    for (r = 1; r < s_nrooms; r++)
        hdr[2] += s_rooms[r].served;
    fsWrite(f, hdr, sizeof(hdr));
    for (t = 0; t < ntex; t++) {
        const uint64_t a = (uint64_t)(uintptr_t)stand[t];
        fsWrite(f, &a, 8);
        fsWrite(f, &t, 4);
    }
    for (r = 1; r < s_nrooms; r++) {
        const struct XlgRoom *o = &s_rooms[r];
        uint32_t i;
        if (!o->served)
            continue;
        fsWrite(f, &r, 4);
        fsWrite(f, pos[r], 12);
        fsWrite(f, &o->nvtx, 4);
        fsWrite(f, &o->npri, 4);
        fsWrite(f, &o->nsec, 4);
        fsWrite(f, o->vtx, (int32_t)(o->nvtx * sizeof(*o->vtx)));
        for (i = 0; i < o->npri; i++) {
            const uint64_t w[2] = { (uint64_t)o->pri[i][0], (uint64_t)o->pri[i][1] };
            fsWrite(f, w, 16);
        }
        for (i = 0; i < o->nsec; i++) {
            const uint64_t w[2] = { (uint64_t)o->sec[i][0], (uint64_t)o->sec[i][1] };
            fsWrite(f, w, 16);
        }
    }
    fsClose(f);
    sysLogPrintf(LOG_NOTE, "xblalevel: rooms dumped to %s", path);
}

/* D923: phase A's outputs (the level's triangles with pictures, the
 * pictures, the file's rooms), kept until the door pass has run */
static struct {
    int valid, row;
    int32_t n, num, ntex, nkeyed;
    uint32_t meshTris;
    struct XbmTri *tris;
    void **stand;
    uint8_t *alpha, *soft, *clampV, *edgeOk, *waterPic;
    int16_t *clampShift;
    int32_t *edgeFirst, *edgeLast;
    struct XblvFile f;
    struct XlgFileTris ft;
} s_keep;
/* the file's own room sizes, restored for a room no longer served or hidden */
static s32 (*s_fileSizes)[3];

static void freeKeep(void)
{
    if (s_keep.valid || s_keep.tris) {
        free(s_keep.tris); free(s_keep.stand); free(s_keep.alpha); free(s_keep.soft); free(s_keep.clampV);
        free(s_keep.edgeOk); free(s_keep.waterPic); free(s_keep.clampShift); free(s_keep.edgeFirst); free(s_keep.edgeLast);
        xblvFileFree(&s_keep.f);
        free(s_keep.ft.tri); free(s_keep.ft.room); free(s_keep.ft.pfirst); free(s_keep.ft.pcount);
    }
    memset(&s_keep, 0, sizeof(s_keep));
}

/* D923: the geometry half of Dab's build() over phase A's kept outputs
 * (s_keep): takeBackdrop, clampCutouts, closeDoorGaps (with doors), the
 * bounds, grids, marks, deal and rooms. Run at load without doors (the room
 * sizes are needed before GoldenEye's setup exists) and again by the door
 * pass. Replaces the rooms and everything built from them. */
/* D1006 GE_XBROOMLOG: how the dealt triangles split by picture */
static int picLog, picN[256], picSoft[256], picFade[256], picCull[256], picAlpha[256];

static int geometry(const struct XbdDoorIn *doors, int32_t ndoors)
{
    const int row = s_keep.row;
    const int32_t n = s_keep.n, ntex = s_keep.ntex, nkeyed = s_keep.nkeyed;
    struct XblvFile f = s_keep.f;            /* read only: s_keep owns these */
    struct XlgFileTris ft = s_keep.ft;
    void **stand = s_keep.stand;
    uint8_t *alpha = s_keep.alpha, *soft = s_keep.soft, *clampV = s_keep.clampV, *edgeOk = s_keep.edgeOk;
    uint8_t *waterPic = s_keep.waterPic;
    int16_t *clampShift = s_keep.clampShift;
    int32_t *edgeFirst = s_keep.edgeFirst, *edgeLast = s_keep.edgeLast;
    struct { uint32_t n; } m;
    struct XblvBackdrop bd;
    struct XblvDeal d;
    struct XbmGrid bean;
    struct XbmPics pics;
    struct XbmTri *tris = NULL;
    uint8_t *hidden = NULL;
    int32_t *opa = NULL, *xlu = NULL;
    int32_t num = s_keep.num, cap, t, r, i, dropped = 0, nserved = 0, nhidden = 0, ntris = 0, moved = 0, fillers = 0;
    float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f }, diag;
    int ok = 0;

    m.n = s_keep.meshTris;
    memset(&bd, 0, sizeof(bd));
    memset(&d, 0, sizeof(d));
    memset(&bean, 0, sizeof(bean));
    freeRooms();
    if (!s_keep.valid)
        return 0;
    cap = num + 1;
    tris = (struct XbmTri *)malloc(sizeof(*tris) * (size_t)cap);
    if (!tris)
        return 0;
    memcpy(tris, s_keep.tris, sizeof(*tris) * (size_t)num);
    memset(clampV, 0, (size_t)ntex + 1);
    memset(clampShift, 0, sizeof(int16_t) * ((size_t)ntex + 1));
    memset(&pics, 0, sizeof(pics));
    pics.n = ntex;
    pics.alpha = alpha; pics.soft = soft; pics.clampV = clampV; pics.clampShift = clampShift;
    pics.edgeOk = edgeOk; pics.edgeFirst = edgeFirst; pics.edgeLast = edgeLast;

    /* Dab build() order: takeBackdrop, clampCutouts, (closeDoorGaps: not
     * ported), the mesh's bounds, the grids, the marks, the deal */
    num = xblvTakeBackdrop(tris, num, &f, &bd);
    xbmClampCutouts(tris, num, &pics);
    if (ndoors > 0)
        moved = xbdCloseDoorGaps(&tris, &num, &cap, doors, ndoors, &fillers);
    for (i = 0; i < num; i++) {
        int v, k;
        for (v = 0; v < 3; v++)
            for (k = 0; k < 3; k++) {
                if (tris[i].pos[v][k] < mn[k]) mn[k] = tris[i].pos[v][k];
                if (tris[i].pos[v][k] > mx[k]) mx[k] = tris[i].pos[v][k];
            }
    }
    if (!xbmGridBuild(&bean, tris, num))
        goto out;
    xbmMarkBacked(tris, num, &bean, &pics);
    xbmMarkFights(tris, num, &bean, &pics);
    xbmMarkDecals(tris, num, &bean, &pics);
    if (!xblvDeal(tris, num, &f, &bd, &d))
        goto out;
    hidden = (uint8_t *)calloc(n + 1, 1);
    if (!hidden)
        goto out;
    nhidden = xblvHidden(&f, &d, &bean, fileTrisOf, &ft, hidden);
    /* D997: which rooms are hidden, kept or dealt, and the doors, by box (a
     * by-eye "missing walls" report is then a coordinate lookup) */
    if (ndoors > 0) {
        for (r = 1; r < n; r++) {
            int32_t nf = 0;
            for (i = 0; i < ft.n; i++)
                nf += ft.room[i] == r;
            if (hidden[r] || d.listlen[r] == 0 || d.listlen[r] * 4 < nf || GE_ENVFLAG("GE_XBROOMLOG"))
                sysLogPrintf(LOG_NOTE, "xblalevel: room %d %s: %d dealt, %d file tris, box (%.0f %.0f %.0f)..(%.0f %.0f %.0f)",
                             r, hidden[r] ? "hidden" : d.listlen[r] == 0 ? "kept" : d.listlen[r] * 4 < nf ? "thin" : "served", d.listlen[r], nf,
                             f.bbmin[r][0], f.bbmin[r][1], f.bbmin[r][2], f.bbmax[r][0], f.bbmax[r][1], f.bbmax[r][2]);
        }
        /* D999 probe: GE_XBPROBEROOM=<room> - the Bean triangles whose middle
         * lies in that room's box (+30), with the room the deal gave them */
        if (getenv("GE_XBPROBEROOM") && atoi(getenv("GE_XBPROBEROOM")) > 0 && atoi(getenv("GE_XBPROBEROOM")) < n) {
            const int32_t pr = atoi(getenv("GE_XBPROBEROOM"));
            int32_t shown = 0, inbox = 0;
            for (t = 0; t < num; t++) {
                float c[3], e1[3], e2[3], nn[3], ln;
                int k2, in = 1;
                for (k2 = 0; k2 < 3; k2++) {
                    c[k2] = (tris[t].pos[0][k2] + tris[t].pos[1][k2] + tris[t].pos[2][k2]) / 3.0f;
                    in &= c[k2] >= f.bbmin[pr][k2] - 30.0f && c[k2] <= f.bbmax[pr][k2] + 30.0f;
                    e1[k2] = tris[t].pos[1][k2] - tris[t].pos[0][k2];
                    e2[k2] = tris[t].pos[2][k2] - tris[t].pos[0][k2];
                }
                if (!in)
                    continue;
                inbox++;
                nn[0] = e1[1] * e2[2] - e1[2] * e2[1];
                nn[1] = e1[2] * e2[0] - e1[0] * e2[2];
                nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
                ln = sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                if (ln > 0.0f) { nn[0] /= ln; nn[1] /= ln; nn[2] /= ln; }
                if (shown++ < 120)
                    sysLogPrintf(LOG_NOTE, "xblalevel: probe %d: tri %d mid (%.0f %.0f %.0f) n (%.2f %.2f %.2f) area %.0f -> room %d tex %d%s%s",
                                 pr, t, c[0], c[1], c[2], nn[0], nn[1], nn[2], ln * 0.5f, (int)tris[t].room, (int)tris[t].tex,
                                 hidden[tris[t].room < (uint32_t)n ? tris[t].room : 0] ? " HIDDEN" : "",
                                 tris[t].room == 0 ? " UNDEALT" : "");
            }
            for (i = 0; i < ft.n; i++)
                if (ft.room[i] == pr)
                    sysLogPrintf(LOG_NOTE, "xblalevel: probe %d: file tri (%.0f %.0f %.0f)(%.0f %.0f %.0f)(%.0f %.0f %.0f)", pr,
                                 ft.tri[i][0][0], ft.tri[i][0][1], ft.tri[i][0][2], ft.tri[i][1][0], ft.tri[i][1][1], ft.tri[i][1][2],
                                 ft.tri[i][2][0], ft.tri[i][2][1], ft.tri[i][2][2]);
            sysLogPrintf(LOG_NOTE, "xblalevel: probe %d: %d Bean tris in its box, %d dealt to it", pr, inbox, d.listlen[pr]);
        }
        /* D999 probe: GE_XBPROBEBOX=x0,y0,z0,x1,y1,z1 - every Bean and file
         * triangle with a vertex in the box, full coordinates (offline diff) */
        if (getenv("GE_XBPROBEBOX")) {
            float bx[6];
            if (sscanf(getenv("GE_XBPROBEBOX"), "%f,%f,%f,%f,%f,%f", &bx[0], &bx[1], &bx[2], &bx[3], &bx[4], &bx[5]) == 6) {
                int v2, k2;
                for (t = 0; t < num; t++)
                    for (v2 = 0; v2 < 3; v2++) {
                        int in = 1;
                        for (k2 = 0; k2 < 3; k2++)
                            in &= tris[t].pos[v2][k2] >= bx[k2] && tris[t].pos[v2][k2] <= bx[3 + k2];
                        if (in) {
                            sysLogPrintf(LOG_NOTE, "PB B %d %d %d %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %d uv %.6f %.6f %.6f %.6f %.6f %.6f",
                                         t, (int)tris[t].room,
                                         (int)tris[t].tex, tris[t].pos[0][0], tris[t].pos[0][1], tris[t].pos[0][2], tris[t].pos[1][0],
                                         tris[t].pos[1][1], tris[t].pos[1][2], tris[t].pos[2][0], tris[t].pos[2][1], tris[t].pos[2][2],
                                         (int)tris[t].backed, tris[t].uv[0][0], tris[t].uv[0][1], tris[t].uv[1][0], tris[t].uv[1][1],
                                         tris[t].uv[2][0], tris[t].uv[2][1]);
                            break;
                        }
                    }
                for (i = 0; i < ft.n; i++)
                    for (v2 = 0; v2 < 3; v2++) {
                        int in = 1;
                        for (k2 = 0; k2 < 3; k2++)
                            in &= ft.tri[i][v2][k2] >= bx[k2] && ft.tri[i][v2][k2] <= bx[3 + k2];
                        if (in) {
                            const int fr = ft.room[i];
                            sysLogPrintf(LOG_NOTE, "PB F %d %d %s %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f", i, fr,
                                         hidden[fr] ? "hidden" : d.listlen[fr] ? "served" : "kept", ft.tri[i][0][0], ft.tri[i][0][1],
                                         ft.tri[i][0][2], ft.tri[i][1][0], ft.tri[i][1][1], ft.tri[i][1][2], ft.tri[i][2][0],
                                         ft.tri[i][2][1], ft.tri[i][2][2]);
                            break;
                        }
                    }
            }
        }
        for (i = 0; i < ndoors; i++)
            sysLogPrintf(LOG_NOTE, "xblalevel: door %d at (%.0f %.0f %.0f)", i, doors[i].pos[0], doors[i].pos[1],
                         doors[i].pos[2]);
    }

    /* Dab writeRoom per dealt room: opaque leaf -> primary, translucent -> secondary */
    s_rooms = (struct XlgRoom *)calloc(n + 1, sizeof(*s_rooms));
    opa = (int32_t *)malloc(sizeof(int32_t) * (num + 1));
    xlu = (int32_t *)malloc(sizeof(int32_t) * (num + 1));
    if (!s_rooms || !opa || !xlu)
        goto out;
    s_nrooms = n;
    picLog = GE_ENVFLAG("GE_XBROOMLOG");
    for (r = 1; r < n; r++) {
        struct XlgRoom *o = &s_rooms[r];
        struct XblLeaf lo, lx;
        struct XblLeafParams lp;
        struct XlgBind bc;
        int32_t no = 0, nx = 0;

        if (d.listlen[r] == 0) {
            o->hidden = hidden[r];
            continue;
        }
        for (i = 0; i < d.listlen[r]; i++) {
            const int32_t k = d.lists[r][i];
            if (xbmTexIsXlu(&pics, tris[k].tex) || xbmTriFades(&pics, &tris[k]))
                xlu[nx++] = k;
            else
                opa[no++] = k;
            if (picLog && tris[k].tex >= 0 && tris[k].tex < 256) {   /* D1006 GE_XBROOMLOG: per-picture split */
                const int pt = tris[k].tex;
                picN[pt]++;
                picSoft[pt] += xbmTexIsXlu(&pics, pt);
                picFade[pt] += !xbmTexIsXlu(&pics, pt) && xbmTriFades(&pics, &tris[k]);
                picCull[pt] += xbmTriCulled(&tris[k]);
                picAlpha[pt] += xbmTexHasAlpha(&pics, pt);
            }
        }
        bc.stand = stand;
        bc.water = waterPic;
        memset(&lp, 0, sizeof(lp));
        lp.pics = &pics;
        lp.origin = f.pos[r];
        {   /* D1009: the N64 Vtx holds whole numbers, so a room's corners are rounded to whole room units. On a level
             * whose room unit is coarse (Statue: a head is 30 units, its triangles 2) that warps every small
             * triangle while the UVs stay exact - a mosaic face, collapsed slivers. Write the corners at the finest
             * power of two that still fits an s16 and let the room matrix divide it out (bgroomtrans.c). */
            float maxabs = 1.0f, vs = 1.0f;
            int32_t ti;
            for (ti = 0; ti < d.listlen[r]; ti++) {
                const struct XbmTri *tt = &tris[d.lists[r][ti]];
                int v3, k3;
                for (v3 = 0; v3 < 3; v3++)
                    for (k3 = 0; k3 < 3; k3++) {
                        const float a = fabsf(tt->pos[v3][k3] - f.pos[r][k3]) + 3.0f;   /* + a decal's lift */
                        maxabs = a > maxabs ? a : maxabs;
                    }
            }
            {   /* GE_XBVSMAX=<n>: dev cap on the scale (a bisect), inert unset */
                const char *cap = GE_ENVSTR("GE_XBVSMAX");
                const float vsmax = cap ? (float)atoi(cap) : XLG_VS_MAX;
                while (vs < XLG_VS_MAX && vs * 2.0f <= vsmax && maxabs * vs * 2.0f < 32000.0f)
                    vs *= 2.0f;
            }
            if (GE_ENVFLAG("GE_XBNOVSCALE"))
                vs = 1.0f;
            o->vs = vs;
            lp.vscale = vs;
        }
        lp.flipv = 1;                       /* pictures bound bottom row first (Dab) */
        lp.cc[0] = 0xFCFFFE04u; lp.cc[1] = 0xFFFCF3FCu;            /* TEXEL0 only (emit.py) */
        lp.ccAlpha[0] = 0xFCFF9804u; lp.ccAlpha[1] = 0xFFFCFFF8u;  /* alpha TEXEL0 x SHADE */
        lp.bind = bindStandin;
        lp.ctx = &bc;
        lp.rmodes = s_geModes;
        xblLeafInit(&lo);
        xblLeafInit(&lx);
        lp.xlu = 0;
        xblLeafWrite(&lo, tris, opa, no, &lp, &dropped);
        lp.xlu = 1;
        xblLeafWrite(&lx, tris, xlu, nx, &lp, &dropped);
        if (lo.oom || lx.oom
            || (lo.ncmd ? !xblLeafToRoomNative(&lo, &o->pri, &o->npri, &o->vtx, &o->nvtx) : 0)
            || (lx.ncmd ? !xblLeafToRoomNative(&lx, &o->sec, &o->nsec, &o->vtx, &o->nvtx) : 0)) {
            sysLogPrintf(LOG_WARNING, "xblalevel: room %d: out of memory, kept the file's", r);
            free(o->pri); free(o->sec); free(o->vtx);
            memset(o, 0, sizeof(*o));
        } else {
            o->served = 1;
            nserved++;
            ntris += lo.ntris + lx.ntris;
        }
        xblLeafFree(&lo);
        xblLeafFree(&lx);
    }

    for (i = 0; picLog && i < 256; i++)
        if (picN[i])
            sysLogPrintf(LOG_NOTE, "xblalevel: picture %d: %d tris dealt, %d soft, %d fading by vertex alpha, %d culled/backed/fights, hasalpha %d, clampV %d (D1006)",
                         i, picN[i], picSoft[i], picFade[i], picCull[i], picAlpha[i] != 0, pics.clampV ? pics.clampV[i] : -1);
    diag = sqrtf((mx[0] - mn[0]) * (mx[0] - mn[0]) + (mx[1] - mn[1]) * (mx[1] - mn[1]) + (mx[2] - mn[2]) * (mx[2] - mn[2]));
    portXblaRoomsSetRuntime(s_rows[row].stage, n, diag);
    xblaBackdropSetRuntime(s_rows[row].stage, bd.tris, bd.num, stand);   /* copied */
    {
        int32_t pk;
        s_passTiles = (uintptr_t *)malloc(sizeof(*s_passTiles) * (ntex + 1));
        s_npass = 0;
        for (pk = 0; s_passTiles && pk < ntex; pk++)
            if (stand[pk] && alpha[pk])
                s_passTiles[s_npass++] = (uintptr_t)stand[pk];
        sysLogPrintf(LOG_NOTE, "xblalevel: %s: %d cut-out/translucent pictures pass bullets (D919)", s_rows[row].dir, s_npass);
        for (pk = 0, t = 0; waterPic && pk < ntex; pk++) {
            t += waterPic[pk] && stand[pk] != NULL;
            if (waterPic[pk] && GE_ENVFLAG("GE_XBROOMLOG"))   /* D1012: which picture(s) the water treatment goes to */
                sysLogPrintf(LOG_NOTE, "xblalevel: %s: picture %d is a water picture (D1012)", s_rows[row].dir, pk);
        }
        sysLogPrintf(LOG_NOTE, "xblalevel: %s: %d water pictures take GoldenEye's moving water (D922)%s", s_rows[row].dir, t,
                     s_waterGdl ? "" : " - no arena, still");
    }
    /* D921: the shell (primary-list tris per room) and room boxes, kept */
    if (ft.pfirst && ft.pcount) {
        int32_t sr, total = 0, at = 0;
        for (sr = 1; sr < n; sr++)
            total += ft.pcount[sr];
        s_shellTri = (float (*)[3][3])malloc(sizeof(*s_shellTri) * ((size_t)total + 1));
        s_shellFirst = (int32_t *)calloc((size_t)n + 1, sizeof(int32_t));
        s_shellCount = (int32_t *)calloc((size_t)n + 1, sizeof(int32_t));
        s_shellMin = (float (*)[3])malloc(sizeof(*s_shellMin) * ((size_t)n + 1));
        s_shellMax = (float (*)[3])malloc(sizeof(*s_shellMax) * ((size_t)n + 1));
        if (s_shellTri && s_shellFirst && s_shellCount && s_shellMin && s_shellMax) {
            for (sr = 1; sr < n; sr++) {
                s_shellFirst[sr] = at;
                s_shellCount[sr] = ft.pcount[sr];
                memcpy(s_shellTri[at], ft.tri[ft.pfirst[sr]], sizeof(*s_shellTri) * (size_t)ft.pcount[sr]);
                at += ft.pcount[sr];
                memcpy(s_shellMin[sr], f.bbmin[sr], sizeof(s_shellMin[sr]));
                memcpy(s_shellMax[sr], f.bbmax[sr], sizeof(s_shellMax[sr]));
            }
            s_shellRooms = n;
        }
    }
    if (getenv("GE_XBROOMSDUMP") && *getenv("GE_XBROOMSDUMP"))
        dumpRooms(getenv("GE_XBROOMSDUMP"), (const float (*)[3])f.pos, stand, ntex);
    sysLogPrintf(LOG_NOTE, "xblalevel: %s: %u tris, %d pictures (%d keyed), %d file tris in %d rooms; "
                 "backdrop %d (far %d), moved %d; %d rooms served (%d leaf tris, %d dropped), %d hidden, %d kept",
                 s_rows[row].dir, m.n, ntex, nkeyed, ft.n, n - 1, bd.num, d.farOff, d.moved,
                 nserved, ntris, dropped, nhidden, n - 1 - nserved - nhidden);
    if (getenv("GE_XBROOMSLOG")) {
        for (r = 1; r < n; r++)
            if (s_rooms[r].served)
                sysLogPrintf(LOG_NOTE, "xblalevel: room %d: %d dealt, %u vtx, %u+%u cmds",
                             r, d.listlen[r], s_rooms[r].nvtx, s_rooms[r].npri, s_rooms[r].nsec);
    }
    if (ndoors > 0)
        sysLogPrintf(LOG_NOTE, "xblalevel: %s: %d vertices pulled onto the edges of %d doors, %d reveals filled (D923)",
                     s_rows[row].dir, moved, ndoors, fillers);
    ok = 1;

out:
    if (!ok) {
        freeRooms();
        sysLogPrintf(LOG_WARNING, "xblalevel: %s: could not build; the file's rooms are kept", s_rows[row].dir);
    }
    free(opa); free(xlu); free(hidden);
    if (d.listlen)
        xblvDealFree(&d, n);
    xbmGridFree(&bean);
    xblvBackdropFree(&bd);
    free(tris);
    (void)t;
    return ok;
}

static int build(int row, u8 *bgname)
{
    const char *files = xblaDumpFiles();
    const int32_t n = g_MaxNumRooms;
    char path[800];
    struct XbCaff c;
    struct XbMesh m;
    struct XblvFile f;
    struct XlgFileTris ft;
    struct XblvBackdrop bd;
    struct XblvDeal d;
    struct XbmGrid bean;
    struct XbmPics pics;
    struct XbmTri *tris = NULL;
    void **stand = NULL;
    uint8_t *waterPic = NULL, *maskUsed = NULL;
    int32_t *tmask = NULL, *tsrc = NULL, nmask = 0;
    uint8_t *alpha = NULL, *soft = NULL, *clampV = NULL, *edgeOk = NULL, *blendAll = NULL, *blendAny = NULL, *hidden = NULL;
    int16_t *clampShift = NULL;
    int32_t *edgeFirst = NULL, *edgeLast = NULL, *opa = NULL, *xlu = NULL;
    int32_t num = 0, ntex = 0, t, r, i, dropped = 0, nserved = 0, nhidden = 0, nkeyed = 0, ntris = 0;
    float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f }, diag;
    int ok = 0;

    memset(&c, 0, sizeof(c));
    memset(&m, 0, sizeof(m));
    memset(&f, 0, sizeof(f));
    memset(&ft, 0, sizeof(ft));
    memset(&bd, 0, sizeof(bd));
    memset(&d, 0, sizeof(d));
    memset(&bean, 0, sizeof(bean));

    if (!files || n < 2)
        return 0;
    snprintf(path, sizeof(path), "%s/new/background/%s/default.bin", files, s_rows[row].dir);
    if (!xbcaffOpen(&c, path)) {
        sysLogPrintf(LOG_WARNING, "xblalevel: %s: no XBLA level at %s", s_rows[row].dir, path);
        return 0;
    }
    if (!xbmeshBuild(&m, &c, uvScaleOf(&c, s_rows[row].uvscale, s_rows[row].dir), XBMESH_WATER) || m.n == 0)
        goto out;
    /* D924: a level's stride 20 vertices carry a UV when its shaders say so
     * (Dab bm->uv20 applies to a level as to any file) */
    if (xbmeshShaderUv20(&c, m.bufend)) {
        xbmeshFree(&m);
        if (!xbmeshBuild(&m, &c, uvScaleOf(&c, s_rows[row].uvscale, s_rows[row].dir), XBMESH_WATER | XBMESH_UV20) || m.n == 0)
            goto out;
    }

    /* Dab collectTri: the level's triangles at the row's scale and offset */
    tris = (struct XbmTri *)calloc(m.n + 1, sizeof(*tris));
    tmask = (int32_t *)malloc(sizeof(int32_t) * (m.n + 1));   /* D925: m.mask per kept tri */
    tsrc = (int32_t *)malloc(sizeof(int32_t) * (m.n + 1));
    if (!tris || !tmask || !tsrc)
        goto out;
    for (i = 0; i < (int32_t)m.n; i++) {
        struct XbmTri *x = &tris[num];
        int v, k;
        if (m.tex[i] < 0)
            continue;
        for (v = 0; v < 3; v++) {
            for (k = 0; k < 3; k++)
                x->pos[v][k] = m.pos[i][v][k] * s_rows[row].scale + s_rows[row].offset[k];
            x->uv[v][0] = m.uv[i][v][0];
            x->uv[v][1] = m.uv[i][v][1];
            x->argb[v] = (uint32_t)m.col[i][v][3] << 24 | (uint32_t)m.col[i][v][0] << 16
                       | (uint32_t)m.col[i][v][1] << 8 | m.col[i][v][2];
        }
        x->tex = (int16_t)m.tex[i];
        x->blend = m.blend[i];
        if (m.tex[i] + 1 > ntex)
            ntex = m.tex[i] + 1;
        tmask[num] = m.mask ? m.mask[i] : -1;
        tsrc[num] = i;
        if (tmask[num] + 1 > ntex)
            ntex = tmask[num] + 1;
        {   /* D1009 probe: GE_XBDRAWBOX=x0,y0,z0,x1,y1,z1 - the triangles with a vertex in the box, with the draw and
             * vertex indices they come from (which draw a mosaic's pieces are in) */
            static float db[6];
            static int dbOn = -1;
            if (dbOn < 0) {
                const char *e = getenv("GE_XBDRAWBOX");
                dbOn = e && sscanf(e, "%f,%f,%f,%f,%f,%f", &db[0], &db[1], &db[2], &db[3], &db[4], &db[5]) == 6;
            }
            if (dbOn) {
                int v2, k2, hit = 0;
                for (v2 = 0; v2 < 3 && !hit; v2++) {
                    hit = 1;
                    for (k2 = 0; k2 < 3; k2++)
                        hit &= x->pos[v2][k2] >= db[k2] && x->pos[v2][k2] <= db[3 + k2];
                }
                if (hit)
                    sysLogPrintf(LOG_NOTE, "DB %d pic %d draw %u vb %u vi %u %u %u uv %.6f %.6f %.6f %.6f %.6f %.6f", i, (int)m.tex[i],
                                 (unsigned)m.draw[i], (unsigned)m.vbo[i], (unsigned)m.vi[i][0], (unsigned)m.vi[i][1], (unsigned)m.vi[i][2],
                                 x->uv[0][0], x->uv[0][1], x->uv[1][0], x->uv[1][1], x->uv[2][0], x->uv[2][1]);
            }
        }
        num++;
    }

    if (num != (int32_t)m.n)
        sysLogPrintf(LOG_NOTE, "xblalevel: %s: %d of the mesh's %u triangles have no picture and are left out (D1012)", s_rows[row].dir, (int)m.n - num, (unsigned)m.n);
    /* D922: Dab's level->water (gebean.c:11044): a picture a stride-36 draw uses */
    waterPic = (uint8_t *)calloc(ntex + 1, 1);
    for (i = 0; waterPic && i < (int32_t)m.n; i++)
        if (m.water[i] && m.tex[i] >= 0 && m.tex[i] < ntex)
            waterPic[m.tex[i]] = 1;
    /* D1013: Caverns' water. Its release level has no stride-36 water buffer (Dam's reservoir does), so no picture was
     * flagged and GoldenEye's moving water (1508) never reached the HD lake. The lake is the picture that is wholly
     * level and made of a few huge triangles: on Caverns picture 7 has 41 triangles, all horizontal, averaging 5.6
     * million area units each, 36 times the next flat picture's (floors and ledges are hundreds of small ones). */
    if (waterPic && s_rows[row].stage == 39) {
        int32_t any = 0, pk, best = -1;
        double bestAvg = 0.0;
        for (pk = 0; pk < ntex; pk++)
            any |= waterPic[pk];
        for (pk = 0; !any && pk < ntex; pk++) {
            double area = 0.0, harea = 0.0;
            int32_t nt = 0;
            for (i = 0; i < (int32_t)m.n; i++) {
                float e1[3], e2[3], nn[3], a;
                int k2;
                if (m.tex[i] != pk)
                    continue;
                for (k2 = 0; k2 < 3; k2++) {
                    e1[k2] = m.pos[i][1][k2] - m.pos[i][0][k2];
                    e2[k2] = m.pos[i][2][k2] - m.pos[i][0][k2];
                }
                nn[0] = e1[1] * e2[2] - e1[2] * e2[1];
                nn[1] = e1[2] * e2[0] - e1[0] * e2[2];
                nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
                a = 0.5f * sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                nt++;
                area += a;
                if (a > 0.0f && fabsf(nn[1]) > 0.97f * 2.0f * a)
                    harea += a;
            }
            if (nt >= 4 && harea >= 0.99 * area && area / nt > bestAvg) {
                bestAvg = area / nt;
                best = pk;
            }
        }
        if (best >= 0 && bestAvg >= 1.0e6) {
            waterPic[best] = 1;
            sysLogPrintf(LOG_NOTE, "xblalevel: %s: picture %d is the lake (all level, triangles averaging %.0f): water by shape (D1013)",
                         s_rows[row].dir, (int)best, bestAvg);
        }
    }
    if (GE_ENVFLAG("GE_XBROOMLOG")) {   /* D1013: why a level has no water pictures */
        int32_t nw = 0, nwNoPic = 0, nwOut = 0;
        for (i = 0; i < (int32_t)m.n; i++)
            if (m.water[i]) {
                nw++;
                nwNoPic += m.tex[i] < 0;
                nwOut += m.tex[i] >= ntex;
            }
        sysLogPrintf(LOG_NOTE, "xblalevel: %d water triangles of %d (%d with no picture, %d past the picture count %d)", (int)nw,
                     (int)m.n, (int)nwNoPic, (int)nwOut, (int)ntex);
        if (GE_ENVFLAG("GE_XBPICSTATS")) {   /* per picture: where a lake would show (large, flat, level) */
            int32_t pk;
            for (pk = 0; pk < ntex; pk++) {
                double area = 0.0, harea = 0.0, ysum = 0.0, y2 = 0.0;
                int32_t nt = 0, nblend = 0, ndraw = 0;
                for (i = 0; i < (int32_t)m.n; i++) {
                    float e1[3], e2[3], nn[3], a;
                    int k2;
                    if (m.tex[i] != pk)
                        continue;
                    for (k2 = 0; k2 < 3; k2++) {
                        e1[k2] = m.pos[i][1][k2] - m.pos[i][0][k2];
                        e2[k2] = m.pos[i][2][k2] - m.pos[i][0][k2];
                    }
                    nn[0] = e1[1] * e2[2] - e1[2] * e2[1];
                    nn[1] = e1[2] * e2[0] - e1[0] * e2[2];
                    nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
                    a = 0.5f * sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                    nt++;
                    nblend += m.blend[i] != 0;
                    area += a;
                    if (a > 0.0f && fabsf(nn[1]) > 0.97f * 2.0f * a) {
                        const double y = (m.pos[i][0][1] + m.pos[i][1][1] + m.pos[i][2][1]) / 3.0;
                        harea += a;
                        ysum += y * a;
                        y2 += y * y * a;
                    }
                }
                (void)ndraw;
                if (nt)
                    sysLogPrintf(LOG_NOTE, "xblalevel: PICSTAT %d: %d tris (%d blended), area %.0f, horizontal %.0f at y %.0f +- %.0f", (int)pk,
                                 (int)nt, (int)nblend, area, harea, harea > 0 ? ysum / harea : 0.0,
                                 harea > 0 ? sqrt(fabs(y2 / harea - (ysum / harea) * (ysum / harea))) : 0.0);
            }
        }
    }
    if (!s_waterGdl)
        s_waterGdl = (Gfx *)xblaArenaAlloc(sizeof(Gfx) * XLG_WATER_CMDS);
    waterBuild();

    /* pictures: Dab's texTile/texAlpha/texSoft + the edge alpha clampCutouts reads */
    stand = (void **)calloc(ntex + 1, sizeof(*stand));
    alpha = (uint8_t *)calloc(ntex + 1, 1); soft = (uint8_t *)calloc(ntex + 1, 1);
    clampV = (uint8_t *)calloc(ntex + 1, 1); edgeOk = (uint8_t *)calloc(ntex + 1, 1);
    blendAll = (uint8_t *)calloc(ntex + 1, 1); blendAny = (uint8_t *)calloc(ntex + 1, 1);
    clampShift = (int16_t *)calloc(ntex + 1, sizeof(int16_t));
    edgeFirst = (int32_t *)calloc(ntex + 1, sizeof(int32_t)); edgeLast = (int32_t *)calloc(ntex + 1, sizeof(int32_t));
    if (!stand || !alpha || !soft || !clampV || !edgeOk || !blendAll || !blendAny || !clampShift || !edgeFirst || !edgeLast)
        goto out;
    memset(blendAll, 1, ntex + 1);
    maskUsed = (uint8_t *)calloc(ntex + 1, 1);
    if (!maskUsed)
        goto out;
    for (i = 0; i < num; i++) {
        blendAll[tris[i].tex] &= tris[i].blend != 0;
        blendAny[tris[i].tex] = 1;
        if (tmask[i] >= 0)
            maskUsed[tmask[i]] = 1;
    }
    {
        struct XbTex tx, *texs = NULL;
        uint32_t cur = 0;
        int ord = 0, ntexAll = 0, nglass = 0;
        /* D933: every picture header, for the placeholders' neighbours */
        while (xbtexNext(&c, &cur, &tx))
            ntexAll++;
        texs = (struct XbTex *)calloc((size_t)ntexAll + 1, sizeof(*texs));
        for (cur = 0; texs && ord < ntexAll && xbtexNext(&c, &cur, &texs[ord]); ord++)
            ;
        for (ord = 0; texs && ord < ntex && ord < ntexAll; ord++) {
            struct XblaPic pic;
            int ph, sub = -1, got;
            uint32_t paint = 0;
            /* Dab beanTexBlendedOnly: every draw of it blended (glass panes
             * not excluded: no glass-overlay test here; a pane has alpha of
             * its own, which the key refuses) */
            /* a mask picture only some draw's second (D925) loads too, not
             * blended-only (Dab beanTexBlendedOnly counts the draws' own) */
            if (!blendAny[ord] && !maskUsed[ord])
                continue;
            /* D933: Rare's magenta placeholder takes a neighbour's picture or
             * is painted (Dab beanBindTexture :4727-4752) */
            ph = xblaPicPlaceholder(m.draws, m.ndraws, texs, ntexAll, ord, &sub, &paint);
            if (ph && sub >= 0)
                sysLogPrintf(LOG_NOTE, "xblalevel: %s: picture %d (%s) is the release's magenta placeholder, drawn with its neighbour %d (D933)",
                             s_rows[row].dir, ord, texs[ord].name, sub);
            else if (ph)
                sysLogPrintf(LOG_NOTE, "xblalevel: %s: picture %d (%s) is the release's magenta placeholder, painted %06x (D933)",
                             s_rows[row].dir, ord, texs[ord].name, (unsigned)paint);
            {
                /* D934: a glass pane (Dab :3479) is never keyed (beanTexBlendedOnly
                 * :4514) and takes alpha 119 when it has none (:4264) */
                const int dec = ph && sub >= 0 ? sub : ord;
                const int glass = m.glass && (uint32_t)dec < m.nglass && (m.glass[dec] & 1);
                const int keyable = blendAny[ord] && blendAll[ord] && !(m.glass && (uint32_t)ord < m.nglass && (m.glass[ord] & 1));
                got = xblaPicFromTexEx(&texs[ord], ph && sub >= 0 ? &texs[sub] : NULL, ph && sub < 0 ? (int32_t)paint : -1,
                                       keyable, 1, glass, &pic);
                nglass += glass;
            }
            if (!got && (blendAny[ord] || maskUsed[ord] || 1))   /* D1012: a picture that will not decode leaves its triangles out */
                sysLogPrintf(LOG_NOTE, "xblalevel: %s: picture %d (%s, %dx%d, fmt %d) did not decode: its triangles are left out (D1012)",
                             s_rows[row].dir, ord, texs[ord].name, (int)texs[ord].w, (int)texs[ord].h, (int)texs[ord].fmt);
            if (got && GE_ENVFLAG("GE_XBROOMLOG"))   /* D1009: the picture's own size (a mosaic is a small picture magnified) */
                sysLogPrintf(LOG_NOTE, "xblalevel: %s: picture %d (%s) is %dx%d", s_rows[row].dir, ord, texs[ord].name, pic.w, pic.h);
            if (got) {
                stand[ord] = pic.stand;
                alpha[ord] = pic.cls != XBLAPIC_OPAQUE;
                soft[ord] = pic.cls == XBLAPIC_BLEND;
                edgeOk[ord] = 1;
                edgeFirst[ord] = pic.edgeFirst;
                edgeLast[ord] = pic.edgeLast;
                nkeyed += pic.keyed;
            }
        }
        if (nglass)
            sysLogPrintf(LOG_NOTE, "xblalevel: %s: %d glass pane pictures (D934: not keyed, alpha 119 where they have none)",
                         s_rows[row].dir, nglass);
        free(texs);
    }
    /* D925, Dab gebean.c:11020-11036 + :11106-11115: an alpha-tested draw of
     * two pictures, one solid and one with alpha: the one with alpha is what
     * the test cuts out, read with its own UV set, and its alpha is the blend
     * word's (Surface's fence shadow on the snow bank; whole bank black when
     * drawn as the snow) */
    for (i = 0; i < num; i++) {
        const int32_t mk = tmask[i], src = tsrc[i];
        int v;
        if (mk < 0 || mk >= ntex || !stand[tris[i].tex] || !stand[mk] || alpha[tris[i].tex] || !alpha[mk])
            continue;
        tris[i].tex = (int16_t)mk;
        for (v = 0; v < 3; v++) {
            tris[i].uv[v][0] = m.maskuv[src][v][0];
            tris[i].uv[v][1] = m.maskuv[src][v][1];
            tris[i].argb[v] = (tris[i].argb[v] & 0x00ffffffu) | ((uint32_t)m.maskalpha[src][v] << 24);
        }
        nmask++;
    }
    if (nmask)
        sysLogPrintf(LOG_NOTE, "xblalevel: %s: %d triangles drawn with their draw's mask picture (D925)", s_rows[row].dir, nmask);

    /* a triangle whose picture would not decode is left out (as the props do) */
    for (i = 0, t = 0; i < num; i++)
        if (stand[tris[i].tex])
            tris[t++] = tris[i];
    if (t != num)
        sysLogPrintf(LOG_NOTE, "xblalevel: %s: %d of %d triangles left out for want of a picture (D1012)", s_rows[row].dir, num - t, num);
    num = t;
    memset(&pics, 0, sizeof(pics));
    pics.n = ntex;
    pics.alpha = alpha; pics.soft = soft; pics.clampV = clampV; pics.clampShift = clampShift;
    pics.edgeOk = edgeOk; pics.edgeFirst = edgeFirst; pics.edgeLast = edgeLast;

    /* the level file's rooms */
    ft.pfirst = (int32_t *)calloc((size_t)n + 1, sizeof(int32_t));
    ft.pcount = (int32_t *)calloc((size_t)n + 1, sizeof(int32_t));
    if (!xblvFileInit(&f, n) || !readFileRooms(bgname, &f, &ft))
        goto out;

    /* D923: phase A's outputs are kept for the door pass (xblaLevelDoorsReady),
     * which runs the geometry again once GoldenEye's doors exist */
    s_keep.valid = 1;
    s_keep.row = row;
    s_keep.n = n;
    s_keep.num = num;
    s_keep.ntex = ntex;
    s_keep.nkeyed = nkeyed;
    s_keep.meshTris = m.n;
    s_keep.tris = tris; tris = NULL;
    s_keep.stand = stand; stand = NULL;
    s_keep.alpha = alpha; alpha = NULL;
    s_keep.soft = soft; soft = NULL;
    s_keep.clampV = clampV; clampV = NULL;
    s_keep.clampShift = clampShift; clampShift = NULL;
    s_keep.edgeOk = edgeOk; edgeOk = NULL;
    s_keep.edgeFirst = edgeFirst; edgeFirst = NULL;
    s_keep.edgeLast = edgeLast; edgeLast = NULL;
    s_keep.waterPic = waterPic; waterPic = NULL;
    s_keep.f = f; memset(&f, 0, sizeof(f));
    s_keep.ft = ft; memset(&ft, 0, sizeof(ft));
    if (!geometry(NULL, 0))
        goto out;
    ok = 1;

out:
    if (!ok) {
        freeRooms();
        freeKeep();
        sysLogPrintf(LOG_WARNING, "xblalevel: %s: could not build; the file's rooms are kept", s_rows[row].dir);
    }
    free(opa); free(xlu); free(hidden);
    if (d.listlen)
        xblvDealFree(&d, n);
    xbmGridFree(&bean);
    xblvBackdropFree(&bd);
    xblvFileFree(&f);
    free(ft.tri); free(ft.room); free(ft.pfirst); free(ft.pcount);
    free(stand); free(alpha); free(soft); free(clampV); free(edgeOk); free(blendAll); free(blendAny); free(waterPic);
    free(maskUsed); free(tmask); free(tsrc);
    free(clampShift); free(edgeFirst); free(edgeLast);
    free(tris);
    xbmeshFree(&m);
    xbcaffFree(&c);
    return ok;
}

static void applyRoomSizes(void);
extern void portHeartbeatLoadHold(int on);

void xblaLevelLoad(void *bgname)
{
    const int stage = (int)lvlGetCurrentStageToLoad();
    int32_t r;

    if (stage != s_stage) {
        const int row = rowFor(stage);
        freeRooms();
        freeKeep();
        free(s_fileSizes);
        s_fileSizes = NULL;
        s_stage = stage;
        s_built = -1;
        if (row >= 0 && xblaHdRoomsWanted())
        {
            const uint64_t t0 = sysGetMicroseconds();
            portHeartbeatLoadHold(1);   /* a big stage's build outlasts the 8 s frame watchdog */
            s_built = build(row, (u8 *)bgname) ? 1 : -1;
            portHeartbeatLoadHold(0);
            sysLogPrintf(LOG_NOTE, "xblalevel: stage %d built in %llu ms", stage, (unsigned long long)((sysGetMicroseconds() - t0) / 1000));
        }
    }
    if (s_built != 1)
        return;
    portXblaRoomsSetRuntime(stage, s_nrooms, -1.0f);   /* keep the marker on across reloads */
    if (!s_fileSizes && (s_fileSizes = (s32 (*)[3])calloc((size_t)g_MaxNumRooms + 1, sizeof(*s_fileSizes))) != NULL)
        for (r = 1; r < g_MaxNumRooms; r++) {
            s_fileSizes[r][0] = g_BgRoomInfo[r].csize_point_index_binary;
            s_fileSizes[r][1] = g_BgRoomInfo[r].csize_primary_DL_binary;
            s_fileSizes[r][2] = g_BgRoomInfo[r].csize_secondary_DL_binary;
        }
    applyRoomSizes();
}

/* The served rooms' sizes into GoldenEye's room table (bgLoadRoomModelData
 * reads them); a room neither served nor hidden gets the file's back */
static void applyRoomSizes(void)
{
    int32_t r;
    for (r = 1; r < s_nrooms && r < g_MaxNumRooms; r++) {
        const struct XlgRoom *o = &s_rooms[r];
        if (!o->served && !o->hidden && s_fileSizes) {
            g_BgRoomInfo[r].csize_point_index_binary = s_fileSizes[r][0];
            g_BgRoomInfo[r].csize_primary_DL_binary = s_fileSizes[r][1];
            g_BgRoomInfo[r].csize_secondary_DL_binary = s_fileSizes[r][2];
        }
        if (o->served) {
            g_BgRoomInfo[r].csize_point_index_binary = (s32)(o->nvtx * sizeof(Vtx));
            g_BgRoomInfo[r].csize_primary_DL_binary = (s32)((o->npri ? o->npri : 1) * sizeof(Gfx));
            g_BgRoomInfo[r].csize_secondary_DL_binary = (s32)(o->nsec * sizeof(Gfx));
        } else if (o->hidden) {
            g_BgRoomInfo[r].csize_primary_DL_binary = (s32)sizeof(Gfx);
            g_BgRoomInfo[r].csize_secondary_DL_binary = 0;
        }
    }
    /* D929: D909 keeps every room resident, so the room pool (boss.c, sized
     * before this build) must hold them all at once */
    {
        extern u32 g_CurentMaMallocValue;
        int64_t need = 0;
        for (r = 1; r < g_MaxNumRooms; r++)
            need += g_BgRoomInfo[r].csize_point_index_binary + g_BgRoomInfo[r].csize_primary_DL_binary
                  + g_BgRoomInfo[r].csize_secondary_DL_binary;
        sysLogPrintf(need > (int64_t)g_CurentMaMallocValue ? LOG_WARNING : LOG_NOTE,
                     "xblalevel: stage %d: every room %d KB, room pool %d KB", s_stage,
                     (int)(need / 1024), (int)(g_CurentMaMallocValue / 1024));
    }
}

/* D919, Dab gebeanStageTilePassesShots (gebeanstage.c:4136): whether a served
 * room's G_SETTIMG (its w1: the served rooms are native Gfx, so the picture's
 * full stand-in address in the >= 4 GiB arena) loads a
 * cut-out or translucent picture. GoldenEye's bullets test a room's primary
 * list only and its railings, fences and grates are not in it, so they never
 * stopped a shot; the HD rooms draw them as cut-outs in the opaque leaf. */
int xblaLevelTilePassesShots(unsigned long long w1)
{
    int i;

    if (s_built != 1 || (int)lvlGetCurrentStageToLoad() != s_stage || !w1)
        return 0;
    for (i = 0; i < s_npass; i++)
        if ((unsigned long long)s_passTiles[i] == w1)
            return 1;
    return 0;
}

/* ---- D921: Dab gebeanStageTickCamera / CullsBackFaces (gebeanstage.c:606-822) */

static float dot3f(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static int normalize3f(float *v)
{
    const float len = sqrtf(dot3f(v, v));
    if (len < 1e-6f)
        return 0;
    v[0] /= len; v[1] /= len; v[2] /= len;
    return 1;
}

static int rayHitsBox(const float *o, const float *inv, const float *mn, const float *mx, float best)
{
    float t0 = 0.0f, t1 = best;
    int k;
    for (k = 0; k < 3; k++) {
        float a = (mn[k] - o[k]) * inv[k], b = (mx[k] - o[k]) * inv[k];
        if (a > b) { const float t = a; a = b; b = t; }
        t0 = a > t0 ? a : t0;
        t1 = b < t1 ? b : t1;
        if (t0 > t1)
            return 0;
    }
    return 1;
}

/* The nearest of GoldenEye's triangles along the ray: 0 none, 1 its front,
 * -1 its back (det > 0: the side G_CULL_BACK keeps) */
static int shellRay(const float *o, const float *d)
{
    float inv[3], best = 1e9f;
    int facing = 0, k;
    int32_t r, i;

    for (k = 0; k < 3; k++)
        inv[k] = 1.0f / (d[k] != 0.0f ? d[k] : 1e-9f);
    for (r = 1; r < s_shellRooms; r++) {
        if (s_shellCount[r] == 0 || !rayHitsBox(o, inv, s_shellMin[r], s_shellMax[r], best))
            continue;
        for (i = s_shellFirst[r]; i < s_shellFirst[r] + s_shellCount[r]; i++) {
            const float (*v)[3] = s_shellTri[i];
            float e1[3], e2[3], p[3], q[3], s[3], det, u, w, t;
            for (k = 0; k < 3; k++) {
                e1[k] = v[1][k] - v[0][k];
                e2[k] = v[2][k] - v[0][k];
            }
            p[0] = d[1] * e2[2] - d[2] * e2[1];
            p[1] = d[2] * e2[0] - d[0] * e2[2];
            p[2] = d[0] * e2[1] - d[1] * e2[0];
            det = dot3f(e1, p);
            if (det > -1e-6f && det < 1e-6f)
                continue;
            for (k = 0; k < 3; k++)
                s[k] = o[k] - v[0][k];
            u = dot3f(s, p) / det;
            if (u < 0.0f || u > 1.0f)
                continue;
            q[0] = s[1] * e1[2] - s[2] * e1[1];
            q[1] = s[2] * e1[0] - s[0] * e1[2];
            q[2] = s[0] * e1[1] - s[1] * e1[0];
            w = dot3f(d, q) / det;
            if (w < 0.0f || u + w > 1.0f)
                continue;
            t = dot3f(e2, q) / det;
            if (t > 1.0f && t < best) {
                best = t;
                facing = det > 0.0f ? 1 : -1;
            }
        }
    }
    return facing;
}

/* Per tick (bg.c, after the far raise). GoldenEye's authored cameras (intro
 * flyby, swirl, mission end) can stand outside the level, which it draws
 * culled; when two thirds of an 8 x 6 ray grid meets the back of
 * GoldenEye's own level, the camera is outside and the HD rooms cull back
 * faces too. GE deltas from Dab: the camera comes from the world-to-camera
 * matrix (GE has no cam_pos/look/up), whose input is file units x the bg
 * scale; tan(fov) from the projection's diagonal (aspect included). */
/* D999 probe: GE_XBPROBEROOMS=r1,r2,... - once, at the 300th camera tick,
 * the rooms' live state (drawn, loaded, bounds, sizes) */
static void probeRooms(void)
{
    static int ticks, init;
    static const char *e;   /* D1213: looked up once, not every camera tick */
    if (!init) { e = getenv("GE_XBPROBEROOMS"); init = 1; }
    char buf[256], *tok;
    if (!e || ++ticks != 300)
        return;
    snprintf(buf, sizeof(buf), "%s", e);
    for (tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        const int r = atoi(tok);
        if (r <= 0 || r >= g_MaxNumRooms)
            continue;
        sysLogPrintf(LOG_NOTE, "xblalevel: live room %d: rendered %d loaded %d bounds (%.0f %.0f %.0f)..(%.0f %.0f %.0f) csize v%d p%d s%d served %d hidden %d",
                     r, (int)g_BgRoomInfo[r].room_rendered, (int)g_BgRoomInfo[r].model_bin_loaded,
                     g_BgRoomInfo[r].minbounds.f[0], g_BgRoomInfo[r].minbounds.f[1], g_BgRoomInfo[r].minbounds.f[2],
                     g_BgRoomInfo[r].maxbounds.f[0], g_BgRoomInfo[r].maxbounds.f[1], g_BgRoomInfo[r].maxbounds.f[2],
                     (int)g_BgRoomInfo[r].csize_point_index_binary, (int)g_BgRoomInfo[r].csize_primary_DL_binary,
                     (int)g_BgRoomInfo[r].csize_secondary_DL_binary, r < s_nrooms && s_rooms ? s_rooms[r].served : -1,
                     r < s_nrooms && s_rooms ? s_rooms[r].hidden : -1);
    }
}

void xblaLevelTickCamera(int authored, const float view[4][4], const float proj[4][4], float scale)
{
    float inv[3][3], det, o[3], right[3], up[3], look[3], tx, ty;
    const float (*m)[4] = view;
    int x, y, k, hits = 0, backs = 0;
    static int logged;
    const int was = s_cullOutside;

    probeRooms();
    s_cullOutside = 0;
    if (!authored || s_built != 1 || (int)lvlGetCurrentStageToLoad() != s_stage || !s_shellTri
        || !view || !proj || scale <= 0.0f || proj[0][0] == 0.0f || proj[1][1] == 0.0f)
        return;
    /* row vectors: cam = world * M + T, so world = (cam - T) * M^-1 */
    det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (det > -1e-12f && det < 1e-12f)
        return;
    inv[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
    inv[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
    inv[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
    inv[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
    inv[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
    inv[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
    inv[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
    inv[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
    inv[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
    for (k = 0; k < 3; k++) {
        o[k] = -(m[3][0] * inv[0][k] + m[3][1] * inv[1][k] + m[3][2] * inv[2][k]) / scale;
        right[k] = inv[0][k];
        up[k] = inv[1][k];
        look[k] = -inv[2][k];   /* the camera looks down -z */
    }
    if (!normalize3f(right) || !normalize3f(up) || !normalize3f(look))
        return;
    ty = 1.0f / proj[1][1];
    tx = 1.0f / proj[0][0];
    if (tx < 0.0f) tx = -tx;
    if (ty < 0.0f) ty = -ty;
    for (y = 0; y < 6; y++) {
        for (x = 0; x < 8; x++) {
            const float sx = ((x + 0.5f) / 8 * 2.0f - 1.0f) * tx;
            const float sy = ((y + 0.5f) / 6 * 2.0f - 1.0f) * ty;
            float d[3];
            int f;
            for (k = 0; k < 3; k++)
                d[k] = look[k] + right[k] * sx + up[k] * sy;
            normalize3f(d);
            f = shellRay(o, d);
            if (f) {
                hits++;
                backs += f < 0;
            }
        }
    }
    /* two thirds of what the camera sees being the back of GoldenEye's level
     * is outside it; from inside, a back face is only ever a seam */
    s_cullOutside = hits >= 8 && backs * 3 >= hits * 2;
    if (s_firstTickLogged != s_stage) {
        s_firstTickLogged = s_stage;
        sysLogPrintf(LOG_NOTE, "xblalevel: first authored-camera tick: %d of 48 rays hit the level, %d backs -> %s",
                     hits, backs, s_cullOutside ? "outside" : "inside");
    } else if (s_cullOutside != was && logged < 16) {
        logged++;
        sysLogPrintf(LOG_NOTE, "xblalevel: authored camera %s the level (%d of 48 rays hit, %d backs): HD rooms %s",
                     s_cullOutside ? "outside" : "inside", hits, backs, s_cullOutside ? "cull back faces" : "draw both sides");
    }
}

/* bg.c, before a room's primary list: a served room's opaque leaf leaves its
 * solid pictures' culling to this (Dab bg.c:3883 / writeLeaf curcull -1) */
void *xblaLevelRoomCull(void *gdlv, int room)
{
    Gfx *gdl = (Gfx *)gdlv;

    if (s_built != 1 || room <= 0 || room >= s_nrooms || (int)lvlGetCurrentStageToLoad() != s_stage
        || !s_rooms[room].served)
        return gdl;
    gSPClearGeometryMode(gdl++, G_CULL_FRONT | G_CULL_BACK);
    if (s_cullOutside)
        gSPSetGeometryMode(gdl++, G_CULL_BACK);
    return gdl;
}

/* D923, after GoldenEye's setup has made its doors (lv.c, after proplvreset2;
 * Dab collects them from the live prop lists, doorBoxes): every door's pad
 * box, in file units (pads are world units = file units x the bg scale, as
 * setupDoor's portal metric shows), and the way a sliding door moves
 * (setupDoor's vector: along look for VERTICAL / FALLAWAY, along up for the
 * other sliding kinds; a swinging, eye, iris or chair door does not slide).
 * Then the geometry again with Dab's closeDoorGaps, before any room loads. */
extern stagesetup g_CurrentSetup;
extern struct ItemModelFileRecord *PitemZ_entries;
extern s32 g_PitemZCount;
extern s32 sizepropdef(struct PropDefHeaderRecord *pdef);

/* D999: the door pass rebuilt the rooms (vertices pulled onto the doors'
 * edges, reveal strips added) after GoldenEye had sized them and cached each
 * one's block size (cur_room_totalsize, bgLoadRoomModelData). A room that grew
 * then failed every load (D914's "xbla need > size" guard) and was never drawn
 * - Dam's room 113 between the two middle gates (need 2224 > 2208) and 117.
 * Each served room whose block no longer fits gets the size it now needs (a
 * loaded one is unloaded first with GoldenEye's own delete_room_data). Not -1
 * ("unknown"): that takes the longest free block per load and, with D909's
 * every-room budget, ran the room pool dry on the first frame. Runs before the
 * first frame. */
extern void delete_room_data(s32 roomID);
static void resetRoomLoads(void)
{
    int32_t r, nre = 0, nfix = 0;
    for (r = 1; r < s_nrooms && r < g_MaxNumRooms; r++) {
        const s32 need = (s32)((xblaLevelRoomNeed(r) + 0xf) & ~0xf);
        if (need <= 0 || g_BgRoomInfo[r].cur_room_totalsize <= 0 || g_BgRoomInfo[r].cur_room_totalsize >= need)
            continue;
        if (g_BgRoomInfo[r].model_bin_loaded) {
            delete_room_data(r);
            nre++;
        }
        g_BgRoomInfo[r].cur_room_totalsize = need;
        nfix++;
    }
    sysLogPrintf(LOG_NOTE, "xblalevel: door pass: %d room blocks grown (%d loaded rooms unloaded first) (D999)", nfix, nre);
}

/* D1014: the centre of room `room` as GoldenEye's own geometry has it (the N64 room box the deal used; already game units), for
 * bgOrderPortal. The level load puts the HD rooms in before bgRoomCalcBB takes the room boxes from their vertices, so a
 * room's HD box (its mesh stands outside the N64 box) moves its centre, and a portal whose two rooms are close to its plane
 * was oriented the other way round: Caverns' elevator doorway (portal 0, rooms 62 and 1) came out reversed, the visibility
 * walk stopped at its first side test, and no guard past the elevator ever counted as on screen. 1 and *dst set when the
 * N64 box is kept for the room; 0 otherwise (off the route, or a room with no triangles). */
int portXblaRoomCentreN64(int room, float dst[3])
{
    int k;
    if (s_built != 1 || !s_shellMin || !s_shellMax || room <= 0 || room >= s_shellRooms || s_shellMin[room][0] > s_shellMax[room][0]
        )
        return 0;
    for (k = 0; k < 3; k++)
        dst[k] = (s_shellMin[room][k] + s_shellMax[room][k]) * 0.5f;   /* already game units: equals bgGetRoomCenter's N64 value */
    return 1;
}

void xblaLevelDoorsReady(void)
{
    const float scale = get_room_data_float2();
    struct XbdDoorIn *doors = NULL;
    PropDefHeaderRecord *pd;
    int32_t nd = 0, cap = 0, k;

    if (s_built != 1 || !s_keep.valid || (int)lvlGetCurrentStageToLoad() != s_stage || scale <= 0.0f)
        return;
    for (pd = (PropDefHeaderRecord *)g_CurrentSetup.propDefs; pd && pd->type != PROPDEF_END;
         pd = &pd[sizepropdef(pd)]) {
        const struct DoorRecord *door = (const struct DoorRecord *)pd;
        const struct BoundPadRecord *pad;
        struct XbdDoorIn *in;

        if (pd->type != PROPDEF_DOOR || !door->prop || door->pad < 0 || !g_CurrentSetup.boundpads)
            continue;
        if (nd == cap) {
            struct XbdDoorIn *g = (struct XbdDoorIn *)realloc(doors, sizeof(*g) * (size_t)(cap ? cap * 2 : 64));
            if (!g)
                break;
            doors = g;
            cap = cap ? cap * 2 : 64;
        }
        pad = &g_CurrentSetup.boundpads[door->pad];
        in = &doors[nd++];
        sysLogPrintf(LOG_NOTE, "xblalevel: door %d is %s (type %d)", nd - 1,
                     door->obj >= 0 && door->obj < g_PitemZCount && PitemZ_entries[door->obj].filename
                         ? PitemZ_entries[door->obj].filename : "?", (int)door->doorType);
        for (k = 0; k < 3; k++) {
            in->pos[k] = pad->pos.f[k] / scale;
            in->up[k] = pad->up.f[k];
            in->look[k] = pad->look.f[k];
            in->slide[k] = 0.0f;
        }
        in->lo[0] = pad->bbox.xmin / scale; in->hi[0] = pad->bbox.xmax / scale;
        in->lo[1] = pad->bbox.ymin / scale; in->hi[1] = pad->bbox.ymax / scale;
        in->lo[2] = pad->bbox.zmin / scale; in->hi[2] = pad->bbox.zmax / scale;
        if (door->doorType == DOORTYPE_VERTICAL || door->doorType == DOORTYPE_FALLAWAY) {
            for (k = 0; k < 3; k++)
                in->slide[k] = pad->look.f[k] * (pad->bbox.zmax - pad->bbox.zmin);
        } else if (door->doorType == DOORTYPE_SLIDING || door->doorType == DOORTYPE_FLEXI1
                   || door->doorType == DOORTYPE_FLEXI2 || door->doorType == DOORTYPE_FLEXI3) {
            for (k = 0; k < 3; k++)
                in->slide[k] = pad->up.f[k] * (pad->bbox.ymin - pad->bbox.ymax);
        }
    }
    if (nd > 0 && geometry(doors, nd)) {
        applyRoomSizes();
        resetRoomLoads();
    }
    else if (nd > 0)
        s_built = -1;   /* geometry failed: freeRooms ran, the file's rooms draw */
    free(doors);
    freeKeep();
}

int xblaLevelRouteWanted(int stage)
{
    return rowFor(stage) >= 0 && xblaHdRoomsWanted();
}

int xblaLevelRoomNeed(int room)
{
    const struct XlgRoom *o;
    s32 vtx, pri, sec;

    if (s_built != 1 || room <= 0 || room >= s_nrooms || (int)lvlGetCurrentStageToLoad() != s_stage)
        return 0;
    o = &s_rooms[room];
    if (!o->served)
        return 0;
    /* bgLoadRoomVtxData / PrimaryGdl / SecondaryGdl each want their size
     * (16-aligned) + 0x20 of what is left of the block */
    vtx = (s32)((o->nvtx * sizeof(Vtx) + 0xf) & ~0xf);
    pri = (s32)((o->npri ? o->npri : 1) * sizeof(Gfx));
    sec = (s32)(o->nsec * sizeof(Gfx));
    return vtx + pri + sec + 0x20;
}

const void *xblaLevelRoomData(int room, int kind, int *len)
{
    const struct XlgRoom *o;

    if (s_built != 1 || room <= 0 || room >= s_nrooms || (int)lvlGetCurrentStageToLoad() != s_stage)
        return NULL;
    o = &s_rooms[room];
    if (o->served) {
        switch (kind) {
        case XBLALEVEL_VTX:
            *len = (s32)(o->nvtx * sizeof(Vtx));
            return o->vtx;
        case XBLALEVEL_PRIMARY:
            if (!o->npri) {
                *len = (s32)sizeof(Gfx);
                return s_end;
            }
            *len = (s32)(o->npri * sizeof(Gfx));
            return o->pri;
        case XBLALEVEL_SECONDARY:
            if (!o->nsec)
                return NULL;
            *len = (s32)(o->nsec * sizeof(Gfx));
            return o->sec;
        }
    } else if (o->hidden && kind == XBLALEVEL_PRIMARY) {
        *len = (s32)sizeof(Gfx);
        return s_end;
    }
    return NULL;
}

/* D1004 (dev, reusable): GE_XBONLYROOMS=r1,r2,... draws only those rooms
 * (any level, HD or not) - which room a piece of the picture comes from, and
 * whether a room draws where it should. 0 (draw it) unless set. */
int xblaLevelRoomSkip(int room)
{
    static int parsed;
    static uint8_t only[256];
    static int on;
    if (!parsed) {
        const char *e = getenv("GE_XBONLYROOMS");
        parsed = 1;
        if (e && *e) {
            char buf[512], *tok;
            snprintf(buf, sizeof(buf), "%s", e);
            for (tok = strtok(buf, ","); tok; tok = strtok(NULL, ","))
                if (atoi(tok) >= 0 && atoi(tok) < 256) {
                    only[atoi(tok)] = 1;
                    on = 1;
                }
            sysLogPrintf(LOG_NOTE, "xblalevel: GE_XBONLYROOMS=%s: only those rooms drawn (D1004)", e);
        }
    }
    return on && (room < 0 || room >= 256 || !only[room]);
}

/* D1005, Dab gebeanStageFogRoom (gebeanstage.c:3818): after bg.c's fog swap
 * (DL_LUT_PRIMARY/SECONDARY_ADDFOG), every render mode of a served room takes
 * G_RM_FOG_SHADE_A as its first cycle - cut-outs, decals and whatever the
 * swap did not know. Dam's far mountainside drew as a scatter of unfogged
 * triangles over fogged ones (the fogged ones sky-coloured at that distance:
 * "broken triangles in the sky"). Called only on a fogged level. */
void xblaLevelFogRoom(int room, void *priv, int prilen, void *secv, int seclen)
{
    const uint32_t cycle1 = 0xcccc0000u;   /* the first cycle's blender (P, A, M, B) */
    const uint32_t fog = (uint32_t)G_RM_FOG_SHADE_A & cycle1;
    int pass, n = 0;

    if (s_built != 1 || room <= 0 || room >= s_nrooms || (int)lvlGetCurrentStageToLoad() != s_stage
        || !s_rooms[room].served)
        return;
    for (pass = 0; pass < 2; pass++) {
        Gfx *g = (Gfx *)(pass ? secv : priv);
        const int len = pass ? seclen : prilen;
        int i;
        for (i = 0; g && i < len / (int)sizeof(Gfx); i++)
            if ((uint32_t)(g[i].words.w0 >> 24) == 0xB9 && ((uint32_t)g[i].words.w0 & 0xffffu) == 0x031d) {
                const uint32_t w1 = (uint32_t)g[i].words.w1;
                if ((w1 & cycle1) != fog) {
                    g[i].words.w1 = (w1 & ~cycle1) | fog;
                    n++;
                }
            }
    }
    if (n && GE_ENVFLAG("GE_XBROOMLOG"))
        sysLogPrintf(LOG_NOTE, "xblalevel: room %d: %d render modes fogged (D1005)", room, n);
}

/* D1009: what a served room's corners were written times (1 for every other room): bgroomtrans.c divides it out of the
 * room matrix, so the picture is the same and the corners are that much finer. */
float portXblaRoomVtxScale(int room)
{
    if (s_built != 1 || room <= 0 || room >= s_nrooms || (int)lvlGetCurrentStageToLoad() != s_stage || !s_rooms[room].served)
        return 1.0f;
    return s_rooms[room].vs > 0.0f ? s_rooms[room].vs : 1.0f;
}
