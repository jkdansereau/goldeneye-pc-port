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

static void refresh(int stage)
{
    char name[32];

    s_active = 0;
    s_roomcount = 0;
    s_meshdiag = 0.0f;
    s_stage = stage;
    s_blob = NULL;
    snprintf(name, sizeof(name), "xbla-rooms-%d", stage);
    s_blob = (const uint8_t *)pccgFindBlob(name, &s_size);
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
    static int farRaised = 0;
    static f32 farOwn = 0.0f;
    static f32 farSet = 0.0f;
    f32 want, zr[2];

    if (portXblaRoomsActive())
        want = portXblaRoomsMeshDiag() * 1.05f * get_room_data_float2();
    else
        want = 0.0f;

    viGetZRange(zr);
    if (farRaised && (fabsf(zr[1] - farSet) > 1.0f))
        farRaised = 0;               /* something else moved the plane */
    if (want > zr[1] + 1.0f) {
        if (!farRaised)
            farOwn = zr[1];
        farRaised = 1;
        farSet = want;
        viSetZRange(zr[0], want);
    } else if (farRaised && want <= 0.0f) {
        farRaised = 0;
        viSetZRange(zr[0], farOwn);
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
