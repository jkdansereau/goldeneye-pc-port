/*
 * D1004: a placed camera for any level, through GoldenEye's own cutscene
 * camera (cameramode 1, bondviewSetCurrentPlayerPosition: the camera's floor
 * tile and room are found by walking the stand tiles from the player's, and
 * the room drawing follows that room). Dev / capture tool, inert unless set:
 *
 *   GE_CAMVIEW="x,y,z,lx,ly,lz"      eye and the point it looks at (world units)
 *   GE_CAMVIEW="x,y,z,lx,ly,lz,from" the same from the from'th rendered frame on
 *
 * Pair with GE_PCDUMP / GE_QUITFRAME for a headless capture of a reported view.
 * F12 (video.c) logs the live camera in this form, so a maintainer's
 * screenshot carries the string that reproduces it (portCamViewDescribe).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ultra64.h>
#include "bondtypes.h"
#include "game/player.h"
#include "system.h"

extern void currentPlayerSetCameraMode(s32 mode);
extern void bondviewSetCurrentPlayerPosition(coord3d *pos, coord3d *pos2, coord3d *offset, StandTile *tile, coord3d *stan_walk_start);
extern s32 lvlGetCurrentStageToLoad(void);

static int s_parsed;
static int s_on;
static float s_eye[3], s_at[3];
static int s_from, s_frames, s_logged;

/* Called by bondviewRenderDebugBondView (bondview2.c) before it reads the
 * camera: with GE_CAMVIEW set, the camera is the placed one. */
void portCamViewTick(void)
{
    if (!s_parsed) {
        const char *e = getenv("GE_CAMVIEW");
        s_parsed = 1;
        if (e && *e)
            s_on = sscanf(e, "%f,%f,%f,%f,%f,%f,%d", &s_eye[0], &s_eye[1], &s_eye[2], &s_at[0], &s_at[1], &s_at[2], &s_from) >= 6;
        if (e && *e && !s_on)
            sysLogPrintf(LOG_WARNING, "camview: GE_CAMVIEW='%s' is not x,y,z,lx,ly,lz[,from]", e);
    }
    if (!s_on || !g_CurrentPlayer || !g_CurrentPlayer->field_488.current_tile_ptr_for_portals)
        return;
    if (s_frames++ < s_from)
        return;
    {
        coord3d eye, at, up;
        eye.x = s_eye[0]; eye.y = s_eye[1]; eye.z = s_eye[2];
        at.x = s_at[0]; at.y = s_at[1]; at.z = s_at[2];
        up.x = 0.0f; up.y = 1.0f; up.z = 0.0f;
        currentPlayerSetCameraMode(1);
        bondviewSetCurrentPlayerPosition(&eye, &at, &up, g_CurrentPlayer->field_488.current_tile_ptr_for_portals,
                                         &g_CurrentPlayer->field_488.pos);
        if (!s_logged++)
            sysLogPrintf(LOG_NOTE, "camview: stage %d, camera at (%.0f %.0f %.0f) looking at (%.0f %.0f %.0f), room %d (D1004)",
                         (int)lvlGetCurrentStageToLoad(), s_eye[0], s_eye[1], s_eye[2], s_at[0], s_at[1], s_at[2],
                         g_CurrentPlayer->cameratile ? (int)g_CurrentPlayer->cameratile->room : -1);
    }
}

/* The live camera as a GE_CAMVIEW string (eye, and a point 1000 units along
 * the view), for the F12 log line; out empty when there is no player. */
void portCamViewDescribe(char *out, size_t n)
{
    const struct collision434 *c;
    if (!n)
        return;
    out[0] = 0;
    if (!g_CurrentPlayer)
        return;
    c = &g_CurrentPlayer->field_488;
    if (g_CurrentPlayer->cameramode == 1)
        snprintf(out, n, "stage %d room %d GE_CAMVIEW=\"%.0f,%.0f,%.0f,%.0f,%.0f,%.0f\"", (int)lvlGetCurrentStageToLoad(),
                 g_CurrentPlayer->cameratile ? (int)g_CurrentPlayer->cameratile->room : -1,
                 g_CurrentPlayer->pos.x, g_CurrentPlayer->pos.y, g_CurrentPlayer->pos.z,
                 g_CurrentPlayer->pos2.x, g_CurrentPlayer->pos2.y, g_CurrentPlayer->pos2.z);
    else
        snprintf(out, n, "stage %d room %d GE_CAMVIEW=\"%.0f,%.0f,%.0f,%.0f,%.0f,%.0f\"", (int)lvlGetCurrentStageToLoad(),
                 c->current_tile_ptr_for_portals ? (int)c->current_tile_ptr_for_portals->room : -1,
                 c->pos.x, c->pos.y, c->pos.z,
                 c->pos.x + c->applied_view.x * 1000.0f, c->pos.y + c->applied_view.y * 1000.0f,
                 c->pos.z + c->applied_view.z * 1000.0f);
}
