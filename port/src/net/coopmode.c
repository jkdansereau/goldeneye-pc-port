/*
 * D1072/D1073: the co-op GAME MODE predicate (see net/coopmode.h).
 *
 * All state is port-allocated. GE_ONLINE only: this module links through
 * SRC_NET, which the faithful build does not compile.
 */

#include <PR/ultratypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"
#include "system.h"
#include "config.h"
#include "net/net.h"
#include "net/netplay.h"
#include "net/coopmode.h"
#include "net/coopai.h"

#include "front.h"         /* gamemode, GAMEMODE_MULTI */
#include "mpstages.h"      /* mpStagesTable / mpStagesCount */
#include "bondaicommands.h" /* HIT_CHEST (GE_NETGUARDKILL, D1083) */
#include "chr.h"           /* g_ChrSlots / g_NumChrSlots (GE_NETGUARDKILL, D1083) */
#include "player.h"        /* getPlayerCount, get_cur_playernum, shuffled position */
#include "bondconstants.h" /* LEVELID_TITLE */
#include "bondview.h"      /* struct player: health, armour (GE_NETCOOPDMG) */
#include "lv.h"            /* g_ClockTimer, g_GlobalTimerDelta */
#include "boss.h"          /* struct memallocstring (D1089); bossReturnTitleStage (D1091) */
#include "objective_status.h" /* get_status_of_objective (D1091) */
#include "chraction.h"     /* chrSetStageFlags (GE_NETCOOPOBJTEST, D1091) */

extern s32 g_StageNum;
extern f32 g_AiDamageModifier;

static int s_requested = 0;     /* host env / client message */
static int s_difficulty = 0;    /* 0..3 */
static int s_hostStage = -1;    /* GE_NETCOOP stage id (host) */
static int s_hostInit = 0;

/* GE_NETCOOPPROBE counters (one frame's worth) */
static int s_probeOn = -1;
static u32 s_probeFrame = 0;
static int s_probeAi = 0;
static int s_probeBgAi = 0;
static int s_probeChrs = 0;
static int s_probeAnim = 0;
static int s_probeCt = 0;

void netCoopHostInit(void)
{
    const char *c, *d;

    if (s_hostInit)
        return;
    s_hostInit = 1;
    c = getenv("GE_NETCOOP");
    if (!c || !*c)
        return;
    d = getenv("GE_NETCOOPDIFF");
    netCoopHostSelect(atoi(c), (d && *d) ? atoi(d) : 0);
    sysLogPrintf(LOG_NOTE,
        "netcoop: host co-op requested: stage %d difficulty %d (GE_NETCOOP)",
        s_hostStage, s_difficulty);
}

/* D1092: the shared host-side request (env path above, Online-page menu path).
 * stageId < 0 clears the request. */
void netCoopHostSelect(s32 stageId, int difficulty)
{
    if (stageId < 0) {
        s_requested = 0;
        s_hostStage = -1;
        s_difficulty = 0;
        return;
    }
    s_hostStage = stageId;
    s_difficulty = (difficulty < 0 || difficulty > 3) ? 0 : difficulty;
    s_requested = 1;
}

void netCoopClientSet(int mode, int difficulty)
{
    if (difficulty < 0 || difficulty > 3)
        difficulty = 0;
    s_requested = (mode != 0);
    s_difficulty = difficulty;
    sysLogPrintf(LOG_NOTE, "netcoop: client mode %d difficulty %d (from STAGE_START)",
                 mode, difficulty);
}

void netCoopReset(void)
{
    s_requested = 0;
    s_hostStage = -1;
    s_difficulty = 0;
    s_hostInit = 0;     /* the next host start re-reads the env */
    /* D1171: s_run is deliberately NOT cleared here. netCoopReset() is exactly
     * what a mid-stage peer drop runs, and the run scope exists to outlive
     * that. netCoopOrphanTick() owns it. */
    netCoopReportClear();   /* D1091 */
}

int netCoopRequested(void)  { return s_requested; }
int netCoopDifficulty(void) { return s_difficulty; }
int netCoopHostStage(void)  { return s_hostStage; }

/* ---- D1171 (D1116): the orphan phase and the co-op RUN scope ------------
 *
 * netCoopActive() is a per-frame GAME-MODE predicate: requested AND a live
 * session AND a 2P stage that is not the title. When a peer dropped mid-stage
 * it went 0 under a still-loaded co-op stage and every co-op fence in
 * src/game flipped back to its solo form at that instant (the D1116 list:
 * coopChrSimBlocked, chrCanSeeBond, the chrTick animation gate, the propobj
 * sim-owner gates, bgfog, the gun probe). The host kept rendering a co-op
 * stage with solo gates; the visible symptom was the retail music-state trap.
 *
 * Two separate things are needed, and conflating them is what made the first
 * attempt on feat/coop-chaos wrong (it latched the client and refused the
 * host, so the one machine that owns the simulation lost its gates):
 *
 *   s_orphan  -- the HOST's co-op gates outlive the session while its co-op
 *                stage is still loaded. The host is the sim owner; an
 *                abandoned host must go on simulating the world it was
 *                simulating, then reset when the stage is actually left.
 *                The client is deliberately NOT latched: dropping its co-op
 *                gates is what lets an abandoned client resume local
 *                simulation and stay playable.
 *   s_run     -- "this machine is inside a co-op run", true from the co-op
 *                launch until this side is back at the front end with no
 *                session. It is for guards that must not be reachable
 *                mid-run, above all the retail `while(1)` music trap behind
 *                the D1078 fence: that fence only ever runs for an
 *                (old,new) pair the retail switch does not handle, so widening
 *                its predicate changes nothing about music and changes only
 *                what would otherwise be an infinite loop. */
static int s_orphan = 0;
static int s_run = 0;

int netCoopOrphaned(void) { return s_orphan; }
int netCoopRunScope(void) { return s_run; }

/* Called by netplayDeactivate() INSTEAD of netCoopReset() when it decides the
 * co-op stage is still loaded. Returns 1 = the gates stay latched (caller must
 * not reset), 0 = nothing latched, reset as before. Host-only by design.
 * `wasHost` is passed in because netplayDeactivate has already cleared the
 * session by the time it asks, and netplayIsHost() is session-scoped. */
int netCoopOrphanBegin(int wasHost)
{
    if (s_orphan)
        return 1;                       /* a second drop while orphaned keeps the latch */
    if (!s_requested || !wasHost || g_StageNum == LEVELID_TITLE)
        return 0;
    s_orphan = 1;
    sysLogPrintf(LOG_NOTE,
        "netcoop: peer dropped mid-stage -- co-op gates held for the rest of stage %d "
        "(orphan latch; the abandoned host keeps simulating what it was simulating)",
        (int)g_StageNum);
    return 1;
}

void netCoopRunBegin(void) { s_run = 1; }   /* D1171: called at a co-op stage load */

/* Runs every frame, session or not: releases the latch when the orphaned
 * co-op stage has actually been left, and ends the run scope when this side
 * is back at the front end with no session. */
void netCoopOrphanTick(void)
{
    if (s_orphan && (g_StageNum == LEVELID_TITLE || gamemode != GAMEMODE_MULTI)) {
        /* D1171: this clears the co-op REQUEST the way netCoopReset() does but
         * deliberately does NOT call netCoopReset(), because that also runs
         * netCoopReportClear(). Measured reason: the release fires while the
         * front end is initialising its menu, and a co-op stage that ends with
         * no report falls through to the solo mission-failed menu, which loads
         * its briefing text out of the Bond save the netplay launch cleared
         * (npFolderClear, D1094) -- a NULL deref:
         *   strcmp <- fileGetIndex+0x41 <- _fileNameLoadToAddr+0x18
         *         <- load_briefing_text_for_stage+0x46
         *         <- init_menu0C_missionfailed+0x30 <- menu_init+0x83c
         *         <- lvlManageMpGame+0x5ea <- bossMainloop+0x6c5
         * EXCEPTION 0xc0000005 at fault address 0, stage 34, the frame after
         * "the orphaned co-op stage was left". The report is what the front end
         * shows instead of that menu, and the next launch or deactivate clears
         * it (netplayLaunchMpStage -> netCoopReportClear, D1091). */
        sysLogPrintf(LOG_NOTE,
            "netcoop: the orphaned co-op stage was left -- co-op mode ends here "
            "(the mission report is kept for the front end)");
        s_orphan = 0;
        s_run = 0;
        s_requested = 0;
        s_hostStage = -1;
        s_difficulty = 0;
        s_hostInit = 0;
    }
    /* The run scope ends at a front end this side reached without being
     * orphaned mid-stage (the orphan path above ends it instead). */
    if (s_run && !s_orphan && g_StageNum == LEVELID_TITLE)
        s_run = 0;
}

int netCoopActive(void)
{
    if (!s_requested || !(netplayActive() || s_orphan))
        return 0;
    if (g_StageNum == LEVELID_TITLE || gamemode != GAMEMODE_MULTI)
        return 0;
    return getPlayerCount() >= 2;
}

/* A campaign level with a solo setup. Many share their id with an MP
 * stage (Facility, Archives, Caverns, Egypt, Bunker 2, Statue, Cradle), so
 * MP-table membership cannot decide the setup; the MP-only arenas
 * (Complex, Temple, Basement, Stack, Library, Caves, Citadel) have none. */
int netCoopStageIsCampaign(s32 stageId)
{
    switch (stageId) {
    case LEVELID_BUNKER1: case LEVELID_SILO: case LEVELID_STATUE:
    case LEVELID_CONTROL: case LEVELID_ARCHIVES: case LEVELID_TRAIN:
    case LEVELID_FRIGATE: case LEVELID_BUNKER2: case LEVELID_AZTEC:
    case LEVELID_STREETS: case LEVELID_DEPOT: case LEVELID_EGYPT:
    case LEVELID_DAM: case LEVELID_FACILITY: case LEVELID_RUNWAY:
    case LEVELID_SURFACE: case LEVELID_JUNGLE: case LEVELID_CAVERNS:
    case LEVELID_CRADLE: case LEVELID_SURFACE2:
        return 1;
    default:
        return 0;
    }
}

int netCoopSoloSetup(void)
{
    return netCoopActive() && netCoopStageIsCampaign(g_StageNum);
}

/* D1089: per-field max of two "-m<key><n>" memory strings (boss.c table rows).
 * Keys present in only one row keep that row's value. */
static void coopMergeMemString(char *out, size_t outsz, const char *a, const char *b)
{
    struct { char key[8]; long val; } f[16];
    int n = 0, i, pass;
    const char *src[2];
    size_t len = 0;

    src[0] = a;
    src[1] = b;
    for (pass = 0; pass < 2; pass++) {
        const char *p = src[pass];
        while (p && *p) {
            char key[8];
            int k = 0;
            long val;
            char *end;

            while (*p == ' ') p++;
            if (p[0] != '-' || p[1] != 'm') { while (*p && *p != ' ') p++; continue; }
            p++;
            while (*p >= 'a' && *p <= 'z' && k < 7) key[k++] = *p++;
            key[k] = 0;
            val = strtol(p, &end, 10);
            p = end;
            for (i = 0; i < n; i++)
                if (strcmp(f[i].key, key) == 0) break;
            if (i == n) {
                if (n == 16) continue;
                strcpy(f[n].key, key);
                f[n].val = val;
                n++;
            } else if (val > f[i].val) {
                f[i].val = val;
            }
        }
    }
    out[0] = 0;
    for (i = 0; i < n && len < outsz; i++)
        len += (size_t)snprintf(out + len, outsz - len, "%s-%s%ld", i ? " " : "", f[i].key, f[i].val);
}

extern struct memallocstring memallocstringtable[]; /* boss.c */

const char *netCoopMemallocString(s32 stageId, int selectedPlayers)
{
    static char buf[128];
    const char *solo = NULL, *mp = NULL;
    int k;

    if (!s_requested || !netplayActive() || selectedPlayers < 2 || !netCoopStageIsCampaign(stageId))
        return NULL;
    for (k = 0; memallocstringtable[k].id != 0; k++) {
        if (memallocstringtable[k].id == stageId) solo = (const char *)memallocstringtable[k].string;
        if (memallocstringtable[k].id == stageId + 400) mp = (const char *)memallocstringtable[k].string;
    }
    if (solo == NULL || mp == NULL)
        return NULL;
    coopMergeMemString(buf, sizeof(buf), solo, mp);
    sysLogPrintf(LOG_NOTE, "netcoop: stage %d memory string '%s' (solo '%s' + MP '%s')", (int)stageId, buf, solo, mp);
    return buf;
}

int netCoopSimOwner(void)
{
    return netCoopActive() && netplayIsHost() &&
           get_player_position_in_shuffled(get_cur_playernum()) == 0;
}

int netCoopSimOwnerFrame(void)
{
    return netCoopActive() && netplayIsHost();
}

int netCoopAnimPass(void)
{
    return get_player_position_in_shuffled(get_cur_playernum()) == 0;
}

/* ---- D1091 / R4 (C4): objectives replication, MISSION_END, the report ----
 * See net/coopmode.h. State is port-allocated. The client handlers run on the
 * net poll thread and only store; every game-state touch is on the game
 * thread (netCoopMissionFrame / netCoopMissionEndTake+Apply, from netplay's
 * per-frame hook). */

extern s32 mission_timer;   /* bondview2.c */

#define CO_HEARTBEAT 120    /* frames: a lost/early first OBJ is re-sent */
#define CO_PERIOD 15

static volatile int s_cliObjHave = 0;
static volatile int s_cliObjN = 0;
static volatile u8  s_cliObj[NET_COOP_OBJ_MAX];

static int s_hostObjN = -1;                 /* last sent (-1 = none yet this stage) */
static u8  s_hostObj[NET_COOP_OBJ_MAX];
static u32 s_hostObjFrame = 0;
static u32 s_hostObjSince = 0;

static int s_ovBypass = 0;                  /* the host's own recompute bypasses the override */
static int s_reportPending = 0;
static int s_frozenN = 0;
static u8  s_frozen[NET_COOP_OBJ_MAX];

static volatile int s_endHave = 0;
static NetCoopEnd   s_endMsg;
static int s_coWasIn = 0;
static int s_reportSentStage = 0;           /* host: MISSION_END already sent for this stage */

static const char *coFmt(char *out, size_t sz, const u8 *st, int n)
{
    int i;
    size_t len = 0;
    out[0] = 0;
    for (i = 0; i < n && len + 4 < sz; i++)
        len += (size_t)snprintf(out + len, sz - len, "%s%d", i ? "," : "", (int)st[i]);
    return out;
}

static int coCount(void)
{
    s32 n = objectiveGetCount();
    if (n < 0) n = 0;
    if (n > NET_COOP_OBJ_MAX) n = NET_COOP_OBJ_MAX;
    return (int)n;
}

/* Live statuses from the game's own recompute (override bypassed). */
static int coLive(u8 *st)
{
    int i, n = coCount();
    s_ovBypass = 1;
    for (i = 0; i < n; i++)
        st[i] = (u8)get_status_of_objective(i);
    s_ovBypass = 0;
    return n;
}

int netCoopObjectiveOverride(s32 i, s32 *st)
{
    if (s_ovBypass || i < 0 || i >= NET_COOP_OBJ_MAX)
        return 0;
    if (s_reportPending) {
        *st = (i < s_frozenN) ? (s32)s_frozen[i] : 0;
        return 1;
    }
    if (netCoopActive() && !netplayIsHost()) {
        *st = (s_cliObjHave && i < s_cliObjN) ? (s32)s_cliObj[i] : 0;
        return 1;
    }
    return 0;
}

void netCoopObjOnMsg(const u8 *p, u16 len)
{
    int n, i;
    if (len < 1 || (n = p[0]) > NET_COOP_OBJ_MAX || len != (u16)(1 + n)) {
        sysLogPrintf(LOG_WARNING, "NET: dropping COOP_OBJ with a %u-byte payload", (unsigned)len);
        return;
    }
    for (i = 0; i < n; i++)
        s_cliObj[i] = p[1 + i] <= 2 ? p[1 + i] : 0;   /* parser law: unknown status -> incomplete */
    s_cliObjN = n;
    s_cliObjHave = 1;
    if (netCoopActive()) {
        char b[64];
        u8 tmp[NET_COOP_OBJ_MAX];
        memcpy(tmp, p + 1, (size_t)n);
        sysLogPrintf(LOG_NOTE, "netcoop: OBJ apply n=%d [%s]", n, coFmt(b, sizeof(b), tmp, n));
    }
}

static void coPut32(u8 *p, s32 v)
{
    p[0] = (u8)((u32)v >> 24); p[1] = (u8)((u32)v >> 16); p[2] = (u8)((u32)v >> 8); p[3] = (u8)v;
}

void netCoopMissionEndOnMsg(const u8 *p, u16 len)
{
    NetCoopEnd e;
    int i, n;

    if (len < 16 || (n = p[15]) > NET_COOP_OBJ_MAX || len != (u16)(16 + n)) {
        sysLogPrintf(LOG_WARNING, "NET: dropping MISSION_END with a %u-byte payload", (unsigned)len);
        return;
    }
    e.syncid = 0;
    for (i = 0; i < 8; i++)
        e.syncid = (e.syncid << 8) | p[i];
    e.reason = p[8];
    e.kia = p[9];
    e.aborted = p[10];
    e.timer = (s32)(((u32)p[11] << 24) | ((u32)p[12] << 16) | ((u32)p[13] << 8) | (u32)p[14]);
    e.n = (u8)n;
    for (i = 0; i < NET_COOP_OBJ_MAX; i++)
        e.st[i] = (i < n && p[16 + i] <= 2) ? p[16 + i] : 0;   /* unknown status -> incomplete */
    if (e.reason > 2) {
        sysLogPrintf(LOG_WARNING, "NET: dropping MISSION_END with reason %u", (unsigned)e.reason);
        return;
    }
    s_endMsg = e;
    s_endHave = 1;   /* last: the game thread reads s_endMsg after seeing this */
}

int netCoopMissionEndTake(NetCoopEnd *e)
{
    if (!s_endHave)
        return 0;
    *e = s_endMsg;
    s_endHave = 0;
    return 1;
}

static void coFreeze(const u8 *st, int n)
{
    int i;
    for (i = 0; i < NET_COOP_OBJ_MAX; i++)
        s_frozen[i] = (i < n) ? st[i] : 0;
    s_frozenN = n;
    s_reportPending = 1;
}

void netCoopMissionEndApply(const NetCoopEnd *e)
{
    char b[64];
    mission_failed_or_aborted = (e->reason == 2 || e->aborted) ? TRUE : FALSE;
    g_isBondKIA = e->kia ? TRUE : FALSE;
    mission_timer = e->timer;
    coFreeze(e->st, e->n);
    sysLogPrintf(LOG_NOTE,
        "netcoop: MISSION_END apply reason=%d kia=%d aborted=%d timer=%d [%s]",
        (int)e->reason, (int)e->kia, (int)e->aborted, (int)e->timer, coFmt(b, sizeof(b), e->st, e->n));
}

void netCoopMissionEndHost(int reason)
{
    u8 st[NET_COOP_OBJ_MAX];
    u8 buf[NET_MSG_OVERHEAD + 16 + NET_COOP_OBJ_MAX];
    u8 *pl = buf + NET_MSG_OVERHEAD;
    char b[64];
    u64 sid;
    int n, i;
    size_t m;

    if (!netCoopActive() || !netplayIsHost() || s_reportSentStage)
        return;
    s_reportSentStage = 1;
    n = coLive(st);
    if (reason < 0) {
        s_ovBypass = 1;
        reason = objectiveIsAllComplete() ? 0 : 1;
        s_ovBypass = 0;
    }
    if (reason == 2)
        mission_failed_or_aborted = TRUE;
    coFreeze(st, n);
    sid = netplayStageSyncId();
    for (i = 0; i < 8; i++)
        pl[i] = (u8)(sid >> (56 - 8 * i));
    pl[8] = (u8)reason;
    pl[9] = (u8)(g_isBondKIA ? 1 : 0);
    pl[10] = (u8)(mission_failed_or_aborted ? 1 : 0);
    coPut32(pl + 11, mission_timer);
    pl[15] = (u8)n;
    for (i = 0; i < n; i++)
        pl[16 + i] = st[i];
    sysLogPrintf(LOG_NOTE,
        "netcoop: MISSION_END send reason=%d kia=%d aborted=%d timer=%d [%s]",
        reason, (int)pl[9], (int)pl[10], (int)mission_timer, coFmt(b, sizeof(b), st, n));
    if (!netServerPeerConnected())
        return;
    m = netMsgEncode(buf, sizeof(buf), NET_MSG_MISSION_END, pl, (u16)(16 + n));
    if (!m || netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) != 0)
        sysLogPrintf(LOG_WARNING, "netcoop: MISSION_END could not be sent (the client follows the host's title beacons)");
}

static void coHostObjSend(const u8 *st, int n, int quiet)
{
    u8 buf[NET_MSG_OVERHEAD + 1 + NET_COOP_OBJ_MAX];
    u8 *pl = buf + NET_MSG_OVERHEAD;
    char b[64];
    int i;
    size_t m;

    pl[0] = (u8)n;
    for (i = 0; i < n; i++)
        pl[1 + i] = st[i];
    m = netMsgEncode(buf, sizeof(buf), NET_MSG_COOP_OBJ, pl, (u16)(1 + n));
    if (!quiet)
        sysLogPrintf(LOG_NOTE, "netcoop: OBJ send n=%d [%s]", n, coFmt(b, sizeof(b), st, n));
    if (m)
        (void)netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m);
}

void netCoopMissionFrame(int isHost, int inStage)
{
    u8 st[NET_COOP_OBJ_MAX];
    int n, changed;

    if (!inStage) {
        if (s_coWasIn) {
            /* stage left: forget this stage's replicated statuses */
            s_cliObjHave = 0;
            s_cliObjN = 0;
            s_hostObjN = -1;
            s_hostObjFrame = 0;
            s_hostObjSince = 0;
            s_reportSentStage = 0;
        }
        s_coWasIn = 0;
        return;
    }
    s_coWasIn = 1;
    if (!isHost || !netCoopActive() || s_reportPending || !netServerPeerConnected())
        return;
    if (s_hostObjFrame++ % CO_PERIOD != 0)
        return;
    n = coLive(st);
    s_hostObjSince += CO_PERIOD;
    changed = (s_hostObjN != n) || memcmp(s_hostObj, st, (size_t)n) != 0;
    if (changed) {
        coHostObjSend(st, n, 0);   /* the first send after a stage start is "changed" (N = -1) */
    } else if (s_hostObjSince >= CO_HEARTBEAT) {
        coHostObjSend(st, n, 1);   /* heartbeat: a client that was still loading catches up */
    } else {
        return;
    }
    memcpy(s_hostObj, st, (size_t)n);
    s_hostObjN = n;
    s_hostObjSince = 0;
}

static int s_reportRouted = 0;   /* the router sent this stage's end to the report */
static int s_reportShown = 0;    /* the report menu is up */

void netCoopReportClear(void)
{
    s_reportPending = 0;
    s_reportRouted = 0;
    s_reportShown = 0;
    s_frozenN = 0;
}

int netCoopReportRoute(void)
{
    if (!netCoopRequested() || !netplayActive() || !netCoopStageIsCampaign(selected_stage))
        return 0;
    s_reportRouted = 1;
    return 1;
}

int netCoopReportActive(void) { return s_reportShown; }

int netCoopReportEnter(void)
{
    int i, first = -1;
    if (!s_reportRouted)
        return 0;
    s_reportRouted = 0;
    for (i = 0; mission_folder_setup_entries[i].folder_text_preset; i++) {
        if (first < 0 && mission_folder_setup_entries[i].stage_id >= 0)
            first = i;
        if (mission_folder_setup_entries[i].stage_id == selected_stage) {
            first = i;
            break;
        }
    }
    if (first < 0 || mission_folder_setup_entries[first].stage_id != selected_stage)
        sysLogPrintf(LOG_WARNING,
            "netcoop: report menu: no briefing entry for stage %d; using entry %d",
            (int)selected_stage, first);
    if (first < 0)
        first = 0;
    briefingpage = first;
    s_reportShown = 1;
    sysLogPrintf(LOG_NOTE, "netcoop: report menu briefingpage=%d stage=%d frozen=%d",
                 (int)briefingpage, (int)selected_stage, s_reportPending);
    return 1;
}

int netCoopReportExit(void)
{
    if (!s_reportShown)
        return 0;
    netCoopReportClear();
    /* the next launch from MP options is a plain MP match unless the host picks
     * "Start mission" again (which re-selects): drop the co-op request so a
     * shared-id MP stage does not load the solo setup (D1092) */
    if (netplayIsHost())
        netCoopHostSelect(-1, 0);
    /* briefingpage stays: the report's own constructor may still run once this
     * frame (menu changes are deferred); every stage launch sets it to -1. */
    sysLogPrintf(LOG_NOTE, "netcoop: report exit -> MP options");
    return 1;
}

/* GE_NETCOOPOBJTEST=<frame>:<hexmask>  host: chrSetStageFlags(NULL, mask)
 * GE_NETCOOPENDTEST=<frame>[:abort]    host: bossReturnTitleStage() / abort path
 * Both fire once, on the s_probeFrame counter (netCoopProbeFrame). */
static void coHarnessTick(void)
{
    static int init = 0, objOn = 0, endOn = 0, endAbort = 0;
    static u32 objFrame, endFrame;
    static s32 objMask;

    if (!init) {
        const char *o = getenv("GE_NETCOOPOBJTEST"), *e = getenv("GE_NETCOOPENDTEST");
        init = 1;
        if (o && *o && strchr(o, ':')) {
            objFrame = (u32)atoi(o);
            {   /* hex mask, parsed by hand (the port include path's stdlib.h has no strtoul) */
                const char *h = strchr(o, ':') + 1;
                u32 v = 0;
                if (h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) h += 2;
                for (; *h; h++) {
                    int d = (*h >= '0' && *h <= '9') ? *h - '0' : (*h >= 'a' && *h <= 'f') ? *h - 'a' + 10 :
                            (*h >= 'A' && *h <= 'F') ? *h - 'A' + 10 : -1;
                    if (d < 0) break;
                    v = (v << 4) | (u32)d;
                }
                objMask = (s32)v;
            }
            objOn = 1;
        }
        if (e && *e) {
            endFrame = (u32)atoi(e);
            endAbort = strstr(e, ":abort") != NULL;
            endOn = 1;
        }
    }
    if (!netplayIsHost() && !netCoopOrphaned())
        return;   /* D1171: an orphaned host is still running the host's stage, and
                   * driving its mission end on demand is how D1116's post-fix
                   * expectation gets measured -- "the host reaches mission end /
                   * results crash-free with the co-op gates still reported".
                   * Harness-only path (GE_NETCOOPOBJTEST / GE_NETCOOPENDTEST). */
    if (objOn && s_probeFrame == objFrame) {
        objOn = 0;
        sysLogPrintf(LOG_NOTE, "netcoop: harness OBJTEST f=%u chrSetStageFlags(NULL, 0x%x)",
                     (unsigned)s_probeFrame, (unsigned)objMask);
        chrSetStageFlags(NULL, objMask);
    }
    if (endOn && s_probeFrame == endFrame) {
        endOn = 0;
        sysLogPrintf(LOG_NOTE, "netcoop: harness ENDTEST f=%u %s", (unsigned)s_probeFrame,
                     endAbort ? "abort" : "bossReturnTitleStage");
        if (endAbort) {
            netCoopMissionEndHost(2);
            mission_failed_or_aborted = TRUE;
            bossRunTitleStage();
        } else {
            bossReturnTitleStage();
        }
    }
}

/* ---- GE_NETCOOPPROBE ------------------------------------------------ */

static int probeOn(void)
{
    if (s_probeOn < 0) {
        const char *p = getenv("GE_NETCOOPPROBE");
        s_probeOn = (p && *p && *p != '0') ? 1 : 0;
    }
    return s_probeOn;
}

void netCoopProbeAi(int bg)
{
    if (!probeOn())
        return;
    if (bg)
        s_probeBgAi++;
    else
        s_probeAi++;
}

void netCoopProbeChrSim(void)
{
    if (probeOn())
        s_probeChrs++;
}

void netCoopProbeAnim(void)
{
    if (probeOn())
        s_probeAnim++;
}

void netCoopProbeChrTick(void)
{
    if (probeOn())
        s_probeCt++;
}

/* ---- GE_NETCOOPDMG (D1081) -------------------------------------------
 * Guard-shot damage + co-op target probes, always compiled, env-gated:
 *   COOPDMG f= pass= shooter= target= amt= dmg= hp_before/after armor_before/after
 *           (one line per chrlvUpdateShotbondsum damage application)
 *   COOPDMGSEC (once per 60 frames): per-guard calls/hits, per-player damage
 *   COOPTGT f= chr= old= new= reason=  (coopai.c, every target change)
 *   COOPTICK ... sb=<shotbondsum calls> sbmax=<max calls on one guard>
 */
#define DMG_MAX_CHR 64
struct dmgChr { const void *chr; int chrnum; int callsFrame; int calls; int hits; };
static struct dmgChr s_dmgChr[DMG_MAX_CHR];
static int s_dmgChrN;
static int s_dmgOn = -1;
static int s_dmgSb, s_dmgSbMax;
static int s_dmgPass = -1, s_dmgPassPos = -1;
static f32 s_dmgHp, s_dmgAr;
static f32 s_dmgPlayer[4];
static int s_dmgPlayerHits[4];

int netCoopDmgProbeOn(void)
{
    if (s_dmgOn < 0) {
        const char *p = getenv("GE_NETCOOPDMG");
        s_dmgOn = (p && *p && *p != '0') ? 1 : 0;
    }
    return s_dmgOn;
}

int netCoopTgtProbeOn(void) { return netCoopDmgProbeOn(); }

/* ---- GE_NETGUARDKILL (D1083) -------------------------------------------
 * Host-side deterministic guard-kill trigger + both-side GUARDST census,
 * always compiled, env-gated (inert without the env var). See
 * scratch/d1083/coopmode_d1083.c (staging record) for the design: the kill
 * sets damage := maxdamage and calls the game's own shot-hit death branch
 * (chraction.c triggered_on_shot_hit) once, with the shot DIRECTION as arg1
 * (call sites pass &shot->dir, chr.c:3779) and angle pi (deterministically
 * skips the 1/20-random stagger-death sub-branch). The guard then runs its
 * normal ACT_DIE -> corpse -> stage-AI chrnum recycle -> same-chrnum
 * respawn (the D1083 trigger). GUARDST (every 30 frames, both sides) logs
 * the local guard-record census with the netchr.c spawn-gate's own test
 * (ncGuardOk semantics: model + prop + PROP_TYPE_CHR + chrnum < 0x1000).
 */

/* chraction.c's shot-hit death branch, not declared in a header (file-scope
 * forward decl at chraction.c:95 only) -- the netchr.c-style extern. */
extern void triggered_on_shot_hit(ChrRecord *self, coord3d *arg1, f32 arg2, s32 req_animation_id, ITEM_IDS item);

static int   s_gkOn = -1;
static int   s_gkFrame = -1;
static int   s_gkChr[8];
static int   s_gkChrN = 0;

static int guardKillProbeOn(void)
{
    const char *p, *c;
    if (s_gkOn < 0) {
        s_gkOn = 0;
        p = getenv("GE_NETGUARDKILL");
        if (!p || !*p)
            return 0;
        c = strchr(p, '@');
        if (!c || c == p) {
            sysLogPrintf(LOG_WARNING,
                "GUARDKILL: bad GE_NETGUARDKILL '%s' (want <frame>@<chr[,chr...]>)", p);
            return 0;
        }
        s_gkFrame = atoi(p);
        for (c++; *c; ) {
            int v = atoi(c);
            if (v < 0 || v >= 0x1000) {
                sysLogPrintf(LOG_WARNING, "GUARDKILL: bad chrnum in '%s'", p);
                return 0;
            }
            s_gkChr[s_gkChrN++] = v;
            if (s_gkChrN >= 8)
                break;
            c = strchr(c, ',');
            if (!c)
                break;
            c++;   /* step past the comma (atoi(",9") == 0 -- the run1 chr=0 SKIPs) */
        }
        if (s_gkChrN == 0) {
            sysLogPrintf(LOG_WARNING, "GUARDKILL: no chrs in '%s'", p);
            return 0;
        }
        s_gkOn = 1;
        sysLogPrintf(LOG_NOTE,
            "GUARDKILL: armed frame=%d chrs=[%d%s] (host-side trigger; GUARDST both sides)",
            s_gkFrame, s_gkChr[0],
            (s_gkChrN > 1) ? ",..." : "");
    }
    return s_gkOn;
}

/* Called from netCoopProbeFrame() every frame, just before s_probeFrame++. */
static void guardKillTick(void)
{
    int i, n;
    if (!guardKillProbeOn())
        return;

    if (netplayIsHost() && s_probeFrame == (u32)s_gkFrame) {
        for (i = 0; i < s_gkChrN; i++) {
            int found = -1;
            for (n = 0; n < g_NumChrSlots; n++) {
                const ChrRecord *c = &g_ChrSlots[n];
                if (c->chrnum == s_gkChr[i] && c->model != NULL && c->prop != NULL &&
                    c->prop->type == PROP_TYPE_CHR)
                {
                    found = n;
                    break;
                }
            }
            if (found < 0) {
                sysLogPrintf(LOG_NOTE, "GUARDKILL side=H f=%u chr=%d SKIP: no live local record",
                             (unsigned)s_probeFrame, s_gkChr[i]);
                continue;
            }
            {
                ChrRecord *c = &g_ChrSlots[found];
                coord3d v;
                if (c->actiontype == ACT_DIE || c->actiontype == ACT_DEAD) {
                    sysLogPrintf(LOG_NOTE, "GUARDKILL side=H f=%u chr=%d SKIP: already dying/dead",
                                 (unsigned)s_probeFrame, s_gkChr[i]);
                    continue;
                }
                /* Shot direction (NOT a position): the guard is launched along
                 * +x by the pistol's impact force, as a real bullet would. */
                v.f[0] = 1.0f;
                v.f[1] = 0.0f;
                v.f[2] = 0.0f;
                c->damage = c->maxdamage;   /* the lethal state the game's own damage path clamps to */
                triggered_on_shot_hit(c, &v, 3.14159265f, HIT_CHEST, ITEM_TT33);
                sysLogPrintf(LOG_NOTE,
                    "GUARDKILL side=H f=%u chr=%d killed via the game's own death path (act=%d)",
                    (unsigned)s_probeFrame, s_gkChr[i], (int)c->actiontype);
            }
        }
    }

    if (s_probeFrame % 30 == 0) {
        int live = 0, side = netplayIsHost() ? 'H' : 'C';
        /* D1165: `nums` was uninitialized, so a census with live == 0 printed the
         * stack bytes after it (unbounded until a stray NUL) instead of an empty
         * list — an uninitialized-memory read in the port's own probe log, and it
         * made netplay_guardrespawn_accept.sh's GUARDST parser choke. */
        char nums[160] = "";
        int pos = 0;
        for (n = 0; n < g_NumChrSlots && n < 512; n++) {
            const ChrRecord *c = &g_ChrSlots[n];
            if (c->model != NULL && c->prop != NULL && c->prop->type == PROP_TYPE_CHR &&
                c->chrnum >= 0 && c->chrnum < 0x1000)
            {
                live++;
                if (pos < (int)sizeof(nums) - 8)
                    pos += snprintf(nums + pos, (size_t)((int)sizeof(nums) - pos),
                                    "%s%d", pos ? "," : "", c->chrnum);
            }
        }
        sysLogPrintf(LOG_NOTE, "GUARDST side=%c f=%u guards=%d nums=%s",
                     (char)side, (unsigned)s_probeFrame, live, nums);
    }
}

/* ---- Net.CoopFriendlyFire (D1082) -------------------------------------
 * 0 (default): in a live co-op stage a player's bullets/explosions never
 * damage the other player, on either side. 1: they do, host-authoritative
 * (D1066: the client applies no local damage, so only the host's sim
 * decides). Self-damage (own rocket) is never blocked. */
static int s_friendlyFire = 0;

PD_CONSTRUCTOR static void coopFfConfigInit(void)
{
    configRegisterInt("Net.CoopFriendlyFire", &s_friendlyFire, 0, 1);
}

/* Returns 1 when the player->player hit must be dropped. */
int netCoopFriendlyFireBlocked(int shooter, int target, float amt)
{
    int blocked = 0;
    if (!netCoopActive() || shooter < 0 || shooter == target)
        return 0;
    blocked = !s_friendlyFire;
    if (netCoopDmgProbeOn())
        sysLogPrintf(LOG_NOTE, "COOPFF f=%u shooter=%d target=%d amt=%.4f applied=%d",
                     (unsigned)s_probeFrame, shooter, target, (double)amt, blocked ? 0 : 1);
    return blocked;
}


static struct dmgChr *dmgFind(const void *chr)
{
    int i;
    for (i = 0; i < s_dmgChrN; i++)
        if (s_dmgChr[i].chr == chr)
            return &s_dmgChr[i];
    if (s_dmgChrN >= DMG_MAX_CHR)
        return NULL;
    s_dmgChr[s_dmgChrN].chr = chr;
    s_dmgChr[s_dmgChrN].chrnum = ((const struct ChrRecord *)chr)->chrnum;
    s_dmgChr[s_dmgChrN].callsFrame = 0;
    s_dmgChr[s_dmgChrN].calls = 0;
    s_dmgChr[s_dmgChrN].hits = 0;
    return &s_dmgChr[s_dmgChrN++];
}

/* chrlvUpdateShotbondsum entry (before the D1080 player swap). */
void netCoopProbeShotCall(const void *chr)
{
    struct dmgChr *d;
    if (!netCoopDmgProbeOn())
        return;
    s_dmgPass = get_cur_playernum();
    s_dmgPassPos = get_player_position_in_shuffled(s_dmgPass);
    d = dmgFind(chr);
    s_dmgSb++;
    if (d) {
        d->calls++;
        if (++d->callsFrame > s_dmgSbMax)
            s_dmgSbMax = d->callsFrame;
    }
}

/* phase 0: just before bondviewCallRecordDamageKills; phase 1: just after.
 * g_CurrentPlayer is the shot's target here (D1080). */
void netCoopProbeDmg(const void *chr, f32 amt, int phase)
{
    s32 tgt;
    if (!netCoopDmgProbeOn() || g_CurrentPlayer == NULL)
        return;
    tgt = get_cur_playernum();
    if (phase == 0) {
        s_dmgHp = g_CurrentPlayer->bondhealth;
        s_dmgAr = g_CurrentPlayer->bondarmour;
        return;
    }
    {
        struct dmgChr *d = dmgFind(chr);
        f32 dh = (s_dmgHp - g_CurrentPlayer->bondhealth) * g_CurrentPlayer->actual_health;
        f32 da = (s_dmgAr - g_CurrentPlayer->bondarmour) * g_CurrentPlayer->actual_armor;
        if (d) d->hits++;
        if (tgt >= 0 && tgt < 4) {
            s_dmgPlayer[tgt] += dh + da;
            s_dmgPlayerHits[tgt]++;
        }
        sysLogPrintf(LOG_NOTE,
            "COOPDMG f=%u pass=%d(pos %d) shooter=%d target=%d amt=%.4f dmg=%.4f hp_before=%.4f hp_after=%.4f "
            "armor_before=%.4f armor_after=%.4f actual_health=%.2f aidmg=%.4f dt=%.3f clk=%d",
            (unsigned)s_probeFrame, s_dmgPass, s_dmgPassPos,
            d ? d->chrnum : -1, tgt, (double)amt, (double)(dh + da),
            (double)s_dmgHp, (double)g_CurrentPlayer->bondhealth,
            (double)s_dmgAr, (double)g_CurrentPlayer->bondarmour,
            (double)g_CurrentPlayer->actual_health, (double)g_AiDamageModifier,
            (double)g_GlobalTimerDelta, (int)g_ClockTimer);
    }
}

static void dmgFrameEnd(void)
{
    int i;
    for (i = 0; i < s_dmgChrN; i++)
        s_dmgChr[i].callsFrame = 0;
    if (s_probeFrame % 60 == 59) {
        sysLogPrintf(LOG_NOTE, "COOPDMGSEC f=%u dmg/s p0=%.4f(%d hits) p1=%.4f(%d hits)",
                     (unsigned)s_probeFrame, (double)s_dmgPlayer[0], s_dmgPlayerHits[0],
                     (double)s_dmgPlayer[1], s_dmgPlayerHits[1]);
        for (i = 0; i < s_dmgChrN; i++) {
            if (s_dmgChr[i].calls || s_dmgChr[i].hits)
                sysLogPrintf(LOG_NOTE, "COOPDMGSEC   chr=%d calls/s=%d hits/s=%d",
                             s_dmgChr[i].chrnum, s_dmgChr[i].calls, s_dmgChr[i].hits);
            s_dmgChr[i].calls = 0;
            s_dmgChr[i].hits = 0;
        }
        for (i = 0; i < 4; i++) {
            s_dmgPlayer[i] = 0.0f;
            s_dmgPlayerHits[i] = 0;
        }
    }
}

void netCoopProbeFrame(void)
{
    if (!netCoopActive())
        return;
    coopAiFrameTick();   /* D1081: the co-op AI target clock */
    if (probeOn()) {
        sysLogPrintf(LOG_NOTE, "COOPTICK f=%u ai=%d chrs=%d anim_adv=%d bgai=%d ct=%d sb=%d sbmax=%d",
                     (unsigned)s_probeFrame, s_probeAi, s_probeChrs, s_probeAnim,
                     s_probeBgAi, s_probeCt, s_dmgSb, s_dmgSbMax);
    }
    if (netCoopDmgProbeOn())
        dmgFrameEnd();
    guardKillTick();
    coHarnessTick();     /* D1091: GE_NETCOOPOBJTEST / GE_NETCOOPENDTEST */
    s_probeFrame++;
    s_probeAi = 0;
    s_probeBgAi = 0;
    s_probeChrs = 0;
    s_probeAnim = 0;
    s_probeCt = 0;
    s_dmgSb = 0;
    s_dmgSbMax = 0;
}
