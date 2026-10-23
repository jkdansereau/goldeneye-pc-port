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
#include "stan.h"       /* D1073: stanFindTileBelowPos (synth pad on a real tile) */

/* ------------------------------------------------------------------ */
/* Piece 5a: the spawn-pad guarantee (D1063)                           */
/* ------------------------------------------------------------------ */

/* thepont's minimum separation: P2 spawns >= this far from P1. */
#define COOP_MIN_START_DISTANCE 100.0f

/* D1073: the synthesized pad sits 1 unit beyond the minimum. The pad pick
 * (bondviewGetRandomSpawnPadIndex) tests d < 100 against the placed player's
 * collision position; a pad at exactly 100.0 rounds under it (Bunker 1: 99.99)
 * and the pick fell back to pad 0, spawning both players on the same pad. */
#define COOP_SYNTH_DISTANCE 101.0f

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

    /* D1073: log what the pad pick will see (player 0's placed collision
     * position vs the table), once per player on the solo setup check. */
    sysLogPrintf(LOG_NOTE,
        "COOP: spawn check p%d: pads=%d pad0=(%.0f,%.0f) look0=(%.2f,%.2f) pad1=(%.0f,%.0f) p0coll=(%.0f,%.0f)",
        (int)get_cur_playernum(), (int)startpadcount,
        (double)base->pos.x, (double)base->pos.z,
        (double)base->look.x, (double)base->look.z,
        (startpadcount >= 2 && g_Startpad[1]) ? (double)g_Startpad[1]->pos.x : 0.0,
        (startpadcount >= 2 && g_Startpad[1]) ? (double)g_Startpad[1]->pos.z : 0.0,
        g_playerPointers[0] ? (double)g_playerPointers[0]->field_488.collision_position.x : 0.0,
        g_playerPointers[0] ? (double)g_playerPointers[0]->field_488.collision_position.z : 0.0);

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

    /* Otherwise synthesize a pad COOP_SYNTH_DISTANCE from the first on a
     * collision tile at the same floor height. D1073: the retail "100 units
     * along the facing" assumes open floor ahead; Bunker 1's start has none
     * (the second player landed off the tile and the collision pushed it back
     * onto pad 0). Try ahead, behind, right, left in turn, then 1.5x and 2x
     * the distance; stage data only, so both machines pick the same pad. */
    {
        static const f32 dirs[4][2] = { {1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f} };
        static const f32 mults[3] = { 1.0f, 1.5f, 2.0f };
        f32 lx = base->look.x, lz = base->look.z;
        f32 len = sqrtf(lx * lx + lz * lz);
        coord3d q0;
        f32 floorY = 0.0f;
        StandTile *t0;
        int found = 0, m, d;

        if (len < 0.001f) { lx = 0.0f; lz = 1.0f; len = 1.0f; }
        lx /= len; lz /= len;
        q0.x = base->pos.x; q0.y = base->pos.y + 50.0f; q0.z = base->pos.z;
        t0 = stanFindTileBelowPos(&q0, NULL, &floorY);

        for (m = 0; m < 3 && !found; m++)
        {
            for (d = 0; d < 4 && !found; d++)
            {
                /* ahead = (lx,lz); behind = -(lx,lz); right = (lz,-lx); left = (-lz,lx) */
                f32 ax = (dirs[d][0] != 0.0f) ? dirs[d][0] * lx : dirs[d][1] * lz;
                f32 az = (dirs[d][0] != 0.0f) ? dirs[d][0] * lz : dirs[d][1] * -lx;
                f32 dist = COOP_SYNTH_DISTANCE * mults[m];
                coord3d q;
                f32 y = 0.0f;
                StandTile *t;

                q.x = base->pos.x + ax * dist;
                q.y = base->pos.y + 50.0f;
                q.z = base->pos.z + az * dist;
                t = stanFindTileBelowPos(&q, NULL, &y);
                if (t != NULL && (t0 == NULL || fabsf(y - floorY) < 20.0f) &&
                    stanTestPointWithinTileBoundsMaybe(t, q.x, q.z))
                {
                    s_coopSynthPad.pos.x = q.x;
                    s_coopSynthPad.pos.y = base->pos.y;
                    s_coopSynthPad.pos.z = q.z;
                    s_coopSynthPad.stan = t;
                    found = 1;
                    sysLogPrintf(LOG_NOTE,
                        "COOP: synth pad dir=%d dist=%.0f tile floorY=%.1f (base floorY=%.1f)",
                        d, (double)dist, (double)y, (double)floorY);
                }
            }
        }
        if (!found)
        {
            s_coopSynthPad.pos.x = base->pos.x + lx * COOP_SYNTH_DISTANCE;
            s_coopSynthPad.pos.y = base->pos.y;
            s_coopSynthPad.pos.z = base->pos.z + lz * COOP_SYNTH_DISTANCE;
            s_coopSynthPad.stan = base->stan;
            sysLogPrintf(LOG_WARNING,
                "COOP: no tile within 2x%.0f units of pad 0 on the same floor; "
                "synthesized the pad ahead on pad 0's tile", (double)COOP_SYNTH_DISTANCE);
        }
    }
    s_coopSynthPad.up = base->up;
    s_coopSynthPad.look = base->look;
    s_coopSynthPad.plink = NULL;
    g_Startpad[1] = &s_coopSynthPad;
    if (startpadcount < 2)
        startpadcount = 2;
    sysLogPrintf(LOG_NOTE,
                 "COOP: startpad table: synthesized the second start pad %s from the authored pad (>= %.0f units)",
                 (startpadcount >= 2) ? "at index 1" : "and grew the table to 2",
                 (double)COOP_SYNTH_DISTANCE);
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
