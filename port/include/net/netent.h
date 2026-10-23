/*
 * Quake-3-style delta snapshot core (co-op netent).
 *
 * A standalone, unit-testable generic core: the host sends each client one
 * UNRELIABLE snapshot per frame holding the state of many entities (guards
 * first; doors/objects later). Each snapshot is delta-encoded against the
 * newest snapshot the client has ACKED. Lost packets are fine: the next
 * snapshot is relative to an older acked baseline, or is full state.
 *
 * This module is ONLY the generic core. Entity state is opaque bytes split
 * into per-type fields; there is no game knowledge here. Game integration
 * (what goes into the fields, ENet transport, the MOVE ack field) is a later
 * lane.
 *
 * Conventions:
 *   - Big-endian wire, every part independently decodable (no part depends on
 *     another's header being present, and a part is never split on a record).
 *   - The caller owns every struct (they may be static); this module never
 *     mallocs. The only scratch is a fixed static part buffer.
 *   - Seq compare: (s16)(a - b) > 0 means a is newer (u16 wrap).
 *
 * Includes only <PR/ultratypes.h> (u8/u16/u32/s16) and the C standard library.
 * No game headers, no logging calls, no platform specifics.
 */
#ifndef PORT_NET_NETENT_H
#define PORT_NET_NETENT_H

#include <PR/ultratypes.h>

#define NETENT_MAX_ENTS     256  /* entities per snapshot                    */
#define NETENT_MAX_FIELDS   15   /* fields per entity type; mask bit 15 = REMOVE */
#define NETENT_MAX_STATE    64   /* state bytes per entity                   */
#define NETENT_RING         32   /* snapshots kept per side (power of two)   */
#define NETENT_MAX_TYPES    8
#define NETENT_NO_BASELINE  0xFFFFu
#define NETENT_REMOVE_BIT   0x8000u  /* mask bit 15: entity gone since baseline */

typedef struct { u16 idlo, idhi; u8 nfields; u8 size[NETENT_MAX_FIELDS]; } NetEntType;
/* An id belongs to the type with idlo <= id <= idhi. sum(size) <= NETENT_MAX_STATE. */
typedef struct { u16 id; u8 state[NETENT_MAX_STATE]; } NetEnt;
typedef struct { u16 seq; u16 n; NetEnt ents[NETENT_MAX_ENTS]; } NetEntSnap;
/* ents sorted by id ascending, ids unique. */

typedef struct { NetEntType types[NETENT_MAX_TYPES]; u8 ntypes; } NetEntSchema;
int  netEntSchemaAdd(NetEntSchema *s, u16 idlo, u16 idhi, const u8 *sizes, u8 nfields); /* 0 ok, -1 bad */
const NetEntType *netEntTypeFor(const NetEntSchema *s, u16 id);                        /* NULL = unknown id */

/* Emits one part (<= mtu bytes) to the transport. Called once per part, in
 * order, during netEntTxEncode. The buffer is valid only for the duration of
 * the call; the callback must copy (it is the send boundary). */
typedef void (*NetEntEmitFn)(void *ctx, const u8 *buf, u16 len);

typedef struct { /* host side, one per client */
    const NetEntSchema *schema;
    NetEntSnap ring[NETENT_RING];    /* slot = seq % NETENT_RING */
    u8  ringValid[NETENT_RING];
    u16 nextSeq;
    u16 ackSeq; u8 haveAck;
} NetEntTx;
void netEntTxInit(NetEntTx *tx, const NetEntSchema *s, u16 firstSeq);
/* Advance the acked baseline to `ack`, ignoring acks older than the current
 * one and acks for seqs never sent or no longer in the ring. */
void netEntTxOnAck(NetEntTx *tx, u16 ack);
/* Stamps cur->seq = nextSeq++, stores a copy in the ring, encodes against the
 * acked baseline (full if none, or if the baseline has left the ring), and
 * emits 1..N parts each <= mtu bytes. Returns the number of parts, or -1 if a
 * single entity record cannot fit in mtu (or mtu < the 8-byte header, or the
 * snapshot would need more than 32 parts). */
int  netEntTxEncode(NetEntTx *tx, NetEntSnap *cur, u16 mtu, NetEntEmitFn emit, void *ctx);

typedef struct { /* client side */
    const NetEntSchema *schema;
    NetEntSnap ring[NETENT_RING]; u8 ringValid[NETENT_RING];
    NetEntSnap pending; u16 pendingSeq; u8 pendingActive; u32 partsSeen; u8 nparts;
    u16 latestSeq; u8 haveLatest;
} NetEntRx;
void netEntRxInit(NetEntRx *rx, const NetEntSchema *s);
/* Feeds one part. Returns 1 when this part completed a snapshot (now at
 * rx->ring[latestSeq % NETENT_RING], latestSeq updated), 0 when accepted but
 * incomplete / the part is stale or a duplicate / the baseline is unknown,
 * and -1 on a malformed packet (any length/range/schema violation). Never
 * reads out of bounds. Re-applying an already-seen part is idempotent, so
 * duplicates are safe. */
int  netEntRxDecode(NetEntRx *rx, const u8 *buf, u16 len);
const NetEntSnap *netEntRxLatest(const NetEntRx *rx);  /* NULL before the first snapshot */
u16  netEntRxAck(const NetEntRx *rx);                   /* latestSeq, NETENT_NO_BASELINE before any */

/* Loopback self-test (used later by GE_NETENTTEST in-game). Runs a synthetic
 * host->client world with loss, reordering, duplication, ack delay, u16 seq
 * wrap (firstSeq starts near the wrap point) and a malformed-input fuzz pass.
 * Returns 0 = PASS, non-zero = FAIL. On FAIL, the reason is readable via
 * netEntTestGetErr(). *outApplied / *outFull / *outBytes are filled on both
 * paths (applied snapshots, full snapshots, total bytes emitted). */
int  netEntSelfTest(u32 seed, int nsnaps, int *outApplied, int *outFull, u32 *outBytes);

/* The most recent self-test failure reason ("NETENTSELFTEST OK" when the last
 * run passed). Valid until the next netEntSelfTest call. */
const char *netEntTestGetErr(void);

#endif /* PORT_NET_NETENT_H */
