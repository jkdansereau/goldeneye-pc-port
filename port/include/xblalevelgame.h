/*
 * XBLA level, runtime route, game side (port/src/xblalevelgame.c): GoldenEye's
 * rooms served from the XBLA level mesh. Inert unless GE_XBROOMS=1, an XBLA
 * dump is present and the stage is on the route.
 */
#ifndef XBLALEVELGAME_H
#define XBLALEVELGAME_H

enum { XBLALEVEL_VTX, XBLALEVEL_PRIMARY, XBLALEVEL_SECONDARY };

/* load_bg_file(), after the room sizes are read and before the room boxes:
 * builds the level once per stage, then sets the served rooms' sizes.
 * `bgname` = levelinfotable[levelentry_index].bg_seg_filename. */
void xblaLevelLoad(void *bgname);

/* A served room's data in the PC layout (Vtx / Gfx), its byte size in *len,
 * or NULL to load the file's. */
const void *xblaLevelRoomData(int room, int kind, int *len);

/* GE_XBROOMS=1, the stage is on the route and an XBLA dump is present
 * (bossMainloop sizes the room pool from it, before load_bg_file). */
int xblaLevelRouteWanted(int stage);

/* Bytes bgLoadRoomModelData's block needs to take served room `room`
 * whole; 0 when the room is not served. */
int xblaLevelRoomNeed(int room);

/* Encoding multiplier for a served room's local vertices; 1 otherwise. */
float portXblaRoomVtxScale(int room);

/* D919: 1 when a served room's G_SETTIMG w1 loads a cut-out or translucent
 * picture (a bullet passes it, as GoldenEye's railings never stopped one). */
int xblaLevelTilePassesShots(unsigned long long w1);

/* D921 (Dab gebeanStageTickCamera): per tick; authored = GoldenEye's own
 * camera (intro, swirl, mission end). view = world-to-camera (row vectors,
 * file units x scale), proj = the projection. */
void xblaLevelTickCamera(int authored, const float view[4][4], const float proj[4][4], float scale);
/* D921: before a served room's primary list, its culling (Gfx * as void *) */
void *xblaLevelRoomCull(void *gdl, int room);
/* D922 (Dab geWaterTick): rebuild the water motion list from GoldenEye's
 * own water floats; per tick on the route */
void xblaLevelTickWater(void);
/* D923 (Dab closeDoorGaps): after GoldenEye's setup made its doors (lv.c,
 * after proplvreset2), the rooms again with the doorways closed to the doors */
void xblaLevelDoorsReady(void);

#endif
