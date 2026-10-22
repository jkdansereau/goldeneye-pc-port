/*
 * D1080 (R3): co-op OBJECT replication (host -> client). See net/netobj.h for
 * the wire. GE_ONLINE only (SRC_NET). Port code only -- no game-logic change.
 *
 * The stable-id SETUP-object half of the R3 object lane. The host serializes
 * the logical destroyed state (flag + level + quantised accumulated damage)
 * of every stable-id setup object; the client mirrors it and runs the
 * cosmetic objDeform once on the transition into destroyed. Mirrors the
 * netchr.c (R2 guard) pattern: a NetEntSchema id-range (netObjSchemaAdd) over
 * a free u16 range, a host fill that walks the live setup objects, and a
 * client apply. */

#ifdef GE_ONLINE

#include <PR/ultratypes.h>
#include <stddef.h>
#include <stdlib.h>

#include "platform.h"
#include "system.h"
#include "net/netent.h"
#include "net/netobj.h"
#include "net/coopmode.h"
#include "net/netplay.h"

#include "bondtypes.h"
#include "bondconstants.h"
#include "chrai.h"            /* g_CurrentSetup */
#include "loadobjectmodel.h"  /* sizepropdef */
#include "propobj.h"          /* objGetDestroyedLevel */

/* propobj.c: not declared in propobj.h (the cosmetic deform, R2/D1076 model) */
extern void objDeform(ObjectRecord *obj, E_EXPLOSIONTYPE explosiontype);

extern s32 g_StageNum;

/* ------------------------------------------------------------------ */
/* schema + field layout                                               */
/* ------------------------------------------------------------------ */

/* f0 flags(1) | f1 level(1) | f2 maxd(2) = 4 bytes (<= NETENT_MAX_STATE) */
enum { OF_FLAGS = 0, OF_LEVEL, OF_MAXD, OBJ_NFIELDS };
static const u8 s_sizes[OBJ_NFIELDS] = { 1, 1, 2 };

/* the wire-flag bits (field f0) */
#define OBJF_DESTROYED   0x01u   /* obj->state & PROPSTATE_DESTROYED */
#define OBJF_REMOVE      0x02u   /* obj->runtime_bitflags & RUNTIMEBITFLAG_REMOVE */

/* The netent core is one combined snapshot: a NetEntSchema holds up to
 * NETENT_MAX_TYPES id-ranges, and the tx/rx each take ONE such schema. The
 * wiring lane assembles the combined schema (guards 0x1000 + objects 0x2000
 * + doors, ...) and registers each range with netEntSchemaAdd -- this is the
 * object range, the R3 counterpart of netchr.c's guard range. Works for a
 * standalone object schema too (call it on a fresh NetEntSchema). */
int netObjSchemaAdd(NetEntSchema *s)
{
    return netEntSchemaAdd(s, NETOBJ_ID_BASE, NETOBJ_ID_BASE + NETOBJ_MAX - 1,
                           s_sizes, OBJ_NFIELDS);
}

/* ------------------------------------------------------------------ */
/* which setup types are replicated                                    */
/* ------------------------------------------------------------------ */

/* Exactly the ObjectRecord-family setup types the game loads as live objects
 * (the "return obj" group of setupCommandGetObject, loadobjectmodel.c), MINUS
 * the doors (this lane excludes them; R1 owns doors). These are the only setup
 * objects with (a) a stable cross-machine id -- the deterministic propDefs
 * walk order, shared by host+client at load -- and (b) the ObjectRecord fields
 * this lane reads (state/type at 0x02/0x03, runtime_bitflags at 0x64,
 * maxdamage/damage at 0x70/0x74). Guard, door, objective, camera, link,
 * switch, tag, rename and safe-item setup records are NOT ObjectRecord-family
 * and are excluded (they inherit PropDefHeaderRecord directly or another type). */
static int objIsReplicatedType(u8 type)
{
    switch (type) {
    case PROPDEF_PROP:
    case PROPDEF_KEY:
    case PROPDEF_ALARM:
    case PROPDEF_CCTV:
    case PROPDEF_MAGAZINE:
    case PROPDEF_COLLECTABLE:
    case PROPDEF_MONITOR:
    case PROPDEF_MULTI_MONITOR:
    case PROPDEF_RACK:
    case PROPDEF_AUTOGUN:
    case PROPDEF_HAT:
    case PROPDEF_AMMO:
    case PROPDEF_ARMOUR:
    case PROPDEF_GAS_RELEASING:
    case PROPDEF_VEHICHLE:
    case PROPDEF_AIRCRAFT:
    case PROPDEF_UNK41:
    case PROPDEF_GLASS:
    case PROPDEF_SAFE:
    case PROPDEF_TANK:
    case PROPDEF_TINTED_GLASS:
        return 1;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* the stable-id ordinal table (host + client build the identical map) */
/* ------------------------------------------------------------------ */

static ObjectRecord **s_objs = NULL;
static u32   s_n = 0;
static void *s_setupKey = NULL;      /* g_CurrentSetup.propDefs the table was built from */

static void objFree(void)
{
    free(s_objs);
    s_objs = NULL;
    s_n = 0;
    s_setupKey = NULL;
}

static void objEnsure(void)
{
    PropDefHeaderRecord *phead;
    u32 n = 0, i;

    if (g_CurrentSetup.propDefs == NULL) {
        if (s_setupKey != NULL)
            objFree();
        return;
    }
    if (s_setupKey == (void *)g_CurrentSetup.propDefs)
        return;
    objFree();
    /* first pass: count the replicated setup objects (same sizepropdef stride
     * walk as netCoopDoor / cdEnsure) */
    for (phead = g_CurrentSetup.propDefs; phead->type != PROPDEF_END;
         phead = (PropDefHeaderRecord *)(((u32 *)phead) + sizepropdef(phead)))
        if (objIsReplicatedType(phead->type))
            n++;
    if (n > NETOBJ_MAX) {
        sysLogPrintf(LOG_WARNING, "NETOBJ: %u objects exceeds the id range; capped", (unsigned)n);
        n = NETOBJ_MAX;
    }
    s_setupKey = (void *)g_CurrentSetup.propDefs;
    s_n = n;
    if (n == 0)
        return;
    s_objs = (ObjectRecord **)calloc(n, sizeof(*s_objs));
    if (!s_objs) {
        sysLogPrintf(LOG_WARNING, "NETOBJ: table allocation failed (%u objects)", (unsigned)n);
        objFree();
        return;
    }
    i = 0;
    for (phead = g_CurrentSetup.propDefs; phead->type != PROPDEF_END && i < n;
         phead = (PropDefHeaderRecord *)(((u32 *)phead) + sizepropdef(phead)))
        if (objIsReplicatedType(phead->type)) {
            /* the setup record IS the live record (D88.4 in-place propDefs
             * walk; the door lane reads runtime fields through the same
             * pointer, coopdoor.c) */
            s_objs[i] = (ObjectRecord *)phead;
            i++;
        }
    sysLogPrintf(LOG_NOTE, "NETOBJ: stage %d object table: %u objects", (int)g_StageNum, (unsigned)s_n);
}

void netObjStageEnd(void)
{
    if (s_setupKey != NULL)
        sysLogPrintf(LOG_NOTE, "NETOBJ: stage end: freed the object table (%u objects)", (unsigned)s_n);
    objFree();
}

/* ------------------------------------------------------------------ */
/* host: fill netent states from the live setup objects                */
/* ------------------------------------------------------------------ */

static u16 quantiseMaxdamage(f32 md)
{
    /* accumulated damage is non-negative and small (0..~1000 pre-destruction;
     * a per-shot counter post-destruction) -- a u16 loses nothing in range. */
    if (!(md == md) || md < 0.0f)
        return 0;
    if (md > 65535.0f)
        return 65535;
    return (u16)(md + 0.5f);
}

static void objWriteState(u8 *st, ObjectRecord *o)
{
    u8  flags = 0;
    s32 level = objGetDestroyedLevel(o);
    u16 maxd = quantiseMaxdamage(o->maxdamage);

    if (o->state & PROPSTATE_DESTROYED)
        flags |= OBJF_DESTROYED;
    if (o->runtime_bitflags & RUNTIMEBITFLAG_REMOVE)
        flags |= OBJF_REMOVE;
    if (level < 0)
        level = 0;
    st[OF_FLAGS] = flags;
    st[OF_LEVEL] = (u8)level;      /* (maxdamage>>2)+1 when destroyed; u8 wraps >255 (won't happen) */
    st[OF_MAXD]     = (u8)(maxd >> 8);
    st[OF_MAXD + 1] = (u8)maxd;
}

int netObjHostFill(NetEnt *ents, u16 budget)
{
    u32 i, n = 0;

    if (!netCoopActive() || !netplayIsHost())
        return 0;
    objEnsure();
    for (i = 0; i < s_n && n < budget; i++) {
        ObjectRecord *o = s_objs[i];
        if (o == NULL)
            continue;
        ents[n].id = (u16)(NETOBJ_ID_BASE + (u32)i);
        objWriteState(ents[n].state, o);
        n++;
    }
    return (int)n;
}

/* ------------------------------------------------------------------ */
/* client: apply a received object state                               */
/* ------------------------------------------------------------------ */

void netObjClientApply(const NetEnt *e)
{
    const u8 *st;
    u32 ord;
    ObjectRecord *o;
    u8 flags, level;
    u16 maxd;
    int wasDestroyed;

    if (!netCoopActive() || netplayIsHost())
        return;
    if (e == NULL || e->id < NETOBJ_ID_BASE || e->id > NETOBJ_ID_BASE + NETOBJ_MAX - 1)
        return;
    ord = (u32)(e->id - NETOBJ_ID_BASE);
    objEnsure();
    if (ord >= s_n)
        return;
    o = s_objs[ord];
    if (o == NULL)
        return;
    st = e->state;
    flags = st[OF_FLAGS];
    level = st[OF_LEVEL];
    maxd  = (u16)(((u16)st[OF_MAXD] << 8) | st[OF_MAXD + 1]);

    wasDestroyed = (o->state & PROPSTATE_DESTROYED) ? 1 : 0;

    /* mirror the logical destroyed state in BOTH directions (set on destroy,
     * clear on respawn). Only the PROPSTATE_DESTROYED bit is touched. */
    if (flags & OBJF_DESTROYED)
        o->state |= PROPSTATE_DESTROYED;
    else
        o->state = (u8)(o->state & ~PROPSTATE_DESTROYED);

    /* mirror the remove bit (delisted on the host via objFree) */
    if (flags & OBJF_REMOVE)
        o->runtime_bitflags |= RUNTIMEBITFLAG_REMOVE;
    else
        o->runtime_bitflags &= ~RUNTIMEBITFLAG_REMOVE;

    /* mirror the accumulated damage (drives the client's level/model) */
    o->maxdamage = (f32)maxd;

    /* cosmetic deform: ONCE, on the transition into destroyed. Non-matching
     * (RNG-seeded on both sides) but broken-looking -- the R2/D1076 model.
     * objDeform reads obj->model; skip it if the object's model is absent. */
    if ((flags & OBJF_DESTROYED) && !wasDestroyed) {
        u32 lv = (level > 0) ? (u32)level : 1u;
        if (o->model != NULL)
            objDeform(o, (E_EXPLOSIONTYPE)lv);
    }
}

#endif /* GE_ONLINE */
