/*
 * D909 (Rule-2 sign-off, docs/dev/notes/XBLA-ROUND1-PROMPTS.md): the XBLA
 * every-room gate, the port side of Dab's XBLA-only engine path.
 *
 * The gate is data, not a build flag.  tools_pc/xbla/xbla_rooms.py emit
 * appends a "xbla-rooms-<stage>" marker blob to the pccg sidecar:
 *
 *     magic "XRM1" | uint32 stage | uint32 roomcount | float meshdiag
 *     (16 bytes, little-endian; meshdiag = the XBLA mesh's bbox diagonal
 *      in file units, the far-plane bound of Dab gebeanStageTickFar())
 *
 * A stage carrying the marker runs Dab's room behaviours (see
 * port/include/xblarooms.h); every stage without it is byte-identical to the
 * stock N64 path (portXblaRoomsActive() returns 0 and nothing here runs).
 */
#include <stdint.h>
#include <string.h>

#include <ultra64.h>

#include "pccg.h"
#include "xblarooms.h"
#include "xbla.h"
#include "envflag.h"
#define OP_SETFOGLINE_EXT 0x4b      /* port/fast3d/gbiex.h G_SETFOGLINE_EXT */
#define OP_FOGLINE_OFFSET 0x1       /* G_FOGLINE_OFFSET_EXT */

extern int  snprintf(char *, size_t, const char *, ...);
extern char *getenv(const char *);
extern void osSyncPrintf(const char *, ...);
extern void viGetZRange(f32 *zrange);
extern void viSetZRange(f32 near, f32 far);
extern f32  get_room_data_float2(void);   /* src/game/bg.c: the bg->gfx scale */
extern s32  lvlGetCurrentStageToLoad(void);
extern float fabsf(float);

static const uint8_t *s_blob;
static uint32_t       s_size;
static int            s_stage = -2;
static int            s_active = 0;
static int            s_roomcount;
static float          s_meshdiag;

/* D909 TickFar far-plane memoization (file scope so the XBLA backdrop can
 * read the level's own far via portXblaRoomsFarOwn()). */
static int  s_farRaised = 0;
static f32  s_farOwn    = 0.0f;   /* the level's own far, captured pre-raise */
static f32  s_farSet    = 0.0f;

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* D910 probe gate (GE_XBDBG, tooling - not Rule-2 scope): the XBLA backdrop
 * dome-vs-far-plane diagnosis.  -1 unread, 0 off, 1 on; every print in the
 * probe is gated on this, so unset => no output, no behavior change. */
static int s_xbdbg = -1;
int portXbdbgOn(void)
{
    if (s_xbdbg < 0)
        s_xbdbg = (getenv("GE_XBDBG") != NULL) ? 1 : 0;
    return s_xbdbg;
}

/* the runtime route's marker (portXblaRoomsSetRuntime), for one stage */
static int   s_rtStage = -2;
static int   s_rtRooms;
static float s_rtDiag;

void portXblaRoomsSetRuntime(int stage, int roomcount, float meshdiag)
{
    s_rtStage = stage;
    s_rtRooms = roomcount;
    if (meshdiag >= 0.0f)
        s_rtDiag = meshdiag;
    s_stage = -2;                      /* re-read on the next query */
}

static void refresh(int stage)
{
    char name[32];

    s_active = 0;
    s_roomcount = 0;
    s_meshdiag = 0.0f;
    s_stage = stage;
    s_blob = NULL;
    snprintf(name, sizeof(name), "xbla-rooms-%d", stage);
    if (stage == s_rtStage) {
        s_active = 1;
        s_roomcount = s_rtRooms;
        s_meshdiag = s_rtDiag;
        return;
    }
    /* D997: an offline-baked blob honours Mod.XblaHd (and the Original N64 preset) too */
    s_blob = xblaHdOn() ? (const uint8_t *)pccgFindBlob(name, &s_size) : NULL;
    if (s_blob && (s_size < 16 || memcmp(s_blob, "XRM1", 4) != 0))
        s_blob = NULL;
    if (s_blob) {
        s_active = 1;
        s_roomcount = (int)rd32(s_blob + 8);
        memcpy(&s_meshdiag, s_blob + 12, 4);
    }
}

int portXblaRoomsActive(void)
{
    int stage = (int)lvlGetCurrentStageToLoad();

    if (stage == s_stage)
        return s_active;
    refresh(stage);
    return s_active;
}

int portXblaRoomsCount(void)
{
    if (!portXblaRoomsActive())
        return 0;
    return s_roomcount;
}

float portXblaRoomsMeshDiag(void)
{
    if (!portXblaRoomsActive())
        return 0.0f;
    return s_meshdiag;
}

/* D910: the level's own far plane, captured by portXblaRoomsTickFar() just
 * before it raises the far to the XBLA mesh diagonal.  0 until the first
 * raise (and for every non-XBLA stage).  The XBLA backdrop scales its dome
 * against this value, not the raised far, so the dome stays at its
 * pre-D909 position (rounds 1-2) instead of being flung ~9x farther out when
 * D909 widens the far plane. */
float portXblaRoomsFarOwn(void)
{
    if (!portXblaRoomsActive())
        return 0.0f;
    return s_farOwn;
}

/*
 * D918, Dab gebeanStageFogFactor (gebeanstage.c:3400): GoldenEye's fog is a
 * line in the projected depth, fog = z/w * fm + fo, which gSPFogPosition(min,
 * max) sets for the projection's own near/far: fm = 128000 / (max - min), fo =
 * (500 - min) * 256 / (max - min). Raising the far (D909) changes z(w) = A - B
 * / w with A = (f + n) / (f - n), B = 2fn / (f - n), which moved the fog. The
 * same fog at every w under the raised A', B' is fm' = fm B / B', fo' = fo + A
 * fm - A' fm'; the floats go out as G_SETFOGLINE_EXT after the s16 pair.
 *
 * D931: `depth` is the eye depth something is drawn at per unit of the depth
 * it really stands at (1 for the rooms; less for the backdrop, drawn scaled
 * towards the eye, Dab gebeanStageFogLine(k * scale)). Drawn at w' = c w,
 * z/w' = A' - B' / (c w), so the same fog takes fm' = c fm B / B'. With the
 * far not raised, A' = A and B' = B. Off the route: nothing emitted.
 */
static Gfx *fogLineAt(Gfx *gdl, int min, int max, double depth)
{
    f32 zr[2];
    double n, f, f2, a, b, a2, b2, m, o, m2;
    union { float f; uint32_t u; } fm, fo;

    if (max <= min || depth <= 0.0 || !portXblaRoomsActive())
        return gdl;
    viGetZRange(zr);
    n = zr[0];
    f2 = zr[1];
    f = s_farRaised ? s_farOwn : f2;
    if (f <= n || f2 <= n)
        return gdl;
    a = (f + n) / (f - n);
    b = 2.0 * f * n / (f - n);
    a2 = (f2 + n) / (f2 - n);
    b2 = 2.0 * f2 * n / (f2 - n);
    m = 128000.0 / (max - min);
    o = (500.0 - min) * 256.0 / (max - min);
    m2 = depth * m * b / b2;
    fm.f = (float)m2;
    fo.f = (float)(o + a * m - a2 * m2);
    gdl->words.w0 = (uintptr_t)OP_SETFOGLINE_EXT << 24;
    gdl->words.w1 = fm.u;
    gdl++;
    gdl->words.w0 = ((uintptr_t)OP_SETFOGLINE_EXT << 24) | OP_FOGLINE_OFFSET;
    gdl->words.w1 = fo.u;
    gdl++;
    return gdl;
}

void *portXblaRoomsFogLine(void *gdlv, int min, int max)
{
    if (!s_farRaised)
        return gdlv;
    return fogLineAt((Gfx *)gdlv, min, max, 1.0);
}

void *portXblaRoomsFogLineAt(void *gdlv, int min, int max, float depth)
{
    return fogLineAt((Gfx *)gdlv, min, max, depth);
}

/*
 * Dab gebeanStageTickFar(): while the stage draws every room, the far plane
 * is at least the stage mesh's bbox diagonal (x1.05, scaled bg->gfx), so the
 * level's own far clip can never cut the mountains.  Save the level's own far
 * once, re-raise it if the environment moves the plane, and restore it when
 * the stage stops drawing every room.  No marker: want == 0 and both branches
 * are no-ops.
 */
void portXblaRoomsTickFar(void)
{
    f32 want, zr[2];

    /* GE_XBNOFAR=1: A/B switch, no far-plane raise (sky blow-up / depth-
     * precision check, 2026-10-12).  Inert when unset. */
    if (portXblaRoomsActive() && !GE_ENVFLAG("GE_XBNOFAR"))   /* every tick: cached (D302) */
        want = portXblaRoomsMeshDiag() * 1.05f * get_room_data_float2();
    else
        want = 0.0f;

    viGetZRange(zr);
    if (s_farRaised && (fabsf(zr[1] - s_farSet) > 1.0f))
        s_farRaised = 0;               /* something else moved the plane */
    if (want > zr[1] + 1.0f) {
        if (!s_farRaised)
            s_farOwn = zr[1];
        s_farRaised = 1;
        s_farSet = want;
        viSetZRange(zr[0], want);
    } else if (s_farRaised && want <= 0.0f) {
        s_farRaised = 0;
        viSetZRange(zr[0], s_farOwn);
    }

    /* D910 probe: the zrange at level-render start (this tick runs right
     * before bgLevelRender).  Re-reads after the raise/restore so the number
     * is the live far the level render sees, for comparison with the
     * backdrop-side number (pre-tick). */
    if (portXbdbgOn()) {
        f32 zc[2];
        viGetZRange(zc);
        osSyncPrintf("XBDBG: levelstart zfar=%.1f active=%d\n", zc[1], portXblaRoomsActive());
    }
}
