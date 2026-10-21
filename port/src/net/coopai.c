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

#include "bondview.h"   /* struct player, g_CameraMode, CAMERAMODE_POSEND */
#include "player.h"     /* g_playerPointers, getPlayerCount */

#define COOP_AI_MAX_GUARDS 64

struct coopAiEntry
{
    const void *chr;   /* the guard's ChrRecord pointer (stage-lifetime) */
    s32 target;        /* owned player index, or -1 (none) */
    u8 owned;
};

static struct coopAiEntry s_table[COOP_AI_MAX_GUARDS];
static int s_count;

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

    /* Owned target, valid until the full death/fade lifecycle is done. */
    {
        const struct coopAiEntry *e = coopAiFind(chr);
        if (e != NULL && e->owned != 0 && e->target >= 0 && e->target < n)
        {
            const struct player *p = g_playerPointers[e->target];
            if (p != NULL && p->prop != NULL && !coopAiDeathDone(p))
                return p->prop;
        }
    }

    /* Default: the nearest living player. */
    i = coopAiNearestLiving(&c->prop->pos);
    if (i >= 0)
        return g_playerPointers[i]->prop;

    return g_playerPointers[0]->prop;
}

void coopAiStimulus(const void *chr, s32 playerNum)
{
    struct coopAiEntry *e;
    const struct player *p;
    s32 n;

    n = getPlayerCount();
    if (chr == NULL || playerNum < 0 || playerNum >= n)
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
    }
    e->target = playerNum;
    e->owned = 1;
}
