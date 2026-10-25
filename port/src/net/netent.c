/*
 * Quake-3-style delta snapshot core (co-op netent) — implementation.
 *
 * See port/include/net/netent.h for the contract. This file is compiled both
 * standalone (the tools_pc/netent_test.c driver, host toolchain) and inside the
 * game build (CMake globs the port/src/net C sources under GE_ONLINE=ON). It therefore
 * declares the memory helpers extern with the N64 u64-length ABI (the D38
 * pattern in net.c / netplay.c) instead of <string.h>, whose repo stub lacks
 * them; the host's real implementations link for the standalone test.
 */

#include <PR/ultratypes.h>
#include "net/netent.h"

/* D38: <string.h> resolves to the decomp stub (no memcpy/memcmp/...); declare
 * the host helpers the module actually needs, the way net.c does. */
extern void *memcpy(void *to, const void *from, unsigned long long n);
extern void *memset(void *s, int c, unsigned long long n);
extern int   memcmp(const void *a, const void *b, unsigned long long n);
extern void *memmove(void *to, const void *from, unsigned long long n);

/* ---------------------------------------------------------------- helpers */

/* (s16)(a-b) > 0  =>  a is newer than b (u16 wrap-safe). */
static int seqNewer(u16 a, u16 b) { return (s16)(a - b) > 0; }

/* Byte offset of field i within a type's state (sum of the earlier sizes). */
static int fieldOff(const NetEntType *t, int i) {
    int off = 0;
    for (int k = 0; k < i; k++) off += t->size[k];
    return off;
}

/* sum(size) over a type's fields (the meaningful state bytes). Self-test only:
 * the core protocol uses per-field sizes directly, so this helper exists solely
 * for the NETENT_SELFTEST comparison (gate it out of the game build). */
#ifdef NETENT_SELFTEST
static int typeStateSize(const NetEntType *t) {
    int off = 0;
    for (int k = 0; k < t->nfields; k++) off += t->size[k];
    return off;
}
#endif

/* All field bits set (for an add): bits [0, nfields). nfields <= 15 so this
 * never touches the REMOVE bit (15). */
static u16 allFieldMask(const NetEntType *t) {
    return (u16)((1u << t->nfields) - 1u);
}

/* ---------------------------------------------------------------- schema */

int netEntSchemaAdd(NetEntSchema *s, u16 idlo, u16 idhi, const u8 *sizes, u8 nfields) {
    if (s->ntypes >= NETENT_MAX_TYPES) return -1;
    if (nfields == 0 || nfields > NETENT_MAX_FIELDS) return -1;
    if (idhi < idlo) return -1;
    int total = 0;
    for (int i = 0; i < nfields; i++) {
        if (sizes[i] == 0) return -1;
        total += sizes[i];
    }
    if (total > NETENT_MAX_STATE) return -1;
    NetEntType *t = &s->types[s->ntypes];
    t->idlo = idlo; t->idhi = idhi; t->nfields = nfields;
    for (int i = 0; i < nfields; i++) t->size[i] = sizes[i];
    s->ntypes++;
    return 0;
}

const NetEntType *netEntTypeFor(const NetEntSchema *s, u16 id) {
    for (int i = 0; i < s->ntypes; i++) {
        const NetEntType *t = &s->types[i];
        if (id >= t->idlo && id <= t->idhi) return t;
    }
    return NULL;
}

/* ---------------------------------------------------------------- tx */

void netEntTxInit(NetEntTx *tx, const NetEntSchema *s, u16 firstSeq) {
    tx->schema  = s;
    tx->nextSeq = firstSeq;
    tx->ackSeq  = firstSeq;
    tx->haveAck = 0;
    memset(tx->ringValid, 0, sizeof(tx->ringValid));
    memset(tx->ring, 0, sizeof(tx->ring));
}

void netEntTxOnAck(NetEntTx *tx, u16 ack) {
    if (tx->haveAck && !seqNewer(ack, tx->ackSeq)) return; /* older or equal */
    u16 slot = ack % NETENT_RING;
    if (!tx->ringValid[slot] || tx->ring[slot].seq != ack) return; /* never sent / evicted */
    tx->ackSeq  = ack;
    tx->haveAck = 1;
}

/* Scratch for one part, sized for the worst case: 2*NETENT_MAX_ENTS records
 * (adds + removes) each at most (4 + NETENT_MAX_STATE) bytes, plus the
 * 8-byte header. A part never needs more, so this always holds a part even
 * when mtu is larger. Static (single owning thread; emit copies immediately). */
#define NETENT_MAX_PARTS 32
#define NETENT_PART_MAX  (8 + 2 * NETENT_MAX_ENTS * (4 + NETENT_MAX_STATE))
static u8 s_partScratch[NETENT_PART_MAX];

struct NetEntRec { u16 id; u16 mask; const u8 *src; }; /* src = cur state, NULL for remove */

static int recSize(const NetEntSchema *s, u16 id, u16 mask) {
    if (mask & NETENT_REMOVE_BIT) return 4;
    const NetEntType *t = netEntTypeFor(s, id);
    if (!t) return -1;
    int sz = 4;
    for (int i = 0; i < t->nfields; i++)
        if (mask & (1u << i)) sz += t->size[i];
    return sz;
}

int netEntTxEncode(NetEntTx *tx, NetEntSnap *cur, u16 mtu, NetEntEmitFn emit, void *ctx) {
    if (!tx || !cur || !emit) return -1;
    if (mtu < 8) return -1; /* can't fit even the empty part's header */

    u16 seq = tx->nextSeq;

    /* Baseline: the acked snapshot, if it is still in the ring. Otherwise (no
     * ack yet, or the baseline has left the ring) this is a full snapshot. */
    const NetEntSnap *base = NULL;
    u16   baseline = NETENT_NO_BASELINE;
    if (tx->haveAck) {
        u16 bslot = tx->ackSeq % NETENT_RING;
        if (tx->ringValid[bslot] && tx->ring[bslot].seq == tx->ackSeq) {
            base = &tx->ring[bslot];
            baseline = tx->ackSeq;
        }
    }

    /* Build the ordered record list (a two-pointer merge over the baseline's
     * and current's id-sorted entity lists). Remove records carry only the
     * REMOVE bit; adds carry all field bits; updates carry the changed bits;
     * unchanged entities are omitted. */
    static struct NetEntRec recs[2 * NETENT_MAX_ENTS];
    int nrec = 0, bi = 0, ci = 0;
    /* base is NULL for a full snapshot (no acked baseline); then the bi-side
     * of the merge is simply empty, so every `bi < base->n` must guard on base. */
    while ((base && bi < base->n) || ci < cur->n) {
        u16 bid = (base && bi < base->n) ? base->ents[bi].id : 0xFFFFu; /* 0xFFFF sentinel: above every real id */
        u16 cid = (ci < cur->n) ? cur->ents[ci].id : 0xFFFFu;
        if (base && bi < base->n && (ci >= cur->n || bid < cid)) {
            recs[nrec].id = bid; recs[nrec].mask = NETENT_REMOVE_BIT; recs[nrec].src = NULL; nrec++;
            bi++;
        } else if (ci < cur->n && ((!base || bi >= base->n) || cid < bid)) {
            const NetEntType *t = netEntTypeFor(tx->schema, cid);
            if (!t) return -1;
            recs[nrec].id = cid; recs[nrec].mask = allFieldMask(t); recs[nrec].src = cur->ents[ci].state; nrec++;
            ci++;
        } else { /* bid == cid: present in both */
            const NetEntType *t = netEntTypeFor(tx->schema, bid);
            if (!t) return -1;
            u16 mask = 0;
            for (int i = 0; i < t->nfields; i++) {
                int off = fieldOff(t, i);
                if (memcmp(&base->ents[bi].state[off], &cur->ents[ci].state[off], t->size[i]) != 0)
                    mask |= (1u << i);
            }
            if (mask) { recs[nrec].id = bid; recs[nrec].mask = mask; recs[nrec].src = cur->ents[ci].state; nrec++; }
            bi++; ci++;
        }
    }

    /* Pass 1: greedily pack records into parts (a record is never split). */
    int partCount[NETENT_MAX_PARTS];
    int nparts = 0, curCount = 0, curSize = 8;
    for (int r = 0; r < nrec; r++) {
        int rs = recSize(tx->schema, recs[r].id, recs[r].mask);
        if (rs < 0 || 8 + rs > mtu) return -1; /* this record cannot fit in a part */
        if (curCount > 0 && curSize + rs > mtu) {
            if (nparts == NETENT_MAX_PARTS) return -1;
            partCount[nparts++] = curCount;
            curCount = 0; curSize = 8;
        }
        curSize += rs; curCount++;
    }
    if (nparts == NETENT_MAX_PARTS) return -1;
    partCount[nparts++] = curCount; /* close the last part (or the lone empty part) */

    /* Pass 2: emit each part with the now-known nparts in its header. */
    int recIdx = 0;
    for (int p = 0; p < nparts; p++) {
        int cnt = partCount[p];
        s_partScratch[0] = (u8)(seq >> 8);      s_partScratch[1] = (u8)(seq & 0xFF);
        s_partScratch[2] = (u8)(baseline >> 8); s_partScratch[3] = (u8)(baseline & 0xFF);
        s_partScratch[4] = (u8)p;               s_partScratch[5] = (u8)nparts;
        s_partScratch[6] = (u8)(cnt >> 8);      s_partScratch[7] = (u8)(cnt & 0xFF);
        int pos = 8;
        for (int c = 0; c < cnt; c++) {
            const struct NetEntRec *r = &recs[recIdx++];
            s_partScratch[pos + 0] = (u8)(r->id >> 8);   s_partScratch[pos + 1] = (u8)(r->id & 0xFF);
            s_partScratch[pos + 2] = (u8)(r->mask >> 8); s_partScratch[pos + 3] = (u8)(r->mask & 0xFF);
            pos += 4;
            if (!(r->mask & NETENT_REMOVE_BIT)) {
                const NetEntType *t = netEntTypeFor(tx->schema, r->id);
                for (int i = 0; i < t->nfields; i++) {
                    if (r->mask & (1u << i)) {
                        int off = fieldOff(t, i);
                        memcpy(&s_partScratch[pos], r->src + off, t->size[i]);
                        pos += t->size[i];
                    }
                }
            }
        }
        emit(ctx, s_partScratch, (u16)pos);
    }

    /* Stamp + store in the ring AFTER encoding (so a colliding slot can't
     * clobber the baseline we just read). */
    cur->seq = seq;
    tx->nextSeq = seq + 1;
    u16 slot = seq % NETENT_RING;
    tx->ring[slot] = *cur;
    tx->ringValid[slot] = 1;
    return nparts;
}

/* ---------------------------------------------------------------- rx */

void netEntRxInit(NetEntRx *rx, const NetEntSchema *s) {
    rx->schema  = s;
    rx->pendingActive = 0;
    rx->haveLatest    = 0;
    rx->nparts        = 0;
    rx->partsSeen     = 0;
    rx->pendingSeq    = 0;
    rx->latestSeq     = 0;
    memset(rx->ringValid, 0, sizeof(rx->ringValid));
    memset(rx->ring, 0, sizeof(rx->ring));
    memset(&rx->pending, 0, sizeof(rx->pending));
}

int netEntRxDecode(NetEntRx *rx, const u8 *buf, u16 len) {
    if (!rx || !buf) return -1;
    if (len < 8) return -1;
    u16 seq      = (u16)((buf[0] << 8) | buf[1]);
    u16 baseline = (u16)((buf[2] << 8) | buf[3]);
    u8  part     = buf[4];
    u8  nparts   = buf[5];
    u16 count    = (u16)((buf[6] << 8) | buf[7]);
    if (nparts < 1 || nparts > NETENT_MAX_PARTS) return -1;
    if (part >= nparts) return -1;
    /* Every record is at least 4 bytes (id + mask).
     * D1164 (lane #2 F8): this comparison used to be done in u16, so for count >= 16382
     * the right-hand side wrapped and the pre-check passed on a packet whose declared
     * record count was arithmetically impossible. Not exploitable as read (the record loop
     * re-checks every field, caps NETENT_MAX_ENTS and rejects trailing bytes), but a
     * cheap pre-check that can be defeated by its own arithmetic invites the next reader
     * to trust it. Compared in int now: max 8 + 65535*4 fits. */
    if ((int)len < 8 + (int)count * 4) return -1;

    /* Stale or duplicate: at or behind the newest committed seq. */
    if (rx->haveLatest && !seqNewer(seq, rx->latestSeq)) return 0;

    int isCont  = (rx->pendingActive && seq == rx->pendingSeq);
    int isNewer = (rx->pendingActive && seqNewer(seq, rx->pendingSeq));
    if (rx->pendingActive && !isCont && !isNewer) return 0; /* older than the pending snapshot */

    if (isCont && nparts != rx->nparts) return -1; /* same seq, conflicting geometry = corrupt */

    if (!isCont) {
        /* First part of this seq (or a replacement of the pending one): seed
         * pending from the baseline, or empty for a full snapshot. */
        if (baseline != NETENT_NO_BASELINE) {
            u16 bslot = baseline % NETENT_RING;
            if (!rx->ringValid[bslot] || rx->ring[bslot].seq != baseline) return 0; /* baseline unknown */
            rx->pending = rx->ring[bslot];
        } else {
            rx->pending.n = 0;
        }
        rx->pendingActive = 1;
        rx->pendingSeq    = seq;
        rx->nparts        = nparts;
        rx->partsSeen     = 0;
    }

    /* Apply this part's records, keeping pending.ents id-sorted. Re-applying
     * an already-seen part is idempotent (field writes repeat the same bytes;
     * a repeat insert is an update; a repeat remove is a no-op). */
    int pos = 8;
    for (int c = 0; c < count; c++) {
        if (pos + 4 > (int)len) return -1;
        u16 id   = (u16)((buf[pos] << 8) | buf[pos + 1]);
        u16 mask = (u16)((buf[pos + 2] << 8) | buf[pos + 3]);
        pos += 4;
        const NetEntType *t = netEntTypeFor(rx->schema, id);
        if (!t) return -1; /* unknown id = schema violation */

        if (mask & NETENT_REMOVE_BIT) {
            int idx = -1;
            for (int i = 0; i < rx->pending.n; i++)
                if (rx->pending.ents[i].id == id) { idx = i; break; }
            if (idx >= 0) {
                memmove(&rx->pending.ents[idx], &rx->pending.ents[idx + 1],
                        (unsigned long long)((rx->pending.n - idx - 1) * sizeof(NetEnt)));
                rx->pending.n--;
            }
            continue;
        }

        int fb = 0;
        for (int i = 0; i < 15; i++) {
            if (!(mask & (1u << i))) continue;
            if (i >= t->nfields) return -1;
            fb += t->size[i];
        }
        if (pos + fb > (int)len) return -1;

        int idx = rx->pending.n;
        for (int i = 0; i < rx->pending.n; i++) {
            if (rx->pending.ents[i].id >= id) { idx = i; break; }
        }
        NetEnt *ent;
        if (idx < rx->pending.n && rx->pending.ents[idx].id == id) {
            ent = &rx->pending.ents[idx]; /* update an existing entity */
        } else {
            if (rx->pending.n >= NETENT_MAX_ENTS) return -1;
            memmove(&rx->pending.ents[idx + 1], &rx->pending.ents[idx],
                    (unsigned long long)((rx->pending.n - idx) * sizeof(NetEnt)));
            rx->pending.n++;
            rx->pending.ents[idx].id = id;
            memset(rx->pending.ents[idx].state, 0, NETENT_MAX_STATE);
            ent = &rx->pending.ents[idx];
        }
        for (int i = 0; i < 15; i++) {
            if (!(mask & (1u << i))) continue;
            int off = fieldOff(t, i);
            memcpy(ent->state + off, buf + pos, t->size[i]);
            pos += t->size[i];
        }
    }
    if (pos != (int)len) return -1; /* trailing garbage */

    rx->partsSeen |= (1u << part);
    u32 all = (nparts == 32) ? 0xFFFFFFFFu : ((1u << nparts) - 1u);
    if (rx->partsSeen == all) {
        u16 slot = rx->pendingSeq % NETENT_RING;
        rx->pending.seq = rx->pendingSeq; /* stamp the slot so netEntRxLatest()->seq is valid (mirrors the tx-side stamp) */
        rx->ring[slot] = rx->pending;
        rx->ringValid[slot] = 1;
        rx->latestSeq   = rx->pendingSeq;
        rx->haveLatest  = 1;
        rx->pendingActive = 0;
        return 1;
    }
    return 0;
}

const NetEntSnap *netEntRxLatest(const NetEntRx *rx) {
    if (!rx || !rx->haveLatest) return NULL;
    return &rx->ring[rx->latestSeq % NETENT_RING];
}

u16 netEntRxAck(const NetEntRx *rx) {
    if (!rx || !rx->haveLatest) return NETENT_NO_BASELINE;
    return rx->latestSeq;
}

/* ---------------------------------------------------------------- self-test */

static const char *s_testErr = "NETENTSELFTEST OK";
const char *netEntTestGetErr(void) { return s_testErr; }

/* The self-test below is a host-only validation driver. It carries a large
 * static capture ring (HWR * sizeof(NetEntSnap), tens of MB) used to compare
 * the client's applied snapshot against the host's world at each frame. That
 * buffer must NEVER link into the game (the N64 has ~8 MB RAM), so the whole
 * self-test body is compiled only when NETENT_SELFTEST is defined -- which
 * only the host test driver (tools_pc/netent_test.c) does. The core protocol
 * above is unconditional. */
#ifdef NETENT_SELFTEST

static u32 s_rand;
static u32 rs_next(u32 *r) {
    u32 x = *r;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *r = x ? x : 1u; /* keep it non-zero */
    return x ? x : 1u;
}
static int rs_int(u32 *r, int n) { return (int)(rs_next(r) % (u32)n); }

static void failSelf(const char *m) { s_testErr = m; }

static int snapsEqual(const NetEntSchema *s, const NetEntSnap *a, const NetEntSnap *b) {
    if (a->n != b->n) { failSelf("rx/host mismatch: entity count"); return 0; }
    for (int i = 0; i < a->n; i++) {
        if (a->ents[i].id != b->ents[i].id) { failSelf("rx/host mismatch: entity id"); return 0; }
        const NetEntType *t = netEntTypeFor(s, a->ents[i].id);
        if (!t) { failSelf("rx/host mismatch: unknown type"); return 0; }
        int sz = typeStateSize(t);
        if (memcmp(a->ents[i].state, b->ents[i].state, (unsigned long long)sz) != 0) { failSelf("rx/host mismatch: entity state"); return 0; }
    }
    return 1;
}

#define SELFTEST_MTU_MAX 1200  /* the largest mtu the self-test uses */
#define FUZZ_POOL        64    /* real parts kept for the fuzz pass */
static u8  s_fuzz[FUZZ_POOL][SELFTEST_MTU_MAX];
static u16 s_fuzzLen[FUZZ_POOL];
static int s_fuzzN;

struct EmitCtx {
    u8  bufs[NETENT_MAX_PARTS][SELFTEST_MTU_MAX];
    u16 lens[NETENT_MAX_PARTS];
    int n;
    u16 mtu;
};
static int s_emitTooLong;
static void emitFn(void *ctx, const u8 *buf, u16 len) {
    struct EmitCtx *e = (struct EmitCtx *)ctx;
    if (len > SELFTEST_MTU_MAX || len > e->mtu) { s_emitTooLong = 1; len = (len > SELFTEST_MTU_MAX) ? SELFTEST_MTU_MAX : len; }
    if (e->n < NETENT_MAX_PARTS) {
        memcpy(e->bufs[e->n], buf, len);
        e->lens[e->n] = len;
        e->n++;
    }
    if (len <= SELFTEST_MTU_MAX) { /* keep a reservoir of real parts for the fuzz pass */
        int slot = s_fuzzN % FUZZ_POOL;
        memcpy(s_fuzz[slot], buf, len);
        s_fuzzLen[slot] = len;
        s_fuzzN++;
    }
}

struct WorldEnt { u16 id; u8 state[NETENT_MAX_STATE]; u8 alive; };

int netEntSelfTest(u32 seed, int nsnaps, int *outApplied, int *outFull, u32 *outBytes) {
    s_testErr  = "NETENTSELFTEST OK";
    s_rand     = seed ? seed : 1u;
    s_emitTooLong = 0;
    s_fuzzN    = 0;
    int applied = 0, full = 0;
    u32 bytes  = 0;

    if (nsnaps < 2) nsnaps = 2;

    /* Schema: 3 types (guard-like 33-byte, and two smaller). */
    NetEntSchema schema;
    memset(&schema, 0, sizeof(schema));
    static const u8 sz0[] = {12,2,2,1,1,4,2,1,1,4,1,2}; /* 33 */
    static const u8 sz1[] = {1,4};
    static const u8 sz2[] = {4,4,4,2};
    if (netEntSchemaAdd(&schema, 0x1000, 0x10FF, sz0, 12) != 0) { failSelf("schema0"); return 1; }
    if (netEntSchemaAdd(&schema, 0x2000, 0x20FF, sz1, 2)  != 0) { failSelf("schema1"); return 1; }
    if (netEntSchemaAdd(&schema, 0x3000, 0x30FF, sz2, 4)  != 0) { failSelf("schema2"); return 1; }

    /* The per-side structs are large (ring[32] of full 256-entity snapshots);
     * the caller owns them and they may be static. The self-test is single-
     * shot, so static keeps the stack small. */
    static NetEntTx tx; netEntTxInit(&tx, &schema, 65500); /* near the u16 wrap point */
    u16 firstSeq = tx.nextSeq; /* frame f encodes seq firstSeq+f ; map sl -> frame = sl-firstSeq */
    static NetEntRx rx; netEntRxInit(&rx, &schema);
    static struct WorldEnt world[NETENT_MAX_ENTS];
    memset(world, 0, sizeof(world));
    int worldN = 0;

    /* The host ring only holds NETENT_RING snapshots, but the client's latest
     * lags the host (20% part drops + ack delay) by more than that, so the
     * ring slot for the applied seq is evicted. To validate correctness we
     * capture the host's world at each frame (before mutation, i.e. the state
     * that was just encoded) in a larger ring and compare the client's applied
     * snapshot against the world at the SAME frame, not the evicted ring slot. */
    enum { HWR = 8192 };
    static NetEntSnap hwSnap[HWR];
    static int hwValid[HWR];
    if (nsnaps > HWR) nsnaps = HWR; /* capture ring is fixed-size */

    /* ack delivery: a FIFO of (seq, deliverFrame) to exercise 1-3 frame delay. */
    enum { ACKQ = 32 };
    struct { u16 seq; int frame; } ackq[ACKQ];
    int ackH = 0, ackT = 0, ackN = 0;

    /* seed ~60 random entities */
    for (int i = 0; i < 60 && worldN < 200; i++) {
        int ti = rs_int(&s_rand, 3);
        u16 idlo = (u16)(0x1000 + 0x1000 * ti);
        u16 id   = (u16)(idlo + rs_int(&s_rand, 256));
        int idx = worldN;
        for (int j = 0; j < worldN; j++) if (world[j].id >= id) { idx = j; break; }
        if (idx < worldN && world[idx].id == id) continue; /* id taken */
        memmove(&world[idx + 1], &world[idx], (unsigned long long)((worldN - idx) * sizeof(struct WorldEnt)));
        worldN++;
        world[idx].id = id; world[idx].alive = 1;
        const NetEntType *t = netEntTypeFor(&schema, id);
        memset(world[idx].state, 0, NETENT_MAX_STATE);
        for (int b = 0; b < typeStateSize(t); b++) world[idx].state[b] = (u8)(rs_next(&s_rand) & 0xFF);
    }

    for (int frame = 0; frame < nsnaps; frame++) {
        /* 1. deliver any acks that came due to the host (before this frame's encode). */
        while (ackN > 0) {
            if (ackq[ackH].frame > frame) break;
            netEntTxOnAck(&tx, ackq[ackH].seq);
            ackH = (ackH + 1) % ACKQ; ackN--;
        }

        /* 2. mutate a few random fields. */
        if (worldN > 0) {
            int m = 1 + rs_int(&s_rand, 6);
            for (int k = 0; k < m && worldN > 0; k++) {
                int wi = rs_int(&s_rand, worldN);
                const NetEntType *t = netEntTypeFor(&schema, world[wi].id);
                int fi = rs_int(&s_rand, t->nfields);
                int off = fieldOff(t, fi);
                for (int b = 0; b < t->size[fi]; b++) world[wi].state[off + b] = (u8)(rs_next(&s_rand) & 0xFF);
            }
        }

        /* 3. occasionally spawn or remove, keeping n <= 200 and sometimes > 120. */
        int r = rs_int(&s_rand, 100);
        if (r < 40 && worldN < 200) { /* spawn */
            int ti = rs_int(&s_rand, 3);
            u16 idlo = (u16)(0x1000 + 0x1000 * ti);
            u16 id   = (u16)(idlo + rs_int(&s_rand, 256));
            int idx = worldN, taken = 0;
            for (int j = 0; j < worldN; j++) { if (world[j].id >= id) { idx = j; break; } }
            if (idx < worldN && world[idx].id == id) taken = 1;
            if (!taken) {
                memmove(&world[idx + 1], &world[idx], (unsigned long long)((worldN - idx) * sizeof(struct WorldEnt)));
                worldN++;
                world[idx].id = id; world[idx].alive = 1;
                const NetEntType *t = netEntTypeFor(&schema, id);
                memset(world[idx].state, 0, NETENT_MAX_STATE);
                for (int b = 0; b < typeStateSize(t); b++) world[idx].state[b] = (u8)(rs_next(&s_rand) & 0xFF);
            }
        } else if (r < 70 && worldN > 30) { /* remove */
            int wi = rs_int(&s_rand, worldN);
            memmove(&world[wi], &world[wi + 1], (unsigned long long)((worldN - wi - 1) * sizeof(struct WorldEnt)));
            worldN--;
        }

        /* 4. build the sorted current snapshot and encode it. */
        static NetEntSnap cur; memset(&cur, 0, sizeof(cur));
        cur.n = (u16)worldN;
        for (int i = 0; i < worldN; i++) { cur.ents[i].id = world[i].id; memcpy(cur.ents[i].state, world[i].state, NETENT_MAX_STATE); }
        /* store this frame's encoded snapshot so we can compare the client's
         * applied snapshot of the same frame against the host's true state
         * (the host ring slot for `sl` is evicted once sl lags by > RING). */
        memcpy(&hwSnap[frame % HWR], &cur, sizeof(NetEntSnap));
        hwValid[frame % HWR] = 1;

        u16 mtu = ((frame % 7) == 3) ? 300 : 1200; /* force many parts on some frames */
        /* this snapshot is full iff the encoder will fall back to NO_BASELINE
         * (mirrors the encoder's baseline test; the ring/ack are unchanged by
         * the encode until it stores the new snapshot at the very end). */
        int willBeFull = 0;
        if (!tx.haveAck) willBeFull = 1;
        else {
            u16 bslot = tx.ackSeq % NETENT_RING;
            if (!(tx.ringValid[bslot] && tx.ring[bslot].seq == tx.ackSeq)) willBeFull = 1;
        }
        static struct EmitCtx ec; memset(&ec, 0, sizeof(ec)); ec.mtu = mtu;
        ec.n = 0; /* the encoder emits fresh each frame; emitFn indexes parts by ec.n */
        int np = netEntTxEncode(&tx, &cur, mtu, emitFn, &ec);
        if (np < 0) { failSelf("encode -1"); return 1; }
        if (ec.n != np) { failSelf("emit count != nparts"); return 1; }
        if (willBeFull) full++;
        for (int k = 0; k < ec.n; k++) bytes += ec.lens[k];

        /* 5. deliver the surviving parts: 20% drop, shuffled (out of order), 20% duplicate. */
        enum { PLAN_CAP = NETENT_MAX_PARTS * 2 };
        int plan[PLAN_CAP]; int planN = 0;
        for (int k = 0; k < ec.n; k++)
            if (rs_int(&s_rand, 100) < 80 && planN < PLAN_CAP) plan[planN++] = k;
        for (int i = planN - 1; i > 0; i--) { int j = rs_int(&s_rand, i + 1); int tmp = plan[i]; plan[i] = plan[j]; plan[j] = tmp; }
        for (int i = 0; i < planN; i++)
            if (rs_int(&s_rand, 100) < 20 && planN < PLAN_CAP) plan[planN++] = plan[i];

        for (int i = 0; i < planN; i++) {
            int k = plan[i];
            int rr = netEntRxDecode(&rx, ec.bufs[k], ec.lens[k]);
            if (rr < 0) { failSelf("decode -1 on own part"); return 1; }
            if (rr == 1) {
                applied++;
                const NetEntSnap *latest = netEntRxLatest(&rx);
                u16 sl = latest->seq;
                /* compare against the host's world at the SAME frame (sl),
                 * captured when that frame was encoded. The host ring slot
                 * ring[sl%NETENT_RING] is evicted once sl lags the host by more
                 * than NETENT_RING frames, so it cannot be used here. Map the
                 * applied seq back to its frame index (sl - firstSeq). */
                u16 sld = (u16)(s16)(sl - firstSeq); /* signed 16-bit distance, handles the u16 wrap */
                if (sld >= (u16)HWR) { failSelf("seq exceeds host-world capture ring"); return 1; }
                const NetEntSnap *host = &hwSnap[sld % HWR];
                if (!hwValid[sld % HWR]) { failSelf("host world capture missing"); return 1; }
                if (!snapsEqual(&schema, latest, host)) return 1; /* snapsEqual already set the detailed s_testErr */
            }
        }

        /* 6. queue the client's ack (1-3 frame delay, 20% drop). */
        u16 ack = netEntRxAck(&rx);
        if (ack != NETENT_NO_BASELINE && rs_int(&s_rand, 100) < 80) {
            if (ackN < ACKQ) { ackq[ackT].seq = ack; ackq[ackT].frame = frame + 1 + rs_int(&s_rand, 3); ackT = (ackT + 1) % ACKQ; ackN++; }
        }
    }

    /* 7. fuzz: feed truncated / bit-flipped copies of real parts to a SEPARATE
     * scratch rx. Must not crash, hang, or touch the main rx. */
    if (s_fuzzN > 0) {
        static NetEntRx frx; netEntRxInit(&frx, &schema);
        for (int it = 0; it < 2000; it++) {
            int slot = rs_int(&s_rand, s_fuzzN) % FUZZ_POOL;
            u16 L = s_fuzzLen[slot];
            u8 tmp[SELFTEST_MTU_MAX];
            memcpy(tmp, s_fuzz[slot], L);
            if (rs_int(&s_rand, 100) < 50) {
                int tl = rs_int(&s_rand, (int)L + 1); /* 0..L : truncate */
                netEntRxDecode(&frx, tmp, (u16)tl);
            } else {
                int b = rs_int(&s_rand, (int)L);
                tmp[b] ^= (u8)(1u << rs_int(&s_rand, 8));
                netEntRxDecode(&frx, tmp, L);
            }
        }
    }

    if (applied < nsnaps / 2) { failSelf("applied < nsnaps/2"); return 1; }
    if (s_emitTooLong)        { failSelf("part longer than mtu"); return 1; }

    *outApplied = applied;
    *outFull    = full;
    *outBytes   = bytes;
    return 0;
}

#endif /* NETENT_SELFTEST */
