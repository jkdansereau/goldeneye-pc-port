#ifndef PORT_NET_COOPDOOR_H
#define PORT_NET_COOPDOOR_H

/*
 * D1076 (R1): co-op door replication, host -> client, and the client's door
 * use request (D1075 H7). Port-owned state only; GE_ONLINE only (SRC_NET).
 *
 * Wire (all big-endian; kinds in net/netplay.h):
 *   DOOR_EVT  S->C reliable ch0     [ordinal u16][state u8]            3 bytes
 *   DOOR_KEY  S->C unreliable ch1   [n u16] n x [ordinal u16][state u8][openPosition f32]
 *   DOOR_USE  C->S reliable ch0     [ordinal u16]                      2 bytes
 *   state u8: bits 0..6 = DoorRecord.openstate (0..3); bit 7 = the door's
 *   PROPFLAG_DOOR_OPENTOFRONT (the swing direction doorsChooseSwingDirection
 *   may have flipped on the host).
 *
 * The game-side hooks (src/game, #ifdef GE_ONLINE, D1075) take the opaque
 * game pointers as void* so this header needs no game types.
 */

#include <PR/ultratypes.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stage lifecycle (netplay frame hook): build the ordinal table when the
 * stage's setup changes, free it at stage end. */
void netCoopDoorStageEnd(void);
/* Per in-stage frame, both roles: host diff + keyframe, probe log. */
void netCoopDoorFrame(int isHost);

/* Wire handlers (net.c dispatch); each bounds-checks, drops + logs. */
void netCoopDoorOnEvt(const u8 *payload, u16 payloadLen);   /* client */
void netCoopDoorOnKey(const u8 *payload, u16 payloadLen);   /* client */
void netCoopDoorOnUse(const u8 *payload, u16 payloadLen);   /* host */

/* src/game hook (propdoorInteract, D1075 H7a): returns 1 when the player's
 * own USE at this door is handled here (client: sent to the host; host: the
 * remote seat's use, which arrives as DOOR_USE instead), 0 to run the
 * retail toggle. doorprop is a PropRecord*. */
int  netCoopDoorUseRoute(void *doorprop);

/* src/game hook (objTick, D1075 H7b): 1 on a live co-op CLIENT session when the
 * DoorRecord* is in the host-replicated table (its displacement may run). */
int  netCoopDoorClientAdvances(void *doorrec);

/* Harness (GE_NETDEMO_USE): nearest activatable door within the retail interact
 * numbers (XZ < 200, |dy| < 200) of pos[3]; returns its ordinal or -1, and the
 * door position / XZ distance. */
int  netCoopDoorNearest(const float *pos, float *outPos3, float *outDist);

/* Harness: a door's current openstate and whether its prop is PROPFLAG_ONSCREEN. */
void netCoopDoorProbe(int ordinal, int *openstate, int *onscreen);

/* Harness: a door's openPosition (-1 for an unknown ordinal). */
float netCoopDoorOpenPosition(int ordinal);

/* Harness: count of door state changes seen on this machine (host: diffed,
 * client: applied). */
unsigned netCoopDoorChanges(void);

#ifdef __cplusplus
}
#endif

#endif
