#ifndef PORT_NET_COOPAI_H
#define PORT_NET_COOPAI_H

/*
 * D1061: the co-op AI target sidecar (GE_ONLINE only).
 *
 * The campaign AI is authored BOND-relative: every guard's perception
 * and reaction reads "the player" through getCurrentPlayerProp(),
 * which resolves to the RENDER pass's player. In 2P co-op a guard with
 * no per-guard target of its own therefore aims at whichever player
 * the camera happens to be drawing -- the AI flickers between the two
 * players on every viewport pass. This module gives every guard an
 * OWNED target (D1054 piece 3):
 *
 *   - a guard owns a target player; a real stimulus (seen, heard,
 *     shot) re-owns it (coopAiStimulus);
 *   - the default (no owner, or the owner's full death/fade lifecycle
 *     is done) is the NEAREST LIVING player;
 *   - a dead player's reference clears only after the FULL
 *     death/fade lifecycle (bonddead && redbloodfinished &&
 *     deathanimfinished && colourfadetimemax60 < 0) -- a guard keeps
 *     watching a dying teammate until the fade is done, then re-
 *     defaults;
 *   - background stage AI (chrnum 0xfe) accepts ANY living player --
 *     no ownership, always the nearest living;
 *   - during the end cutscene (g_CameraMode == CAMERAMODE_POSEND) all
 *     Bond-relative AI is pinned to P1 (player 0, the canonical Bond).
 *
 * The table is stage-local and allocated HERE (module statics keyed on
 * the guard's ChrRecord pointer -- never a ChrRecord field, the
 * retail ABI is untouched, the D1054 constraint). coopAiStageReset()
 * runs at every stage load (the old stage's ChrRecord pointers are
 * stale after a level swap).
 *
 * Call sites (all #ifdef GE_ONLINE, src/game): chraction.c's
 * Bond-relative reads switch from getCurrentPlayerProp() to
 * coopAiGetTargetProp(self); chrai.c's stage-script "Bond" reference
 * uses g_playerPointers[0]; chr.c's hearing path measures the noiser
 * (the pass player) and adds a stimulus.
 */

#include <PR/ultratypes.h>
#include "bondtypes.h"   /* PropRecord */

#ifdef __cplusplus
extern "C" {
#endif

/* Fresh stage: clear the ownership table. Called from lv.c's per-stage
 * init (after the per-player setup loop). */
void coopAiStageReset(void);

/* The guard's owned target, or the default (nearest living player).
 * Always returns a live PropRecord* (falls back to player 0's prop).
 * `chr` is the guard's ChrRecord (passed as void* so the header stays
 * free of the full game include chain). */
PropRecord *coopAiGetTargetProp(const void *chr);

/* A real stimulus re-owns the guard's target: seen (LOS sight test),
 * heard (noise within the guard's hearing scale), or shot
 * (handles_shot_actors). `playerNum` is the player who made the
 * stimulus (the render pass's player at the call site). A player whose
 * full death/fade lifecycle is already done is not a stimulus target
 * (the guard re-defaults instead). No-op for a bad index or a player
 * with no prop. */
void coopAiStimulus(const void *chr, s32 playerNum);

/* D1081: stimulus kinds (the guard's committed target is re-evaluated once
 * per frame; see coopai.c). coopAiStimulus == COOPAI_SEEN. */
enum { COOPAI_SEEN = 0, COOPAI_SHOT = 1, COOPAI_HEARD = 2 };
void coopAiStimulusKind(const void *chr, s32 playerNum, int kind);

/* Once per netplay frame: the AI target clock. */
void coopAiFrameTick(void);

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_COOPAI_H */
