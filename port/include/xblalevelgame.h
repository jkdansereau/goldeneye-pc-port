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

#endif
