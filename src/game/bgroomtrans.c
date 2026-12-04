/**
file bgroomtrans.c
*/

#include <ultra64.h>
#include "player.h"
#include "bg.h"
#include "bgroomtrans.h"
#include "matrixmath.h"

#ifdef PORT
#include <string.h>
/* D1134: the host libc declarations below used to be spelled with `unsigned long long`,
 * which is Windows' size_t only. AppleClang (the macOS arm64 track) treats a mismatch
 * against its builtin malloc as a hard error, and -fpermissive -- which silences it on
 * GNU -- is gated to GNU in CMakeLists. size_t arrives via <string.h> (port/shim routes
 * that to the host header). Deliberately NOT hoststdlib.h here: this TU also includes
 * <stdlib.h>, which resolves to the decomp's N64 stub, and pulling the host stdlib in
 * first makes the stub's lldiv_t collide with MinGW's. No behavior change. */
#include "xblarooms.h"
#include "dyn.h"
extern float fabsf(float);
extern void *malloc(size_t size);
extern void  free(void *ptr);
/* D909-2P probe (GE_XRMDEBUG) diagnostics. */
extern void osSyncPrintf(const char *fmt, ...);
extern char *getenv(const char *name);
extern int  atexit(void (*func)(void));
#endif

#ifdef VERSION_EU
#define AMT300 100
#else
#define AMT300 300
#endif

// bss
/**
 * EU .bss 8007DC90
*/
u8 roomStatusFlags[AMT300];

s32 roomIndices[AMT300]; //mtxbufferroom
s32 roomOwners[AMT300];
Mtx roomMatrices[AMT300];

#ifdef PORT
/*
 * D909 (Rule-2 sign-off, XBLA-ROUND1-PROMPTS.md): the room-matrix cache is
 * sized to the level's room count, Dab's way (his commit 3f725cfff:
 * roomsReset() sizes the cache from the stage's room count; his static cache
 * was 120/200 slots and Dam's 136 rooms overflowed it in 2P).  GE's static
 * AMT300 (300 NTSC) covers 1P but a two-player stage keeps up to four
 * overlapping sets (each player's current set + the previous set, which
 * ages out over two updateRoomStatusFlags ticks), so 2P Dam
 * ((getMaxNumRooms()+1) x 2 x 2 = 552 live with the 137-room XBLA matrix;
 * the pre-probe 548 assumed the marker's 136-room count) would silently
 * fall back to slot 0 (findAvailableRoomIndex) and drop the far rooms.
 *
 * The four cache arrays above stay the backing store: the pointers default
 * to them, and roomMtxEnsureCap() (called from initializeRoomData, the GE
 * analogue of Dab's roomsReset()) heap-allocates larger arrays - bump only,
 * never freed - when the gate asks for more.  s_roomMtxCap is the live
 * bound.  With the XBLA gate off the cap is AMT300, the pointers are the
 * static arrays, and nothing is ever allocated: the N64 path is unchanged.
 *
 * The parallel s_roomMatricesFloat / s_roomMtxIsFloat storage (behaviour 4)
 * holds room matrices whose translation exceeds s16 (Dam's mountainside is
 * past 32767) as floats, emitted with G_MTX_FLOATS (see applyRoomMatrixTo
 * DisplayList and port/fast3d/gfx_pc.cpp gfx_sp_matrix).  Dab's
 * roomTouchMtx()/roomApplyMtx() pattern; GE's matrix_4x4_f32_to_s32 is a
 * pure s15.16 pack (no gfx-scale fold-in, unlike Dab's mtxF2L), so no
 * scale correction is needed on the float path.
 */
static u8 *s_roomStatusFlags = roomStatusFlags;
static s32 *s_roomIndices = roomIndices;
static s32 *s_roomOwners = roomOwners;
static Mtx *s_roomMatrices = roomMatrices;
static Mtxf *s_roomMatricesFloat;
static u8 *s_roomMtxIsFloat;
static float *s_roomMtxVs;   /* D1012: the vertex scale (portXblaRoomVtxScale) each cached matrix was built with */
extern float portXblaRoomVtxScale(int room);
static s32 s_roomMtxCap = AMT300;

#define roomMtxCap() s_roomMtxCap

/* D928: the two matrix arrays go into GBI words (gSPMatrix), and fast3d's
 * seg_addr() passes a pointer through untouched only at or above 4 GiB; plain
 * malloc() can land below it and is then read as an N64 address (a 2P cache
 * at 0x69e100b0 was rebased image-relative to 0x169e100b0 and faulted). So
 * they come from the XBLA arena (xblaarena.c: >= 4 GiB, zeroed, never freed),
 * as every other runtime-built GBI source on the route does. The float
 * storage is made on every route stage, also when the slots stay static (1P
 * Dam is 276 slots): before, it existed only once the cache grew, so the
 * float matrices never ran in 1P. */
extern void *xblaArenaAlloc(unsigned long long n);

static void roomMtxEnsureCap(s32 wanted)
{
    u8 *st;
    s32 *ri, *ro;
    Mtx *m;
    Mtxf *mf;
    u8 *fl;
    float *vsa;
    s32 k;

    if (wanted < s_roomMtxCap)
        wanted = s_roomMtxCap;
    if (wanted == s_roomMtxCap)
    {
        if (s_roomMtxIsFloat)
            return;
        mf = (Mtxf *)xblaArenaAlloc(wanted * sizeof(Mtxf));
        fl = (u8 *)malloc(wanted);
        vsa = (float *)malloc(wanted * sizeof(float));
        if (!mf || !fl || !vsa)
        {
            /* D1162: the allocations that DID succeed used to be dropped here. Behavior
             * is unchanged -- no float path, the s32 pack runs as before -- only the leak
             * is closed. xblaArenaAlloc is a bump arena: the Mtxf slab it handed out is
             * not individually freeable and is left to the arena, as always. */
            if (fl)  free(fl);
            if (vsa) free(vsa);
            return;
        }
        memset(fl, 0, wanted);
        for (k = 0; k < wanted; k++)
            vsa[k] = 1.0f;
        s_roomMatricesFloat = mf;
        s_roomMtxIsFloat = fl;
        s_roomMtxVs = vsa;
        return;
    }
    st = (u8 *)malloc(wanted);
    ri = (s32 *)malloc(wanted * sizeof(s32));
    ro = (s32 *)malloc(wanted * sizeof(s32));
    m = (Mtx *)xblaArenaAlloc(wanted * sizeof(Mtx));
    mf = (Mtxf *)xblaArenaAlloc(wanted * sizeof(Mtxf));
    fl = (u8 *)malloc(wanted);
    vsa = (float *)malloc(wanted * sizeof(float));
    if (!st || !ri || !ro || !m || !mf || !fl || !vsa)
    {
        /* D1162: same class as above -- the successful allocations are released instead
         * of dropped, and the current cache stays in place. No behavior change; the two
         * xblaArenaAlloc slabs are not individually freeable in a bump arena. */
        if (st)  free(st);
        if (ri)  free(ri);
        if (ro)  free(ro);
        if (fl)  free(fl);
        if (vsa) free(vsa);
        return;                    /* keep the current cache */
    }
    /* carry over the live slots; the new tail is initialized by the
     * initializeRoomData reset loop (its bound is roomMtxCap()) */
    memcpy(st, s_roomStatusFlags, s_roomMtxCap);
    memcpy(ri, s_roomIndices, s_roomMtxCap * sizeof(s32));
    memcpy(ro, s_roomOwners, s_roomMtxCap * sizeof(s32));
    memcpy(m, s_roomMatrices, s_roomMtxCap * sizeof(Mtx));
    memset(fl, 0, wanted);
    for (k = 0; k < wanted; k++)
        vsa[k] = 1.0f;
    if (s_roomMatricesFloat)
    {
        memcpy(mf, s_roomMatricesFloat, s_roomMtxCap * sizeof(Mtxf));
        memcpy(fl, s_roomMtxIsFloat, s_roomMtxCap);
        if (s_roomMtxVs)
            memcpy(vsa, s_roomMtxVs, s_roomMtxCap * sizeof(float));
    }
    s_roomStatusFlags = st;
    s_roomIndices = ri;
    s_roomOwners = ro;
    s_roomMatrices = m;
    s_roomMatricesFloat = mf;
    s_roomMtxIsFloat = fl;
    s_roomMtxVs = vsa;
    s_roomMtxCap = wanted;
}

#define roomStatusFlags s_roomStatusFlags
#define roomIndices s_roomIndices
#define roomOwners s_roomOwners
#define roomMatrices s_roomMatrices

/* D909-2P probe (GE_XRMDEBUG, tooling - not Rule-2 scope): report the room-
 * matrix cache sizing after initializeRoomData() and, at end-of-run, how many
 * distinct slots were ever allocated (max index + count).  Pure diagnostic:
 * every effect is gated on GE_XRMDEBUG; unset => no buffer, no atexit, no
 * behavior change. */
static int  s_xrmDbgOn = -1;   /* -1 unread, 0 off, 1 on */
static int  s_xrmDbgAtexit;
static s32  s_xrmMaxSlot;      /* highest slot ever assigned (-1 = none) */
static int  s_xrmDistinct;     /* distinct slots ever assigned */
static u8  *s_xrmUsed;        /* per-slot "ever assigned" set (cap-sized) */
static s32  s_xrmUsedCap;
static s32  s_xrmCap;         /* roomMtxCap() at last initializeRoomData */
static int  s_xrmHeap;        /* cache is heap-backed (cap > AMT300) */

static int xrmDbgFlag(void)
{
    if (s_xrmDbgOn < 0)
        s_xrmDbgOn = (getenv("GE_XRMDEBUG") != NULL) ? 1 : 0;
    return s_xrmDbgOn;
}

static void xrmDbgAtExit(void)
{
    osSyncPrintf("XRMDEBUG: end-of-run cap=%d heap=%s maxSlot=%d distinct=%d\n",
                 s_xrmCap, s_xrmHeap ? "yes" : "no", s_xrmMaxSlot, s_xrmDistinct);
}

static void xrmDbgNoteSlot(s32 slot)
{
    if (!xrmDbgFlag() || slot < 0 || s_xrmUsed == NULL || slot >= s_xrmUsedCap)
        return;
    if (!s_xrmUsed[slot]) { s_xrmUsed[slot] = 1; s_xrmDistinct++; }
    if (slot > s_xrmMaxSlot)
        s_xrmMaxSlot = slot;
}

static void xrmDbgAfterInit(s32 wanted, s32 players)
{
    if (!xrmDbgFlag())
        return;
    s_xrmCap  = roomMtxCap();
    s_xrmHeap = (roomMtxCap() > AMT300);
    if (s_xrmUsed == NULL || s_xrmUsedCap < s_xrmCap) {
        free(s_xrmUsed);
        s_xrmUsed = (u8 *)malloc(s_xrmCap);
        s_xrmUsedCap = s_xrmCap;
    }
    if (s_xrmUsed) {
        memset(s_xrmUsed, 0, s_xrmCap);
        s_xrmMaxSlot  = -1;
        s_xrmDistinct = 0;
    }
    if (!s_xrmDbgAtexit)
        s_xrmDbgAtexit = (atexit(xrmDbgAtExit) == 0) ? 1 : 0;
    osSyncPrintf("XRMDEBUG: init players=%d wanted=%d cap=%d heap=%s\n",
                 players, wanted, s_xrmCap, s_xrmHeap ? "yes" : "no");
}
#endif

#ifndef PORT
#define roomMtxCap() AMT300
#endif


/**
 * Initialize room and player-related data structures.
 * Sets all rooms and players to an initial state.
 *
 * Address: 0x7F0BC530
 */
void initializeRoomData(void)
{
    int i;
#ifdef PORT
    s32 xrmPlayers = getPlayerCount();
    s32 xrmWanted  = (getMaxNumRooms() + 1) * 2 * (xrmPlayers > 1 ? xrmPlayers : 1);

    /* D909 behaviour 3: size the cache to the level's room count.  One
     * player keeps two overlapping sets, two players up to four: see the
     * block above.  No-op (static cap, no allocation) when the stage has
     * no xbla-rooms marker. */
    if (portXblaRoomsActive())
        roomMtxEnsureCap(xrmWanted);
#endif

    for (i=0; i<getPlayerCount(); i++)
    {
        g_playerPointers[i]->curRoomIndex = -1;
    }

    for (i=0; i<roomMtxCap(); i++)
    {
      roomIndices[i] = -1;
      roomStatusFlags[i] = 2;

      roomOwners[i] = -1;


    }

    for (i=0; i<getMaxNumRooms(); ++i)
    {
        g_BgRoomInfo[i].field_36 = -1;
    }
#ifdef PORT
    xrmDbgAfterInit(xrmWanted, xrmPlayers);
#endif
}


/**
 * Set the player's room field.
 *
 * Address: 0x7F0BC624
 */
void setPlayerRoomField(s32 roomIndex) {
  g_CurrentPlayer->curRoomIndex = roomIndex;
}


/**
 * Assigns a room index to a specific room ID.
 *
 * Address: 0x7F0BC634
 */
void assignRoomIndexToRoomID(int mtx,int room)
{
#ifdef DEBUG
    //check we are clear first before assignment
    assert(g_BgRoomInfo[room].mtxid == -1);
    assert(mtxbufferroom[mtx] == -1);
#endif

    g_BgRoomInfo[room].field_36 = mtx;
    roomIndices[mtx] = room;
#ifdef PORT
    xrmDbgNoteSlot(mtx);
#endif
}


/**
 * Removes the room index assignment for a specific room ID.
 *
 * Address: 0x7F0BC660
 */
void removeRoomIndexFromRoomID(int mtx,int room)
{
#ifdef DEBUG
    // check the requested mtx is assigned before removing
    assert(g_BgRoomInfo[room].mtxid == mtx);
    assert(mtxbufferroom[mtx] == room);
#endif

    g_BgRoomInfo[room].field_36 = -1;
    roomIndices[mtx] = -1;
}


/**
 * Resets a room's state to its initial condition.
 *
 * Address: 0x7F0BC690
 */
void resetRoomState(int roomIndex)
{
    if (roomIndices[roomIndex] != -1) {
        removeRoomIndexFromRoomID(roomIndex,roomIndices[roomIndex]);
    }
    roomStatusFlags[roomIndex] = 2;
    roomOwners[roomIndex] = -1;
}


/**
 * Finds and returns the first available room index.
 * Returns 0 if no available room is found.
 *
 * Address: 0x7F0BC6F0
 */
s32 findAvailableRoomIndex(void)
{
    s32 i;

    for (i = 0; i<roomMtxCap(); i++)
    {
        if (((s32) roomStatusFlags[i] >= 2) && (roomOwners[i] == -1))
        {
            return i;
        }
    }
    return 0;
}


/**
 * Updates the status flags for rooms, resetting those that are inactive.
 *
 * NTSC address 0x7F0BC7D4.
 */
void updateRoomStatusFlags(void)
{
    s32 i;

    for(i = 0; i<roomMtxCap(); ++i)
    {
        if (roomOwners[i] > -1)
        {
            roomStatusFlags[i]++;

            if (roomStatusFlags[i] >= 2)
            {
                resetRoomState(i);
            }
        }
    }
}




/**
 * Manages room index allocation and matrix setup for a given room.
 *
 * NTSC address 0x7F0BC85C.
 */
s32 setupRoomTransformationMatrix(s32 room)
{
    s32 mtx;
    Mtxf roomTransformMatrix;

    mtx = g_BgRoomInfo[room].field_36;//mtxid

#ifdef PORT
    /* D1012: a served HD room's corners are written times its scale, and the door pass can rebuild the room with
     * another: a matrix cached with the old one would draw the room at the wrong size. Rebuild it. */
    if (mtx != -1 && s_roomMtxVs && portXblaRoomsActive() && s_roomMtxVs[mtx] != portXblaRoomVtxScale(room))
        roomOwners[mtx] = -1;
#endif
    if ((mtx == -1) || (g_CurrentPlayer->curRoomIndex != roomOwners[mtx]))
    {
        if (mtx != -1)
        {
            removeRoomIndexFromRoomID(mtx, room);
        }

        mtx = findAvailableRoomIndex();
        assignRoomIndexToRoomID(mtx, room);

        roomStatusFlags[mtx] = 0;
#ifdef DEBUG
        assert(g_BgRoomInfo[room].mtxid == mtx);
       // assert(mtxbufferroom[mtx] == room);
#endif
    }
    else
    {
        roomStatusFlags[mtx] = 0;
        #ifdef DEBUG
        assert(g_BgRoomInfo[room].mtxid == mtx);
        //assert(mtxbufferroom[mtx] == room);
        #endif
        return mtx;
    }

    roomOwners[mtx] = g_CurrentPlayer->curRoomIndex;

    matrix_4x4_set_identity(&roomTransformMatrix);

    // set room size according to level scaling
    roomTransformMatrix.m[0][0] = room_data_float2;
    roomTransformMatrix.m[1][1] = room_data_float2;
    roomTransformMatrix.m[2][2] = room_data_float2;

    // room translation to position it relative to the player
    roomTransformMatrix.m[3][0] = (ptr_bgdata_room_fileposition_list[room].pos.f[0] * room_data_float2) - g_CurrentPlayer->current_model_pos.f[0];
    roomTransformMatrix.m[3][1] = (ptr_bgdata_room_fileposition_list[room].pos.f[1] * room_data_float2) - g_CurrentPlayer->current_model_pos.f[1];
    roomTransformMatrix.m[3][2] = (ptr_bgdata_room_fileposition_list[room].pos.f[2] * room_data_float2) - g_CurrentPlayer->current_model_pos.f[2];

#ifdef PORT
    /* D909 behaviour 4 (Dab roomTouchMtx): a translation past s16 (Dam's
     * mountainside) would wrap in the s15.16 pack, so keep the matrix as
     * floats and flag the slot for G_MTX_FLOATS.  The float storage only
     * exists after roomMtxEnsureCap allocated it (XBLA stage); on the stock
     * path s_roomMtxIsFloat is NULL and the s32 pack runs exactly as on the
     * N64. */
    if (s_roomMtxIsFloat && portXblaRoomsActive())
    {
        /* D1009: a served HD room's corners were written times vs (a finer whole-number unit, see
         * xblalevelgame.c); the matrix divides it out so the room is where it was, and stays exact as floats.
         * vs is 1 for every other room and off the XBLA route. */
        extern float portXblaRoomVtxScale(int room);
        const float vs = portXblaRoomVtxScale(room);
        if (vs != 1.0f)
        {
            roomTransformMatrix.m[0][0] /= vs;
            roomTransformMatrix.m[1][1] /= vs;
            roomTransformMatrix.m[2][2] /= vs;
        }
        if (s_roomMtxVs)
            s_roomMtxVs[mtx] = vs;
        s_roomMtxIsFloat[mtx] = (vs != 1.0f
            || fabsf(roomTransformMatrix.m[3][0]) >= 32767.0f
            || fabsf(roomTransformMatrix.m[3][1]) >= 32767.0f
            || fabsf(roomTransformMatrix.m[3][2]) >= 32767.0f);
        if (s_roomMtxIsFloat[mtx])
        {
            /* D1012: matrix_4x4_f32_to_s32 is not a pure pack: it scales the first three columns of every row
             * (translation included) by D_80032310[0] / 65536, the game's matrix scale (0.2 in play), and the camera
             * and projection matrices make that up. A float matrix has to carry the same factor or the room draws
             * 1 / scale times too large (Dam's intro: the cliffs huge, the road gone). */
            extern f32 D_80032310[2];
            const float k = D_80032310[0] / 65536.0f;
            s32 ri, ci;
            for (ri = 0; ri < 4; ri++)
                for (ci = 0; ci < 3; ci++)
                    roomTransformMatrix.m[ri][ci] *= k;
            s_roomMatricesFloat[mtx] = roomTransformMatrix;
            return mtx;
        }
    }
#endif
    matrix_4x4_f32_to_s32(&roomTransformMatrix, &roomMatrices[mtx]);

    return mtx;
}


/**
 * Updates the display list with the room matrix for a specific room roomID.
 *
 * Address: 0x7F0BC9C4
 */
#ifdef PORT
static Gfx *emitRoomMatrix(Gfx *gdl, int roomID, int scenery)
#else
Gfx * applyRoomMatrixToDisplayList(Gfx *gdl,int roomID)
#endif
{
    s32 roomIndex;

    roomIndex = setupRoomTransformationMatrix(roomID);
#ifdef PORT
    /* D997: gated like the setup above - the flags outlive an XBLA stage */
    if (s_roomMtxIsFloat && portXblaRoomsActive() && s_roomMtxIsFloat[roomIndex])
    {
        /* D909: room matrix outside s15.16 range — emit the 4x4 float matrix
           directly (software RSP decodes G_MTX_FLOATS, see port/fast3d).
           Note the braces: gSPMatrix expands to a braced compound statement
           (gDma1p), so the if body must be a braced block or the following
           gSPMatrix detaches from the if. */
        const Mtxf *matrix = &s_roomMatricesFloat[roomIndex];
        const float vs = s_roomMtxVs[roomIndex];
        if (!scenery && vs != 1.0f)
        {
            /* Effects still submit original room-local vertices. Restore their
             * scale without touching the cached scenery matrix or its translation. */
            Mtxf *effect = (Mtxf *)dynAllocateMatrix();
            *effect = *matrix;
            for (int axis = 0; axis < 3; axis++)
                effect->m[axis][axis] *= vs;
            matrix = effect;
        }
        gSPMatrix(gdl++, matrix, G_MTX_MODELVIEW|G_MTX_LOAD|G_MTX_NOPUSH|G_MTX_FLOATS);
        return gdl;
    }
#endif
    gSPMatrix(gdl++, &roomMatrices[roomIndex], G_MTX_MODELVIEW|G_MTX_LOAD|G_MTX_NOPUSH);
    return gdl;
}

#ifdef PORT
Gfx *applyRoomMatrixToDisplayList(Gfx *gdl, s32 room)
{
    return emitRoomMatrix(gdl, room, 0);
}

Gfx *portApplySceneryRoomMatrix(Gfx *gdl, s32 room)
{
    return emitRoomMatrix(gdl, room, 1);
}
#endif

/**
 * Returns the position of a room by its roomID.
 *
 * Address: 0x7f0bca14
 */
struct coord3d* getRoomPositionByIndex(s32 roomID)
{
    return &ptr_bgdata_room_fileposition_list[roomID].pos;
}


/**
 * Retrieves and scales the position of a room by its roomID.
 *
 * Address: 0x7F0BCA34
 */
void getRoomPositionScaledByIndex(s32 roomID, coord3d *scaledPos)
{
    scaledPos->x = ptr_bgdata_room_fileposition_list[roomID].pos.x * room_data_float2;
    scaledPos->y = ptr_bgdata_room_fileposition_list[roomID].pos.y * room_data_float2;
    scaledPos->z = ptr_bgdata_room_fileposition_list[roomID].pos.z * room_data_float2;
}

