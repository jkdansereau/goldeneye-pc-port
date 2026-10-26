#ifndef PORT_NET_COOPMODE_H
#define PORT_NET_COOPMODE_H

/*
 * D1072/D1073: the co-op GAME MODE predicate (campaign co-op over the
 * client/server session). Co-op = GAMEMODE_MULTI + this port-owned
 * predicate; no new enum value, no game struct field (all state here is
 * port-allocated). Called from fenced #ifdef GE_ONLINE hunks in src/game
 * (prop.c, lv.c, chraction.c, chrprop.c, propobj.c, chr.c); the faithful
 * build compiles no call to it and does not link this module (SRC_NET).
 *
 * Entry (v1 dev gate): the host sets GE_NETCOOP=<stage id>
 * [GE_NETCOOPDIFF=0..3]; the client follows the host's STAGE_START, which
 * carries [mode u8][difficulty u8].
 */

#include <PR/ultratypes.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Host: read GE_NETCOOP / GE_NETCOOPDIFF (idempotent). Client: set from
 * the host's STAGE_START before the stage load. */
void netCoopHostInit(void);
/* D1092: the Online page's mission picker; stageId < 0 clears the request. */
void netCoopHostSelect(s32 stageId, int difficulty);
/* D1095 (netmenu.c): host + partner connected: launch a mission chosen in the
 * normal mission select as co-op. Returns 1 when it launched (caller returns). */
int  netmenuCoopFromSolo(s32 stage, int difficulty);
void netCoopClientSet(int mode, int difficulty);
void netCoopReset(void);

/* A co-op session is requested (host env / client message) -- true before
 * the stage load too; the launch path keys on this. */
int  netCoopRequested(void);
int  netCoopDifficulty(void);
/* The stage the host asked for (-1 if none). */
int  netCoopHostStage(void);

/* ---- D1171 (D1116): the orphan phase, and the co-op RUN scope ----
 *
 * netCoopOrphaned(): an abandoned HOST still carrying the co-op stage keeps its
 * co-op gates until that stage is actually left (the peer is gone; the
 * simulation it owns must not flip to solo form mid-mission). Host-only on
 * purpose: for the client, dropping the co-op gates is what lets it resume
 * local simulation and stay playable.
 * netCoopRunScope(): "this machine is inside a co-op run", true from the co-op
 * stage load until this side is back at the front end. Guards that must be
 * unreachable mid-run key on this instead of on the per-frame session
 * predicate -- above all the retail music-state trap behind the D1078 fence in
 * src/game/mp_music.c. */
int  netCoopOrphaned(void);
int  netCoopRunScope(void);
/* netplayDeactivate(): 1 = the co-op gates stay latched (do NOT netCoopReset()). */
int  netCoopOrphanBegin(int wasHost);
void netCoopRunBegin(void);
void netCoopOrphanTick(void);

/* True while a co-op session's stage is loaded (host and client): requested
 * AND a 2-player GAMEMODE_MULTI stage that is not the title. */
int  netCoopActive(void);

/* True when netCoopActive() and the stage is a solo (non-MP-table) stage:
 * steers the setup name and the setup-load count>=2 branches to the 1P arm. */
int  netCoopSoloSetup(void);

/* D1089: the boss.c stage memory string for a co-op load of a solo stage. The
 * 2P lookup takes the stage's MP row (<stage>+400), sized for the MP setup, but
 * co-op loads the solo setup (D1072 H1). Returns the per-field max of the solo
 * and MP rows (capacity only, never smaller than either), or NULL when this is
 * not a co-op solo-stage load or the stage has no MP row. */
const char *netCoopMemallocString(s32 stageId, int selectedPlayers);

/* True for a campaign level (it has a solo setup), whether or not its id is
 * also in the MP stage table. The co-op launcher and netCoopSoloSetup use it. */
int  netCoopStageIsCampaign(s32 stageId);

/* True on the host's shuffled-position-0 pass; never on the client. The
 * single predicate for "run campaign AI / object sim now". */
int  netCoopSimOwner(void);

/* Host only, no pass condition: the once-per-frame BG-script owner
 * (chrpropTick is called outside the viewport loop). */
int  netCoopSimOwnerFrame(void);

/* True on the shuffled-position-0 pass on either role: the once-per-frame
 * chr animation advance. */
int  netCoopAnimPass(void);

/* GE_NETCOOPPROBE: per-frame COOPTICK log. The hooks bump the counters;
 * the frame line is printed from netplay's per-frame tick.
 *   ai        ai() calls from live chrs (chrlvActionTick, not the BG pass)
 *   bgai      ai() calls from the BG-script pass (chrlvAllChrTick)
 *   chrs      live-chr sim ticks that passed the owner gate and ran
 *   anim_adv  chrTick calls that advanced animation (tickamount > 0)
 *   ct        all chrTick calls on non-viewer chrs (every viewport pass) */
void netCoopProbeAi(int bg);
void netCoopProbeChrSim(void);
void netCoopProbeAnim(void);
void netCoopProbeChrTick(void);
void netCoopProbeFrame(void);

/* GE_NETCOOPDMG=1 (D1081): COOPDMG / COOPDMGSEC / COOPTGT logs.
 * netCoopProbeShotCall: chrlvUpdateShotbondsum entry (counts calls per guard
 * per frame; remembers the pass). netCoopProbeDmg(chr, amt, 0|1): before /
 * after the guard-shot damage application. */
int  netCoopDmgProbeOn(void);
int  netCoopTgtProbeOn(void);
void netCoopProbeShotCall(const void *chr);
void netCoopProbeDmg(const void *chr, f32 amt, int phase);

/* D1082: Net.CoopFriendlyFire (default 0). 1 = drop this player->player hit. */
int  netCoopFriendlyFireBlocked(int shooter, int target, float amt);


/* ---- D1091 / R4 (C4): co-op objectives + mission end + the solo report ----
 * (D1072 H6). Host statuses are authoritative: the client runs no AI, so its
 * own get_status_of_objective() recompute is wrong. NET_MSG_COOP_OBJ carries
 * [n u8][status u8 x n]; NET_MSG_MISSION_END carries
 * [syncid u64][reason u8 0 complete/1 failed/2 aborted][kia u8][aborted u8]
 * [timer s32][n u8][status u8 x n] (all big-endian). */
#define NET_COOP_OBJ_MAX 10

typedef struct NetCoopEnd {
    u64 syncid;
    u8  reason, kia, aborted;
    s32 timer;
    u8  n;
    u8  st[NET_COOP_OBJ_MAX];
} NetCoopEnd;

/* src/game/objective_status.c hook: nonzero = *st is the status to return. */
int  netCoopObjectiveOverride(s32 objectiveNum, s32 *st);
/* Per frame, game thread. inStage = a stage (not the title) is running. */
void netCoopMissionFrame(int isHost, int inStage);
/* Net poll thread: store only; never touch game state. */
void netCoopObjOnMsg(const u8 *payload, u16 payloadLen);
void netCoopMissionEndOnMsg(const u8 *payload, u16 payloadLen);
/* Game thread: 1 once when a MISSION_END is waiting (copied to *e). */
int  netCoopMissionEndTake(NetCoopEnd *e);
/* Game thread: apply a taken MISSION_END (flags, timer, frozen statuses). */
void netCoopMissionEndApply(const NetCoopEnd *e);
/* Host: freeze the statuses, send MISSION_END (reason 0/1/2, -1 = derive from
 * objectiveIsAllComplete), set the report flag. Idempotent per stage. */
void netCoopMissionEndHost(int reason);
/* The co-op solo-report state (front.c router/exits). */
/* front.c: the post-stage menu is chosen when the stage is QUEUED (the router at
 * MENU_RUN_STAGE sets menu_update; init_menus_or_reset keeps it across the
 * stage). netCoopReportRoute() = this launch is a co-op campaign stage: the
 * router sends it to the solo report (MENU_MISSION_FAILED). */
int  netCoopReportRoute(void);
/* init_menu0C (post-stage): resolve briefingpage from selected_stage and mark
 * the report shown. 0 = not a routed co-op report (retail path). */
int  netCoopReportEnter(void);
/* 1 while the co-op report is showing (front.c exits, stats screen). */
int  netCoopReportActive(void);
int  netCoopReportExit(void);    /* 1 = was a co-op report; flags cleared */
void netCoopReportClear(void);

#ifdef __cplusplus
}
#endif

#endif
