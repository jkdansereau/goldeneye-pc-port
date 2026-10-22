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
void netCoopClientSet(int mode, int difficulty);
void netCoopReset(void);

/* A co-op session is requested (host env / client message) -- true before
 * the stage load too; the launch path keys on this. */
int  netCoopRequested(void);
int  netCoopDifficulty(void);
/* The stage the host asked for (-1 if none). */
int  netCoopHostStage(void);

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

#ifdef __cplusplus
}
#endif

#endif
