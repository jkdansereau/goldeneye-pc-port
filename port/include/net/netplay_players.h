#ifndef PORT_NET_NETPLAY_PLAYERS_H
#define PORT_NET_NETPLAY_PLAYERS_H

/*
 * D1056: co-op netplay P1 — the player-array count-macro split
 * (architecture note §4, "done exactly once").
 *
 * The game's capacity macro MAX_PLAYER_COUNT (src/bondconstants.h:2150)
 * is the array/network capacity — 4, the N64 original size — and is
 * untouched. This header adds the netplay-side names the net layer
 * (port/src/net/, GE_ONLINE-only) uses:
 *
 *   NET_PLAYER_CAPACITY   the capacity the wire and the port-allocated
 *                         arrays are sized for (== MAX_PLAYER_COUNT, 4);
 *   MAX_LOCAL_VIEW_COUNT  the local view count — 1 in v1: each machine
 *                         renders its own local player's view; the remote
 *                         players are rendered in the world, never in a
 *                         split viewport (no 3/4-way viewports, no 4P
 *                         menu path in v1);
 *   PLAYERCOUNT()         the LIVE player count (the game's
 *                         getPlayerCount()), never a hard-coded 2;
 *   PLAYER_IS_ANTI(plr)   "any non-Bond player" (port-net's mechanical
 *                         key). With the fixed Bond (Q6) slot 0 is always
 *                         Bond, so the slot-0 pointer test is the whole
 *                         mechanism — there is no g_Vars.anti analogue.
 *
 * The macro bodies reference getPlayerCount() / g_playerPointers
 * (src/game/player.h) only at the expansion site, so a translation unit
 * includes player.h before using them. The faithful build (GE_ONLINE off)
 * never includes this header and references none of these names.
 */

#define NET_PLAYER_CAPACITY   4   /* == MAX_PLAYER_COUNT (src/bondconstants.h) */
#define MAX_LOCAL_VIEW_COUNT  1   /* v1: one local view per machine */

#define PLAYERCOUNT()         (getPlayerCount())
#define PLAYER_IS_ANTI(plr)   ((plr) != NULL && (plr) != g_playerPointers[0])

#endif /* PORT_NET_NETPLAY_PLAYERS_H */
