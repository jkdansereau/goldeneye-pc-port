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
#include "config.h"
#include "net/netplay.h"
#include "net/coopmode.h"
#include "net/coopai.h"

#include "front.h"         /* gamemode, GAMEMODE_MULTI */
#include "mpstages.h"      /* mpStagesTable / mpStagesCount */
#include "player.h"        /* getPlayerCount, get_cur_playernum, shuffled position */
#include "bondconstants.h" /* LEVELID_TITLE */
#include "bondview.h"      /* struct player: health, armour (GE_NETCOOPDMG) */
#include "lv.h"            /* g_ClockTimer, g_GlobalTimerDelta */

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
    s_probeFrame++;
    s_probeAi = 0;
    s_probeBgAi = 0;
    s_probeChrs = 0;
    s_probeAnim = 0;
    s_probeCt = 0;
    s_dmgSb = 0;
    s_dmgSbMax = 0;
}
