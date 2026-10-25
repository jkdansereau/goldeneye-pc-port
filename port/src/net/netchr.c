/*
 * D1077 H8: co-op client guard-damage fences (netCoopClientNoChrDamage).
 *
 * R2 (D1078): the guard snapshot serializer (host) and apply (client), on top
 * of the generic netent delta-snapshot core. The wire layout is documented in
 * net/netchr.h. GE_ONLINE only (SRC_NET): the faithful build compiles none of
 * this.
 *
 * Host: once per in-stage frame, build one NetEntSnap from the live setup
 * guards (g_ChrSlots, chrnum 0..4095, PROP_TYPE_CHR), delta-encode it against
 * the client's acked baseline and send the parts as NET_MSG_SNAP (unreliable).
 * Events (hit / death / fire) are derived by diffing the host's own state
 * between frames (no game hook): an event is state in the snapshot (evseq
 * advances; ev holds the bits of the frame that advanced it), never a message.
 *
 * Client: render the guards ~NC_DELAY host frames behind the newest snapshot,
 * interpolating pos/heading between the two bracketing snapshots. Anim is set
 * from the snapshot's id/frame and then continues locally (chrTick keeps
 * advancing it; the frame is corrected when it drifts). Position is corrected
 * through the game's own teleport sequence (setsuboffset + the ground
 * callback + chrDetectRooms) when the local anim-driven position drifts, with
 * the stan tile placed from the C2 tile ordinal. Death, fade, hidden/REMOVE
 * come from the state. The FIRE_WEAPON hidden bits are masked out of the encode
 * (NC_HIDDEN_MASK), so the damaging half of the guard fire path never runs here; what the
 * wire's EV_FIRE_R/EV_FIRE_L bits DO drive on this side is chrSetFiring +
 * sub_GAME_7F02BFE4 (ncApplyEvents), i.e. muzzle visibility, the attack SFX and
 * CHRHIDDEN_FIRE_TRACER - sub_GAME_7F02BFE4 ends by setting hidden |= 0x80
 * (src/game/chraction.c:5869-5946), and CHRHIDDEN_FIRE_WEAPON_* is what
 * chrlvTriggerFireWeapon consumes, so no damage follows. The fence that keeps damage off
 * the local player is netCoopClientNoChrDamage (D1077 H8), used from src/game/chr.c:3808
 * and src/game/chraction.c:2588/2646/2673/2850. (D1164: this paragraph used to claim the
 * client "can never run the guard fire path", which the event handler contradicted.)
 */
#ifdef GE_ONLINE

#include <PR/ultratypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "platform.h"
#include "port_math.h"
#include "system.h"
#include "net/net.h"
#include "net/netent.h"
#include "net/netchr.h"
#include "net/netobj.h"
#include "net/coopmode.h"
#include "net/netplay.h"

#include "bondtypes.h"
#include "bondconstants.h"
#include "chr.h"
#include "chraction.h"
#include "model.h"
#include "stan.h"
#include "initanitable.h"
#include "chrobjdata.h"   /* c_item_entries (the body table) */

extern s32 g_StageNum;

/* not declared in a header the port can include cleanly */
extern void sub_GAME_7F02BFE4(ChrRecord *self, s32 hand, s32 firing);
extern void play_sound_for_shot_actor(ChrRecord *chr);
extern void *bullet_spark_create(coord3d *pos, s32 count, f32 size, s16 room);
extern PropRecord *chrSpawnAtCoord(s32 bodynum, s32 headnum, coord3d *pos, StandTile *stan,
                                   f32 angle, AIListRecord *ailist, s32 spawnflags);

/* ------------------------------------------------------------------ */
/* D1077 H8                                                            */
/* ------------------------------------------------------------------ */

int netCoopClientNoChrDamage(void)
{
    return netCoopActive() && !netplayIsHost();
}

/* ------------------------------------------------------------------ */
/* schema                                                              */
/* ------------------------------------------------------------------ */

#define NC_ID_BASE   0x1000u
#define NC_MAX_CHRNUM 0x1000
#define NC_MTU        1100   /* netent part size; + the 12-byte envelope < 1200 */
#define NC_DELAY      4      /* render delay, host frames */
#define NC_STARTUP_GATE 30   /* D1079: the client's setup-load window (frames); D1085: named + the blind-window drops it causes are counted separately */
#define NC_TAU        6.28318530718f

enum {
    F_POS = 0, F_HEAD, F_TILE, F_ROOM, F_ACT, F_FLAGS, F_ANIM, F_AFLAGS,
    F_FRAME, F_SPEED, F_END, F_HEALTH, F_BODY, F_EVSEQ, F_EV, NC_NFIELDS
};
static const u8 s_sizes[NC_NFIELDS] = { 12, 2, 2, 1, 1, 4, 2, 1, 2, 4, 2, 2, 2, 1, 3 };
static u8 s_off[NC_NFIELDS];
static NetEntSchema s_schema;
static int s_schemaOk = 0;

enum { EV_HIT = 1, EV_DEATH = 2, EV_FIRE_R = 4, EV_FIRE_L = 8 };
enum { CF_HIDDEN = 1, CF_40000 = 2, CF_CULL = 4 };
#define NC_HIDDEN_MASK (CHRHIDDEN_FIRE_WEAPON_LEFT | CHRHIDDEN_FIRE_WEAPON_RIGHT | CHRHIDDEN_FIRE_TRACER)

static void ncSchemaInit(void)
{
    int i, off = 0;

    if (s_schemaOk)
        return;
    memset(&s_schema, 0, sizeof(s_schema));
    for (i = 0; i < NC_NFIELDS; i++) {
        s_off[i] = (u8)off;
        off += s_sizes[i];
    }
    if (netEntSchemaAdd(&s_schema, NC_ID_BASE, NC_ID_BASE + NC_MAX_CHRNUM - 1,
                        s_sizes, NC_NFIELDS) != 0) {
        sysLogPrintf(LOG_ERROR, "NETSNAP: schema add failed");
    } else {
        s_schemaOk = 1;
        /* R3 (D1084): the setup-object range in the same combined schema. */
        if (netObjSchemaAdd(&s_schema) != 0)
            sysLogPrintf(LOG_WARNING, "NETSNAP: object schema add failed");
    }
}

static void wr16(u8 *p, u32 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static u16  rd16(const u8 *p)  { return (u16)(((u16)p[0] << 8) | p[1]); }
static void wrf(u8 *p, f32 f)
{
    u32 v;
    memcpy(&v, &f, 4);
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}
static f32 rdf(const u8 *p)
{
    u32 v = ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
    f32 f;
    memcpy(&f, &v, 4);
    return f;
}

static const char *ncAnimBase(void)
{
    return (ptr_animation_table != NULL) ? (const char *)&ptr_animation_table->data : NULL;
}

static int ncGuardOk(const ChrRecord *c)
{
    return c->model != NULL && c->prop != NULL && c->prop->type == PROP_TYPE_CHR &&
           c->chrnum >= 0 && c->chrnum < NC_MAX_CHRNUM;
}

/* ------------------------------------------------------------------ */
/* host                                                                */
/* ------------------------------------------------------------------ */

struct ncHostMem {   /* host-side per-chrnum memory for event derivation */
    u8  seen;
    u8  evseq;
    u8  act;
    u8  fire[2];
    f32 damage;
};

static struct ncHostMem s_hm[NC_MAX_CHRNUM];
static NetEntTx  s_tx;
static NetEntSnap s_cur;
static int  s_txInit = 0;
static u16  s_nextSeq = 1000;   /* continues across stages (stale acks stay unambiguous) */
static s16  s_slotOfChrnum[NC_MAX_CHRNUM];

/* send accounting */
static u32 s_bytesWin, s_bytesTot, s_pktsWin, s_framesWin, s_entsWin, s_fullWin;

static void ncEmit(void *ctx, const u8 *buf, u16 len)
{
    u8 out[NET_MSG_OVERHEAD + NC_MTU + 16];
    size_t m = netMsgEncode(out, sizeof(out), NET_MSG_SNAP, buf, len);

    (void)ctx;
    if (m == 0)
        return;
    netServerSendRawUnreliable(out, (u32)m);
    s_bytesWin += (u32)m;
    s_bytesTot += (u32)m;
    s_pktsWin++;
}

static void ncWriteState(u8 *st, ChrRecord *c, struct ncHostMem *hm)
{
    const char *abase = ncAnimBase();
    Model *m = c->model;
    f32 h;
    u16 animid = 0xFFFF, loopf, endf;
    u8 aflags = 0, cf = 0, held = 0, health = 255, ev = 0;
    s32 sp;
    f32 frame;

    wrf(st + s_off[F_POS], c->prop->pos.x);
    wrf(st + s_off[F_POS] + 4, c->prop->pos.y);
    wrf(st + s_off[F_POS] + 8, c->prop->pos.z);

    h = getsubroty(m);
    if (!(h == h) || h > 1.0e6f || h < -1.0e6f)
        h = 0.0f;
    h = fmodf(h, NC_TAU);
    if (h < 0.0f)
        h += NC_TAU;
    wr16(st + s_off[F_HEAD], (u32)(h * (65536.0f / NC_TAU)) & 0xFFFFu);

    wr16(st + s_off[F_TILE], netplayTileOrdinal(c->prop->stan));
    st[s_off[F_ROOM]] = c->prop->rooms[0];
    st[s_off[F_ACT]] = (u8)c->actiontype;

    if (c->chrflags & CHRFLAG_HIDDEN) cf |= CF_HIDDEN;
    if (c->chrflags & CHRFLAG_00040000) cf |= CF_40000;
    if (c->chrflags & CHRFLAG_CULL_USING_HITBOX) cf |= CF_CULL;
    wr16(st + s_off[F_FLAGS], (u32)(c->hidden & ~NC_HIDDEN_MASK) & 0xFFFFu);
    st[s_off[F_FLAGS] + 2] = cf;
    st[s_off[F_FLAGS] + 3] = c->fadealpha;

    if (m->anim != NULL && abase != NULL) {
        ptrdiff_t d = (const char *)m->anim - abase;
        if (d >= 0 && d < 0xFFFF)
            animid = (u16)d;
    }
    wr16(st + s_off[F_ANIM], animid);
    if (m->gunhand) aflags |= 1;
    if (m->animlooping) aflags |= 2;
    st[s_off[F_AFLAGS]] = aflags;
    frame = m->animframe1;
    if (!(frame == frame) || frame < 0.0f) frame = 0.0f;
    if (frame > 8000.0f) frame = 8000.0f;
    wr16(st + s_off[F_FRAME], (u32)(frame * 8.0f));
    if (!(m->speed == m->speed))
        sp = 0;
    else if (m->speed > 31.0f)
        sp = 32767;
    else if (m->speed < -31.0f)
        sp = -32768;
    else
        sp = (s32)(m->speed * 1024.0f);
    wr16(st + s_off[F_SPEED], (u32)(s16)sp);
    loopf = (m->animloopframe > 0.0f && m->animloopframe < 8000.0f) ? (u16)(m->animloopframe * 8.0f) : 0;
    wr16(st + s_off[F_SPEED] + 2, loopf);
    endf = (m->endframe >= 0.0f && m->endframe < 8000.0f) ? (u16)(m->endframe * 8.0f) : 0xFFFF;
    wr16(st + s_off[F_END], endf);

    if (c->maxdamage > 0.0f) {
        f32 r = 1.0f - c->damage / c->maxdamage;
        if (r < 0.0f) r = 0.0f;
        if (r > 1.0f) r = 1.0f;
        health = (u8)(r * 255.0f);
    }
    if (c->weapons_held[GUNRIGHT] != NULL) held |= 1;
    if (c->weapons_held[GUNLEFT] != NULL) held |= 2;
    st[s_off[F_HEALTH]] = health;
    st[s_off[F_HEALTH] + 1] = held;
    st[s_off[F_BODY]] = (u8)c->bodynum;
    st[s_off[F_BODY] + 1] = (u8)c->headnum;

    /* events: diff against this chr's previous host sample */
    if (hm->seen) {
        if (c->damage > hm->damage + 0.001f)
            ev |= EV_HIT;
        if (c->actiontype == ACT_DIE && hm->act != ACT_DIE && hm->act != ACT_DEAD)
            ev |= EV_DEATH;
        if (c->firecount[GUNRIGHT] != hm->fire[GUNRIGHT]) ev |= EV_FIRE_R;
        if (c->firecount[GUNLEFT] != hm->fire[GUNLEFT]) ev |= EV_FIRE_L;
        if (ev)
            hm->evseq++;
    }
    hm->seen = 1;
    hm->act = (u8)c->actiontype;
    hm->damage = c->damage;
    hm->fire[0] = c->firecount[0];
    hm->fire[1] = c->firecount[1];
    st[s_off[F_EVSEQ]] = hm->evseq;
    st[s_off[F_EV]] = ev;
    wr16(st + s_off[F_EV] + 1, 0);
}

static void ncHostFrame(void)
{
    int i, n = 0, nslots = get_numguards();

    ncSchemaInit();
    if (!s_schemaOk || g_ChrSlots == NULL)
        return;
    if (!s_txInit) {
        netEntTxInit(&s_tx, &s_schema, s_nextSeq);
        s_txInit = 1;
    }
    for (i = 0; i < NC_MAX_CHRNUM; i++)
        s_slotOfChrnum[i] = -1;
    for (i = 0; i < nslots; i++) {
        const ChrRecord *c = &g_ChrSlots[i];
        if (ncGuardOk(c) && s_slotOfChrnum[c->chrnum] < 0)
            s_slotOfChrnum[c->chrnum] = (s16)i;
    }
    for (i = 0; i < NC_MAX_CHRNUM && n < NETENT_MAX_ENTS; i++) {
        if (s_slotOfChrnum[i] < 0) {
            s_hm[i].seen = 0;   /* gone (or never there): the next sighting is fresh */
            continue;
        }
        s_cur.ents[n].id = (u16)(NC_ID_BASE + (u32)i);
        ncWriteState(s_cur.ents[n].state, &g_ChrSlots[s_slotOfChrnum[i]], &s_hm[i]);
        n++;
    }
    /* R3 (D1084): the live setup objects share this snapshot (ids 0x2000+).
     * The core delta-encodes them exactly like the guards. */
    n += netObjHostFill(&s_cur.ents[n], (u16)(NETENT_MAX_ENTS - n));
    s_cur.n = (u16)n;
    {
        int parts = netEntTxEncode(&s_tx, &s_cur, NC_MTU, ncEmit, NULL);
        s_nextSeq = s_tx.nextSeq;
        if (parts < 0)
            sysLogPrintf(LOG_WARNING, "NETSNAP: encode failed (%d ents)", n);
        s_entsWin += (u32)n;
        s_framesWin++;
        if (!s_tx.haveAck)
            s_fullWin++;
    }
    if (s_framesWin >= 300) {
        /* ~5 s at 60 fps: bytes on the wire incl. the 12-byte envelope */
        sysLogPrintf(LOG_NOTE,
            "NETSNAP-HOST: frames=%u ents/frame=%.1f bytes=%u (%.0f B/frame, %.0f B/s @60) pkts=%u noack-frames=%u total=%u B per-guard=%.2f B/frame",
            s_framesWin, (double)s_entsWin / (double)s_framesWin, s_bytesWin,
            (double)s_bytesWin / (double)s_framesWin, (double)s_bytesWin * 60.0 / (double)s_framesWin,
            s_pktsWin, s_fullWin, s_bytesTot,
            s_entsWin ? (double)s_bytesWin / (double)s_entsWin : 0.0);
        s_bytesWin = s_pktsWin = s_framesWin = s_entsWin = s_fullWin = 0;
    }
}

void netChrHostOnAck(u16 ack)
{
    if (!s_txInit)
        return;
    if (ack == NETENT_NO_BASELINE) {
        s_tx.haveAck = 0;   /* the client has nothing (new stage / restart): full state */
        return;
    }
    netEntTxOnAck(&s_tx, ack);
}

/* ------------------------------------------------------------------ */
/* client                                                              */
/* ------------------------------------------------------------------ */

struct ncCliMem {
    u8 evInit;
    u8 evseq;
    u8 hiddenDrop;      /* last snapshot DROP_HELD_ITEMS value (edge detect) */
    u8 flash[2];        /* frames until the muzzle flash is cleared */
    u8 bodyWarned;
    u8 unkWarned;
    u8 spawnTries;      /* R2b (D1079): client spawn attempts for an unknown chrnum */
    u8 spawnWait;       /* frames until the next attempt */
};

static NetEntRx s_rx;
static int s_rxInit = 0;
static struct ncCliMem s_cm[NC_MAX_CHRNUM];
static u8 s_present[NC_MAX_CHRNUM / 8];
static int s_haveGuards = 0;               /* R2b: the client's setup guards exist (setup loads together at stage start) */
static int s_havePresent = 0;
static u16 s_prevLatest;
static int s_havePrev = 0;
static f32 s_offF = (f32)NC_DELAY;
static s16 s_cslot[NC_MAX_CHRNUM];
static u32 s_cliFrames, s_cliSnaps, s_cliMalformed, s_cliUnknown, s_cliCorr,
           s_cliAnimSet, s_cliFrameFix, s_cliEvHit, s_cliEvDeath, s_cliEvFire, s_cliRemoved,
           s_cliBodyMismatch, s_cliBadAnim, s_cliBadVal;
static u32 s_cliBytes, s_cliLogFrame, s_cliSpawned, s_cliSpawnFail, s_cliBlind;

void netChrStageReset(void)
{
    memset(s_hm, 0, sizeof(s_hm));
    netObjStageEnd();   /* R3 (D1084): free the per-stage object ordinal table */
    s_txInit = 0;   /* nextSeq is kept */
    ncSchemaInit();
    if (s_schemaOk) {
        netEntRxInit(&s_rx, &s_schema);
        s_rxInit = 1;
    }
    memset(s_cm, 0, sizeof(s_cm));
    memset(s_present, 0, sizeof(s_present));
    s_haveGuards = 0;
    s_havePresent = 0;
    s_havePrev = 0;
    s_offF = (f32)NC_DELAY;
    s_cliFrames = s_cliSnaps = s_cliMalformed = s_cliUnknown = s_cliCorr = 0;
    s_cliAnimSet = s_cliFrameFix = s_cliEvHit = s_cliEvDeath = s_cliEvFire = s_cliRemoved = 0;
    s_cliBodyMismatch = s_cliBadAnim = s_cliBadVal = 0;
    s_cliBytes = s_cliLogFrame = s_cliSpawned = s_cliSpawnFail = s_cliBlind = 0;
    s_bytesWin = s_bytesTot = s_pktsWin = s_framesWin = s_entsWin = s_fullWin = 0;
}

u16 netChrClientAck(void)
{
    if (!s_rxInit)
        return NETENT_NO_BASELINE;
    return netEntRxAck(&s_rx);
}

void netChrOnSnap(const u8 *payload, u16 len)
{
    int r;

    if (!s_rxInit || !netCoopActive() || netplayIsHost())
        return;
    r = netEntRxDecode(&s_rx, payload, len);
    if (r < 0) {
        s_cliMalformed++;
        sysLogPrintf(LOG_WARNING,
            "NET: dropping SNAP part (%u bytes): malformed (session kept)", (unsigned)len);
    } else if (r > 0) {
        s_cliSnaps++;
    }
    s_cliBytes += (u32)len + NET_MSG_OVERHEAD;
}

static const NetEntSnap *ncSnapAt(u16 seq)
{
    const NetEntSnap *s = &s_rx.ring[seq % NETENT_RING];
    if (s_rx.ringValid[seq % NETENT_RING] && s->seq == seq)
        return s;
    return NULL;
}

static const NetEnt *ncFind(const NetEntSnap *s, u16 id)
{
    int lo = 0, hi = (int)s->n - 1;

    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (s->ents[mid].id == id)
            return &s->ents[mid];
        if (s->ents[mid].id < id)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return NULL;
}

static int ncFinite(f32 v) { return v == v && v < 1.0e7f && v > -1.0e7f; }

static f32 ncLerpAngle(f32 a, f32 b, f32 t)
{
    f32 d = b - a;
    while (d > NC_TAU * 0.5f) d -= NC_TAU;
    while (d < -NC_TAU * 0.5f) d += NC_TAU;
    return a + d * t;
}

/* D1168: the animation segment's extent is measurable from this tree, in every
 * region, and the game itself uses it at load time:
 *   scripts/filelist.u.csv:5      "2681216,59360,assets/animationtable_data.bin"
 *   port/src/romassets_u.s:3313-3317  _animation_dataSegmentStart = 0x1028E980,
 *                                     _animation_dataSegmentEnd   = 0x1029D160  -> 0xE7E0
 *   port/src/romassets_e.s / port/src/romassets_j.s  same 0xE7E0 (measured here)
 *   src/game/initanitable.c:285-289  allocates and romCopy's exactly
 *     (s32)&_animation_dataSegmentEnd - (s32)&_animation_dataSegmentStart bytes into
 *     ptr_animation_table — the base every anim id is an offset into.
 * These are the symbols the linker script's asset map generates for the build;
 * bondgame.h declares them for the game (src/bondgame.h:31-32). */
extern u32 *_animation_dataSegmentStart;
extern u32 *_animation_dataSegmentEnd;

#define NC_ANIM_EXTENT_MEASURED 0xE7E0u  /* 59360: scripts/filelist.<r>.csv, all regions */

static u32 ncAnimExtent(void)
{
    static u32 cached = 0;
    if (cached == 0) {
        uintptr_t n = (uintptr_t)&_animation_dataSegmentEnd -
                      (uintptr_t)&_animation_dataSegmentStart;
        /* Same expression the game uses, in pointer width rather than the
         * game's (s32) truncation. Fall back to the manifest number if the
         * symbols ever stop resolving, rather than falling back to a guess. */
        cached = (n > 0u && n <= 0x400000u) ? (u32)n : NC_ANIM_EXTENT_MEASURED;
    }
    return cached;
}

/* A shipped anim id must land inside the loaded animation segment and point at a
 * sane ModelAnimation (frame count 1..4095). D1164 F7 named this as the one
 * D1163-class hole left open in the layer: the bound was the constant 0xFFF0
 * while the table's length had never been measured, so the sanity test below
 * decided by dereferencing candidates up to 0xFFF0 — 6 160 bytes past the end of
 * the 0xE7E0-byte blob (and ~6 180 past it counting the field it reads). Now
 * bounded by the measured segment. Margin: the candidate read touches
 * ModelAnimation::unk04 at +4..+5. Named residual: an id in the last bytes of
 * the blob still lets the consumer read a whole record past the end — that is
 * the game's own behaviour at its highest entry (the largest offset the decomp
 * names is 0xE7C0, PTR_ANIM_helicopter_takeoff), and the port does not change
 * game behaviour. */
static int ncAnimValid(u16 id)
{
    const char *base = ncAnimBase();
    const ModelAnimation *a;

    if (base == NULL || (u32)id + 8u > ncAnimExtent())
        return 0;
    a = (const ModelAnimation *)(base + id);
    return a->unk04 >= 1 && a->unk04 < 4096;
}

static void ncApplyEvents(ChrRecord *c, u8 ev)
{
    if (ev & EV_HIT) {
        coord3d p = c->prop->pos;
        p.y += 80.0f;
        play_sound_for_shot_actor(c);
        bullet_spark_create(&p, 1, 26.0f, (s16)c->prop->rooms[0]);
        s_cliEvHit++;
    }
    if (ev & EV_DEATH)
        s_cliEvDeath++;
    if (ev & (EV_FIRE_R | EV_FIRE_L)) {
        int hand;
        for (hand = 0; hand < 2; hand++) {
            if (!(ev & (hand == GUNRIGHT ? EV_FIRE_R : EV_FIRE_L)))
                continue;
            if (c->weapons_held[hand] == NULL)
                continue;
            chrSetFiring(c, hand, 1);
            sub_GAME_7F02BFE4(c, hand, 1);
            s_cm[c->chrnum].flash[hand] = 2;
            s_cliEvFire++;
        }
    }
}

/* R2b (D1079): the host has a guard this side lacks (a reinforcement the host's
 * level AI spawned: the client's AI never fires the same trigger). Spawn it
 * through the game's own spawn routine (chrSpawnAtCoord, the one
 * AI_TRYSpawningChrAtPad / ...NextToChr end in) with the host's body/head at the
 * snapshot position, no AI list (a puppet: the client runs no guard AI), and
 * give it the host's chrnum (the host's own AI scripts set theirs after the
 * spawn). Returns the slot or -1 (retried a few times: the chr pool or the
 * model load may refuse). */
static int ncSpawnUnknown(int chrnum, const NetEnt *e)
{
    struct ncCliMem *cm = &s_cm[chrnum];
    const u8 *st = e->state;
    s32 body = (s8)st[s_off[F_BODY]];
    s32 head = (s8)st[s_off[F_BODY] + 1];
    coord3d P;
    f32 ph;
    StandTile *tile;
    PropRecord *prop;
    int i, nbodies = 0;

    if (cm->spawnTries >= 10)
        return -1;
    if (cm->spawnWait > 0) {
        cm->spawnWait--;
        return -1;
    }
    cm->spawnTries++;
    cm->spawnWait = 30;

    while (nbodies < 512 && c_item_entries[nbodies].header != 0)
        nbodies++;
    P.x = rdf(st + s_off[F_POS]);
    P.y = rdf(st + s_off[F_POS] + 4);
    P.z = rdf(st + s_off[F_POS] + 8);
    /* D1163: head is an index into the SAME runtime table as body, and the game
     * applies it unchecked - chraction.c:197 retrieve_header_for_body_and_head does
     * `head_header = c_item_entries[head].header` with no bounds check of its own,
     * and chrSpawnAtCoord only replaces a negative headnum. The constant 255 was the
     * wrong quantity to compare against: the vanilla table is 80 rows plus the NULL
     * terminator (assets/obseg/chr/chrModelFileRecords.inc.c) and a mod's rebuilt
     * table (rommodPatchChrs) can be shorter, so any head in [nbodies, 255] read
     * past the end of a heap array whose contents are then dereferenced. Bound it by
     * the table actually scanned for body; -1 stays legal (the game picks a head). */
    if (body < 0 || body >= nbodies || head < -1 || (head >= 0 && head >= nbodies) ||
        !ncFinite(P.x) || !ncFinite(P.y) || !ncFinite(P.z)) {
        s_cliBadVal++;
        s_cliSpawnFail++;
        sysLogPrintf(LOG_WARNING, "NETSNAP: refusing to spawn chrnum %d: body %d head %d out of range", chrnum, (int)body, (int)head);
        cm->spawnTries = 10;
        return -1;
    }
    ph = (f32)rd16(st + s_off[F_HEAD]) * (NC_TAU / 65536.0f);
    tile = (StandTile *)netplayTileValidate(rd16(st + s_off[F_TILE]), P.x, P.z, "SPAWN");
    if (tile == NULL)
        tile = stanFindTileBelowPos(&P, NULL, NULL);
    if (tile == NULL) {
        s_cliSpawnFail++;
        return -1;
    }
    prop = chrSpawnAtCoord(body, head, &P, tile, ph, NULL, 0);
    if (prop == NULL || prop->chr == NULL) {
        s_cliSpawnFail++;
        sysLogPrintf(LOG_WARNING, "NETSNAP: spawn of chrnum %d failed (try %u; pool/model)", chrnum, (unsigned)cm->spawnTries);
        return -1;
    }
    prop->chr->chrnum = (s16)chrnum;
    for (i = 0; i < g_NumChrSlots; i++) {
        if (&g_ChrSlots[i] == prop->chr) {
            s_cliSpawned++;
            sysLogPrintf(LOG_NOTE,
                "NETSNAP: spawned chrnum %d on the client (body %d head %d pos %.0f,%.0f,%.0f slot %d)",
                chrnum, (int)body, (int)head, (double)P.x, (double)P.y, (double)P.z, i);
            return i;
        }
    }
    return -1;
}

/* Apply one entity. `lo` is the discrete-state snapshot entity, `hi` the later
 * one (interpolation target; == lo when none), t in [0,1]. */
static void ncApplyOne(ChrRecord *c, const NetEnt *lo, const NetEnt *hi, f32 t)
{
    const u8 *st = lo->state;
    const u8 *sh = hi->state;
    struct ncCliMem *cm = &s_cm[c->chrnum];
    Model *m = c->model;
    u8 act = st[s_off[F_ACT]];
    u16 hid = rd16(st + s_off[F_FLAGS]);
    u8 cf = st[s_off[F_FLAGS] + 2];
    u16 animid = rd16(st + s_off[F_ANIM]);
    f32 ph;
    coord3d P;

    if (!cm->bodyWarned && ((s8)st[s_off[F_BODY]] != c->bodynum || (s8)st[s_off[F_BODY] + 1] != c->headnum)) {
        cm->bodyWarned = 1;   /* body/head: state only (the RNG is not synced; the model is not rebuilt) */
        s_cliBodyMismatch++;
    }

    /* ---- discrete state ---- */
    if (cf & CF_HIDDEN) c->chrflags |= CHRFLAG_HIDDEN; else c->chrflags &= ~CHRFLAG_HIDDEN;
    if (cf & CF_40000) c->chrflags |= CHRFLAG_00040000; else c->chrflags &= ~CHRFLAG_00040000;
    if (cf & CF_CULL) c->chrflags |= CHRFLAG_CULL_USING_HITBOX; else c->chrflags &= ~CHRFLAG_CULL_USING_HITBOX;

    if (hid & CHRHIDDEN_REMOVE) c->hidden |= CHRHIDDEN_REMOVE;
    if (hid & CHRHIDDEN_FREEZE) c->hidden |= CHRHIDDEN_FREEZE; else c->hidden &= ~CHRHIDDEN_FREEZE;
    {
        u8 drop = (hid & CHRHIDDEN_DROP_HELD_ITEMS) ? 1 : 0;
        if (drop && !cm->hiddenDrop)
            c->hidden |= CHRHIDDEN_DROP_HELD_ITEMS;
        cm->hiddenDrop = drop;
    }
    c->fadealpha = st[s_off[F_FLAGS] + 3];

    if (act < ACT_TYPE_MAX && (u8)c->actiontype != act) {
        /* the action union is per-action state the client never builds: zero it */
        memset((void *)&c->act_init, 0, (size_t)((u8 *)&c->sumground - (u8 *)&c->act_init));
        c->actiontype = (ACT_TYPE)act;
    }

    /* ---- animation ---- */
    if (animid != 0xFFFF && m->obj != NULL) {
        if (!ncAnimValid(animid)) {
            s_cliBadAnim++;
        } else {
            ModelAnimation *want = (ModelAnimation *)(ncAnimBase() + animid);
            s32 flip = (st[s_off[F_AFLAGS]] & 1) ? 1 : 0;
            f32 frame = (f32)rd16(st + s_off[F_FRAME]) / 8.0f;
            f32 speed = (f32)(s16)rd16(st + s_off[F_SPEED]) / 1024.0f;
            f32 loopf = (f32)rd16(st + s_off[F_SPEED] + 2) / 8.0f;
            u16 endf = rd16(st + s_off[F_END]);

            if (m->anim != want || m->gunhand != flip) {
                if (m->anim != NULL)
                    modelSetAnimation(m, want, flip, frame, speed, 4.0f);
                else
                    modelSetAnimation2(m, want, flip, frame, speed, 0.0f);
                s_cliAnimSet++;
            } else {
                f32 d = fabsf(m->animframe1 - frame);
                f32 len = (f32)want->unk04;
                if (d > len * 0.5f)
                    d = len - d;
                if (d > 6.0f) {
                    modelSetAnimFrame(m, frame);
                    s_cliFrameFix++;
                }
                m->speed = speed;
            }
            if (st[s_off[F_AFLAGS]] & 2) {
                if (!m->animlooping || fabsf(m->animloopframe - loopf) > 0.01f)
                    modelSetAnimLooping(m, loopf, 0.0f);
            } else {
                m->animlooping = 0;
            }
            m->endframe = (endf == 0xFFFF) ? -1.0f : (f32)endf / 8.0f;
        }
    }

    /* ---- position / heading (interpolated) ---- */
    P.x = rdf(st + s_off[F_POS]);
    P.y = rdf(st + s_off[F_POS] + 4);
    P.z = rdf(st + s_off[F_POS] + 8);
    ph = (f32)rd16(st + s_off[F_HEAD]) * (NC_TAU / 65536.0f);
    if (hi != lo) {
        f32 qx = rdf(sh + s_off[F_POS]), qy = rdf(sh + s_off[F_POS] + 4), qz = rdf(sh + s_off[F_POS] + 8);
        if (ncFinite(qx) && ncFinite(qy) && ncFinite(qz)) {
            P.x += (qx - P.x) * t;
            P.y += (qy - P.y) * t;
            P.z += (qz - P.z) * t;
            ph = ncLerpAngle(ph, (f32)rd16(sh + s_off[F_HEAD]) * (NC_TAU / 65536.0f), t);
        }
    }
    if (!ncFinite(P.x) || !ncFinite(P.y) || !ncFinite(P.z)) {
        s_cliBadVal++;
        return;
    }
    {
        f32 dx = c->prop->pos.x - P.x, dz = c->prop->pos.z - P.z, dy = c->prop->pos.y - P.y;
        f32 dh = fabsf(getsubroty(m) - ph);

        if (dx * dx + dz * dz > 36.0f || fabsf(dy) > 20.0f) {
            StandTile *tile = (StandTile *)netplayTileValidate(rd16((t >= 0.5f ? sh : st) + s_off[F_TILE]),
                                                               P.x, P.z, "SNAP");
            if (tile == NULL)
                tile = stanFindTileBelowPos(&P, NULL, NULL);
            if (tile != NULL) {
                /* the game's own guard teleport (chraction.c patrol step / chrai.c) */
                c->prop->pos = P;
                c->prop->stan = tile;
                c->chrflags |= CHRFLAG_INIT;
                setsuboffset(m, &P);
                setsubroty(m, ph);
                sub_GAME_7F01FC10(m, &c->prop->pos, &c->prop->pos, &c->ground);
                chrDetectRooms(c);
                s_cliCorr++;
            }
        } else if (dh > 0.2f && dh < NC_TAU - 0.2f) {
            setsubroty(m, ph);   /* heading off by > ~11 degrees (wrap-safe) */
        }
    }
}

static void ncClientFrame(void)
{
    const NetEntSnap *lo = NULL, *hi = NULL, *latest;
    u16 latestSeq, loSeq = 0, hiSeq = 0;
    f32 t = 0.0f;
    int i, k;

    if (!s_rxInit)
        return;
    latest = netEntRxLatest(&s_rx);
    s_cliFrames++;

    /* D1085: one summary when the D1079 startup-gate window closes. Drops
     * inside it are EXPECTED (the client's own setup guards have not loaded
     * yet, so neither the apply path nor the spawn gate can act), not a
     * desync: the stage setup is deterministic, so the client's load creates
     * the same chrnums and host state applies from the next frame. */
    if (s_cliFrames == (u32)NC_STARTUP_GATE + 1u && s_cliBlind > 0) {
        sysLogPrintf(LOG_NOTE,
            "NETSNAP-CLI: startup gate (first %d frames): %u host guard "
            "entit(y/ies) not applied while the client's setup load was "
            "incomplete (expected; self-heal -- the local setup load creates "
            "the same chrnums, host state applies from frame %d)",
            NC_STARTUP_GATE, (unsigned)s_cliBlind, NC_STARTUP_GATE + 1);
    }

    /* muzzle-flash clears run even without a new snapshot */
    for (i = 0; i < g_NumChrSlots; i++) {
        ChrRecord *c = &g_ChrSlots[i];
        int h;
        if (!ncGuardOk(c))
            continue;
        for (h = 0; h < 2; h++) {
            u8 *f = &s_cm[c->chrnum].flash[h];
            if (*f && --(*f) == 0)
                chrSetFiring(c, h, 0);
        }
    }

    if (latest == NULL)
        return;
    latestSeq = latest->seq;

    /* render offset (frames behind the newest snapshot): one frame passes per
     * call, each newly received snapshot pushes the newest forward. */
    if (s_havePrev) {
        s16 adv = (s16)(latestSeq - s_prevLatest);
        s_offF += (f32)adv - 1.0f;
        if (s_offF < 1.0f) s_offF = 1.0f;
        if (s_offF > 12.0f) s_offF = (f32)NC_DELAY;
    }
    s_prevLatest = latestSeq;
    s_havePrev = 1;

    /* bracket the render point (latestSeq - s_offF): lo = newest snapshot at
     * or before it, hi = the next received one. */
    {
        s32 dBase = (s32)ceilf(s_offF);
        s32 dLo = 0, dHi = 0;

        for (k = 0; k < NETENT_RING - 1; k++) {
            u16 q = (u16)(latestSeq - (u16)(dBase + k));
            const NetEntSnap *s = ncSnapAt(q);
            if (s) { lo = s; loSeq = q; dLo = dBase + k; break; }
        }
        if (lo == NULL) {
            lo = latest; loSeq = latestSeq; dLo = 0;
        }
        for (k = 1; k < NETENT_RING; k++) {
            u16 q = (u16)(loSeq + (u16)k);
            const NetEntSnap *s;
            if ((s16)(q - latestSeq) > 0)
                break;
            s = ncSnapAt(q);
            if (s) { hi = s; hiSeq = q; dHi = (s32)(s16)(latestSeq - q); break; }
        }
        if (hi == NULL) {
            hi = lo;
            t = 0.0f;
        } else if (dLo > dHi) {
            t = ((f32)dLo - s_offF) / (f32)(dLo - dHi);
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
        }
        (void)hiSeq;
    }

    /* chrnum -> slot */
    for (i = 0; i < NC_MAX_CHRNUM; i++)
        s_cslot[i] = -1;
    for (i = 0; i < g_NumChrSlots; i++) {
        const ChrRecord *c = &g_ChrSlots[i];
        if (ncGuardOk(c) && s_cslot[c->chrnum] < 0)
            s_cslot[c->chrnum] = (s16)i;
        if (ncGuardOk(c))
            s_haveGuards = 1;
    }

    for (i = 0; i < (int)lo->n; i++) {
        const NetEnt *e = &lo->ents[i];
        if (e->id >= NETOBJ_ID_BASE) {
            /* R3 (D1084): logical destroyed state, not interpolated --
             * apply from lo only (a transition is edge-triggered). */
            netObjClientApply(e);
            continue;
        }
        const NetEnt *eh = (hi != lo) ? ncFind(hi, e->id) : NULL;
        int chrnum = (int)e->id - (int)NC_ID_BASE;
        ChrRecord *c;
        struct ncCliMem *cm;
        u8 evseq, ev;

        if (chrnum < 0 || chrnum >= NC_MAX_CHRNUM)
            continue;
        /* R2b (D1079): spawn a chrnum this side has no local copy of (its setup
         * guards exist, the 30-frame gate covers the client's setup-load lag).
         * D1083: the stage AI REUSES chrnums when it respawns guards (byeye5:
         * chrnum 8/9 corpses freed at ~seq 1590/1620, new guards respawned with
         * the same chrnums at ~1650). The old gate (s_everHad: never spawn a
         * chrnum this side held) silently dropped those respawns -- the client
         * kept 3 guards while the host ran 5, a permanent desync. "No local
         * copy right now" is the correct gate: setup guards load together at
         * stage start, and a chrnum whose local copy was freed because the host
         * removed it is exactly what must be re-spawned when the host brings it
         * back. */
        if (s_cslot[chrnum] < 0 && s_haveGuards && s_cliFrames > NC_STARTUP_GATE)
            s_cslot[chrnum] = (s16)ncSpawnUnknown(chrnum, e);
        if (s_cslot[chrnum] < 0) {
            if (!s_cm[chrnum].unkWarned) {
                s_cm[chrnum].unkWarned = 1;
                /* D1085: inside the startup-gate window this is the expected
                 * blind spot (the summary above counts it); past the gate a
                 * drop is a real signal (spawn failed / no local copy) and
                 * keeps the per-chrnum line + the unknownchr gate. */
                if (s_cliFrames <= (u32)NC_STARTUP_GATE) {
                    s_cliBlind++;
                    continue;
                }
                s_cliUnknown++;
                sysLogPrintf(LOG_NOTE, "NETSNAP: dropping entity chrnum %d: no such guard on this side (logged once)", chrnum);
            }
            continue;
        }
        c = &g_ChrSlots[s_cslot[chrnum]];
        cm = &s_cm[chrnum];
        ncApplyOne(c, e, eh ? eh : e, eh ? t : 0.0f);

        evseq = e->state[s_off[F_EVSEQ]];
        ev = e->state[s_off[F_EV]];
        if (!cm->evInit) {
            cm->evInit = 1;
            cm->evseq = evseq;
        } else if ((s8)(evseq - cm->evseq) > 0) {
            cm->evseq = evseq;
            if (c->model != NULL)
                ncApplyEvents(c, ev);
        }
    }

    /* removals: present in the previous applied snapshot, absent now */
    {
        u8 now[NC_MAX_CHRNUM / 8];
        memset(now, 0, sizeof(now));
        for (i = 0; i < (int)lo->n; i++) {
            int chrnum = (int)lo->ents[i].id - (int)NC_ID_BASE;
            if (chrnum >= 0 && chrnum < NC_MAX_CHRNUM)
                now[chrnum >> 3] |= (u8)(1u << (chrnum & 7));
        }
        if (s_havePresent) {
            for (i = 0; i < NC_MAX_CHRNUM; i++) {
                if ((s_present[i >> 3] & (1u << (i & 7))) && !(now[i >> 3] & (1u << (i & 7))) && s_cslot[i] >= 0) {
                    g_ChrSlots[s_cslot[i]].hidden |= CHRHIDDEN_REMOVE;
                    s_cliRemoved++;
                    s_cm[i].evInit = 0;
                    /* D1083: the host may bring this chrnum back (respawn with the
                     * same chrnum); clear the failed-spawn memory so a later
                     * sighting gets a fresh retry budget. */
                    s_cm[i].spawnTries = 0;
                    s_cm[i].spawnWait = 0;
                }
            }
        }
        memcpy(s_present, now, sizeof(s_present));
        s_havePresent = 1;
    }

    if (s_cliFrames - s_cliLogFrame >= 300) {
        u32 fr = s_cliFrames - s_cliLogFrame;
        sysLogPrintf(LOG_NOTE,
            "NETSNAP-CLI: frames=%u snaps=%u malformed=%u rx=%u B (%.0f B/s @60) latest=%u off=%.1f corr=%u animset=%u framefix=%u "
            "ev(hit=%u death=%u fire=%u) removed=%u unknownchr=%u blind=%u badanim=%u badval=%u body/head-mismatch=%u spawned=%u spawnfail=%u",
            fr, s_cliSnaps, s_cliMalformed, s_cliBytes, (double)s_cliBytes * 60.0 / (double)fr,
            (unsigned)latestSeq, (double)s_offF, s_cliCorr, s_cliAnimSet, s_cliFrameFix, s_cliEvHit,
            s_cliEvDeath, s_cliEvFire, s_cliRemoved, s_cliUnknown, s_cliBlind, s_cliBadAnim, s_cliBadVal,
            s_cliBodyMismatch, s_cliSpawned, s_cliSpawnFail);
        s_cliBytes = 0;
        s_cliLogFrame = s_cliFrames;
    }
}

void netChrFrame(int isHost)
{
    if (isHost)
        ncHostFrame();
    else
        ncClientFrame();
}

#endif /* GE_ONLINE */
