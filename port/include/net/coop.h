#ifndef PORT_NET_COOP_H
#define PORT_NET_COOP_H

/*
 * D1062/D1063: co-op v1 game hooks (GE_ONLINE only).
 *
 * The pieces that cannot live in the wire layer (D1054): spawn-pad
 * guarantees and team-owned mission items. All state here is
 * PORT-ALLOCATED (static module state, never a game struct field -- the
 * retail ABI stays untouched, the D1054 constraint), keyed on the
 * current stage, and every hook is a no-op outside the conditions that
 * need it (single player, no mission item, ...), so the faithful
 * build is byte-identical.
 *
 * These functions are called from #ifdef GE_ONLINE blocks in the game
 * (bondview.c / bondview_r.c / bondinv.c); the faithful build compiles
 * no call to them and does not link this module at all (SRC_NET is
 * GE_ONLINE-only, CMakeLists).
 */

#include <PR/ultratypes.h>
#include "bondconstants.h"   /* ITEM_IDS (the mission-item range) */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * D1063 (D1054 piece 5): the thepont fallback for spawn pads -- "if
 * there's only one spawn point, place P2 100 units away from P1 on the
 * same collision tile, facing the pad's facing direction."
 *
 * Called per player from bondviewLoadSetupIntroSection() AFTER the
 * intro parse populated g_Startpad/startpadcount and BEFORE the current
 * player picks a pad. Deterministic (stage data only, no PRNG) so both
 * machines derive the identical table. With two or more authored pads
 * that are >= 100 units apart the authored table is kept untouched
 * (the retail 2P stages already satisfy the rule).
 */
void coopSpawnEnsureDistinctPads(void);

/*
 * D1062 (D1054 piece 4): team-owned mission items (gadgets and keys,
 * ITEM_BOMBCASE..ITEM_KEYBOLT).
 *
 * The set is stage-lifetime: a player GAINing a mission item
 * (pickup / intro / script -- every grant path runs through
 * bondinvAddInvItem) marks it shared and the item is re-granted to
 * every other player idempotently; a DEATH/RESPAWN rebuilds the
 * inventory and must NOT lose one (the retail MP respawn path
 * re-injects only ITEM_FIST), so coopItemsRestoreToCurrentPlayer()
 * replays the whole set to the current player at life start.
 */
void coopItemsMarkShared(ITEM_IDS item);
void coopItemsRestoreToCurrentPlayer(void);
void coopItemsStageReset(void);

/*
 * D1063 (D1054 piece 5): the respawn ucmd lives in the netplay wire
 * layer (netplay.h / netplay.c): the dead local player asks the server
 * for a new life (client: netplayRespawnRequest, reliable C->S); the
 * server -- which owns the remote player's state -- respawns it and
 * broadcasts the event; each machine mirrors the event with
 * mp_respawn_handler(). The host's own respawn runs locally AND calls
 * netplayServerEmitRespawnEvent() so the client mirrors it. The game
 * hook (bondview2.c death screen) includes <net/netplay.h> for it.
 */

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_COOP_H */
