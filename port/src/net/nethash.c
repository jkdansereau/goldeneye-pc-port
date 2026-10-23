/*
 * D1073: the state-hash desync tool (see net/nethash.h). Log only; GE_ONLINE
 * only (SRC_NET). Written from the #141 idea only (no #141 code).
 *
 * Sections: players, doors, chrs.discrete, chrs.pos (quantized list, max-error
 * stat computed by tools_pc/netplay_hashdiff.py), chrs.list (per-guard
 * chrnum:live:actiontype:animid:hidden breakdown, so a diff names WHICH guard
 * diverged), objs, objectives.
 */

#include <PR/ultratypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"
#include "system.h"
#include "net/nethash.h"
#include "net/netplay.h"

#include "bondtypes.h"
#include "bondconstants.h"
#include "bondview.h"        /* struct player */
#include "player.h"          /* g_playerPointers, getPlayerCount */
#include "chr.h"             /* g_ChrSlots, get_numguards */
#include "chrai.h"           /* g_CurrentSetup */
#include "loadobjectmodel.h" /* sizepropdef */
#include "objective_status.h"
#include "initanitable.h"    /* ptr_animation_table (guard animation table) */

extern s32 g_StageNum;

/* ---- FNV-1a 32 over canonical little-endian fields ------------------ */

#define FNV_BASIS 2166136261u
#define FNV_PRIME 16777619u

static u32 hb(u32 h, u8 b) { return (h ^ b) * FNV_PRIME; }
static u32 h8(u32 h, u32 v)  { return hb(h, (u8)v); }
static u32 h16(u32 h, u32 v) { h = hb(h, (u8)v); return hb(h, (u8)(v >> 8)); }
static u32 h32(u32 h, u32 v)
{
    h = hb(h, (u8)v);
    h = hb(h, (u8)(v >> 8));
    h = hb(h, (u8)(v >> 16));
    return hb(h, (u8)(v >> 24));
}

/* ---- sections ------------------------------------------------------- */

/* Host seat order: the host's own seat is index 0; the client's local seat
 * order is swapped (seat 0 = itself), so it reads i ^ 1. */
static u32 hashPlayers(int isHost)
{
    u32 h = FNV_BASIS;
    int i, n = getPlayerCount();

    h = h8(h, (u32)n);
    for (i = 0; i < n; i++) {
        int seat = (!isHost && i < 2) ? (i ^ 1) : i;
        const struct player *p = g_playerPointers[seat];
        h = h8(h, (p && p->bonddead != 0) ? 1 : 0);
    }
    return h;
}

static int isObjType(u8 t)
{
    switch (t) {
    case PROPDEF_PROP: case PROPDEF_KEY: case PROPDEF_ALARM: case PROPDEF_CCTV:
    case PROPDEF_MAGAZINE: case PROPDEF_COLLECTABLE: case PROPDEF_MONITOR:
    case PROPDEF_MULTI_MONITOR: case PROPDEF_RACK: case PROPDEF_AUTOGUN:
    case PROPDEF_AMMO: case PROPDEF_ARMOUR: case PROPDEF_GLASS:
    case PROPDEF_TINTED_GLASS: case PROPDEF_SAFE:
        return 1;
    default:
        return 0;
    }
}

/* Walk the setup propdefs in file order; doors and objects hashed apart. */
static void hashSetup(u32 *doors, u32 *objs, u32 *doorsOpen)
{
    PropDefHeaderRecord *phead = g_CurrentSetup.propDefs;
    u32 hd = FNV_BASIS, ho = FNV_BASIS;
    u32 idx = 0, nopen = 0;

    if (phead != NULL) {
        while (phead->type != PROPDEF_END) {
            if (phead->type == PROPDEF_DOOR) {
                const DoorRecord *d = (const DoorRecord *)phead;
                hd = h32(hd, idx);
                hd = h8(hd, (u32)(s32)d->openstate);
                hd = h8(hd, phead->state);
                if (d->openstate != DOORSTATE_STATIONARY || d->openPosition > 0.0f)
                    nopen++;
            } else if (isObjType(phead->type)) {
                ho = h32(ho, idx);
                ho = h8(ho, phead->type);
                ho = h8(ho, phead->state);
            }
            phead = (PropDefHeaderRecord *)(((u32 *)phead) + sizepropdef(phead));
            idx++;
        }
    }
    *doors = hd;
    *objs = ho;
    *doorsOpen = nopen;   /* D1076: doors not fully closed (the doors section is vacuous at 0) */
}

/* chrs.discrete (hash) + chrs.pos (list written to posout) + chrs.list
 * (per-guard chrnum:live:actiontype:animid:hidden breakdown written to listout). */
static u32 hashChrs(char *posout, size_t poscap, char *listout, size_t listcap)
{
    u32 h = FNV_BASIS;
    s32 i, max = get_numguards();
    size_t off = 0, loff = 0;
    const char *abase = (ptr_animation_table != NULL)
        ? (const char *)&ptr_animation_table->data : NULL;

    h = h32(h, (u32)max);
    for (i = 0; i < max; i++) {
        const ChrRecord *c = &g_ChrSlots[i];
        /* R2 (D1078): player bodies (PROP_TYPE_VIEWER chrs) are not guards; their slots are
         * seat-swapped on the client, so they are hashed as not live. */
        int live = (c->model != NULL) && !(c->prop != NULL && c->prop->type == PROP_TYPE_VIEWER);
        int animid = -1;

        h = h16(h, (c->model != NULL && !live) ? 0xFFFFu : (u32)(u16)c->chrnum);
        h = h8(h, live ? 1 : 0);
        if (live) {
            h = h8(h, (u32)c->actiontype);
            h = h8(h, (c->chrflags & CHRFLAG_HIDDEN) ? 1 : 0);
            /* Current animation: stable id = byte offset of model->anim within
             * the guard animation table (the ANIM_DATA_* / PTR_ANIM_* offset --
             * the same base the game re-bases pointers to in initanitable.c).
             * The anim frame is excluded: the client lags ~1 RTT, so even
             * its integer part differs on most samples. */
            if (c->model->anim != NULL && abase != NULL)
                animid = (s32)((const char *)c->model->anim - abase);
            h = h16(h, (u32)(u16)animid);
        }
        if (off + 48 < poscap) {
            if (live && c->prop != NULL)
                off += (size_t)snprintf(posout + off, poscap - off, "%s%d,%d,%d",
                    i ? "/" : "", (int)c->prop->pos.x, (int)c->prop->pos.y,
                    (int)c->prop->pos.z);
            else
                off += (size_t)snprintf(posout + off, poscap - off, "%s-", i ? "/" : "");
        }
        if (loff + 48 < listcap) {
            if (live)
                loff += (size_t)snprintf(listout + loff, listcap - loff,
                    "%s%d:%d:%d:%d:%d", i ? "/" : "", (int)c->chrnum, live,
                    (int)c->actiontype, (int)animid,
                    (c->chrflags & CHRFLAG_HIDDEN) ? 1 : 0);
            else
                loff += (size_t)snprintf(listout + loff, listcap - loff, "%s-",
                    i ? "/" : "");
        }
    }
    if (off == 0 && poscap)
        snprintf(posout, poscap, "-");
    if (loff == 0 && listcap)
        snprintf(listout, listcap, "-");
    return h;
}

static u32 hashObjectives(void)
{
    u32 h = FNV_BASIS;
    s32 i, n = objective_count;

    if (n < 0 || n > OBJECTIVES_MAX)
        n = 0;
    h = h8(h, (u32)n);
    for (i = 0; i < n; i++)
        h = h8(h, (u32)get_status_of_objective(i));
    return h;
}

/* ---- driver --------------------------------------------------------- */

void netHashFrame(unsigned seq, int isHost, int inStage)
{
    static int s_every = -1;
    static s32 s_stage = -2;
    static unsigned s_frames = 0;
    static unsigned s_lastBucket = 0;
    static char s_pos[4096];
    static char s_list[4096];
    u32 hp, hd, ho, hc, hobj, hopen;

    if (s_every < 0) {
        const char *e = getenv("GE_NETHASH");
        s_every = (e && *e) ? atoi(e) : 0;
        if (s_every < 0)
            s_every = 0;
    }
    if (s_every == 0 || !inStage || g_StageNum == LEVELID_TITLE) {
        s_stage = -2;
        return;
    }
    if (g_StageNum != s_stage) {
        s_stage = g_StageNum;
        s_frames = 0;
    }
    /* Sample once per bucket of n STATE seqs and stamp the bucket's base seq:
     * the host (its published seq) and the client (the last seq it applied)
     * reach the same bucket a few frames apart, so the two logs join exactly. */
    {
        unsigned bucket = seq / (unsigned)s_every;
        if (s_frames++ != 0 && bucket == s_lastBucket)
            return;
        s_lastBucket = bucket;
        seq = bucket * (unsigned)s_every;
    }
    if (g_CurrentSetup.propDefs == NULL || g_ChrSlots == NULL)
        return;

    hp = hashPlayers(isHost);
    hashSetup(&hd, &ho, &hopen);
    hc = hashChrs(s_pos, sizeof(s_pos), s_list, sizeof(s_list));
    hobj = hashObjectives();
    sysLogPrintf(LOG_NOTE,
        "NETHASH seq=%u stage=%d players=%08x doors=%08x chrs.discrete=%08x "
        "chrs.pos=%s chrs.list=%s objs=%08x objectives=%08x doors.open=%u",
        seq, (int)g_StageNum, (unsigned)hp, (unsigned)hd, (unsigned)hc, s_pos,
        s_list, (unsigned)ho, (unsigned)hobj, (unsigned)hopen);
}
