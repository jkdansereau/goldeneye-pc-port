/* D1077 H8: co-op client guard-damage fences; R2 (D1078): the guard
 * snapshot serializer + client apply (GE_ONLINE only, SRC_NET).
 *
 * Wire (NET_MSG_SNAP, S->C unreliable ch1): one netent part per message, see
 * port/include/net/netent.h. Entity id = 0x1000 + chrnum (setup guards,
 * chrnum 0..4095). Per-entity state (41 bytes, 15 fields, big-endian):
 *   f0  pos            3 x f32                      12
 *   f1  heading        u16 (2*pi/65536 units)         2
 *   f2  tile           u16 stan tile ordinal (C2)     2   0xFFFF = none
 *   f3  room           u8  prop->rooms[0]             1
 *   f4  actiontype     u8                             1
 *   f5  flags          hidden u16 (FIRE_* masked), chrflags-subset u8
 *                      (b0 HIDDEN, b1 00040000, b2 CULL_USING_HITBOX),
 *                      fadealpha u8                   4
 *   f6  anim id        u16 byte offset in the guard anim table, 0xFFFF none  2
 *   f7  anim flags     u8 (b0 flip, b1 looping)       1
 *   f8  anim frame     u16 (frame * 8)                2
 *   f9  speed/loop     s16 speed*1024, u16 loopframe*8 4
 *   f10 endframe       u16 (frame * 8), 0xFFFF = -1   2
 *   f11 health/weapons u8 health (255 = full), u8 held bits (b0 right, b1 left) 2
 *   f12 body/head      s8, s8 (state only, not applied: RNG not synced)   2
 *   f13 evseq          u8                             1
 *   f14 event          u8 bits (b0 HIT, b1 DEATH, b2 FIRE_R, b3 FIRE_L),
 *                      u16 param                      3
 */
#ifndef PORT_NET_NETCHR_H
#define PORT_NET_NETCHR_H

#include <PR/ultratypes.h>

#ifdef GE_ONLINE

int netCoopClientNoChrDamage(void); /* D1077 H8: 1 on a live co-op client */

/* R2 (D1078) */
void netChrStageReset(void);                      /* both: a new stage */
void netChrFrame(int isHost);                     /* host: snapshot + send; client: apply */
void netChrOnSnap(const u8 *payload, u16 len);    /* client: one NET_MSG_SNAP part */
u16  netChrClientAck(void);                       /* client: newest applied seq (0xFFFF none) */
void netChrHostOnAck(u16 ack);                    /* host: the client's ack (off its MOVE) */

#endif /* GE_ONLINE */
#endif /* PORT_NET_NETCHR_H */
