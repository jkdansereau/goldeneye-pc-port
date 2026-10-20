/*
 * XBLA level, runtime route (plan step 6a): dealing the HD level's triangles
 * into GoldenEye's rooms. A faithful port of perfect-dark-dabs-mod's
 * port/src/gebeanstage.c build() (MIT, Dab) passes that decide where each
 * triangle goes: takeBackdrop() :2184, the deal + far-triangle move :3115-3190,
 * the hidden-room test :3197-3225 (fileTriNearBean :549). Host-testable: no
 * game headers. The game side (reading the level file's rooms, the per-room
 * leaves, serving them to bg.c) is step 6b. Oracle: tools_pc/xbla/xblevelcheck.py.
 */
#ifndef XBLALEVEL_H
#define XBLALEVEL_H

#include <stdint.h>
#include "xblamat.h"

#define XBLV_ASSIGN_CELL  64.0f   /* gebeanstage.c:50 */
#define XBLV_ASSIGN_RINGS 2       /* gebeanstage.c:51 */

/* The level file's rooms as their display lists draw them (primary and
 * secondary: Dab's fileRoomTrianglesEach with xlutoo = 1), in world units.
 * Rooms 1 .. nrooms-1 are real (Dab: g_Vars.roomcount, "n being the end entry"). */
struct XblvFile {
    int32_t nrooms;
    float (*pos)[3];       /* [nrooms] room position (Dab g_BgRooms[r].pos) */
    float (*bbmin)[3];     /* [nrooms] the room's box (Dab g_Rooms[r].bbmin/bbmax); */
    float (*bbmax)[3];     /*   here: the extent of its file triangles (xblvFileAddTri) */
    int32_t *ntris;        /* [nrooms] file triangles per room */
    struct XbmGrid grid;   /* every file triangle, XBLV_ASSIGN_CELL; filed by room
                            * (Dab fileRoomTriangles: tgridAdd(g, v, room)) */
};

/* Allocates the per-room arrays (zeroed) and the grid. 1 on success. */
int  xblvFileInit(struct XblvFile *f, int32_t nrooms);
void xblvFileFree(struct XblvFile *f);
/* One file triangle of room r (1 <= r < nrooms), world coordinates; also
 * extends the room's box (takeBackdrop's level extent is the rooms' boxes,
 * not the grid's: xbmGridAdd skips the big triangles). */
void xblvFileAddTri(struct XblvFile *f, int32_t r, const float v[3][3]);
/* Kept for the call sequence: the boxes are accumulated in xblvFileAddTri;
 * a room with nothing keeps min > max (1e30/-1e30). */
void xblvFileFinish(struct XblvFile *f);

/* Triangles that leave the rooms: the backdrop (Dab's `backdrop` array). */
struct XblvBackdrop {
    struct XbmTri *tris;
    int32_t num, cap;
    float mid[3];          /* Dab backdropMid */
};
void xblvBackdropFree(struct XblvBackdrop *b);

/* takeBackdrop (:2184): every triangle of a backdrop picture moves from
 * tris[] to b (tris[] compacted in place, order kept). Returns the new count. */
int32_t xblvTakeBackdrop(struct XbmTri *tris, int32_t num, const struct XblvFile *f, struct XblvBackdrop *b);

struct XblvDeal {
    int32_t *listlen;      /* [nrooms] triangles dealt to each room */
    int32_t **lists;       /* [nrooms] their indices into tris[], ascending (Dab build() :3192-3203) */
    uint16_t *pre;         /* [num] the dealt room before the move step; pre[t] != tris[t].room
                            * marks a moved (or farOff) triangle.  xblvDealFree releases d. */
    int32_t moved, farOff, nofogs;
};

/* The deal (:3115-3190) + the lists (:3192-3203): tri->room for every
 * triangle (nearest file triangle to its middle within XBLV_ASSIGN_RINGS,
 * else the nearest room box); a triangle out of a Vtx's reach of its room
 * (triFitsRoom :1029) moves to the nearest room with triangles it fits, else
 * goes to b with room 0. tri->nofog stays 0 (step 6b: the file's fog test).
 * 1 on success; xblvDealFree releases d. */
int  xblvDeal(struct XbmTri *tris, int32_t num, const struct XblvFile *f, struct XblvBackdrop *b, struct XblvDeal *d);
void xblvDealFree(struct XblvDeal *d, int32_t nrooms);

/* :3197-3225: a room dealt nothing whose file triangles mostly lie away
 * from the HD mesh is hidden (hidden[r] = 1). `bean` = the BEAN_CELL grid of
 * every triangle left after xblvTakeBackdrop (xbmGridBuild; Dab :3104, the
 * same grid the marks use). `fileTris(r, fn, arg)` calls fn once per
 * file triangle of room r (the caller keeps them; Dab re-walks the room).
 * Returns the number hidden. */
int32_t xblvHidden(const struct XblvFile *f, const struct XblvDeal *d, const struct XbmGrid *bean,
                   void (*fileTris)(void *ctx, int32_t r, void (*fn)(void *arg, const float v[3][3]), void *arg),
                   void *ctx, uint8_t *hidden);

#endif
