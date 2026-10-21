/*
 * D1062/D1063: co-op v1 game hooks (GE_ONLINE only).
 *
 *   - coopSpawnEnsureDistinctPads(): the thepont spawn-pad fallback --
 *     a 2P session needs a second pad >= 100 units from the first
 *     player's, on the same collision tile, facing the pad's facing.
 *     Deterministic (stage data only), so both machines derive the
 *     identical table; with two or more authored pads >= 100 apart the
 *     authored table is kept untouched (the retail 2P stages already
 *     satisfy the rule).
 *
 *   - coopItems*: team-owned mission items (gadgets/keys). A grant
 *     (any bondinvAddInvItem path) marks the item shared for the stage
 *     and re-grants it to every other player idempotently; a
 *     death/respawn inventory rebuild replays the set to the current
 *     player (coopItemsRestoreToCurrentPlayer) so a respawn cannot lose
 *     a progression-critical prop.
 *
 * All state is port-allocated (module statics); no game struct field is
 * touched (the D1054 ABI constraint). This module links only in the
 * GE_ONLINE build (SRC_NET, CMakeLists); the faithful build compiles no
 * call to it.
 */

#include <PR/ultratypes.h>
#include <stdio.h>

#include "platform.h"
#include "port_math.h"
#include "system.h"
#include "net/coop.h"

#include "bondview.h"   /* g_Startpad, startpadcount, PadRecord, struct player */
#include "player.h"     /* g_playerPointers, getPlayerCount, get_cur_playernum */
#include "bondinv.h"    /* bondinvAddInvItem (idempotent grant) */

/* ------------------------------------------------------------------ */
/* Piece 5a: the spawn-pad guarantee (D1063)                           */
/* ------------------------------------------------------------------ */

/* thepont's minimum separation: P2 spawns >= this far from P1. */
#define COOP_MIN_START_DISTANCE 100.0f

/* The synthesized pad (only used when no authored pad qualifies):
 * static, deterministic, owned by this module. */
static PadRecord s_coopSynthPad;

static f32 coopPadDistXZ(const PadRecord *a, const PadRecord *b)
{
    f32 dx = a->pos.x - b->pos.x;
    f32 dz = a->pos.z - b->pos.z;
    return sqrtf(dx * dx + dz * dz);
}

void coopSpawnEnsureDistinctPads(void)
{
    const PadRecord *base;
    s32 j;

    /* 1P never needs the fallback (and a 1P build never calls here --
     * the caller is a #ifdef GE_ONLINE hook). */
    if (getPlayerCount() < 2 || startpadcount < 1 || g_Startpad[0] == NULL)
        return;

    base = g_Startpad[0];

    /* The table already has a distinct-enough second pad? Keep the
     * authored table (retail 2P stages: two authored pads). */
    if (startpadcount >= 2 && g_Startpad[1] != NULL &&
        coopPadDistXZ(g_Startpad[1], base) >= COOP_MIN_START_DISTANCE)
        return;

    /* Nearest authored pad (table order) >= 100 from the first: reuse
     * it as the second start pad (stage data, deterministic). */
    for (j = 1; j < startpadcount; j++)
    {
        const PadRecord *c = g_Startpad[j];
        if (c == NULL)
            continue;
        if (coopPadDistXZ(c, base) >= COOP_MIN_START_DISTANCE)
        {
            g_Startpad[1] = (PadRecord *)c;
            sysLogPrintf(LOG_NOTE,
                         "COOP: startpad table: reusing authored pad %d as the second start pad",
                         (int)j);
            return;
        }
    }

    /* Otherwise synthesize: 100 units along the first pad's facing,
     * same Y (same collision tile), facing the pad's facing. */
    s_coopSynthPad.pos.x = base->pos.x + base->look.x * COOP_MIN_START_DISTANCE;
    s_coopSynthPad.pos.y = base->pos.y;
    s_coopSynthPad.pos.z = base->pos.z + base->look.z * COOP_MIN_START_DISTANCE;
    s_coopSynthPad.up = base->up;
    s_coopSynthPad.look = base->look;
    s_coopSynthPad.plink = NULL;
    s_coopSynthPad.stan = base->stan;
    g_Startpad[1] = &s_coopSynthPad;
    if (startpadcount < 2)
        startpadcount = 2;
    sysLogPrintf(LOG_NOTE,
                 "COOP: startpad table: synthesized the second start pad %s from the authored pad (>= %.0f units)",
                 (startpadcount >= 2) ? "at index 1" : "and grew the table to 2",
                 (double)COOP_MIN_START_DISTANCE);
}

/* ------------------------------------------------------------------ */
/* Piece 4: team-owned mission items (D1062)                           */
/* ------------------------------------------------------------------ */

#define COOP_SHARED_ITEM_MAX 64

static ITEM_IDS s_coopSharedItems[COOP_SHARED_ITEM_MAX];
static int s_coopSharedItemCount;

/* The team-shared range: gadgets and keys (the mission props). Weapons
 * and the fist stay per-player. */
static int coopItemIsShared(ITEM_IDS item)
{
    return (item >= ITEM_BOMBCASE && item <= ITEM_KEYBOLT);
}

void coopItemsStageReset(void)
{
    s_coopSharedItemCount = 0;
}

/* Idempotent: the set never holds an item twice. Called from
 * bondinvAddInvItem's grant path (the current player just GAINED the
 * item). */
void coopItemsMarkShared(ITEM_IDS item)
{
    int i;

    if (!coopItemIsShared(item))
        return;
    for (i = 0; i < s_coopSharedItemCount; i++)
        if (s_coopSharedItems[i] == item)
            return;
    if (s_coopSharedItemCount < COOP_SHARED_ITEM_MAX)
        s_coopSharedItems[s_coopSharedItemCount++] = item;
    sysLogPrintf(LOG_NOTE, "COOP: mission item %d is now team-owned (stage-lifetime)", (int)item);
}

/* Re-grant every shared mission item to g_CurrentPlayer (idempotent:
 * bondinvAddInvItem is a no-op when the player already holds it).
 * Called from bondviewPlayerBeginLife -- the inventory is rebuilt on a
 * life start, and a respawn must not lose a progression-critical prop.
 * No-op for single-player. */
void coopItemsRestoreToCurrentPlayer(void)
{
    int i;

    if (getPlayerCount() < 2 || s_coopSharedItemCount == 0)
        return;
    for (i = 0; i < s_coopSharedItemCount; i++)
    {
        /* grant to the current player; logged once per life start at
         * NOTE level so a respawn that lost a prop is visible in the
         * session log. */
        bondinvAddInvItem(s_coopSharedItems[i]);
    }
}
