/*
 * D1076 (R1): co-op door replication (host -> client) + the client's door
 * use request. See net/coopdoor.h for the wire. GE_ONLINE only (SRC_NET).
 *
 * Authority: the host. Both sides loaded the identical solo setup, so a
 * door's index in setup object order is a stable id. The host diffs every
 * door's openstate (+ the swing-direction flag) each frame (no game hook) and
 * sends changes as reliable events plus a keyframe every 30 frames; the
 * client applies through the game's own per-door doorSetOpenState (never the
 * linked-door propagation of doorActivate: each linked door has its own
 * event). The client's USE at a door is a request the host validates and then
 * runs through the faithful doorActivateWrapper (D1075 H7a).
 */

#include <PR/ultratypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "platform.h"
#include "system.h"
#include "net/net.h"
#include "net/netplay.h"
#include "net/coopmode.h"
#include "net/coopdoor.h"

#include "bondtypes.h"
#include "bondconstants.h"
#include "bondview.h"        /* struct player */
#include "player.h"          /* g_playerPointers, getPlayerCount, set_cur_player */
#include "chrai.h"           /* g_CurrentSetup */
#include "loadobjectmodel.h" /* sizepropdef */

extern s32 g_StageNum;

/* propobj.c: not all declared in propobj.h */
extern void doorSetOpenState(DoorRecord *door, s32 state);
extern void doorActivateWrapper(PropRecord *prop);
extern void doorsChooseSwingDirection(PropRecord *chrprop, DoorRecord *door);
extern bool doorIsPadlockFree(DoorRecord *door);
extern bool chrpropTestPointInPaddedBoundPad(coord3d *pos, f32 arg1, BoundPadRecord *boundpads);

#define CD_MAX_DOORS 65534u
#define CD_KEY_EVERY 30u         /* keyframe period, frames */
#define CD_KEY_RECENT 120u       /* include doors that changed this recently */
#define CD_KEY_PER_PACKET 100u   /* 7 bytes each -> 702-byte payloads */
#define CD_USE_GUARD 30u         /* host: frames between uses of one door */
#define CD_FLAG_FRONT 0x80u
#define CD_POS_TOL 0.1f          /* keyframe correction tolerance (fraction of maxFrac) */

static DoorRecord **s_doors = NULL;
static u32   s_n = 0;
static void *s_setupKey = NULL;      /* g_CurrentSetup.propDefs the table was built from */
static u8   *s_last = NULL;          /* host: last sent state byte per door */
static u32  *s_changedF = NULL;      /* frame of the last change per door */
static u32  *s_useF = NULL;          /* host: frame of the last accepted use per door */
static u32   s_frame = 0;
static unsigned s_changes = 0;
static unsigned s_useAccepted = 0, s_useRejected = 0, s_useSent = 0;
static u32   s_lastUseSendF = 0;
static int   s_probe = -1;

static void cdFree(void)
{
    free(s_doors); free(s_last); free(s_changedF); free(s_useF);
    s_doors = NULL; s_last = NULL; s_changedF = NULL; s_useF = NULL;
    s_n = 0;
    s_setupKey = NULL;
}

static u8 cdStateByte(const DoorRecord *d)
{
    return (u8)(((u32)(s32)d->openstate & 0x7fu) |
                ((d->flags & PROPFLAG_DOOR_OPENTOFRONT) ? CD_FLAG_FRONT : 0u));
}

/* The stable ordinal walk: DoorRecords in setup object order (identical code on
 * both sides). Rebuilt when the setup's propDefs pointer changes. */
static void cdEnsure(void)
{
    PropDefHeaderRecord *phead;
    u32 n = 0, i;

    if (g_CurrentSetup.propDefs == NULL) {
        if (s_setupKey != NULL)
            cdFree();
        return;
    }
    if (s_setupKey == (void *)g_CurrentSetup.propDefs)
        return;
    cdFree();
    for (phead = g_CurrentSetup.propDefs; phead->type != PROPDEF_END;
         phead = (PropDefHeaderRecord *)(((u32 *)phead) + sizepropdef(phead)))
        if (phead->type == PROPDEF_DOOR)
            n++;
    if (n > CD_MAX_DOORS) {
        sysLogPrintf(LOG_WARNING, "NETDOOR: %u doors exceeds the u16 ordinal; capped", (unsigned)n);
        n = CD_MAX_DOORS;
    }
    s_setupKey = (void *)g_CurrentSetup.propDefs;
    s_n = n;
    if (n == 0)
        return;
    s_doors = (DoorRecord **)calloc(n, sizeof(*s_doors));
    s_last = (u8 *)calloc(n, 1);
    s_changedF = (u32 *)calloc(n, sizeof(u32));
    s_useF = (u32 *)calloc(n, sizeof(u32));
    if (!s_doors || !s_last || !s_changedF || !s_useF) {
        sysLogPrintf(LOG_WARNING, "NETDOOR: table allocation failed (%u doors)", (unsigned)n);
        cdFree();
        return;
    }
    i = 0;
    for (phead = g_CurrentSetup.propDefs; phead->type != PROPDEF_END && i < n;
         phead = (PropDefHeaderRecord *)(((u32 *)phead) + sizepropdef(phead)))
        if (phead->type == PROPDEF_DOOR) {
            s_doors[i] = (DoorRecord *)phead;
            s_last[i] = cdStateByte(s_doors[i]);
            i++;
        }
    s_frame = 0;
    s_changes = 0;
    sysLogPrintf(LOG_NOTE, "NETDOOR: stage %d door table: %u doors", (int)g_StageNum, (unsigned)s_n);
}

void netCoopDoorStageEnd(void)
{
    if (s_setupKey != NULL)
        sysLogPrintf(LOG_NOTE, "NETDOOR: stage end: freed the door table (%u doors; use sent=%u accepted=%u rejected=%u)",
                     (unsigned)s_n, s_useSent, s_useAccepted, s_useRejected);
    cdFree();
}

static int cdOrdinal(const DoorRecord *d)
{
    u32 lo = 0, hi;
    cdEnsure();
    hi = s_n;
    /* the table is in increasing address order (setup object order) */
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (s_doors[mid] < d) lo = mid + 1; else hi = mid;
    }
    return (lo < s_n && s_doors[lo] == d) ? (int)lo : -1;
}

int netCoopDoorClientAdvances(void *doorrec)
{
    /* a live client session only: after the session goes inactive the host also
     * reads netplayIsHost() == 0, and must keep its retail door sim */
    return netCoopActive() && netplayActive() && !netplayIsHost() &&
           cdOrdinal((const DoorRecord *)doorrec) >= 0;
}

int netCoopDoorNearest(const float *pos, float *outPos3, float *outDist)
{
    u32 i;
    int best = -1;
    float bd = 1e30f;

    cdEnsure();
    for (i = 0; i < s_n; i++) {
        const DoorRecord *d = s_doors[i];
        float dx = d->runtime_pos.x - pos[0], dy = d->runtime_pos.y - pos[1], dz = d->runtime_pos.z - pos[2];
        float xz = dx * dx + dz * dz;
        if ((d->flags & PROPFLAG_CANNOT_ACTIVATE) || d->maxFrac <= 0)
            continue;
        if (xz < 40000.0f && dy < 200.0f && dy > -200.0f && xz < bd) {
            bd = xz; best = (int)i;
        }
    }
    if (best >= 0) {
        outPos3[0] = s_doors[best]->runtime_pos.x;
        outPos3[1] = s_doors[best]->runtime_pos.y;
        outPos3[2] = s_doors[best]->runtime_pos.z;
        *outDist = sqrtf(bd);
    }
    return best;
}

void netCoopDoorProbe(int ordinal, int *openstate, int *onscreen)
{
    cdEnsure();
    *openstate = -1; *onscreen = 0;
    if (ordinal >= 0 && (u32)ordinal < s_n) {
        *openstate = (int)s_doors[ordinal]->openstate;
        *onscreen = (s_doors[ordinal]->prop && (s_doors[ordinal]->prop->flags & PROPFLAG_ONSCREEN)) ? 1 : 0;
    }
}

float netCoopDoorOpenPosition(int ordinal)
{
    cdEnsure();
    return (ordinal >= 0 && (u32)ordinal < s_n) ? (float)s_doors[ordinal]->openPosition : -1.0f;
}

unsigned netCoopDoorChanges(void) { return s_changes; }

static void cdPutF32(u8 *p, f32 v)
{
    u32 u;
    memcpy(&u, &v, 4);
    p[0] = (u8)(u >> 24); p[1] = (u8)(u >> 16); p[2] = (u8)(u >> 8); p[3] = (u8)u;
}

static f32 cdGetF32(const u8 *p)
{
    u32 u = ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
    f32 v;
    memcpy(&v, &u, 4);
    return v;
}

/* ---- host: diff + keyframe ------------------------------------------ */

static void cdHostTick(void)
{
    u8 buf[NET_MSG_OVERHEAD + 2 + CD_KEY_PER_PACKET * 7 + 16];
    u32 i;

    for (i = 0; i < s_n; i++) {
        u8 cur = cdStateByte(s_doors[i]);
        if (cur != s_last[i]) {
            u8 ev[3];
            size_t m;
            ev[0] = (u8)(i >> 8); ev[1] = (u8)i; ev[2] = cur;
            m = netMsgEncode(buf, sizeof(buf), NET_MSG_DOOR_EVT, ev, 3);
            if (m)
                netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m);
            sysLogPrintf(LOG_NOTE,
                "NETDOOR: host door %u state %u->%u front=%d pos=%.3f f=%u",
                (unsigned)i, (unsigned)(s_last[i] & 0x7f), (unsigned)(cur & 0x7f),
                (cur & CD_FLAG_FRONT) ? 1 : 0, (double)s_doors[i]->openPosition,
                (unsigned)s_frame);
            s_last[i] = cur;
            s_changedF[i] = s_frame;
            s_changes++;
        }
    }
    if ((s_frame % CD_KEY_EVERY) == 0) {
        u8 pay[2 + CD_KEY_PER_PACKET * 7];
        u32 cnt = 0;
        for (i = 0; i <= s_n; i++) {
            if (i < s_n) {
                const DoorRecord *d = s_doors[i];
                int incl = (d->openstate != DOORSTATE_STATIONARY) || (d->openPosition > 0.0f) ||
                           (s_changedF[i] != 0 && s_frame - s_changedF[i] <= CD_KEY_RECENT);
                if (incl) {
                    u8 *e = pay + 2 + cnt * 7;
                    e[0] = (u8)(i >> 8); e[1] = (u8)i; e[2] = cdStateByte(s_doors[i]);
                    cdPutF32(e + 3, s_doors[i]->openPosition);
                    cnt++;
                }
            }
            if (cnt != 0 && (cnt == CD_KEY_PER_PACKET || i == s_n)) {
                size_t m;
                pay[0] = (u8)(cnt >> 8); pay[1] = (u8)cnt;
                m = netMsgEncode(buf, sizeof(buf), NET_MSG_DOOR_KEY, pay, (u16)(2 + cnt * 7));
                if (m)
                    netServerSendRawUnreliable(buf, (u32)m);
                cnt = 0;
            }
        }
    }
}

/* ---- client: apply -------------------------------------------------- */

/* H7(b) (door displacement on the client, D1075): 1 when the objTick hook that
 * lets the client advance replicated doors is compiled in and active. */
#define CD_CLIENT_ADVANCES 1

static void cdApplyEvt(u32 ord, u8 sb)
{
    DoorRecord *d = s_doors[ord];
    s32 st = (s32)(sb & 0x7f);
    f32 before = d->openPosition;
    s32 was = (s32)d->openstate;

    if (sb & CD_FLAG_FRONT) d->flags |= PROPFLAG_DOOR_OPENTOFRONT;
    else                    d->flags &= ~(u32)PROPFLAG_DOOR_OPENTOFRONT;
    if (CD_CLIENT_ADVANCES && st == DOORSTATE_STATIONARY &&
        (was == DOORSTATE_OPENING || was == DOORSTATE_CLOSING)) {
        /* the client's own displacement finishes the move (and runs the game's
         * finish-open/close path); the keyframe corrects it if it cannot */
        return;
    }
    doorSetOpenState(d, st);
    s_changes++;
    sysLogPrintf(LOG_NOTE, "NETDOOR: client door %u evt state %d->%d pos=%.3f f=%u",
                 (unsigned)ord, (int)was, (int)d->openstate, (double)before,
                 (unsigned)s_frame);
}

void netCoopDoorOnEvt(const u8 *p, u16 n)
{
    u32 ord;

    if (!netCoopActive() || netplayIsHost() || g_StageNum == LEVELID_TITLE)
        return;
    if (n != 3) {
        sysLogPrintf(LOG_WARNING, "NET: dropping DOOR_EVT with a %u-byte payload (want 3)", (unsigned)n);
        return;
    }
    cdEnsure();
    ord = ((u32)p[0] << 8) | p[1];
    if (ord >= s_n || (p[2] & 0x7f) > DOORSTATE_WAITING) {
        sysLogPrintf(LOG_WARNING, "NET: dropping DOOR_EVT ordinal %u state %u (doors %u)",
                     (unsigned)ord, (unsigned)p[2], (unsigned)s_n);
        return;
    }
    cdApplyEvt(ord, p[2]);
}

void netCoopDoorOnKey(const u8 *p, u16 n)
{
    u32 cnt, i;

    if (!netCoopActive() || netplayIsHost() || g_StageNum == LEVELID_TITLE)
        return;
    if (n < 2) {
        sysLogPrintf(LOG_WARNING, "NET: dropping DOOR_KEY with a %u-byte payload", (unsigned)n);
        return;
    }
    cnt = ((u32)p[0] << 8) | p[1];
    if (cnt > CD_KEY_PER_PACKET || (u32)n != 2 + cnt * 7) {
        sysLogPrintf(LOG_WARNING, "NET: dropping DOOR_KEY n=%u with a %u-byte payload", (unsigned)cnt, (unsigned)n);
        return;
    }
    cdEnsure();
    for (i = 0; i < cnt; i++) {
        const u8 *e = p + 2 + i * 7;
        u32 ord = ((u32)e[0] << 8) | e[1];
        u8 sb = e[2];
        f32 hp = cdGetF32(e + 3);
        DoorRecord *d;
        f32 tol, diff;
        s32 hs, cs;

        if (ord >= s_n || (sb & 0x7f) > DOORSTATE_WAITING || !(hp == hp) || hp < -1.0f || hp > 1000.0f) {
            sysLogPrintf(LOG_WARNING, "NET: dropping DOOR_KEY entry ordinal %u state %u pos %f (doors %u)",
                         (unsigned)ord, (unsigned)sb, (double)hp, (unsigned)s_n);
            continue;
        }
        d = s_doors[ord];
        hs = (s32)(sb & 0x7f);
        cs = (s32)d->openstate;
        tol = CD_POS_TOL * (d->maxFrac > 0.01f ? d->maxFrac : 0.01f);
        diff = d->openPosition - hp;
        if (diff < 0) diff = -diff;
        if (diff <= tol && (hs == cs || hs == DOORSTATE_STATIONARY))
            continue;                    /* agrees (a client still finishing its own move is left alone) */
        if (sb & CD_FLAG_FRONT) d->flags |= PROPFLAG_DOOR_OPENTOFRONT;
        else                    d->flags &= ~(u32)PROPFLAG_DOOR_OPENTOFRONT;
        if (hs != cs && hs != DOORSTATE_STATIONARY) {
            doorSetOpenState(d, hs);
        } else if (hs == DOORSTATE_STATIONARY) {
            /* the host's door is at rest and the client is far from it */
            if (cs == DOORSTATE_STATIONARY && d->openPosition <= 0.0f && hp > 0.0f)
                doorSetOpenState(d, DOORSTATE_OPENING);      /* starts sound + portal */
            else if (cs == DOORSTATE_STATIONARY && d->openPosition > 0.0f && hp <= 0.0f)
                doorSetOpenState(d, DOORSTATE_CLOSING);
            else if (!CD_CLIENT_ADVANCES)
                d->openstate = DOORSTATE_STATIONARY;
        }
        sysLogPrintf(LOG_NOTE, "NETDOOR: client door %u keyframe fix: host state %d pos %.3f, client state %d pos %.3f",
                     (unsigned)ord, (int)hs, (double)hp, (int)cs, (double)d->openPosition);
        d->openPosition = hp;
        s_changes++;
    }
}

/* ---- client request / host validation ------------------------------- */

int netCoopDoorUseRoute(void *doorprop)
{
    PropRecord *prop = (PropRecord *)doorprop;
    int ord;
    u8 pay[2], buf[NET_MSG_OVERHEAD + 2];
    size_t m;

    if (!netCoopActive() || !netplayActive())
        return 0;                          /* no live session: the retail toggle */
    if (netplayIsHost())
        return get_cur_playernum() != 0;   /* the remote seat's use arrives as DOOR_USE */
    if (get_cur_playernum() != 0)
        return 1;                          /* the host-mirror seat never acts here */
    ord = cdOrdinal(prop->door);
    if (ord < 0) {
        sysLogPrintf(LOG_NOTE, "NETDOOR: client use at a door with no ordinal; not sent");
        return 1;
    }
    if (s_useSent != 0 && s_frame - s_lastUseSendF < 10u)
        return 1;                          /* local double-press guard */
    pay[0] = (u8)(ord >> 8); pay[1] = (u8)ord;
    m = netMsgEncode(buf, sizeof(buf), NET_MSG_DOOR_USE, pay, 2);
    if (m && netClientSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) == 0) {
        s_useSent++;
        s_lastUseSendF = s_frame;
        sysLogPrintf(LOG_NOTE, "NETDOOR: client sent DOOR_USE ordinal %d f=%u", ord, (unsigned)s_frame);
    }
    return 1;
}

void netCoopDoorOnUse(const u8 *p, u16 n)
{
    u32 ord;
    DoorRecord *d;
    struct player *rp;
    s32 rem;
    f32 dx, dz, dy;
    const char *why = NULL;

    if (!netCoopActive() || !netplayIsHost() || g_StageNum == LEVELID_TITLE)
        return;
    if (n != 2) {
        sysLogPrintf(LOG_WARNING, "NET: dropping DOOR_USE with a %u-byte payload (want 2)", (unsigned)n);
        return;
    }
    cdEnsure();
    ord = ((u32)p[0] << 8) | p[1];
    if (ord >= s_n) {
        sysLogPrintf(LOG_WARNING, "NET: dropping DOOR_USE ordinal %u (doors %u)", (unsigned)ord, (unsigned)s_n);
        return;
    }
    rem = getPlayerCount() - 1;
    rp = (rem >= 1 && rem < 4) ? g_playerPointers[rem] : NULL;
    if (rp == NULL || rp->prop == NULL) {
        sysLogPrintf(LOG_NOTE, "NETDOOR: DOOR_USE ordinal %u rejected: no remote seat", (unsigned)ord);
        s_useRejected++;
        return;
    }
    d = s_doors[ord];
    dx = d->runtime_pos.x - rp->prop->pos.x;
    dy = d->runtime_pos.y - rp->prop->pos.y;
    dz = d->runtime_pos.z - rp->prop->pos.z;
    if (s_useF[ord] != 0 && s_frame - s_useF[ord] < CD_USE_GUARD)
        why = "used within the last 30 frames";
    else if ((d->flags & PROPFLAG_CANNOT_ACTIVATE) != 0 || d->maxFrac <= 0)
        why = "door cannot be activated";
    else if (!(dx * dx + dz * dz < 40000.0f * 1.5f && dy < 200.0f && dy > -200.0f) &&
             !chrpropTestPointInPaddedBoundPad(&rp->prop->pos, 150.0f * 1.25f,
                                               &g_CurrentSetup.boundpads[d->pad]))
        why = "client seat out of interact range";
    else if (doorIsPadlockFree(d) == 0)
        why = "padlocked";
    if (why) {
        s_useRejected++;
        sysLogPrintf(LOG_NOTE, "NETDOOR: DOOR_USE ordinal %u rejected: %s (dx=%.0f dz=%.0f dy=%.0f)",
                     (unsigned)ord, why, (double)dx, (double)dz, (double)dy);
        return;
    }
    {
        s32 saved = get_cur_playernum();
        s32 was = (s32)d->openstate;
        set_cur_player(rem);
        doorsChooseSwingDirection(rp->prop, d);
        doorActivateWrapper(d->prop);
        set_cur_player(saved);
        s_useF[ord] = s_frame ? s_frame : 1;
        s_useAccepted++;
        sysLogPrintf(LOG_NOTE, "NETDOOR: DOOR_USE ordinal %u accepted: state %d->%d f=%u",
                     (unsigned)ord, (int)was, (int)d->openstate, (unsigned)s_frame);
    }
}

/* ---- per-frame ------------------------------------------------------ */

void netCoopDoorFrame(int isHost)
{
    if (!netCoopActive() || g_StageNum == LEVELID_TITLE)
        return;
    cdEnsure();
    if (s_n == 0)
        return;
    s_frame++;
    if (isHost)
        cdHostTick();
    if (s_probe < 0) {
        const char *e = getenv("GE_NETDOORPROBE");
        s_probe = (e && *e && *e != '0') ? 1 : 0;
    }
    if (s_probe) {
        u32 i;
        for (i = 0; i < s_n; i++) {
            const DoorRecord *d = s_doors[i];
            /* log only moving doors and position changes: a per-frame line for every
             * resting-open door floods the log and slows the run (D1076 A2) */
            static float lastPos[256];
            int moving = d->openstate != DOORSTATE_STATIONARY;
            if (i >= 256)
                break;
            if (moving || (float)d->openPosition != lastPos[i]) {
                lastPos[i] = (float)d->openPosition;
                sysLogPrintf(LOG_NOTE, "NETDOORPOS side=%c f=%u ord=%u st=%d pos=%.4f",
                             isHost ? 'H' : 'C', (unsigned)s_frame, (unsigned)i,
                             (int)d->openstate, (double)d->openPosition);
            }
        }
    }
}
