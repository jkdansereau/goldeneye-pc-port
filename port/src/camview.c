/*
 * D1004: a placed camera for any level, through GoldenEye's own cutscene
 * camera (cameramode 1, bondviewSetCurrentPlayerPosition). The room drawing
 * follows the camera's stand tile: the floor tile under the eye
 * (stanFindTileBelowPos, in `room` when given), else the tile the walk from
 * the player's reaches. Dev / capture tool, inert unless set:
 *
 *   GE_CAMVIEW="x,y,z,lx,ly,lz"           eye and the point it looks at (world units)
 *   GE_CAMVIEW="x,y,z,lx,ly,lz,from"      from the from'th rendered frame on
 *   GE_CAMVIEW="x,y,z,lx,ly,lz,from,room" the floor tile looked for in that room
 *
 * Pair with GE_PCDUMP / GE_QUITFRAME for a headless capture of a reported view.
 * F12 (video.c) logs the live camera in this form, so a maintainer's
 * screenshot carries the string that reproduces it (portCamViewDescribe).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern float sqrtf(float);   /* not <math.h>: the game header shadows it (porting-notes D54) */
#include <ultra64.h>
#include "bondtypes.h"
#include "game/player.h"
#include "system.h"
#include "camtrace.h"   /* D1216 */

extern void currentPlayerSetCameraMode(s32 mode);
extern void bondviewSetCurrentPlayerPosition(coord3d *pos, coord3d *pos2, coord3d *offset, StandTile *tile, coord3d *stan_walk_start);
extern s32 lvlGetCurrentStageToLoad(void);
extern StandTile *stanFindTileBelowPos(coord3d *pos, u8 *rooms, f32 *yRtn);

static int s_parsed;
static int s_on;
static float s_eye[3], s_at[3];
static int s_from, s_frames, s_logged, s_room = -1;

/* Called by bondviewRenderDebugBondView (bondview2.c) before it reads the
 * camera: with GE_CAMVIEW set, the camera is the placed one. */
void portCamViewTick(void)
{
    if (portCamTraceOn() && g_CurrentPlayer) {   /* D1216 */
        const struct player *p = g_CurrentPlayer;
        extern s32 g_ClockTimer;
        portCamTrace('C', "%.3f %.3f %.3f %.3f %.3f %d %.0f %.0f %.0f %.4f %.4f %.4f %d", (double)p->vv_theta, (double)p->vv_verta,
                     (double)p->autoaimx, (double)p->autoaimy, (double)p->speedtheta, (int)g_ClockTimer,
                     p->prop ? (double)p->prop->pos.x : 0.0, p->prop ? (double)p->prop->pos.y : 0.0, p->prop ? (double)p->prop->pos.z : 0.0,
                     (double)p->crosshair_x_pos, (double)p->crosshair_y_pos, (double)p->gun_azimuth_angle, p->autoaim_target_x != NULL);
    }
    {   /* D1031: GE_SHOTLIST drives the camera view by view (spotcheck.c) */
        extern int portSpotTick(float eye[3], float at[3], int *room);
        static int s_spot;
        if (portSpotTick(s_eye, s_at, &s_room)) {
            s_spot = 1;
            s_on = 1;
            s_from = 0;
            s_frames = 1;
            s_parsed = 1;
        } else if (s_spot)
            return;
    }
    if (!s_parsed) {
        const char *e = getenv("GE_CAMVIEW");
        s_parsed = 1;
        if (e && *e)
            s_on = sscanf(e, "%f,%f,%f,%f,%f,%f,%d,%d", &s_eye[0], &s_eye[1], &s_eye[2], &s_at[0], &s_at[1], &s_at[2], &s_from, &s_room) >= 6;
        if (e && *e && !s_on)
            sysLogPrintf(LOG_WARNING, "camview: GE_CAMVIEW='%s' is not x,y,z,lx,ly,lz[,from[,room]]", e);
    }
    if (!s_on || !g_CurrentPlayer || !g_CurrentPlayer->field_488.current_tile_ptr_for_portals)
        return;
    if (s_frames++ < s_from)
        return;
    {
        coord3d eye, at, up;
        StandTile *under;
        u8 rooms[2];
        f32 floory;
        eye.x = s_eye[0]; eye.y = s_eye[1]; eye.z = s_eye[2];
        at.x = s_at[0]; at.y = s_at[1]; at.z = s_at[2];
        up.x = 0.0f; up.y = 1.0f; up.z = 0.0f;
        rooms[0] = (u8)s_room;
        rooms[1] = 0xff;
        under = stanFindTileBelowPos(&eye, s_room >= 0 ? rooms : NULL, &floory);
        currentPlayerSetCameraMode(1);
        if (under) {
            g_CurrentPlayer->cameratile = NULL;   /* walk from the tile under the eye to the eye itself */
            bondviewSetCurrentPlayerPosition(&eye, &at, &up, under, &eye);
        } else
            bondviewSetCurrentPlayerPosition(&eye, &at, &up, g_CurrentPlayer->field_488.current_tile_ptr_for_portals,
                                             &g_CurrentPlayer->field_488.pos);
        if (!s_logged++)
            sysLogPrintf(LOG_NOTE, "camview: stage %d, camera at (%.0f %.0f %.0f) looking at (%.0f %.0f %.0f), room %d (%s) (D1004)",
                         (int)lvlGetCurrentStageToLoad(), s_eye[0], s_eye[1], s_eye[2], s_at[0], s_at[1], s_at[2],
                         g_CurrentPlayer->cameratile ? (int)g_CurrentPlayer->cameratile->room : -1,
                         under ? "the floor under the eye" : "no floor under the eye: walked from the player");
    }
}

/* Called by bondviewUpdateCameraMatrices (bondview2.c) with the camera it
 * builds the view from - every mode's (gameplay, intro, cutscene, death) */
static float s_noteEye[3], s_noteLook[3];
static int s_noted;
/* D1221: the room and stage are snapshotted here, on the game thread, while
 * the player that built this camera is valid. portCamViewDescribe runs on the
 * render thread (F12) and used to read g_CurrentPlayer's tile pointers itself;
 * after a level -> title change those point into the freed stage pool, and
 * the read crashed (0xc0000005, chaos sign-off 2026-11-24). */
static int s_noteRoom = -1, s_noteStage = -1;

void portCamViewNote(const void *posv, const void *lookv)
{
    const coord3d *pos = (const coord3d *)posv, *look = (const coord3d *)lookv;
    s_noteEye[0] = pos->x; s_noteEye[1] = pos->y; s_noteEye[2] = pos->z;
    s_noteLook[0] = look->x; s_noteLook[1] = look->y; s_noteLook[2] = look->z;
    s_noteRoom = -1;
    if (g_CurrentPlayer) {
        if (g_CurrentPlayer->cameramode == 1 && g_CurrentPlayer->cameratile)
            s_noteRoom = g_CurrentPlayer->cameratile->room;
        else if (g_CurrentPlayer->field_488.current_tile_ptr_for_portals)
            s_noteRoom = g_CurrentPlayer->field_488.current_tile_ptr_for_portals->room;
    }
    s_noteStage = (int)lvlGetCurrentStageToLoad();
    s_noted = 1;
}

/* D1006: the drawn camera's height (Dam's release fog reaches further the lower it is) */
float portCamViewEyeY(void)
{
    return s_noted ? s_noteEye[1] : 1.0e9f;
}

/* The camera last drawn as a GE_CAMVIEW string (the eye, and a point 1000
 * units along the view), for the F12 log line; out empty before the first. */
void portCamViewDescribe(char *out, size_t n)
{
    float len, k;
    const int room = s_noteRoom, stage = s_noteStage;
    if (!n)
        return;
    out[0] = 0;
    /* D1221: snapshot only; no camera line once the stage has changed (the
     * menus after a level would otherwise report the level's last camera) */
    if (!s_noted || stage != (int)lvlGetCurrentStageToLoad())
        return;
    len = sqrtf(s_noteLook[0] * s_noteLook[0] + s_noteLook[1] * s_noteLook[1] + s_noteLook[2] * s_noteLook[2]);
    k = len > 0.0f ? 1000.0f / len : 0.0f;
    snprintf(out, n, "stage %d room %d GE_CAMVIEW=\"%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,0,%d\"", stage, room,
             s_noteEye[0], s_noteEye[1], s_noteEye[2],
             s_noteEye[0] + s_noteLook[0] * k, s_noteEye[1] + s_noteLook[1] * k, s_noteEye[2] + s_noteLook[2] * k, room);
}
