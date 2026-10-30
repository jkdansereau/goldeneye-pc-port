/*
 * D1202: Game.QoLXluSort -- room lookup for the translucent-sort QoL option.
 *
 * bg.c draws a room's translucent geometry (railings, grates, glass panes) by
 * setting SPSEGMENT_BG_VTX to the room's vertices and calling the room's
 * secondary display list (bgRenderRoomSecondary). Its triangles are drawn in
 * the order the level data lists them, without depth writes, so where two of
 * them overlap on screen the later one is on top whichever is nearer (Cradle's
 * catwalk half-walls; the same on 1964). The renderer (port/fast3d/gfx_pc.cpp)
 * sorts those triangles far to near when the option is on; this file tells it
 * which display list is the current room's secondary one.
 *
 * Only that display list is affected: shadows, explosions, smoke and props are
 * translucent too but are drawn by the prop passes, never through it (the
 * D1124 lesson: render mode alone cannot tell them apart).
 */
#include <stdint.h>
#include <stddef.h>

#include "PR/os.h"
#include "bondtypes.h"
#include "bondconstants.h"
#include "bg.h"

/* The room whose vertex segment is `seg14` (bg.c registers it as
 * OS_K0_TO_PHYSICAL(vertices), the same value interpportal.c keys rooms by):
 * its secondary display list as the word bg.c puts in the G_DL command
 * (OS_K0_TO_PHYSICAL of the pointer), or 0. Compared raw: the host pointer
 * seg_addr() resolves is not the struct's pointer. Called when the segment
 * changes. */
uint32_t qolRoomSecondaryDl(uint32_t seg14)
{
    s32 i;

    if (seg14 == 0) {
        return 0;
    }
    for (i = 0; i < MAXROOMCOUNT; i++) {
        if (g_BgRoomInfo[i].vertices != NULL &&
            (uint32_t) OS_K0_TO_PHYSICAL(g_BgRoomInfo[i].vertices) == seg14) {
            return g_BgRoomInfo[i].ptr_secondary_expanded_mapping_info != NULL
                       ? (uint32_t) OS_K0_TO_PHYSICAL(g_BgRoomInfo[i].ptr_secondary_expanded_mapping_info)
                       : 0;
        }
    }
    return 0;
}
