/*
 * D909 (Rule-2 sign-off, docs/dev/notes/XBLA-ROUND1-PROMPTS.md): the XBLA
 * every-room gate, the PC-side of Dab's XBLA-only engine path.
 *
 * The gate is data, not a build flag: tools_pc/xbla/xbla_rooms.py emit appends
 * a "xbla-rooms-<stage>" marker blob (magic XRM1: stage, N64 room count, XBLA
 * mesh bbox diagonal in file units) to the pccg sidecar.  A stage carrying the
 * marker runs Dab's room behaviours (see the XBLA-ROUND1-PROMPTS.md scope):
 * draw every room (no portal visibility walk, no room-box culling), a far
 * plane raised to the stage mesh's bbox diagonal, a room-matrix cache sized to
 * the level's room count, and room matrices whose translation exceeds s16
 * held as floats (G_MTX_FLOATS).
 *
 * Without the marker (every stock level, and an XBLA level without its rooms
 * data) everything here is a no-op and the N64 path is untouched.
 */
#ifndef XBLAROOMS_H
#define XBLAROOMS_H

#ifdef __cplusplus
extern "C" {
#endif

int   portXblaRoomsActive(void);  /* marker present for the current stage */
int   portXblaRoomsCount(void);   /* N64 room count from the marker; 0 if absent */
float portXblaRoomsMeshDiag(void);/* XBLA mesh bbox diagonal, file units; 0 if absent */
void  portXblaRoomsTickFar(void); /* Dab gebeanStageTickFar(), marker-driven */
float portXblaRoomsFarOwn(void);   /* D910: level's own far pre-raise; 0 if absent/unraised */
/* D918 (Dab gebeanStageFogFactor): after gSPFogPosition(min, max), the same
 * fog for the level's own far under the raised one, as G_SETFOGLINE_EXT
 * floats. Returns gdl unchanged unless the far is raised. Gfx * as void *. */
void *portXblaRoomsFogLine(void *gdl, int min, int max);
/* D931: the same for geometry drawn at `depth` eye units per unit of the depth
 * it really stands at (the backdrop, scaled towards the eye); emitted on any
 * route stage, raised or not. */
void *portXblaRoomsFogLineAt(void *gdl, int min, int max, float depth);
int   portXbdbgOn(void);          /* D910 GE_XBDBG probe gate; 0 unless set */
/* The runtime route (xblalevelgame.c) turns the stage's marker on without a
 * pccg blob; meshdiag < 0 keeps the value set before. */
void  portXblaRoomsSetRuntime(int stage, int roomcount, float meshdiag);
/* The runtime route's backdrop (xblabackdrop.c): Dab takeBackdrop()'s
 * triangles with the stand-in of each picture, copied; num = 0 drops them. */
struct XbmTri;
void  xblaBackdropSetRuntime(int stage, const struct XbmTri *tris, int num, void *const *stand);

#ifdef __cplusplus
}
#endif

#endif
