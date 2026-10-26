/*
 * D979: multiplayer stage registry + paged stage-select grid.
 * See port/include/mpstages.h. Rule 2: Game.CutContent was approved by the
 * maintainer 2026-10-18 as an opt-in setting. D1160 states the default precisely:
 * the kVideoPresets row (port/src/video.c) is 0 in BOTH columns, so neither the
 * Port-defaults button nor the Original N64 button turns it on -- an opt-in has to be
 * made in the ini and is cleared by either preset. With it off the registry is exactly
 * the vanilla multi_stage_setups[] table, so the select screen is unchanged.
 */
#include <ultra64.h>
#include <SDL.h>
#include "bondconstants.h"
#include "game/front.h"
#include "game/language.h"
#include "joy.h"
#include "system.h"
#include "mpstages.h"

/* src/game/front.c: the vanilla table (MP_STAGE_SELECTED_MAX entries) and the
 * cut entries restored from its commented-out lines (#ifdef PORT). */
extern struct mp_stage_setup multi_stage_setups[];
extern struct mp_stage_setup port_cut_stage_setups[];
extern const s32 port_cut_stage_count;
/* port/src/video.c */
extern s32 portCutContent;

/* Headroom for mod stages later. What ships today is vanilla 12 + the 2 cut maps the
 * cartridge's own comments mark "works" (Statue, Cradle): see port_cut_stage_setups[] /
 * port_cut_stage_count = 2 in src/game/front.c (D979). The other six commented-out rows
 * are not restored -- they have no MP setup the ROM provides. */
#define MPSTAGES_MAX 64

static struct mp_stage_setup s_Stages[MPSTAGES_MAX];
/* Registry display names; NULL = use the game's langGet() text. */
static const char *s_SelectName[MPSTAGES_MAX];
static const char *s_FolderName[MPSTAGES_MAX];
static s32 s_Count;
static s32 s_Built;

s32 g_MpStagePage;

/* The cartridge's strings for the cut maps are developer placeholders
 * ("stat", "crad"/"cradle"; LtitleE.c TITLE_STR_178-181), so the registry
 * names them in the style of the shipped entries ("Temple"/"TEMPLE"). */
static const struct {
    s32 stage_id;
    const char *folder;
    const char *select;
} kCutNames[] = {
    { LEVELID_STATUE, "Statue Park", "STATUE" },
    { LEVELID_CRADLE, "Cradle",      "CRADLE" },
};

void mpStagesRebuild(void)
{
    s32 i, n = 0;

    for (i = 0; i < MP_STAGE_SELECTED_MAX && n < MPSTAGES_MAX; i++, n++) {
        s_Stages[n] = multi_stage_setups[i];
        s_SelectName[n] = NULL;
        s_FolderName[n] = NULL;
    }
    if (portCutContent) {
        for (i = 0; i < port_cut_stage_count && n < MPSTAGES_MAX; i++, n++) {
            s32 k;
            s_Stages[n] = port_cut_stage_setups[i];
            s_SelectName[n] = NULL;
            s_FolderName[n] = NULL;
            for (k = 0; k < (s32)(sizeof(kCutNames) / sizeof(kCutNames[0])); k++) {
                if (kCutNames[k].stage_id == s_Stages[n].stage_id) {
                    s_SelectName[n] = kCutNames[k].select;
                    s_FolderName[n] = kCutNames[k].folder;
                }
            }
        }
    }
    s_Count = n;
    s_Built = 1;
    if (g_MpStagePage >= mpStagesPageCount()) {
        g_MpStagePage = 0;
    }
    sysLogPrintf(LOG_INFO, "mpstages: %d stages (Game.CutContent=%d), %d page(s)",
                 (int)s_Count, (int)portCutContent, (int)mpStagesPageCount());
}

struct mp_stage_setup *mpStagesTable(void)
{
    if (!s_Built) {
        mpStagesRebuild();
    }
    return s_Stages;
}

s32 mpStagesCount(void)
{
    if (!s_Built) {
        mpStagesRebuild();
    }
    return s_Count;
}

s32 mpStagesPageCount(void)
{
    s32 n = mpStagesCount();
    return (n + MPSTAGES_PER_PAGE - 1) / MPSTAGES_PER_PAGE;
}

u8 *mpStageSelectText(s32 i)
{
    if (i >= 0 && i < mpStagesCount() && s_SelectName[i]) {
        return (u8 *)s_SelectName[i];
    }
    return langGet(mpStagesTable()[i].select_screen_text_preset);
}

u8 *mpStageFolderText(s32 i)
{
    if (i >= 0 && i < mpStagesCount() && s_FolderName[i]) {
        return (u8 *)s_FolderName[i];
    }
    return langGet(mpStagesTable()[i].folder_text_preset);
}

s32 mpStagesHandlePageInput(void)
{
    s32 pages = mpStagesPageCount();
    s32 old = g_MpStagePage;
    /* D979 follow-up 2: PC keyboards have no L/R triggers by default, so
     * PageUp/PageDown page directly (SDL scancode poll, edge-detected so a
     * held key doesn't cycle). Same main-thread context as input.c's own
     * SDL polls. */
    static int s_PageKeyPrev[2]; /* [0] PageUp, [1] PageDown */
    int s_PageKeyCur[2] = {0, 0};
    const unsigned char *s_kb = SDL_GetKeyboardState(NULL);
    if (s_kb) {
        s_PageKeyCur[0] = (s_kb[SDL_SCANCODE_PAGEUP] != 0);
        s_PageKeyCur[1] = (s_kb[SDL_SCANCODE_PAGEDOWN] != 0);
    }

    if (pages <= 1) {
        g_MpStagePage = 0;
        s_PageKeyPrev[0] = s_PageKeyCur[0];
        s_PageKeyPrev[1] = s_PageKeyCur[1];
        return 0;
    }
    if (joyGetButtonsPressedThisFrame(PLAYER_1, R_TRIG | R_CBUTTONS | R_JPAD)) {
        g_MpStagePage = (g_MpStagePage + 1) % pages;
    } else if (joyGetButtonsPressedThisFrame(PLAYER_1, L_TRIG | L_CBUTTONS | L_JPAD)) {
        g_MpStagePage = (g_MpStagePage + pages - 1) % pages;
    } else if (s_PageKeyCur[1] && !s_PageKeyPrev[1]) {
        g_MpStagePage = (g_MpStagePage + 1) % pages;
    } else if (s_PageKeyCur[0] && !s_PageKeyPrev[0]) {
        g_MpStagePage = (g_MpStagePage + pages - 1) % pages;
    }
    s_PageKeyPrev[0] = s_PageKeyCur[0];
    s_PageKeyPrev[1] = s_PageKeyCur[1];
    return g_MpStagePage != old;
}
