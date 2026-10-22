/*
 * D1072/D1073: the co-op GAME MODE predicate (see net/coopmode.h).
 *
 * All state is port-allocated. GE_ONLINE only: this module links through
 * SRC_NET, which the faithful build does not compile.
 */

#include <PR/ultratypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "platform.h"
#include "system.h"
#include "net/netplay.h"
#include "net/coopmode.h"

#include "front.h"         /* gamemode, GAMEMODE_MULTI */
#include "mpstages.h"      /* mpStagesTable / mpStagesCount */
#include "player.h"        /* getPlayerCount, get_cur_playernum, shuffled position */
#include "bondconstants.h" /* LEVELID_TITLE */

extern s32 g_StageNum;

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
    s_hostStage = atoi(c);
    d = getenv("GE_NETCOOPDIFF");
    s_difficulty = (d && *d) ? atoi(d) : 0;
    if (s_difficulty < 0 || s_difficulty > 3)
        s_difficulty = 0;
    s_requested = 1;
    sysLogPrintf(LOG_NOTE,
        "netcoop: host co-op requested: stage %d difficulty %d (GE_NETCOOP)",
        s_hostStage, s_difficulty);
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
}

int netCoopRequested(void)  { return s_requested; }
int netCoopDifficulty(void) { return s_difficulty; }
int netCoopHostStage(void)  { return s_hostStage; }

int netCoopActive(void)
{
    if (!s_requested || !netplayActive())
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

void netCoopProbeFrame(void)
{
    if (!probeOn() || !netCoopActive())
        return;
    sysLogPrintf(LOG_NOTE, "COOPTICK f=%u ai=%d chrs=%d anim_adv=%d bgai=%d ct=%d",
                 (unsigned)s_probeFrame, s_probeAi, s_probeChrs, s_probeAnim,
                 s_probeBgAi, s_probeCt);
    s_probeFrame++;
    s_probeAi = 0;
    s_probeBgAi = 0;
    s_probeChrs = 0;
    s_probeAnim = 0;
    s_probeCt = 0;
}
