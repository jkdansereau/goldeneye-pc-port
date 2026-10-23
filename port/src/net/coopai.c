/*
 * D1061: the co-op AI target sidecar (GE_ONLINE only). See
 * port/include/net/coopai.h for the full design record.
 *
 * Port-allocated: module statics keyed on the guard's ChrRecord
 * pointer; no game struct field is touched. Links only in the GE_ONLINE
 * build (SRC_NET, CMakeLists).
 */

#include <PR/ultratypes.h>
#include <stdio.h>

#include "platform.h"
#include "port_math.h"
#include "system.h"
#include "net/coopai.h"

#include "net/coopmode.h"
#include "bondview.h"   /* struct player, g_CameraMode, CAMERAMODE_POSEND */
#include "player.h"     /* g_playerPointers, getPlayerCount */

#define COOP_AI_MAX_GUARDS 64
#define COOP_AI_MAX_PLAYERS 4

/* D1081 targeting (frames are the netplay frame counter, ~60/s). */
#define COOP_AI_SEEN_TIMEOUT 120   /* current target unseen this long -> may switch (~2 s) */
#define COOP_AI_ATTACK_WINDOW 60   /* a shot / nearby shot counts as "just attacked" (~1 s) */
#define COOP_AI_DWELL 30           /* min frames between attack-driven switches */
#define COOP_AI_CLOSER_SQ 0.49f    /* "clearly closer": distance < 0.7x -> squared 0.49x */

struct coopAiEntry
{
    const void *chr;   /* the guard's ChrRecord pointer (stage-lifetime) */
    s32 target;        /* owned player index, or -1 (none) */
    u8 owned;
    u32 evalFrame;     /* last frame the target was re-evaluated */
    u32 since;         /* frame the current target was chosen */
    u32 seen[COOP_AI_MAX_PLAYERS];    /* frame+1 of the last "seen" (0 = never) */
    u32 shot[COOP_AI_MAX_PLAYERS];    /* ... last "shot by" */
    u32 heard[COOP_AI_MAX_PLAYERS];   /* ... last "heard fire near" */
};

static struct coopAiEntry s_table[COOP_AI_MAX_GUARDS];
static int s_count;
static u32 s_frame = 1;

void coopAiFrameTick(void)
{
    s_frame++;
}

void coopAiStageReset(void)
{
    s_count = 0;
}

static struct coopAiEntry *coopAiFind(const void *chr)
{
    int i;
    for (i = 0; i < s_count; i++)
        if (s_table[i].chr == chr)
            return &s_table[i];
    return NULL;
}

/* The full death/fade lifecycle is done: the corpse is gone (fade
 * timer expired negative). A dead-but-still-fading player is NOT done
 * yet -- a guard keeps watching the death until then. */
static int coopAiDeathDone(const struct player *p)
{
    return p != NULL &&
           p->bonddead != 0 &&
           p->redbloodfinished != 0 &&
           p->deathanimfinished != 0 &&
           p->colourfadetimemax60 < 0;
}

/* Living for the default rule: has a prop and is not (mid-)dead.
 * (A dying player is still a valid OWNED target via the lifecycle
 * rule; it simply is not a fresh default pick.) */
static int coopAiLiving(const struct player *p)
{
    return p != NULL && p->prop != NULL && p->bonddead == 0;
}

/* Nearest living player by squared distance (the min is the same
 * without the sqrt). Returns the player index or -1. */
static int coopAiNearestLiving(const coord3d *from)
{
    s32 i;
    s32 n;
    s32 best = -1;
    f32 bestDist = 0.0f;

    n = getPlayerCount();
    for (i = 0; i < n; i++)
    {
        const struct player *p = g_playerPointers[i];
        f32 dx, dy, dz, d2;
        if (!coopAiLiving(p))
            continue;
        dx = p->prop->pos.x - from->x;
        dy = p->prop->pos.y - from->y;
        dz = p->prop->pos.z - from->z;
        d2 = dx * dx + dy * dy + dz * dz;
        if (best < 0 || d2 < bestDist)
        {
            best = i;
            bestDist = d2;
        }
    }
    return best;
}

static int coopAiValid(s32 p, s32 n)
{
    const struct player *pl;
    if (p < 0 || p >= n || p >= COOP_AI_MAX_PLAYERS)
        return 0;
    pl = g_playerPointers[p];
    return pl != NULL && pl->prop != NULL && !coopAiDeathDone(pl);
}

static f32 coopAiDist2(const struct ChrRecord *c, s32 p)
{
    const coord3d *a = &c->prop->pos;
    const coord3d *b = &g_playerPointers[p]->prop->pos;
    f32 dx = b->x - a->x, dy = b->y - a->y, dz = b->z - a->z;
    return dx * dx + dy * dy + dz * dz;
}

static int coopAiVisible(const struct coopAiEntry *e, s32 p)
{
    return e->seen[p] != 0 && (s_frame + 1 - e->seen[p]) <= COOP_AI_SEEN_TIMEOUT;
}

/* nearest valid player that is visible (vis != 0) or any living one; `skip` excluded */
static int coopAiPick(const struct coopAiEntry *e, const struct ChrRecord *c, s32 n, int vis, int skip)
{
    int p, best = -1;
    f32 bd = 0.0f;
    for (p = 0; p < n; p++)
    {
        f32 d;
        if (p == skip || !coopAiValid(p, n) || !coopAiLiving(g_playerPointers[p]))
            continue;
        if (vis && !coopAiVisible(e, p))
            continue;
        d = coopAiDist2(c, p);
        if (best < 0 || d < bd)
        {
            best = p;
            bd = d;
        }
    }
    return best;
}

static void coopAiSet(struct coopAiEntry *e, const struct ChrRecord *c, int np, const char *reason)
{
    if (np == e->target)
        return;
    if (netCoopTgtProbeOn())
        sysLogPrintf(LOG_NOTE, "COOPTGT f=%u chr=%d old=%d new=%d reason=%s",
                     (unsigned)s_frame, (int)c->chrnum, (int)e->target, np, reason);
    e->target = np;
    e->since = s_frame;
}

/* D1081: re-evaluate the guard's committed target once per frame.
 *  - someone shot it (or fired nearby, within hearing) in the last ~1 s:
 *    switch to that player (shot beats heard; >= DWELL frames since the
 *    last switch);
 *  - the target is gone (death/fade done): nearest visible, else nearest living;
 *  - the target has been out of sight > ~2 s: nearest visible other player;
 *  - otherwise keep it, unless another VISIBLE player is clearly closer. */
static void coopAiEval(struct coopAiEntry *e, const struct ChrRecord *c, s32 n)
{
    int p, atk = -1;
    const char *why = "";
    int curValid = coopAiValid(e->target, n);

    for (p = 0; p < n && p < COOP_AI_MAX_PLAYERS; p++)
    {
        if (!coopAiValid(p, n))
            continue;
        if (e->shot[p] && (s_frame + 1 - e->shot[p]) <= COOP_AI_ATTACK_WINDOW &&
            (atk < 0 || e->shot[p] > e->shot[atk]))
        {
            atk = p;
            why = "shot";
        }
    }
    if (atk < 0)
    {
        for (p = 0; p < n && p < COOP_AI_MAX_PLAYERS; p++)
        {
            if (!coopAiValid(p, n))
                continue;
            if (e->heard[p] && (s_frame + 1 - e->heard[p]) <= COOP_AI_ATTACK_WINDOW &&
                (atk < 0 || e->heard[p] > e->heard[atk]))
            {
                atk = p;
                why = "heard";
            }
        }
    }

    if (!curValid)
    {
        int np = (atk >= 0) ? atk : coopAiPick(e, c, n, 1, -1);
        if (np < 0)
            np = coopAiPick(e, c, n, 0, -1);
        if (np >= 0)
            coopAiSet(e, c, np, atk >= 0 ? why : (e->target < 0 ? "init" : "gone"));
        return;
    }

    if (atk >= 0 && atk != e->target && (s_frame - e->since) >= COOP_AI_DWELL)
    {
        coopAiSet(e, c, atk, why);
        return;
    }

    if (!coopAiVisible(e, e->target))
    {
        int np = coopAiPick(e, c, n, 1, e->target);
        if (np >= 0)
            coopAiSet(e, c, np, "unseen");
        return;
    }

    {
        int np = coopAiPick(e, c, n, 1, e->target);
        if (np >= 0 && coopAiDist2(c, np) < COOP_AI_CLOSER_SQ * coopAiDist2(c, e->target))
            coopAiSet(e, c, np, "closer");
    }
}

PropRecord *coopAiGetTargetProp(const void *chr)
{
    const struct ChrRecord *c = (const struct ChrRecord *)chr;
    s32 n;
    s32 i;

    /* Single player (or no guard): the faithful target is the only
     * player. */
    n = getPlayerCount();
    if (n <= 1 || g_playerPointers[0] == NULL)
        return (g_playerPointers[0] != NULL) ? g_playerPointers[0]->prop : NULL;

    /* End cutscene: all Bond-relative AI pins to P1 (the canonical
     * Bond). */
    if (g_CameraMode == CAMERAMODE_POSEND)
        return g_playerPointers[0]->prop;

    if (c == NULL || c->prop == NULL)
        return g_playerPointers[0]->prop;

    /* Background stage AI (chrnum 0xfe): no ownership -- always the
     * nearest living player. */
    if (c->chrnum == 0xfe)
    {
        i = coopAiNearestLiving(&c->prop->pos);
        if (i >= 0)
            return g_playerPointers[i]->prop;
    }

    /* Owned target (D1081 hysteresis, re-evaluated once per frame). */
    {
        struct coopAiEntry *e = coopAiFind(chr);
        if (e != NULL && e->owned != 0)
        {
            if (e->evalFrame != s_frame)
            {
                e->evalFrame = s_frame;
                coopAiEval(e, c, n);
            }
            if (coopAiValid(e->target, n))
                return g_playerPointers[e->target]->prop;
        }
    }

    /* Default: the nearest living player. */
    i = coopAiNearestLiving(&c->prop->pos);
    if (i >= 0)
        return g_playerPointers[i]->prop;

    return g_playerPointers[0]->prop;
}

void coopAiStimulusKind(const void *chr, s32 playerNum, int kind)
{
    struct coopAiEntry *e;
    const struct player *p;
    s32 n;

    n = getPlayerCount();
    if (chr == NULL || playerNum < 0 || playerNum >= n || playerNum >= COOP_AI_MAX_PLAYERS)
        return;

    p = g_playerPointers[playerNum];
    if (p == NULL || p->prop == NULL)
        return;
    /* A player whose full death/fade lifecycle is done is not a
     * stimulus target: the guard re-defaults (nearest living) instead
     * of owning a corpse. */
    if (coopAiDeathDone(p))
        return;

    e = coopAiFind(chr);
    if (e == NULL)
    {
        if (s_count >= COOP_AI_MAX_GUARDS)
            return;
        e = &s_table[s_count++];
        e->chr = chr;
        e->target = -1;
        e->owned = 0;
        e->evalFrame = 0;
        e->since = s_frame;
        for (n = 0; n < COOP_AI_MAX_PLAYERS; n++)
            e->seen[n] = e->shot[n] = e->heard[n] = 0;
    }
    e->owned = 1;
    if (kind == COOPAI_SHOT)
        e->shot[playerNum] = s_frame + 1;
    else if (kind == COOPAI_HEARD)
        e->heard[playerNum] = s_frame + 1;
    else
        e->seen[playerNum] = s_frame + 1;
}

void coopAiStimulus(const void *chr, s32 playerNum)
{
    coopAiStimulusKind(chr, playerNum, COOPAI_SEEN);
}
