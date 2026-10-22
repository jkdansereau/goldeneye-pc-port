/* D1084 (R3): co-op OBJECT replication (host -> client), the stable-id
 * SETUP-object half of the R3 object lane. GE_ONLINE only (SRC_NET). Port
 * code only -- no game-logic change; the logical destroyed state is mirrored
 * through the game's own ObjectRecord fields and the cosmetic objDeform.
 *
 * Authority: the host. Both sides loaded the identical solo setup, so a setup
 * object's position in the propDefs walk (the game's ObjectRecord-family
 * types, in setup order) is a stable cross-machine id. Doors and the
 * pool-allocated projectiles/crates (no stable id) are excluded.
 *
 * Wire: reuses the netent core (port/include/net/netent.h) as a second entity
 * type in the same NET_MSG_SNAP stream. id = 0x2000 + ordinal (0x2000..0x20FF);
 * the R2 guard type owns 0x1000..0x1FFF (netchr.c). Per-entity state (4 bytes,
 * 3 fields, big-endian, delta-encoded by the core):
 *   f0  flags  u8  b0 PROPSTATE_DESTROYED (obj->state & 0x80),
 *                       b1 RUNTIMEBITFLAG_REMOVE (obj->runtime_bitflags & 0x4) 1
 *   f1  level  u8  objGetDestroyedLevel(obj): 0 = alive, else (maxdamage>>2)+1 1
 *   f2  maxd   u16 obj->maxdamage quantised 0..65535 -- the shot count /
 *                       pre-destruction health that drives the level          2
 *
 * The client mirrors the logical state in BOTH directions (set on destroy,
 * clear on respawn) and runs objDeform exactly once on the transition into
 * destroyed. It never calls objExplode / objApplyDamage (those re-run the
 * RNG-seeded destruction and would not match the host; R2/D1076 model).
 *
 * WIRING (landed in the same lane): netchr.c owns the transport (one combined
 * NetEntSchema + one NetEntTx/NetEntRx per peer; guards and objects ride in
 * the same NET_MSG_SNAP stream):
 *   - ncSchemaInit calls netObjSchemaAdd alongside the guard range;
 *   - ncHostFrame calls netObjHostFill before the encode (the core
 *     delta-encodes the object ents exactly like the guards);
 *   - the ncClientFrame ent dispatch routes ids >= NETOBJ_ID_BASE to
 *     netObjClientApply (lo-snapshot only -- a logical transition is
 *     edge-triggered, not interpolated);
 *   - netChrStageReset calls netObjStageEnd;
 *   - the netplay tick calls netObjFrame (both roles; runs the sweep probe).
 */
#ifndef PORT_NET_NETOBJ_H
#define PORT_NET_NETOBJ_H

#include <PR/ultratypes.h>

#ifdef GE_ONLINE

#include "net/netent.h"

/* reserved netent id range for the object type (0x2000..0x20FF) */
#define NETOBJ_ID_BASE   0x2000u
#define NETOBJ_MAX       256u     /* == NETENT_MAX_ENTS (256); id range must fit */

/* both: register the object id-range into a (combined) NetEntSchema. Returns
 * 0 ok, -1 if the schema is full / the layout is bad. The wiring lane folds
 * this in alongside the guard range (netchr.c) and the door range. */
int  netObjSchemaAdd(NetEntSchema *s);

/* host: fill netent entity states from the live setup objects (the host
 * already ran the prop sim; this only serializes the logical state). Returns
 * the number of entities written (0 when there are none / not a co-op host). */
int  netObjHostFill(NetEnt *ents, u16 budget);

/* client: apply one received object state (a NetEnt whose id lies in
 * [NETOBJ_ID_BASE, NETOBJ_ID_BASE+NETOBJ_MAX)). On the transition into
 * destroyed, runs objDeform exactly once. Never calls objExplode /
 * objApplyDamage. Unknown / out-of-range ids and non-client roles are no-ops. */
void netObjClientApply(const NetEnt *e);

/* both: a new stage / session end -- free the per-stage ordinal table. */
void netObjStageEnd(void);

/* both: the netplay per-stage tick (mirrors netChrFrame). Host: runs the
 * GE_NETOBJTEST / GE_NETOBJCLEAR sweep probe (inert unless set) -- at the
 * given in-stage frame, K<ord> destroys the object through the game's own
 * damage path and C<ord> clears PROPSTATE_DESTROYED directly (sweep-only
 * clear-direction test). Both roles: while a probe is set, a destroyed-set
 * census every 120 frames (NETOBJST). */
void netObjFrame(int isHost);

#endif /* GE_ONLINE */
#endif /* PORT_NET_NETOBJ_H */
