#ifndef PORT_NET_NETPLAY_H
#define PORT_NET_NETPLAY_H

/*
 * D1056: co-op netplay P1 — the session, the per-frame input relay, the
 * server sim of the remote player.
 *
 * P0 (net.c) owns the transport: ENet, two channels (0 = reliable
 * control, 1 = unreliable data), the ROM-identity connect handshake.
 * P1 layers the game on top of it:
 *
 *   - the pre-game session (GE_NET_HOST=1 / GE_NET_JOIN=<ip[:port]>)
 *     started on the main thread before the game thread comes up (the P0
 *     threading contract: one owning thread — the pre-game main thread,
 *     then the game thread owns netPoll() from the first frame);
 *   - the input-capture seam (architecture note §3, the F2 law): the net
 *     client feeds the same fixed point the local input path writes —
 *     one capture point per seat, one sample per frame on the game
 *     thread, through the RAMROM playback-hook seam
 *     (joySetPlaybackFunc + joySetContDataIndex). Seats the net own
 *     yield neutral from the keyboard/mouse path;
 *   - the wire: the per-frame move (C->S, unreliable ch1) and the
 *     server-recorded player state (S->C, unreliable ch1). Moves are
 *     delta-compressed — a field is sent only when it changed since the
 *     last sent move (the port-net netClientNeedMove pattern); state is
 *     interpolated client-side ~3 ticks with a snap on a large delta
 *     (the port-net bwalkUpdateRemote pattern);
 *   - the sanitization law (architecture note §1.5/§8): every peer byte
 *     is bounds-checked before use; peer floats are clamped
 *     idempotently in the decoder (the F15 freeze class); a malformed
 *     packet is dropped + logged and the session keeps living — never a
 *     trap.
 *
 * Threading: netplayPreGame() runs on the pre-game main thread; the rest
 * runs on the game thread from netplay_playback_handler (one call per
 * frame, from joyConsumeSamplesWrapper). The input layer (sched thread)
 * publishes the fixed-point sample that the playback tick reads: the
 * input write happens before the retrace message post (a mutex), and the
 * tick runs after the main thread wakes on that retrace — the message
 * queue's mutex is the happens-before.
 *
 * Sim-affecting port knobs (architecture note §3: pinned per the note).
 * In the listen-server v1 the client's presentation knobs re-simulate
 * nothing, so no knob is forced on the wire; per knob: the aim level is
 * captured AFTER aimRangeScale() is applied (the hook's own output
 * unit), so the aim range scale is presentation-local; the camera wire
 * field is the absolute angle the port wrote this frame (after the
 * FOV-scaled direct writes), so the FOV knob is presentation-local;
 * draw distance / LOD / hit flash are render-only and never touch the
 * sim. The server is the one machine that simulates, and its own knobs
 * are whatever that host runs.
 */

#include <PR/ultratypes.h>
#include "net/netplay_players.h"

#ifdef __cplusplus
extern "C" {
#endif

/* P1 wire kinds (extend the P0 kind space; 1-5 are unchanged). */
#define NET_MSG_MOVE  6   /* C->S unreliable ch1: this frame's input sample (delta) */
#define NET_MSG_STATE 7   /* S->C unreliable ch1: server-recorded player state */

/* D1063 (D1054 piece 5): the respawn ucmd rides the RELIABLE control
 * channel. The dead local player asks the server for a new life (REQ,
 * empty payload); the server -- which owns the remote player's state --
 * respawns it and broadcasts the event (EVT, [playerId u8]) to every
 * peer; each machine mirrors the event by running mp_respawn_handler()
 * for the named player. The host's own respawn takes the same path:
 * the game hook respawns locally AND calls
 * netplayServerEmitRespawnEvent() so the client mirrors it (the client's
 * mirror of the host's player picks up the new life; the next STATE
 * snaps it onto the respawned pad). */
#define NET_MSG_RESPAWN_REQ 8  /* C->S reliable ch0: empty payload */
/* D1074: the event carries the host's respawn-pad choice (co-op campaign
 * stages only): [playerId u8][pad u16 BE], 0xFFFF = the faithful pad
 * (the mirrored mp_respawn_handler() placement stands; every MP stage and
 * the host's non-co-op resawns). Every machine applies the same pad after
 * its mirrored mp_respawn_handler() -- the host inside
 * netplayServerEmitRespawnEvent (both its own seat and the remote seat
 * route through it), the client in netplayClientOnRespawnEvent. */
#define NET_MSG_RESPAWN_EVT 9  /* S->C reliable ch0: [playerId u8][pad u16 BE] (D1074) */
#define NP_RESPAWN_PAD_NONE 0xFFFF  /* the faithful respawn pad */

/* D1065 (P3): the stage-lifecycle sync rides the RELIABLE control
 * channel. STAGE_START ([stageId u8][syncid u64 BE]): the host announces
 * the stage it runs, whenever a peer is present and this stage has not
 * been announced to it yet (covers both "the host enters a stage with
 * the client connected" and "the client joins an already-live stage" --
 * the v1 case, where both sides boot into the stage). STAGE_END
 * ([syncid u64 BE]): broadcast exactly once when the MATCH ends -- the
 * server's own g_gameOverFlag 0->nonzero transition (every end path,
 * timeout / kill limit / YOLT, runs through mpCalculateAwards, which
 * sets it), the server-authoritative end. The client verifies the
 * announced stage (v1: the operator loads the stage on both sides; a
 * mismatch is logged) and returns to title on STAGE_END. The syncid is
 * a 64-bit per-stage sequence owned by the host: it increments per
 * announced stage, and the client stores it from STAGE_START and
 * matches it against STAGE_END (a mismatch is a stale/foreign end). */
#define NET_MSG_STAGE_START 10 /* S->C reliable ch0: [stageId u8][syncid u64 BE][mode u8][difficulty u8] (D1073) */
#define NET_MSG_STAGE_END 11   /* S->C reliable ch0: [syncid u64 BE] */

#define NP_STAGE_START_PAYLOAD 15 /* stageId + syncid + mode + difficulty (D1073) + RNG seed u32 BE (D1079) */
#define NP_STAGE_END_PAYLOAD 8    /* syncid */

/* D1065 (P3): the player display names (the D1054 Q6 "fixed Bond" ruling:
 * the v1 sync scope is the player name only). Each machine sends its
 * display name once at session start -- the client with NET_MSG_NAME,
 * the host with NET_MSG_NAME_HOST -- reliable ch0, a fixed 24-byte ASCII
 * field (sanitized on receipt; display-only identity for the logs and
 * the future kill feed / death screen). */
#define NET_MSG_NAME 12      /* C->S reliable ch0: [name 24 bytes ASCII] */
#define NET_MSG_NAME_HOST 13 /* S->C reliable ch0: [name 24 bytes ASCII] */

#define NP_NAME_WIRE_SIZE 24 /* the fixed name field (NUL-padded ASCII) */

/* D1067: the host-authoritative MP score tables. The host broadcasts the
 * per-player score fields the end-of-match screen reads (reliable ch0)
 * on change and every NP_SCORES_REFRESH in-stage frames; the client
 * applies them to g_playerPlayerData, remapping BOTH the player index
 * and the kill_counts[victim] dimension through the client seat swap
 * (npClientSeatFromWire). Payload: [n u8] then n x
 * [kill_count s32][killed_gg_owner_count s32][kill_counts s32 x 4]
 * [flag_counter s32][have_token_or_goldengun u8][order_out_in_yolt u8]
 * (all big-endian), n <= NET_PLAYER_CAPACITY. */
#define NET_MSG_SCORES 14    /* S->C reliable ch0 */

/* D1076 (R1): co-op doors (port/include/net/coopdoor.h has the byte layout). */
#define NET_MSG_DOOR_EVT 15  /* S->C reliable ch0: [ordinal u16][state u8] */
#define NET_MSG_DOOR_KEY 16  /* S->C unreliable ch1: [n u16] n x [ordinal u16][state u8][openPosition f32] */
#define NET_MSG_DOOR_USE 17  /* C->S reliable ch0: [ordinal u16] */
/* R2 (D1078): the guard snapshot. S->C unreliable ch1: one netent part
 * (port/include/net/netent.h wire) per message; the client acks the newest
 * snapshot seq it applied on its MOVE (NET_MOVE_ACK). */
#define NET_MSG_SNAP 18      /* S->C unreliable ch1 */
/* R4 (D1091): co-op objectives + mission end (port/include/net/coopmode.h has the layouts). */
#define NET_MSG_COOP_OBJ 19     /* S->C reliable ch0: [n u8][status u8 x n] */
#define NET_MSG_MISSION_END 20  /* S->C reliable ch0: [syncid u64][reason u8][kia u8][aborted u8][timer s32][n u8][status u8 x n] */

#define NP_SCORES_PER_PLAYER 30
#define NP_SCORES_REFRESH 180

/* MOVE dirty bits: a field is sent only when it differs from the last
 * SENT move (the delta compression). The decoder clamps each field
 * idempotently (see the bounds below). */
#define NET_MOVE_BUTTON   0x01
#define NET_MOVE_STICKX   0x02
#define NET_MOVE_STICKY   0x04
#define NET_MOVE_AIM      0x08   /* aimX + aimY (the PD-hook turn unit) */
#define NET_MOVE_CAM      0x10   /* camYawDeg + camPitchDeg (absolute, degrees) */
#define NET_MOVE_CROUCH   0x20
#define NET_MOVE_POS      0x40   /* GE_NETAUTH: the client's absolute own position (3 x f32) */
#define NET_MOVE_ACK      0x80   /* R2 (D1078): the newest SNAP seq the client applied (u16 BE; 0xFFFF = none) */

/* STATE per-player flag bits. */
#define NET_STATE_DEAD     0x01
#define NET_STATE_CROUCH   0x02
#define NET_STATE_AIMMODE  0x04

/* Sanitizer bounds: idempotent clamps — a value already in range passes
 * through unchanged, and a NaN/inf maps to the low bound (clamping the
 * result again yields the same value). The camera yaw is UNWRAPPED in
 * the port (the GEPD edge-scroll accumulator, input.c) — ±18000 degrees
 * is many hours of continuous rotation at game speeds. */
#define NETPLAY_AIM_MIN    (-8.0f)
#define NETPLAY_AIM_MAX     (8.0f)
#define NETPLAY_YAW_MIN   (-18000.0f)
#define NETPLAY_YAW_MAX   (18000.0f)
#define NETPLAY_PITCH_MIN  (-90.0f)
#define NETPLAY_PITCH_MAX   (90.0f)
#define NETPLAY_POS_MAX     (1.0e6f)
#define NETPLAY_HP_MAX      (1000.0f)

/* The fixed-point per-frame input sample (architecture note §3): the
 * same bytes the local input path writes (button + stick — what the
 * controller ring carries) plus the F2 outside-path writes captured at
 * the fixed point (aim level, absolute camera, crouch stance). The
 * client sends seat 0's sample; the server applies it to its remote
 * seat. */
struct netplaySample {
    u16 button;       /* the CONT_* mask (include/PR/os.h) */
    s8  stickX;       /* -127..127 */
    s8  stickY;
    f32 aimX;         /* the PD-hook turn value (aimRangeScale applied) */
    f32 aimY;
    f32 camYawDeg;    /* the camera yaw after this frame's writes (unwrapped) */
    f32 camPitchDeg;  /* the camera pitch after this frame's writes (±90) */
    u8  crouch;       /* 0 = stand, 1 = squat */
    f32 pos[3];       /* GE_NETAUTH: the client's own collision_position (NET_MOVE_POS) */
    u16 tile;         /* D1074: the client's own current_tile_ptr as a u16 ordinal into the stage tile table (rides NET_MOVE_POS); 0xFFFF = none / not found */
    u16 ack;          /* R2 (D1078): newest SNAP seq applied (NET_MOVE_ACK); 0xFFFF = none */
};

/* D1074: the STATE per-player entry also carries the sender's
 * current_tile_ptr as a u16 ordinal (bytes 28..30 of the 30-byte entry,
 * 0xFFFF = none / not found). Both ordinal wire fields are validated on
 * receipt (ordinal < count, the within-tile bounds test holds for the
 * target); a failed check drops the tile identity (logged) and falls
 * back to the search. */

/* ---------------------------------------------------------------------
 * Session lifecycle.
 * ------------------------------------------------------------------- */

/* Pre-game session (owning thread = the pre-game main thread). Reads
 * GE_NET_HOST=1 / GE_NET_JOIN=<ip[:port]> (GE_NET_PORT=<n> overrides the
 * port, default NET_DEFAULT_PORT). On success the session is live and
 * the input layer's net flags are set; on failure (no env, no ROM,
 * refused, timeout) a reason is logged and the game continues as a
 * local 1P game — a net failure is not a boot failure. Returns 0 when a
 * session is live, -1 when it is not. */
int  netplayPreGame(void);

/* D1067: the in-game start (the F10 / PC Options "Online" page; the same
 * code the env vars reach through netplayPreGame). Non-blocking: a
 * session goes live from netplayFrameHook once the peer is accepted.
 * `name` is the configured display name (GE_NET_NAME overrides; NULL or
 * "" = the seat default). Return 0 once the listen/connect is under way,
 * -1 with the reason in netplayStatus(). netplayStop() cancels a pending
 * start or leaves a live session. netplayStatus() returns 0 idle,
 * 1 hosting/waiting, 2 joining, 3 live host, 4 live client, and writes a
 * one-line text. */
int  netplayStartHost(u16 port, const char *name);
int  netplayStartJoin(const char *addr, u16 port, const char *name);
void netplayStop(void);
int  netplayStatus(char *out, int n);
/* Host-or-client: load the MP stage `stageId` (an MP stage-table stage
 * id) for a 2-player session through the front end's own start path.
 * Returns 0 when the load was requested. The client calls it on
 * STAGE_START; the in-UI/harness host calls it to start a match. */
int  netplayLaunchMpStage(s32 stageId);
int  netplayActive(void);
/* 1 on a live client session (src/game damage hook, GE_ONLINE only): the
 * server's STATE is the only source of the client's health/death. */
int  netplayClientSuppressLocalDamage(void);
int  netplayIsHost(void);
/* R4 (D1091): the current stage announce's syncid (host). */
u64  netplayStageSyncId(void);

/* Session teardown (disconnect detection runs this mid-game from the
 * frame tick; a mid-stage disconnect keeps the local game running with
 * the net seat neutral). */
void netplayDeactivate(const char *why);

/* ---------------------------------------------------------------------
 * The netplay-side view of the input layer (port/src/input.c, defined
 * under GE_ONLINE).
 * ------------------------------------------------------------------- */

/* The input layer's mirror of the session flag (set from
 * netplayPreGame / netplayDeactivate). */
void inputNetSessionState(int active);

/* The fixed-point sample of the local seat 0 (input.c, sched thread,
 * written once per poll; the game-thread tick reads it — retrace
 * ordering). Defined under GE_ONLINE; the struct above is the shared
 * shape. */
void inputNetLocalSampleGet(struct netplaySample *out);

/* Server-side: inject the remote aim level into the PD aim hook for a
 * net seat (input.c; game thread writes, the hook reads on the game
 * thread). The value is already the hook's own unit (the client's hook
 * output) — the hook returns it directly, no aimRangeScale round-trip.
 * (0,0) means the client is not in PD-aim mode; the hook then falls
 * through to the stick path. */
void inputNetRemoteAimSet(int seat, f32 x, f32 y);

/* ---------------------------------------------------------------------
 * The game-thread frame tick.
 * ------------------------------------------------------------------- */

/* Called once per frame from the port's controller snapshot path
 * (libultra.c, game thread) while GE_ONLINE: polls ENet, runs the
 * disconnect detection (the session goes inert on a drop — the local
 * game keeps running with the net seat neutral), and maintains the
 * RAMROM playback-seam registration: registered while the session is
 * live and a stage is running (the game then reads the playback ring,
 * which the handler below fills), cleared otherwise. */
void netplayFrameHook(void);

/* The net seat's pad sample for the normal controller ring (seat 1):
 * the host fills it with the accumulated remote move; the client (and
 * the inert session) yield neutral-but-present. libultra.c applies it
 * over its snapshot while the session is live. */
void netplaySeat1Sample(void *out);   /* one OSContPad */

/* libultra.c: the GE_NETDEMO harness override — the scripted local
 * seat-0 pad. Applied inside the per-frame snapshot (game thread) over
 * the keyboard/pad result, before the ring push and before any mirror
 * copy (osContMirrorSampleGet copies at call time), so the scripted
 * input flows through the exact same fixed point as real input — the
 * local sim consumes it and the client's MOVE capture sees it. */
void netplayDemoSeat0Pad(u16 button, s8 stickX, s8 stickY);

/* The playback function netplayFrameHook() registers with the joy
 * layer while a stage is running (architecture note §3 seam): fills
 * this frame's controller ring (seat 0 = the local fixed point; seat 1
 * = the net sample on the host, neutral on the client; seats 2-3
 * absent) and runs the per-frame send/apply work. Returns the ring
 * slot index it wrote (the contplaybackfunc contract, src/joy.h;
 * registered with an explicit cast — the sample array is
 * struct contsample). */
s32  netplay_playback_handler(void *samples, s32 curlast);

/* libultra.c: the per-seat sample mirror — the same bytes the local
 * input path writes into the controller ring (osContGetReadData's
 * source). out must hold MAXCONTROLLERS OSContPad slots. */
void osContMirrorSampleGet(void *out);

/* net.c routing (P1): the payload handlers. The envelope (magic, kind,
 * declared length) is already validated by net.c's parser; the handler
 * bounds-checks its own payload and drops + logs on any violation
 * (parser law, architecture note §1.5). */
void netplayServerOnMove(const u8 *payload, u16 payloadLen);
/* R2 (D1078): tile ordinal helpers for the guard serializer (void* = StandTile*). */
u16   netplayTileOrdinal(void *tile);
void *netplayTileValidate(u16 ordinal, float x, float z, const char *what);
void netplayClientOnState(const u8 *payload, u16 payloadLen);
/* D1063: the respawn ucmd. netplayRespawnRequest() -- the client's dead
 * local player asks the server for a new life (reliable ch0, empty).
 * netplayServerEmitRespawnEvent() -- the server broadcasts "player
 * <playerIndex> is on a new life" (reliable ch0, [id]) after respawning
 * that player locally. The two _On* hooks below are the wire handlers
 * net.c dispatches to (server: REQ; client: EVT). */
void netplayRespawnRequest(void);
void netplayServerEmitRespawnEvent(s32 playerIndex);
void netplayServerOnRespawnReq(const u8 *payload, u16 payloadLen);
void netplayClientOnRespawnEvent(const u8 *payload, u16 payloadLen);
/* D1065 (P3): the stage-lifecycle sync. The host-side announce/end work
 * runs from netplayFrameHook (game thread); these two are the WIRE
 * handlers net.c dispatches to (client: STAGE_START / STAGE_END). */
void netplayClientOnStageStart(const u8 *payload, u16 payloadLen);
void netplayClientOnStageEnd(const u8 *payload, u16 payloadLen);
/* D1067: the SCORES wire handler (client). */
void netplayClientOnScores(const u8 *payload, u16 payloadLen);
/* D1065 (P3): the display names. netplayServerOnName / netplayClientOnNameHost
 * are the WIRE handlers net.c dispatches to; the getters return the local
 * and peer names ("" until the peer's arrives) for the logs and the future
 * UI surfaces. */
void netplayServerOnName(const u8 *payload, u16 payloadLen);
void netplayClientOnNameHost(const u8 *payload, u16 payloadLen);
const char *netplayLocalName(void);
const char *netplayPeerName(void);

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_NETPLAY_H */
