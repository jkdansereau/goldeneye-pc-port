/*
 * D1006: the XBLA release's own fog for the HD levels.
 *
 * Dab gebeanstage.c:3400-3830 (gebeanStageFog / FogLine / ObjFog). The release
 * (default.xex) carries an environment table in Perfect Dark's fogenvironment
 * layout, 56 bytes a row, the level id first; at +0x24 the distance the fog is
 * whole at, at +0x28 its colour. The environment tick fogs linearly from -100 to
 * that distance, in that colour. GoldenEye's N64 fog (z/w, its own colour) stays
 * for everything that is not an HD stage: portXblaRoomsActive() is the gate, so
 * Original N64 and every stock level never reach this file's output.
 *
 * Distances are in the units of GoldenEye's own FarFog, which is the eye depth of
 * the stock room matrices we keep (Dam's base 15000 is its N64 far plane, checked
 * 2026-10-19), so the rooms' `depth` is 1; Dab's bg->gfx factor belongs to his
 * converted coordinates. The line goes to the renderer as G_SETFOGLINE_EXT with
 * the linear bit (fog at the eye depth).
 *
 * GE_XBFOG=0 keeps GoldenEye's own fog on an HD stage (A/B switch).
 * Not ported yet (D1006 follow-ups): the gas/sky-switch fade (Dab :3783) and
 * the Community Edition's patched default.xex.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ultra64.h>

#include "xblarooms.h"
#include "xblaprops.h"
#include "system.h"
#include "envflag.h"

extern char *getenv(const char *);
extern s32  lvlGetCurrentStageToLoad(void);
extern f32  get_room_data_float2(void);   /* src/game/bg.c: the bg->gfx scale */
extern f32  bgGetLevelVisibilityScale(void);
extern void viGetZRange(f32 *zrange);
extern float portCamViewEyeY(void);       /* port/src/camview.c: the camera last drawn */
extern int   portFogTransition(float *frac, float *farRatio, unsigned char torgb[3]);   /* src/game/bgfog.c (D1011) */

#define OP_SETFOGLINE_EXT 0x4b   /* port/fast3d/gbiex.h */
#define FOGLINE_OFFSET    0x1
#define FOGLINE_LINEAR    0x2

#define FOG_ROW   56
#define FOG_MAX   128
#define FOG_START -100.0f

/* Dam's fog reaches further the lower the player is: +65000 at 2782 and under,
 * nothing at 9161 and over (GoldenEye's raw heights; ours are unshifted, Dab's
 * constants carry his conversion's +13219). */
#define FOG_DAM       33
#define FOG_DAM_REACH 65000.0f
#define FOG_DAM_LOW   2782.0f
#define FOG_DAM_HIGH  9161.0f
#define FOG_SURFACE2  43

struct fogrow {
    int16_t level;
    int32_t end;
    uint32_t rgb;
};

/* The retail table's HD columns, for a dump whose default.xex is not there */
static const struct fogrow s_retail[] = {
    { 22, 3500, 0x000008 },  { 23, 10000, 0x000000 }, { 24, 3000, 0x000000 },  { 25, 1500, 0x000008 },
    { 27, 10000, 0x100000 }, { 28, 15000, 0x000000 }, { 29, 7500, 0x101820 },  { 30, 5000, 0x000008 },
    { 31, 5000, 0x280000 },  { 32, 20000, 0x103060 }, { 33, 15000, 0x85adca }, { 34, 5000, 0x102001 },
    { 35, 55000, 0x85adca }, { 36, 45000, 0xa49682 }, { 37, 2500, 0x182000 },  { 38, 6000, 0x181828 },
    { 39, 6000, 0x080008 },  { 41, 30000, 0x6080a0 }, { 43, 10000, 0x201010 },
};

static struct fogrow s_rows[FOG_MAX];
static int s_numRows = -1;

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Statue's row is first in the release (level 22, near 15, far 3500); the rows
 * run in 56s to one whose level is 0. Returns the rows' byte length, 0 if absent. */
static uint32_t tableFind(const uint8_t *xex, uint32_t len, uint32_t *at)
{
    static const uint8_t first[] = { 0x00, 0x16, 0x00, 0x0f, 0x0d, 0xac };

    for (uint32_t o = 0; o + FOG_ROW <= len; o += 2) {
        uint32_t n;

        if (memcmp(xex + o, first, sizeof(first)) != 0)
            continue;
        for (n = 0; n < FOG_MAX && o + (n + 1) * FOG_ROW <= len; n++) {
            const int id = (int16_t)(xex[o + n * FOG_ROW] << 8 | xex[o + n * FOG_ROW + 1]);

            if (id == 0) {
                *at = o;
                return (n + 1) * FOG_ROW;
            }
            if (id < 0 || id >= 1000)
                break;
        }
    }
    return 0;
}

static void tableRead(const uint8_t *rows, uint32_t len)
{
    s_numRows = 0;
    for (uint32_t o = 0; o + FOG_ROW <= len && s_numRows < FOG_MAX; o += FOG_ROW) {
        struct fogrow *f = &s_rows[s_numRows];

        f->level = (int16_t)(rows[o] << 8 | rows[o + 1]);
        if (f->level == 0)
            break;
        f->end = (int32_t)be32(rows + o + 0x24);
        f->rgb = be32(rows + o + 0x28) >> 8;
        s_numRows++;
    }
}

static void tableLoad(void)
{
    const char *files;
    const char *from = "the retail rows built in";

    if (s_numRows >= 0)
        return;
    s_numRows = 0;
    files = xblaDumpFiles();
    if (files) {
        char path[760];
        FILE *fp;

        snprintf(path, sizeof(path), "%s/../default.xex", files);
        fp = fopen(path, "rb");
        if (fp) {
            long size;
            uint8_t *data = NULL;

            if (fseek(fp, 0, SEEK_END) == 0 && (size = ftell(fp)) > 0 && fseek(fp, 0, SEEK_SET) == 0 &&
                (data = malloc(size)) != NULL) {
                uint32_t at, n;

                if (fread(data, 1, size, fp) == (size_t)size && (n = tableFind(data, (uint32_t)size, &at)) > 0) {
                    tableRead(data + at, n);
                    from = "the release's default.xex";
                }
                free(data);
            }
            fclose(fp);
        }
    }
    if (s_numRows == 0) {
        for (unsigned i = 0; i < sizeof(s_retail) / sizeof(s_retail[0]); i++)
            s_rows[s_numRows++] = s_retail[i];
    }
    for (int i = 0; i < s_numRows; i++) {
        /* Facility's 0x102001 reads as GoldenEye's 0x102010 with two nibbles swapped */
        if (s_rows[i].level == 34 && s_rows[i].rgb == 0x102001)
            s_rows[i].rgb = 0x102010;
        /* Surface 2: the Community Edition's one correction ("closer to N64") */
        if (s_rows[i].level == FOG_SURFACE2 && s_rows[i].end == 10000)
            s_rows[i].end = 6500;
    }
    sysLogPrintf(LOG_NOTE, "xblafog: the HD levels' fog: %d rows from %s (D1006)", s_numRows, from);
}

/* The release's fog for the HD stage being drawn: where it starts and where it
 * is whole in world units, and its colour. 0 when the stage is not an HD one,
 * GE_XBFOG=0, or the release has no fog for the level. */
int portXblaFogGet(float *start, float *end, uint8_t rgb[3])
{
    const char *e;
    int stage, i;

    if (!portXblaRoomsActive())
        return 0;
    e = GE_ENVSTR("GE_XBFOG");
    if (e && *e == '0')
        return 0;
    tableLoad();
    stage = (int)lvlGetCurrentStageToLoad();
    for (i = 0; i < s_numRows && s_rows[i].level != stage; i++)
        ;
    if (i == s_numRows)
        return 0;

    *start = FOG_START;
    *end = (float)s_rows[i].end;
    if (stage == FOG_DAM) {
        const float t = (FOG_DAM_HIGH - portCamViewEyeY()) / (FOG_DAM_HIGH - FOG_DAM_LOW);

        *end += FOG_DAM_REACH * (t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t);
    }
    rgb[0] = s_rows[i].rgb >> 16;
    rgb[1] = s_rows[i].rgb >> 8;
    rgb[2] = s_rows[i].rgb;
    {   /* once a stage: the numbers the unit question (world vs eye depth) rests on */
        static int logged = -1;

        if (logged != stage) {
            f32 zr[2];

            logged = stage;
            viGetZRange(zr);
            sysLogPrintf(LOG_NOTE, "xblafog: stage %d fog start %.0f end %.0f rgb %02x%02x%02x; zrange %.1f..%.1f, bg2gfx %.6f, visscale %.3f (D1006)",
                         stage, *start, *end, rgb[0], rgb[1], rgb[2], zr[0], zr[1], get_room_data_float2(),
                         bgGetLevelVisibilityScale());
        }
    }
    {   /* Dab gebeanstage.c:3783: GoldenEye's gas cloud (and sky switch) fades the level's fog to its second sky
         * (bgfog.c fogSwitchToSolosky2): the release's fog closes in by the same share as GoldenEye's own far fog
         * (Facility's goes from 5000 to 1000) and takes the second sky's colour, the gas's green. Not in effect
         * (share 0) unless the level asked for it. */
        float frac, ratio;
        uint8_t torgb[3];

        if (portFogTransition(&frac, &ratio, torgb)) {
            const float share = 1.0f + frac * (ratio - 1.0f);
            int c;

            *end = *start + (*end - *start) * share;
            for (c = 0; c < 3; c++)
                rgb[c] = (uint8_t)((float)rgb[c] + frac * ((float)torgb[c] - (float)rgb[c]));
        }
    }
    return 1;
}

/* Fog colour + linear line for geometry drawn at `depth` eye units per unit of
 * the depth it really stands at (1 = the rooms). gdl unchanged if the release
 * fog does not apply. */
void *portXblaFogApplyAt(void *gdlv, float depth)
{
    Gfx *gdl = (Gfx *)gdlv;
    float start, end;
    uint8_t rgb[3];
    union { float f; uint32_t u; } m, o;

    if (!portXblaFogGet(&start, &end, rgb) || end <= start || depth <= 0.0f)
        return gdlv;
    m.f = 255.0f / ((end - start) * depth);
    o.f = -start * 255.0f / (end - start);
    gDPSetFogColor(gdl++, rgb[0], rgb[1], rgb[2], 0xff);
    gdl->words.w0 = ((uintptr_t)OP_SETFOGLINE_EXT << 24) | FOGLINE_LINEAR;
    gdl->words.w1 = m.u;
    gdl++;
    gdl->words.w0 = ((uintptr_t)OP_SETFOGLINE_EXT << 24) | FOGLINE_LINEAR | FOGLINE_OFFSET;
    gdl->words.w1 = o.u;
    gdl++;
    return gdl;
}

void *portXblaFogApply(void *gdl)
{
    return portXblaFogApplyAt(gdl, 1.0f);
}

/* A prop's or chr's share of the release's fog at its depth (fogGetPropDistColor):
 * 2 = no fog, 1 = fog colour applies at *frac, 0 = wholly fogged; -1 = the
 * release fog does not apply (the caller keeps GoldenEye's). */
int portXblaFogObj(float zDepth, float *frac, float rgbf[3])
{
    float start, end, world;
    uint8_t rgb[3];

    if (!portXblaFogGet(&start, &end, rgb) || end <= start)
        return -1;
    /* zDepth is in FarFog / visibility-scale units: the eye depth, which is
     * what the table counts in, is zDepth * visibility scale */
    world = zDepth * bgGetLevelVisibilityScale();
    *frac = (world - start) / (end - start);
    rgbf[0] = rgb[0] / 255.0f;
    rgbf[1] = rgb[1] / 255.0f;
    rgbf[2] = rgb[2] / 255.0f;
    if (*frac < 0.0f)
        return 2;
    if (*frac > 1.0f)
        return 0;
    return 1;
}
