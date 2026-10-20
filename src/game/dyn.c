#include <ultra64.h>
#include "dyn.h"
#include <token.h>
#include <str.h>
#include <memp.h>
#include <macro.h>

/**
 * This file handles memory usage for graphics related tasks.
 *
 * There are two pools, "gfx" and "vtx", which are used to store different data.
 *
 * The gfx pool (g_GfxBuffers) is sized based on the stage's -mgfx
 * argument. It contains only the master display list's GBI bytecode.
 * The master gdl is passed through all rendering functions in the game engine,
 * where each appends to the display list.
 *
 * The vtx pool (g_VtxBuffers) is sized based on the stage's -mvtx argument.
 * It is used for auxiliary graphics data such as vertex arrays, matrices and
 * colours.
 *
 * Both the gfx and vtx pools are split into two buffers of equal size.
 * Only one buffer is active at a time - the other is being drawn to the screen
 * while the active one is being built. Each time a frame is finished the active
 * buffer index is swapped to the other one.
 *
 * Both the gfx and vtx pools have a third element in them, but this is just a
 * marker for the end of the second element's allocation.
 */

u8 *g_GfxBuffers[3];
u8 *g_VtxBuffers[3];
u8 *g_GfxMemPos;
u8 g_GfxActiveBufferIndex;
s32 g_GfxRequestedDisplayList;
s32 D_800482E0 = 0;
s32 g_GfxSizesByPlayerCount[] = {0x10000, 0x18000, 0x20000, 0x28000};
s32 g_VtxSizesByPlayerCount[] = {0x10000, 0x18000, 0x20000, 0x28000};

#ifdef PORT
/* D500: see dynInitMemory. Two 384 KB halves (~10x Aztec's budget, ~4x the
 * multiplayer maps') in the unused top of emulated DRAM: [+0x700000,
 * +0x7C0000), above the mempool end (D95, n64stubs.c) and below
 * animations_frame_buffer (+0x7FFD30, dram_syms.S). */
#include <portaddr.h>
#define PORT_VTX_HALF 0x60000
#define PORT_VTX_POOL ((u8 *)(uintptr_t)(PORT_DRAM_V1_BASE + (portBigDram() ? PORT_DRAM_BIG_TOP : PORT_DRAM_N64_TOP)))
static s32 s_portVtxN64Budget;
static s32 s_portVtxWarned;   /* 1 = past the N64 budget logged, 2 = past the port pool logged */
/* D917: master display list halves on an XBLA HD stage (Dab gfxmemory.c
 * GFX_POOL_SCALE 8). D909 draws every room, and every object in them within
 * fog, so a busy view can emit more GBI than the N64-sized half, and the bare
 * `gdl++` runs on into the other half, which the render worker may still be
 * drawing (a frame mixing two frames, or drawn under the wrong matrices).
 * The scale steps down to what the STAGE bank holds; boss.c reserves it
 * before the room pool takes the bank. */
#include "system.h"
#include "xblalevelgame.h"
extern s32 g_StageNum;
#define PORT_GFX_XBLA_SCALE 8
static s32 s_portGfxWarned;

static s32 portGfxHalfN64(void)
{
    s32 half = g_GfxSizesByPlayerCount[getPlayerCount() - 1];
    if (tokenFind(1, "-mgfx")) {
        half = strtol(tokenFind(1, "-mgfx"), NULL, 0) * 1024;
    }
    return half * ((s32)sizeof(Gfx) / 8);
}

/* Bytes the XBLA stage's x8 halves take from the STAGE bank; 0 off the route
 * (stock path unchanged). boss.c keeps them out of the room pool. */
s32 portDynGfxReserve(void)
{
    if (!xblaLevelRouteWanted(g_StageNum)) {
        return 0;
    }
    return portGfxHalfN64() * PORT_GFX_XBLA_SCALE * 2;
}

/* D929: what an XBLA stage leaves in the STAGE bank for the level load after
 * the room pool and the display list halves (boss.c, dynInitMemory). The
 * route's 32x pool used to stop 128 KB short of the bank, which starved
 * lvlStageLoad on a stage whose pool reached the cap (Surface 2: 563 KB setup
 * allocation, 273 KB left -> memp OOM hang before the first frame). Keep what
 * the N64's own bank would leave the load - this bank minus everything above
 * the N64 heap end (n64stubs.c: +0x2F4400; D95 and the big layout raised it),
 * the authored -ma pool and the N64-sized halves - plus 1 MB for PC's wider
 * structs. Measured: Surface 2's load takes 1459 KB of 1701, Frigate's 1782
 * of 1946 (boss.c logs what is left after the load). Called by boss.c with
 * the authored -ma before it scales the pool; 128 KB off the route and as the
 * floor. */
static s32 s_portStageHeadroom = 0x20000;

s32 portDynStageHeadroom(s32 maAuthored)
{
    const s32 extra = (s32)(PORT_DRAM_BIG_TOP - 0x2F4400UL);
    s32 left;

    s_portStageHeadroom = 0x20000;
    if (!xblaLevelRouteWanted(g_StageNum) || !portBigDram()) {
        return s_portStageHeadroom;
    }
    left = mempGetBankSizeLeft(MEMPOOL_STAGE) - extra - maAuthored - portGfxHalfN64() * 2 + 0x100000;
    if (left > s_portStageHeadroom) {
        s_portStageHeadroom = left;
    }
    return s_portStageHeadroom;
}
#endif

char membars_string1[] = ">>>>>>>>>>>>>>>>>>>>>>>>>";
char membars_string2[] = "=========================";
char membars_string3[] = "-------------------------";

void dynInit(void) {
    debTryAdd(&D_800482E0, "dyn_c_debug");
}

void dynInitMemory(void) {
    if (tokenFind(1, "-mgfx")) {
        g_GfxSizesByPlayerCount[getPlayerCount() - 1] = strtol(tokenFind(1, "-mgfx"), NULL, 0) * 1024;
    }
    if (tokenFind(1, "-mvtx")) {
        g_VtxSizesByPlayerCount[getPlayerCount() - 1] = strtol(tokenFind(1, "-mvtx"), NULL, 0) * 1024;
    }

#ifdef PORT
    /* D95: the -mgfx budget (from boss.c's per-level memallocstringtable) is a
     * byte count sized for N64 8-byte `Gfx` slots. On x86-64 a `Gfx` is 16
     * bytes, so the same master display list needs 2x the bytes -- otherwise
     * `gdl` (bumped with a bare `gdl++` by every render fn, no bounds check)
     * marches past g_GfxBuffers[1]/[2], off the stage mempool, and eventually
     * faults at the end of the 8 MB emulated DRAM (0x70800000) while writing a
     * GBI command. Scale by sizeof(Gfx)/8. Vtx/Mtx are 16/64 bytes on both
     * targets, so g_VtxBuffers is left alone. */
    {
        s32 gfxHalf = g_GfxSizesByPlayerCount[getPlayerCount() - 1] * ((s32)sizeof(Gfx) / 8);
        /* D917: x8 on an XBLA stage, halved until both halves fit the bank
         * with the level load's headroom to spare (D929; never an OOM hang) */
        if (xblaLevelRouteWanted(g_StageNum)) {
            s32 left = mempGetBankSizeLeft(MEMPOOL_STAGE) - s_portStageHeadroom;
            s32 k = PORT_GFX_XBLA_SCALE;
            while (k > 1 && gfxHalf * k * 2 > left) {
                k >>= 1;
            }
            gfxHalf *= k;
            sysLogPrintf(LOG_INFO, "dyn: XBLA stage %d: master display list %d KB per half (x%d), stage bank left %d KB, %d KB kept for the level load",
                         (s32)g_StageNum, gfxHalf / 1024, k, (left + s_portStageHeadroom) / 1024, s_portStageHeadroom / 1024);
        }
        s_portGfxWarned = 0;
        g_GfxBuffers[0] = mempAllocBytesInBank(gfxHalf * 2, MEMPOOL_STAGE);
        g_GfxBuffers[1] = (g_GfxBuffers[0] + gfxHalf);
        g_GfxBuffers[2] = (g_GfxBuffers[1] + gfxHalf);
    }
#else
    g_GfxBuffers[0] = mempAllocBytesInBank(g_GfxSizesByPlayerCount[getPlayerCount() - 1] * 2, MEMPOOL_STAGE);
    g_GfxBuffers[1] = (g_GfxBuffers[0] + g_GfxSizesByPlayerCount[getPlayerCount() - 1]);
    g_GfxBuffers[2] = (g_GfxBuffers[1] + g_GfxSizesByPlayerCount[getPlayerCount() - 1]);
#endif

#ifdef PORT
    /* D500: the vtx pool (per-frame vertices, matrices, lights; bump-allocated
     * with no bounds check) is sized per level for what the N64 could see,
     * as low as -mvtx40 (Aztec, Streets). The port's wider FOV, draw distance
     * and LOD put more models in view, so a busy frame could run past its
     * half into the other half, which the render worker may still be drawing
     * (triangles "falling apart", Aztec shuttle room, 2026-10-03). Use a
     * fixed, much larger pool in the free top of emulated DRAM instead of
     * the stage bank (tight, see D294). The addresses stay 0x70xxxxxx, so
     * they survive every s32 path and osVirtualToPhysical like any other
     * game RAM pointer. */
    g_VtxBuffers[0] = PORT_VTX_POOL;
    g_VtxBuffers[1] = (g_VtxBuffers[0] + PORT_VTX_HALF);
    g_VtxBuffers[2] = (g_VtxBuffers[1] + PORT_VTX_HALF);
    s_portVtxN64Budget = g_VtxSizesByPlayerCount[getPlayerCount() - 1];
    s_portVtxWarned = 0;
#else
    g_VtxBuffers[0] = mempAllocBytesInBank(g_VtxSizesByPlayerCount[getPlayerCount() - 1] * 2, MEMPOOL_STAGE);
    g_VtxBuffers[1] = (g_VtxBuffers[0] + g_VtxSizesByPlayerCount[getPlayerCount() - 1]);
    g_VtxBuffers[2] = (g_VtxBuffers[1] + g_VtxSizesByPlayerCount[getPlayerCount() - 1]);
#endif

    g_GfxActiveBufferIndex = 0;
    g_GfxRequestedDisplayList = FALSE;
    g_GfxMemPos = g_VtxBuffers[0];
}

Gfx *dynGetMasterDisplayList(void) {
    g_GfxRequestedDisplayList = TRUE;

    return (Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex];
}

s32 dynGetFreeGfx2(Gfx *gdl) {
#ifdef PORT
    /* D917 (Dab gfxCheckGfxPool): boss.c asks this at the end of each frame;
     * report the stage's first overrun of the master display list. */
    if (gdl > (Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex + 1] && !s_portGfxWarned) {
        s_portGfxWarned = 1;
        sysLogPrintf(LOG_ERROR, "dyn: stage %d overran the master display list: %d commands past a %d command half",
                     (s32)g_StageNum, (s32)(gdl - (Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex + 1]),
                     (s32)((Gfx*)g_GfxBuffers[1] - (Gfx*)g_GfxBuffers[0]));
    }
#endif
    return (Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex + 1] - gdl;
}

/**
 * Address: 7F0BD6C4
 */
Vtx *dynAllocateVertices(s32 count) 
{
    void *ptr = g_GfxMemPos;
	g_GfxMemPos += count * sizeof(Vtx);
	return ptr;
}

Mtx *dynAllocateMatrix(void)
{
	void *ptr = g_GfxMemPos;
	g_GfxMemPos += sizeof(Mtx);
	return ptr;
}

/**
 * Address: 7F0BD6F8
 */
Light *dynAllocateLights(s32 count)
{
    void *ptr = g_GfxMemPos;
    g_GfxMemPos += count * sizeof(Light);
    return ptr;
}

void *dynAllocate(s32 size) {
    void *ptr = g_GfxMemPos;
	size = ALIGN16_a(size);
	g_GfxMemPos += size;
	return ptr;
}

void dynSwapBuffers(void) {
#ifdef PORT
    {
        /* D500: report (once per level each) a frame that used more than the
         * N64 budget, and one that overran even the port pool. */
        s32 used = (s32)(g_GfxMemPos - g_VtxBuffers[g_GfxActiveBufferIndex]);
        if (used > PORT_VTX_HALF && s_portVtxWarned < 2) {
            s_portVtxWarned = 2;
            osSyncPrintf("D500: vtx pool OVERRUN: frame used %d bytes, port pool %d\n", used, PORT_VTX_HALF);
        } else if (used > s_portVtxN64Budget && s_portVtxWarned < 1) {
            s_portVtxWarned = 1;
            osSyncPrintf("D500: vtx pool: frame used %d bytes, N64 budget %d (port pool %d)\n",
                         used, s_portVtxN64Budget, PORT_VTX_HALF);
        }
    }
#endif
    g_GfxActiveBufferIndex = (g_GfxActiveBufferIndex ^ 1);
    g_GfxRequestedDisplayList = FALSE;
    g_GfxMemPos = g_VtxBuffers[g_GfxActiveBufferIndex];
}

void dynRemovedFunc(Gfx *gdl) {
}

s32 dynGetFreeGfx(Gfx *gdl) {
    return (Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex + 1] - gdl;
}

s32 dynGetFreeVtx(void) {
	return g_VtxBuffers[g_GfxActiveBufferIndex + 1] - g_GfxMemPos;
}

// Address 0x7F0BD7CC NTSC
void dynCalculateMembarLength(const char* arg0, f32 arg1, f32 arg2)
{
    s32 len;
    f32 zero = 0;
    
    len = strlen(arg0);
    
    arg1 /= arg2;
    
    if(zero);
    
    if (arg1 < zero && len > 1)
    {
        if (len > 1)
        {
            
        }
    }
}

void dynDrawMembars(Gfx *gdl) {
    dynCalculateMembarLength(membars_string2, ((Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex + 1] - gdl), ((Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex + 1] - (Gfx*)g_GfxBuffers[g_GfxActiveBufferIndex]));
    dynCalculateMembarLength(membars_string2, (g_VtxBuffers[g_GfxActiveBufferIndex + 1] - g_GfxMemPos), (g_VtxBuffers[g_GfxActiveBufferIndex + 1] - g_VtxBuffers[g_GfxActiveBufferIndex]));
}
