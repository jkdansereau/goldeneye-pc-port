#ifndef PORT_MPSTAGES_H
#define PORT_MPSTAGES_H

/*
 * D979: the multiplayer stage registry. The stage-select screen
 * (src/game/front.c) reads this instead of its fixed 12-entry
 * multi_stage_setups[] table. Entry 0..11 are always the vanilla table,
 * copied verbatim; Game.CutContent appends the cut maps the cartridge
 * leaves commented out; later, mods will append their own stages.
 * With the setting off (and no mod stages) the registry IS the vanilla
 * table and the screen never shows a second page.
 */

#include <ultra64.h>

struct mp_stage_setup;

/* Entries per page of the 3x4 select grid. Page 0 is the original screen. */
#define MPSTAGES_PER_PAGE 12

struct mp_stage_setup *mpStagesTable(void);
s32 mpStagesCount(void);
/* Rebuild from the current settings. Called when the stage menu opens. */
void mpStagesRebuild(void);

/* Display text for entry `i`: a registry name when the entry has one (the
 * cartridge's strings for the cut maps are placeholders such as "stat"),
 * else the game's own langGet() text. */
u8 *mpStageSelectText(s32 i);
u8 *mpStageFolderText(s32 i);

/* Paging of the select grid. */
extern s32 g_MpStagePage;
s32 mpStagesPageCount(void);
/* Applies page switching, once per frame. Next: R trigger / C-right / D-right
 * (on the PC the L/R triggers are pad-only by default, so the C/D buttons,
 * the PageUp/PageDown keys, and the screen's clickable MORE tab keep paging
 * reachable); prev: L trigger / C-left / D-left / PageUp. The stage
 * screen additionally pages on a mouse click of its "PAGE" hint (front.c). */
s32 mpStagesHandlePageInput(void);

#endif
