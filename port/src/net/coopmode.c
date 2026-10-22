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
#include "boss.h"          /* struct memallocstring (D1089) */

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
        char nums[160];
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
    s_probeFrame++;
    s_probeAi = 0;
    s_probeBgAi = 0;
    s_probeChrs = 0;
    s_probeAnim = 0;
    s_probeCt = 0;
    s_dmgSb = 0;
    s_dmgSbMax = 0;
}
