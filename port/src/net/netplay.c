/*
 * D1056: co-op netplay P1 — the session, the per-frame input relay, the
 * server sim of the remote player.
 *
 * The design (and the threading / sanitizer laws) is in
 * port/include/net/netplay.h. In one paragraph: the pre-game session
 * (GE_NET_HOST / GE_NET_JOIN) is established on the main thread over the
 * P0 transport; from the first frame the game thread owns everything,
 * driven by the RAMROM playback-hook seam (joySetPlaybackFunc +
 * joySetContDataIndex, the seam the RAMROM demo replay uses). While a
 * stage runs the game reads the playback ring, which
 * netplay_playback_handler() fills each frame (seat 0 = the
 * local fixed point from the input layer; seat 1 = the sanitized remote
 * move on the host, neutral on the client); the client delta-encodes its
 * fixed-point sample and sends it as a MOVE (unreliable ch1); the host
 * applies the remote move (pads + camera + crouch + the aim-hook
 * injection) and publishes the server-recorded player state as a STATE
 * (unreliable ch1); the client interpolates the STATE ~3 ticks (snap on
 * a large delta — the port-net bwalkUpdateRemote pattern) into the
 * player structs. Every peer byte is bounds-checked; every peer float is
 * clamped idempotently; a malformed packet is dropped + logged and the
 * session keeps living.
 */

#include <PR/ultratypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "platform.h"
#include "port_math.h"   /* fabsf (the real system math decls) */
#include "system.h"
#include "video.h"
#include "romdata.h"
#include "net/net.h"
#include "net/sha256.h"
#include "net/netplay.h"
#include "net/netmenu.h"
#include "net/coopmode.h"   /* D1073: the co-op GAME MODE predicate */
#include "net/coopdoor.h"   /* D1076 (R1) */
#include "net/nethash.h"    /* D1073: GE_NETHASH */
#include "net/netchr.h"     /* R2 (D1078): guard snapshot hooks */
#include "net/netobj.h"     /* R3 (D1084): object snapshot hooks */

#include "random.h"        /* D1079: randomGetNext / randomSetSeed (the stage RNG sync) */
#include "front.h"         /* D1067: the MP start state (gamemode, selected_stage, ...) */
#include "mpstages.h"      /* D1067: mpStagesTable (stage id -> table index) */
#include "mpmenu.h"        /* D1070: mpCalculateAwards, g_gameOverFlag */
#include "joy.h"           /* the playback seam: struct contsample, CONTSAMPLE_LEN */
#include "player.h"        /* g_playerPointers, getPlayerCount */
#include "bondview.h"      /* struct player (the net-applied fields) */
#include "bondconstants.h" /* the CROUCH enum, GUNRIGHT */
#include "stan.h"          /* stanFindTileBelowPos, the within-tile test */
#include "enet/enet.h"     /* enet_time_get (the wait-loop clock) */

/* D38: <string.h> resolves to the decomp stub (no memcpy/strrchr); declare
 * the host helpers the file actually needs, the way net.c does. */
extern void *memcpy(void *to, const void *from, unsigned long long n);
extern void *memset(void *s, int c, unsigned long long n);
extern char *strrchr(const char *s, int c);

/* <stdlib.h>/<stdio.h> define the errno macro; OSContPad has a field
 * literally named `errno` (libultra.c does the same push/undef around its
 * g_contPad block). netplay.c never uses the C errno variable, so the
 * push/undef spans the whole file. */
#pragma push_macro("errno")
#undef errno

/* The stage-in gate (the input.c convention): a running stage, or the
 * pre-loop state the stage load passes through (MENU_INVALID). */
/* current_menu: front.h (MENU) */
#define NP_MENU_RUN_STAGE   11
#define NP_MENU_INVALID     (-1)
static int npInStage(void)
{
    return current_menu == NP_MENU_RUN_STAGE || current_menu == NP_MENU_INVALID;
}

/* D1065 (P3): the game-side symbols the stage-lifecycle sync + the gate
 * harness touch (all read/written on the game thread, the thread that
 * normally owns them). g_gameOverFlag: the match-end flag -- every end
 * path (the timeout crossing, the kill limit, YOLT) runs through
 * mpCalculateAwards(), which sets it, so the host's 0->nonzero edge is
 * the server-authoritative end. g_MpTime / g_MpPoint: the MP end limits
 * -- the client zeros them every frame so its local end evaluation never
 * fires (the host's STAGE_END is the only end); the gate harness
 * shortens the host's g_MpTime so the game's own timeout end falls
 * inside an acceptance run. g_StageNum: the loaded stage's LEVELID (the
 * stageId the host announces). bossRunTitleStage: the game's own stage
 * switch, used when the client returns to title on STAGE_END. */
extern s32 g_gameOverFlag;               /* src/game/mpmenu.c */
extern s32 g_StageNum;                   /* src/boss.c */
extern s32 g_MpTime;                     /* src/game/lv.c (frames; 0 = off) */
extern s32 g_MpPoint;                    /* src/game/lv.c (kills; 0 = off) */
extern s32 D_80048394;                   /* src/game/lv.c (accumulated MP ticks) */
extern void bossRunTitleStage(void);     /* src/boss.c */
extern stagesetup g_CurrentSetup;       /* src/game/chrai.h (the loaded stage setup: the full pad list) */
extern void mp_respawn_handler(void);   /* src/game/bondview2.c (the faithful campaign respawn, run under set_cur_player) */

/* D1074: the stage tile table (tile identity on the wire). The walk is
 * stanBuildRoomData (src/game/stan.c:284-320) verbatim: start at
 * stan_prefix->ptr_firstroom, loop while (*(u32 *)tile), advance with
 * list_of_tilesizes[tile->tail.hdrTail.pointCount & 0xf]. Both globals
 * are non-static in stan.c (stan_prefix: stan.c:39, list_of_tilesizes:
 * stan.c:96); the struct definition mirrors stan.c's (stanfile s32 +
 * ptr_firstroom StandTile*) -- stan.c owns it, the port side mirrors the
 * layout and never edits the game file. Tiles are in increasing address
 * order, so the ordinal is a binary search. The table is rebuilt when
 * stan_prefix changes (stage load) and freed at stage end; a stage with
 * more than 65534 tiles cannot be covered by the u16 ordinal (logged;
 * those stages send 0xFFFF = no tile identity). */
struct StanPrefixRecord {
    s32 stanfile;
    StandTile *ptr_firstroom;
};
extern struct StanPrefixRecord *stan_prefix;   /* src/game/stan.c */
extern u8 list_of_tilesizes[];                 /* src/game/stan.c */

#define NP_TILE_NONE 0xFFFF   /* wire: no tile / not found */
static StandTile **s_tiles = NULL;
static u32  s_tilesCap = 0;   /* table entries (capped at 65534) */
static int  s_tilesValid = 0;
static struct StanPrefixRecord *s_tilesPrefix = NULL;

static void npTileTableFree(void)
{
    free(s_tiles);
    s_tiles = NULL;
    s_tilesCap = 0;
    s_tilesValid = 0;
    s_tilesPrefix = NULL;
}

static void npTileTableRebuild(void)
{
    StandTile *tile;

    npTileTableFree();
    if (stan_prefix == NULL || stan_prefix->ptr_firstroom == NULL)
        return;
    s_tilesPrefix = stan_prefix;
    tile = stan_prefix->ptr_firstroom;
    while (*(u32 *)tile) {
        s_tilesCap++;
        tile = (StandTile *)((u8 *)tile + list_of_tilesizes[tile->tail.hdrTail.pointCount & 0xf]);
    }
    if (s_tilesCap > 65534) {
        sysLogPrintf(LOG_WARNING,
            "NETTILE: stage has %u stan tiles (> 65534) -- the u16 ordinal "
            "cannot cover them; tile identity is sent as 0xFFFF (none)",
            (unsigned)s_tilesCap);
        s_tilesCap = 65534;
    }
    if (s_tilesCap == 0) {
        s_tilesValid = 1;
        return;
    }
    s_tiles = (StandTile **)malloc((size_t)s_tilesCap * sizeof(StandTile *));
    if (s_tiles == NULL) {
        sysLogPrintf(LOG_WARNING, "NETTILE: tile table allocation failed (%u tiles)", (unsigned)s_tilesCap);
        s_tilesCap = 0;
        return;
    }
    {
        u32 i = 0;
        tile = stan_prefix->ptr_firstroom;
        while (i < s_tilesCap && *(u32 *)tile) {
            s_tiles[i++] = tile;
            tile = (StandTile *)((u8 *)tile + list_of_tilesizes[tile->tail.hdrTail.pointCount & 0xf]);
        }
    }
    s_tilesValid = 1;
    sysLogPrintf(LOG_NOTE,
        "NETTILE: tile table built for the current stage: %u tiles (prefix %p)",
        (unsigned)s_tilesCap, (void *)s_tilesPrefix);
}

static void npTileTableEnsure(void)
{
    /* D1074 fix: in the front end stan_prefix still points at the last
     * stage's freed stan data (a client whose stage launch failed, then lost
     * the host, walked it and faulted), so never build or walk it there. */
    if (g_StageNum == LEVELID_TITLE) {
        if (s_tilesValid || s_tiles != NULL)
            npTileTableFree();
        return;
    }
    if (s_tilesValid && s_tilesPrefix == stan_prefix)
        return;
    npTileTableRebuild();
}

/* Pointer -> ordinal. Binary search (tiles are in increasing address
 * order); 0xFFFF when absent (NULL, no table, or past the u16 cap). */
static u16 npTileOrdinal(StandTile *t)
{
    u32 lo, hi;

    npTileTableEnsure();
    if (t == NULL || !s_tilesValid)
        return NP_TILE_NONE;
    lo = 0;
    hi = s_tilesCap;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (s_tiles[mid] < t)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < s_tilesCap && s_tiles[lo] == t)
        return (u16)lo;
    return NP_TILE_NONE;
}

/* Ordinal -> tile. NULL for 0xFFFF / out of range / no table. */
static StandTile *npTileByOrdinal(u16 ord)
{
    npTileTableEnsure();
    if (ord == NP_TILE_NONE || !s_tilesValid || ord >= s_tilesCap)
        return NULL;
    return s_tiles[ord];
}

/* D1074 wire validation (parser law): the ordinal is in range AND the
 * within-tile bounds test holds for the target point. A failed check
 * drops the tile identity (logged) -- the caller falls back to the
 * search; never a trap. NULL (no hint) is the no-identity case. */
static StandTile *npTileValidateHint(u16 ord, f32 x, f32 z, const char *what)
{
    StandTile *t;

    if (ord == NP_TILE_NONE)
        return NULL;
    t = npTileByOrdinal(ord);
    if (t == NULL) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping tile ordinal %u from %s (no such tile in the %u-tile "
            "table; malformed; search fallback, session kept)",
            (unsigned)ord, what, (unsigned)s_tilesCap);
        return NULL;
    }
    if (!stanTestPointWithinTileBoundsMaybe(t, x, z)) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping tile ordinal %u from %s: the within-tile bounds test "
            "fails at (%.1f, %.1f) (search fallback, session kept)",
            (unsigned)ord, what, (double)x, (double)z);
        return NULL;
    }
    return t;
}

/* R2 (D1078): public wrappers for the guard serializer (netchr.c). */
u16 netplayTileOrdinal(void *tile)
{
    return npTileOrdinal((StandTile *)tile);
}

void *netplayTileValidate(u16 ordinal, float x, float z, const char *what)
{
    return npTileValidateHint(ordinal, x, z, what);
}

/* GE_NETTILECHECK=1: at stage load, walk every tile and assert the
 * ordinal round-trip ordinal(s_tiles[i]) == i. Logs the count + pass/fail. */
static void npTileCheckRun(void)
{
    u32 i;
    int ok = 1;

    npTileTableEnsure();
    for (i = 0; i < s_tilesCap; i++)
        if (npTileOrdinal(s_tiles[i]) != (u16)i)
            {
                ok = 0;
                sysLogPrintf(LOG_WARNING, "NETTILECHECK: FAIL at tile %u (ordinal %u)",
                             (unsigned)i, (unsigned)npTileOrdinal(s_tiles[i]));
                break;
            }
    sysLogPrintf(ok ? LOG_NOTE : LOG_WARNING,
        "NETTILECHECK: stage %d: %u tiles, ordinal identity %s",
        (int)g_StageNum, (unsigned)s_tilesCap, ok ? "PASS" : "FAIL");
}

/* The STATE per-player entry, sanitized (30 wire bytes, see
 * npStateDecode). D1074: bytes 28..30 carry the sender's current_tile_ptr
 * as a u16 ordinal (NP_TILE_NONE = 0xFFFF = none / not found). */
struct npState {
    u8   id;
    u8   flags;        /* NET_STATE_* bits */
    f32  pos[3];
    f32  yaw;
    f32  pitch;
    f32  health;
    u16  weapon;
    u16  tile;         /* D1074: tile ordinal (0xFFFF = none) */
};
#define NP_STATE_SIZE 30

/* ------------------------------------------------------------------ */
/* state                                                               */
/* ------------------------------------------------------------------ */

enum { NP_ROLE_NONE = 0, NP_ROLE_HOST, NP_ROLE_CLIENT };
static int   s_role = NP_ROLE_NONE;
static int   s_active = 0;

/* Wire sequence numbers (monotonic mod 65536, per side per session). */
static u16   s_moveSeq = 0;    /* client: the last SENT move's seq */
static u16   s_stateSeq = 0;   /* host: the last published state's seq */

/* The client's last-sent move (the delta-compression base; holds
 * sanitized values only). */
static struct netplaySample s_lastSent;

/* The host's accumulated remote move (the decoder commits to it
 * atomically — a truncated/malformed MOVE is dropped as a whole). */
static struct netplaySample s_remote;
static int   s_remoteHave = 0;

/* GE_NETAUTH (default ON; =0 restores the pre-authority behavior
 * exactly): the client's own movement is client-authoritative -- its
 * sim's collision-correct position is sent in MOVE and the host pins
 * the remote seat to it (validated). */
static int   s_netauth = 1;
static int   s_remotePosFresh = 0;    /* host: a POS arrived, not yet validated */
static u16   s_remotePosSeq = 0;      /* host: seq of the last POS taken */
static int   s_remotePosSeqHave = 0;
static f32   s_authPos[3];            /* host: the last ACCEPTED client position */
static int   s_authHave = 0;
static u32   s_authAge = 0;           /* host: frames since the last accepted POS */
static u32   s_authFramesSince = 0;   /* host: frames since the last POS arrival (speed cap window) */
static int   s_authHold = 0;          /* host: frames to ignore POS (just respawned the seat) */
static int   s_authRejectLogged = 0;
/* D1164 (lane #2 F6): one capped log for a STATE weapon id outside ITEM_IDS. */
static int   s_weaponRejectLogged = 0;
static u32   s_authRejects = 0;
static f32   s_authMaxSpeed = 0.0f;   /* host: max accepted units/frame (tuning evidence) */
static StandTile *s_authTileHint = NULL; /* D1074: host: the validated tile of the last ACCEPTED client POS */
static u32   s_sendKeyCount = 0;      /* client: frames since the last full keyframe */
static int   s_ownSnap = 1;           /* client: snap the own player to the next STATE record */
static int   s_posSuppress = 0;       /* client: frames to omit POS after a respawn snap */

/* D1074 harness (inert unless the env flags are set): GE_NETTILECHECK=1
 * runs the ordinal round-trip walk at stage load; GE_NETTILEBAD=1 fires
 * one corrupted tile ordinal per side (the host corrupts one STATE entry,
 * the client sends one MOVE whose POS tile is 65534 -- always >= the
 * tile count) so the receiver's drop + search-fallback path is exercised
 * end to end. */
static int   s_tileCheck = 0;
static int   s_tileBad = 0;
static int   s_tileBadHostFired = 0;
static int   s_tileBadClientFired = 0;

/* GE_NETTRACE=<N>: one greppable divergence line per player every N
 * in-stage frames (0 = off). */
static int   s_traceN = 0;
static u32   s_traceFrame = 0;
static u32   s_moveRxFrame = 0;       /* host: trace frame of the last MOVE */
static u32   s_moveRxCount = 0;
static u32   s_moveSeqGaps = 0;
static u16   s_moveLastSeq = 0;
static int   s_moveLastSeqHave = 0;
static u32   s_corrCount = 0;         /* client: nonzero own-player corrections */
static f32   s_traceCorr[NET_PLAYER_CAPACITY];   /* client: distance npRelocate moved the seat this frame */
static f32   s_traceGap[NET_PLAYER_CAPACITY];    /* client: |host record - local| (xz) */
static f32   s_traceRec[NET_PLAYER_CAPACITY][3]; /* client: the host record used */

/* 1 while this session owns the RAMROM playback seam (netplayFrameHook
 * registers/clears it). */
static int   s_seamOn = 0;

/* The client's STATE ring: per player, 8 (seq, state) slots; the
 * interpolation target is ~2 seqs behind the latest (the ~3-tick
 * interpolation delay; a loss falls back to the latest). */
struct npEntry {
    u16 seq;
    struct npState st;
    int used;
};
static struct npEntry s_ring[NET_PLAYER_CAPACITY][8];
static u16  s_latest[NET_PLAYER_CAPACITY];
static int  s_have[NET_PLAYER_CAPACITY];

/* ------------------------------------------------------------------ */
/* test harness (the D1056 gate: GE_NETDEMO / GE_NETSAN /              */
/* GE_NETSAN_NAME — inert unless the env flags are set; the faithful   */
/* and the normal online builds never take these paths)                */
/* ------------------------------------------------------------------ */

/* GE_NETDEMO=1: scripted synthetic seat moves at the fixed point (the
 * D1056 gate A: two machines, one real netplay session, both seats
 * driven by a deterministic script so a headless 2P run can prove the
 * relay end to end — movement on the wire, server-side damage to the
 * local player with shooter attribution). */
static int   s_demoOn = 0;
static u32   s_demoFrame = 0;      /* in-stage frame counter (demo mode) */
static int   s_demoWalk2 = 0;
static u32   s_pairBucket = 0xFFFFFFFFu;   /* D1076: NETPAIR bucket (reset per stage) */
/* D1076 (R1 piece 0) GE_NETDEMO_USE=1: the door-capable route harness. When the
 * scripted walk is commanded but the seat makes < 20 units of progress over 60
 * frames, press USE (B) for 6 frames from where it stands, then stand still for
 * a 300-frame cooldown so a mechanical door opens fully, then resume. No
 * pathfinding. Logs NETUSE lines (presses, room changes). */
static int   s_demoUse = 0;
static u32   s_useWinF = 0;
static f32   s_useWinPos[2];
static u32   s_usePressUntil = 0;
static u32   s_useCoolUntil = 0;
static u32   s_usePresses = 0;
static int   s_useRoom = -2;
static f32   s_useYawOff = 0.0f;     /* added to the scripted walk yaw */
static f32   s_useBaseYaw = 0.0f;    /* this frame's scripted yaw before the offset */
static int   s_useTurnSign = 1;
static int   s_useMode = 0;          /* 0 walk, 1 turn, 2 press, 3 cooldown */
static u32   s_useModeF = 0;
static f32   s_useFace = 0.0f;
static int   s_useDoor = -1, s_useState0 = 0, s_useOnscr = 0;
static u32   s_usePressOpened = 0;
#define NP_PAD_B 0x4000
#define NP_USE_WINDOW 60u
#define NP_USE_MINMOVE 20.0f
#define NP_USE_PRESS 6u
#define NP_USE_COOLDOWN 300u
/* D1070 GE_NETVISWARP=1 (both sides): the render-truth test. At in-stage
 * frame NP_VW_WARP the HOST moves the client's seat next to its own player
 * (through the respawn-style hold, so the POS validator and the client's
 * snap treat it like a spawn); frames NP_VW_FROM..NP_VW_TO both scripted
 * seats stand and aim at each other, so the remote body MUST be on screen
 * in that window (the matrix asserts it). Stage geometry/spawn distance
 * (Cradle spawns ~18000 units apart) otherwise makes "never in view" the
 * normal outcome of a walking session. */
static int   s_visWarp = 0;
/* D1070 match-end flow. s_endApplied: this side has entered the game's own
 * end-of-match path for the current stage (client: STAGE_END received or the
 * local pause-menu exit). s_endTest (GE_NETENDTEST=<stage frame>, both sides;
 * GE_NETENDWHO=client picks the quitter): scripted end through the pause
 * menu's own Exit-confirm branch, then auto-press A on the results screen. */
static int   s_endApplied = 0;
static int   s_endPending = 0;
static int   s_endLogged = 0;
static u32   s_endResultsFrame = 0;
static int   s_endTest = 0;
static int   s_endClientQuits = 0;
static int   s_endHadSession = 0;
static int   s_endPrevInStage = 0;
#define NP_PAD_A 0x8000
#define NP_VW_WARP 200
#define NP_VW_FROM 330
#define NP_VW_TO   600
static int   s_demoWalk = 0;       /* GE_NETDEMO=walk (divergence test script) */
static f32   s_prevHealth = 0.0f;  /* host: the local player's last health */
static int   s_prevHealthHave = 0;
static u16   s_lastFireSeq = 0;    /* last remote MOVE with the fire bit */
static u32   s_lastFireFrame = 0;
static f32   s_lastFireCam[2];     /* that MOVE's (clamped) camera */
static f32   s_remotePos100[3];    /* the remote player's pos 100 frames ago */
static int   s_remotePos100Have = 0;

/* ------------------------------------------------------------------ */
/* D1065 (P3): player display names + the stage-lifecycle sync         */
/* ------------------------------------------------------------------ */

/* The display names (the D1054 Q6 "fixed Bond" ruling: the v1 sync
 * scope is the player name only -- body/head/outfit are server-fixed
 * from the stage, and there are no per-player model sync messages).
 * Each machine carries a display name -- the GE_NET_NAME env var
 * (sanitized like every peer/user string: non-printable and non-ASCII
 * bytes clamped to '?', length-capped) or the seat default ("Player 1"
 * = the host seat, "Player 2" = the client seat; the game's own
 * human-facing 1-based numbering) -- and sends it once at session start
 * (NET_MSG_NAME / NET_MSG_NAME_HOST, reliable ch0, the fixed 24-byte
 * ASCII field). The game has no MP player-name field of its own
 * (players are numbered), so the name is netplay-layer identity: it is
 * logged at the exchange and exposed through the getters for the future
 * UI surfaces (kill feed / death screen, v2+). */
static char  s_localName[NP_NAME_WIRE_SIZE];
static char  s_peerName[NP_NAME_WIRE_SIZE];  /* "" until the peer's arrives */
static int   s_nameSent = 0;

/* Host-side stage sync: the syncid is a 64-bit per-stage sequence owned
 * by the host -- it increments per announced stage, and the client
 * stores it from STAGE_START and matches it against STAGE_END (a
 * mismatch is a stale/foreign end). */
static u64   s_stageSeq = 0;
static int   s_stageAnnounced = 0; /* STAGE_START sent for this stage + peer */
static s32   s_announcedStage = -1;/* the stageId the last announce covered */
static int   s_matchEndSent = 0;   /* STAGE_END sent for this stage */
static s32   s_prevGameOver = 0;   /* the host's g_gameOverFlag, last frame */

/* Client-side stage sync. */
static u64   s_clientSyncId = 0;
static int   s_clientHaveSync = 0;

/* D1079: the client follows the host's stage. s_followPending: leave the
 * current stage (bossSetLoadedStage(TITLE), the game's own exit) and, when
 * s_followStage >= 0, launch that stage from the front end. The host re-sends
 * STAGE_START about once a second as a beacon (same syncid); a client that
 * missed the real announce, or is in a different stage, converges. */
extern s32 g_MainStageNum;                  /* src/boss.c: >= 0 while a stage switch is queued */
extern void bossSetLoadedStage(LEVELID stage);
static int   s_followPending = 0;
static s32   s_followStage = -1;
static int   s_followExitIssued = 0;
static int   s_followSettle = 0;
static int   s_hostTitleBeacons = 0;        /* consecutive "host is in the front end" beacons */

/* D1169: the front-end launch latch. D1164 landed a rate cap (one launch request
 * per second) and D1166's storm probe measured what a rate cap does not cover:
 * a legal second request for a stage this side is already loading runs a second
 * npStartMpStage over the half-loaded one, and the client stops rendering —
 * `kernel heartbeat: no frame rendered for 8016 ms (frames=229)` with the follow
 * path mid-`launching co-op stage 9`. So the gate is idempotence, not rate:
 * a launch already in flight for this stage, or a stage this side is already in,
 * is not a launch request. The rate cap stays as the backstop for a host that
 * legitimately changes stages fast. */
static u32   s_launchGateLastMs = 0;
static s32   s_launchGatePendingStage = -1;  /* requested, not yet entered */
static u32   s_launchGatePendingMs = 0;
#define NP_LAUNCH_PENDING_MS 20000u          /* longer than the slowest stage load */
/* D1169 (2): what this side last actually started loading, through either
 * launch path, plus when. The latch above names a request not yet entered;
 * this names the load that is running, and the follow path must not tear that
 * down (the measured hang does exactly that). The guard is time-bounded by the
 * same NP_LAUNCH_PENDING_MS window the latch uses: past the window the load has
 * either settled or failed, and a follow is a follow again. */
static s32   s_launchRunningStage = -1;
static u32   s_launchRunningMs = 0;
static u32   s_beaconFrame = 0;             /* host: frames since the last beacon */
static int   s_hostEverAnnounced = 0;
/* D1079 RNG sync: the host picks a seed when its stage load reaches
 * bodiesReset (netCoopStageSeedRng, called from src/game/lv.c); it rides
 * STAGE_START; the client applies it at the same point of its own load, so the
 * random body/head choices of the setup guards match. 0 = none. */
static u32   s_hostSeed = 0;       /* the seed the last/next announce carries */
static int   s_hostSeedPending = 0;/* announced before this side's load ran: the load must use s_hostSeed */
static u32   s_hostLoads = 0;      /* stage loads that reached the seed hook */
static u32   s_hostLoadsAnnounced = 0;
static u32   s_cliSeed = 0;

/* GE_NETGATE_TIME=<frames> (host only, gate harness): shorten the host's
 * MP time limit at stage-live so the game's own timeout end (the
 * g_MpTime crossing in the MP manage loop -> mpCalculateAwards(FALSE)
 * -> g_gameOverFlag) falls inside an acceptance run. Inert unless set. */
static s32   s_gateTime = 0;
static int   s_gateTimeHave = 0;

/* D1067: GE_NETKILLTEST=<in-stage frame> (host harness): one real kill
 * of the remote seat, so the SCORES sync has a change to carry. */
static s32  s_killTestFrame = -1;    /* GE_NETKILLTEST=<in-stage frame> (host harness) */
static u32  s_killTestTick = 0;
static int  s_killTestDone = 0;

/* D1068: GE_NETRESPTEST=<in-stage frame> (host harness, inert unless set):
 * the repeated death/respawn script (host kills the client seat, the
 * client seat kills the host seat, x3 each) with an automatic respawn
 * press (A held on a dead local seat, both sides -- the host's seat 1
 * gets it over the wire like a real press). GE_NETTRACE or this flag
 * turns the RSP-* per-player transition/periodic lines on. */
static s32  s_respTestFrame = -1;
static u32  s_respTestTick = 0;
static int  s_respStep = 0;          /* 0..11 = kills issued, 12 = done */
static u32  s_respWait = 0;
static int  s_respOn = 0;            /* RSP-* logging on */
static int  s_respPress = 0;         /* auto respawn press on */

/* GE_NETSAN=1: malformed-float injection (the D1056 gate B): the client
 * sends two bad MOVEs (an out-of-range float, then NaN) plus one good
 * MOVE with a marker camera (123.456 degrees — the host logs it as
 * proof the session kept applying packets after the sanitize burst);
 * the host corrupts one pos field of the first STATE the same way. */
static int   s_sanOn = 0;
static int   s_sanFired = 0;       /* client: the bad MOVEs are sent */
static int   s_sanStateFired = 0;  /* host: the bad STATE is published */

/* GE_NETSAN_NAME=1: the client joins with non-ASCII identity bytes —
 * the server must sanitize (ASCII-clamp) and refuse with a clean
 * ASCII reason (the F6 class). */
static int   s_sanNameOn = 0;

/* The pad bits the script uses (the input.c GE_CONT_* table; the Z
 * trigger is IA_FIRE and the default GE control's forward stick is
 * +STICK_MAX on Y). */
#define NP_PAD_FIRE   0x2000   /* Z trigger */
#define NP_PAD_CUP    0x0008   /* C-up (CONT_E = U_CBUTTONS): the SOLITARE/GOODNIGHT walk input (D1057) */
#define NP_STICK_FWD  80       /* input.c's STICK_MAX */
#define NP_PI         3.14159265358979323846
#define NP_SAN_MARKER_CAM_YAW 123.456f

/* ------------------------------------------------------------------ */
/* small wire helpers (big-endian on the wire, host order in the head) */
/* ------------------------------------------------------------------ */

static void npF32BEout(u8 *out, f32 v)
{
    u32 u;
    memcpy(&u, &v, 4);
    u = ((u << 24) & 0xff000000) | ((u << 8) & 0x00ff0000) |
        ((u >> 8) & 0x0000ff00) | ((u >> 24) & 0x000000ff);
    memcpy(out, &u, 4);
}

static f32 npF32BEin(const u8 *p)
{
    u32 u = ((u32)p[0] << 24) | ((u32)p[1] << 16) |
            ((u32)p[2] << 8)  |  (u32)p[3];
    f32 v;
    memcpy(&v, &u, 4);
    return v;
}

/*
 * The sanitizer law in one place (architecture note §8, the F15 class):
 * a peer float is clamped IDEMPOTENTLY — a NaN/inf maps to the low bound
 * (a NaN fails every comparison, so this never loops or traps, unlike
 * the `while (v >= 360) v -= 360` freeze), and a value already in range
 * passes through unchanged. Clamping the result of a clamp yields the
 * same value.
 */
static f32 npClampF(f32 v, f32 lo, f32 hi)
{
    if (!(v >= lo))
        return lo;
    if (v > hi)
        return hi;
    return v;
}

/* ------------------------------------------------------------------ */
/* the pre-game session (owning thread = the pre-game main thread)     */
/* ------------------------------------------------------------------ */

/* The local file-level ROM identity — the same construction the
 * GE_NETPROBE probe uses (region string + base ROM file name + size +
 * sha256; the cart image is audio-byte-swapped in place, so the hash
 * comes from the file on disk, not the mapped bytes). */
static int npLocalIdentity(struct netRomIdentity *out)
{
    char rel[1024];
    if (!romdataResolveBasePath(rel, sizeof(rel))) {
        sysLogPrintf(LOG_ERROR, "netplay: no base ROM found (is data/ "
                    "present?); cannot build a ROM identity");
        return -1;
    }
    {
        const char *base = rel;
        const char *s;
        if ((s = strrchr(rel, '/')) && s + 1 > base)
            base = s + 1;
        if ((s = strrchr(rel, '\\')) && s + 1 > base)
            base = s + 1;
        snprintf(out->region, sizeof(out->region), "%.*s",
                 (int)sizeof(out->region) - 1, GE007_ROMID);
        snprintf(out->romName, sizeof(out->romName), "%.*s",
                 (int)sizeof(out->romName) - 1, base);
    }
    out->size = romdataGetRomSize();
    {
        /* sysResolvePath returns one static buffer; copy it out now. */
        char abs[1024];
        snprintf(abs, sizeof(abs), "%s", sysResolvePath(rel));
        if (netSha256File(abs, out->sha256) != 0) {
            sysLogPrintf(LOG_ERROR, "netplay: cannot hash %s", abs);
            return -1;
        }
    }
    {
        char h[65];
        netSha256Hex(out->sha256, h);
        sysLogPrintf(LOG_NOTE,
            "netplay: local ROM identity region=%s file=%.80s size=%lu "
            "sha256=%s", out->region, out->romName,
            (unsigned long)out->size, h);
    }
    return 0;
}

/* The idempotent clamp + a log when the clamp actually changed the
 * value (the GE_NETSAN gate evidence; silent in normal play — an
 * in-range value passes through bit-identical and never logs). */
static f32 npClampLogF(f32 raw, f32 lo, f32 hi, const char *what)
{
    f32 v = npClampF(raw, lo, hi);
    if (v != raw) {
        sysLogPrintf(LOG_WARNING,
            "NET-SAN: sanitized %s: %g -> %g (clamped, session kept)",
            what, (double)raw, (double)v);
    }
    return v;
}

static int npEnvFlag(const char *name)
{
    const char *v = getenv(name);
    return (v && *v && strcmp(v, "0") != 0) ? 1 : 0;
}

static u16 npPortFromEnv(void)
{
    const char *p = getenv("GE_NET_PORT");
    u16 port = NET_DEFAULT_PORT;
    if (p && *p) {
        long n = strtol(p, NULL, 10);
        if (n >= 1 && n <= 65535)
            port = (u16)n;
        else
            sysLogPrintf(LOG_WARNING, "netplay: bad GE_NET_PORT '%s' "
                        "(using %u)", p, (unsigned)NET_DEFAULT_PORT);
    }
    return port;
}

/* ------------------------------------------------------------------ */
/* D1067: the session start -- one non-blocking path for the env vars  */
/* (netplayPreGame) and the in-game UI (netplayStartHost/StartJoin).   */
/* ------------------------------------------------------------------ */

enum { NP_PEND_NONE = 0, NP_PEND_HOST, NP_PEND_JOIN };
static int   s_pend = NP_PEND_NONE;
static u32   s_pendStart = 0;             /* enet_time_get() at the start */
static u16   s_pendPort = 0;
static char  s_pendAddr[128];
static char  s_statusMsg[160] = "";        /* the last human-readable outcome */
static const char *s_startVia = "ui";     /* "env" | "ui": log evidence */

static void npSetStatus(const char *fmt, const char *a, unsigned b)
{
    snprintf(s_statusMsg, sizeof(s_statusMsg), fmt, a ? a : "", b);
}

/* The env-gated test harness flags + the local display name. Called by
 * both start paths; every env var is inert unless set. `uiName` is the
 * configured name (GE_NET_NAME overrides it, the seat default fills a
 * blank). */
static void npSessionInit(int isHost, const char *uiName)
{
    s_demoOn = npEnvFlag("GE_NETDEMO");
    {
        /* GE_NETDEMO=walk: the divergence-test script (client walks
         * continuously with periodic turns, host stands). */
        const char *dv = getenv("GE_NETDEMO");
        s_demoWalk = (dv && (strcmp(dv, "walk") == 0 || strcmp(dv, "walk2") == 0));
        s_demoWalk2 = (dv && strcmp(dv, "walk2") == 0);   /* both seats walk (mirror-anim test) */
        s_demoUse = npEnvFlag("GE_NETDEMO_USE");          /* D1076 (R1 piece 0) */
        s_visWarp = npEnvFlag("GE_NETVISWARP");
        {
            const char *et = getenv("GE_NETENDTEST"), *ew = getenv("GE_NETENDWHO");
            s_endTest = (et && *et) ? atoi(et) : 0;
            s_endClientQuits = (ew && strcmp(ew, "client") == 0);
        }
    }
    s_sanOn = npEnvFlag("GE_NETSAN");
    s_tileCheck = npEnvFlag("GE_NETTILECHECK");   /* D1074 */
    s_tileBad = npEnvFlag("GE_NETTILEBAD");       /* D1074 */
    {
        const char *na = getenv("GE_NETAUTH");
        s_netauth = !(na && *na && strcmp(na, "0") == 0);
        const char *nt = getenv("GE_NETTRACE");
        s_traceN = (nt && *nt) ? atoi(nt) : 0;
        if (s_traceN < 0) s_traceN = 0;
        sysLogPrintf(LOG_NOTE, "netplay: GE_NETAUTH=%d GE_NETTRACE=%d",
                     s_netauth, s_traceN);
        {
            const char *rt = getenv("GE_NETRESPTEST");
            s_respPress = (rt && rt[0]) ? 1 : 0;
            s_respOn = (s_traceN > 0 || s_respPress) ? 1 : 0;
        }
    }
    s_sanNameOn = npEnvFlag("GE_NETSAN_NAME");

    /* D1065: the local display name -- GE_NET_NAME=<name> (sanitized),
     * else the configured name, else the seat default. */
    {
        const char *nm = getenv("GE_NET_NAME");
        char local[NP_NAME_WIRE_SIZE];
        size_t i;
        int bad = 0;
        if (!(nm && nm[0]))
            nm = (uiName && uiName[0]) ? uiName : NULL;
        if (nm) {
            for (i = 0; i + 1 < sizeof(local) && nm[i] != 0; i++) {
                u8 c = (u8)nm[i];
                if (c < 0x20 || c >= 0x7f) { c = '?'; bad++; }
                local[i] = (char)c;
            }
            local[i] = 0;
        } else if (isHost) {
            snprintf(local, sizeof(local), "Player 1");
        } else {
            snprintf(local, sizeof(local), "Player 2");
        }
        memcpy(s_localName, local, sizeof(s_localName));
        if (bad > 0) {
            sysLogPrintf(LOG_WARNING,
                "netplay: display name sanitized: %d non-printable byte(s) "
                "clamped to '?' (display-only; the session is unaffected)",
                bad);
        }
        sysLogPrintf(LOG_NOTE, "netplay: local display name '%s'",
                     s_localName);
    }

    /* D1068: the repeated death/respawn harness (host drives the kills). */
    if (isHost) {
        const char *rt = getenv("GE_NETRESPTEST");
        if (rt && rt[0]) {
            s_respTestFrame = (s32)strtol(rt, NULL, 0);
            if (s_respTestFrame < 1)
                s_respTestFrame = 400;
            s_respTestTick = 0;
            s_respStep = 0;
            s_respWait = 0;
        }
    }

    /* D1067: the kill-sync harness (host only). */
    if (isHost) {
        const char *kt = getenv("GE_NETKILLTEST");
        if (kt && kt[0]) {
            s_killTestFrame = (s32)strtol(kt, NULL, 0);
            if (s_killTestFrame < 1)
                s_killTestFrame = 300;
            s_killTestTick = 0;
            s_killTestDone = 0;
        }
    }

    /* D1065: the gate's natural-end harness (host only). */
    if (isHost) {
        const char *g = getenv("GE_NETGATE_TIME");
        if (g && g[0]) {
            long v = strtol(g, NULL, 0);
            if (v > 0) {
                s_gateTime = (s32)v;
                sysLogPrintf(LOG_WARNING,
                    "netplay: GE_NETGATE_TIME=%ld — the host's MP time "
                    "limit is shortened to %ld frame(s) at stage live "
                    "(the gate's natural timeout end)", (long)v, (long)v);
            }
        }
    }
}

static void npGoLive(int role)
{
    s_role = role;
    s_active = 1;
    s_pend = NP_PEND_NONE;
    inputNetSessionState(1);
}

static void npPendFail(const char *why)
{
    sysLogPrintf(LOG_WARNING, "netplay: %s — no session", why);
    snprintf(s_statusMsg, sizeof(s_statusMsg), "%s", why);
    if (s_pend == NP_PEND_JOIN)
        netClientStop();
    netDeinit();
    s_pend = NP_PEND_NONE;
}

/* Start hosting: bind the port and wait (non-blocking) for a client with
 * the same ROM. The session goes live from netplayFrameHook (or the
 * pre-game wait loop) once the client's handshake is accepted. Returns 0
 * when the listen socket is up, -1 otherwise (status text set). */
int netplayStartHost(u16 port, const char *name)
{
    struct netRomIdentity id;

    if (s_active || s_pend != NP_PEND_NONE) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "a session is already running");
        return -1;
    }
    if (port == 0)
        port = NET_DEFAULT_PORT;
    npSessionInit(1, name);
    netCoopHostInit();     /* D1073: GE_NETCOOP / GE_NETCOOPDIFF (host only) */
    if (npLocalIdentity(&id) != 0) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "cannot read the ROM identity");
        return -1;
    }
    if (netInit() != 0) {
        sysLogPrintf(LOG_ERROR, "netplay: netInit failed");
        snprintf(s_statusMsg, sizeof(s_statusMsg), "network init failed");
        return -1;
    }
    if (netHostStart(port) != 0) {
        netDeinit();
        snprintf(s_statusMsg, sizeof(s_statusMsg),
                 "cannot listen on port %u", (unsigned)port);
        return -1;
    }
    netSetLocalIdentity(&id);
    s_pend = NP_PEND_HOST;
    s_pendPort = netHostPort();
    s_pendStart = enet_time_get();
    npSetStatus("hosting on port %.0s%u: waiting for a player", "", (unsigned)s_pendPort);
    sysLogPrintf(LOG_NOTE,
        "netplay: host listening on port %u (start via %s) — waiting for a "
        "client to join with the same ROM ...",
        (unsigned)s_pendPort, s_startVia);
    return 0;
}

/* Start joining addr ("ip", "host" or "ip:port"; an embedded port wins
 * over `port`). Non-blocking: netplayFrameHook (or the pre-game loop)
 * finishes it. */
int netplayStartJoin(const char *addr, u16 port, const char *name)
{
    struct netRomIdentity id;
    char *colon;

    if (s_active || s_pend != NP_PEND_NONE) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "a session is already running");
        return -1;
    }
    if (!addr || !addr[0]) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "enter the host's address first");
        return -1;
    }
    if (port == 0)
        port = NET_DEFAULT_PORT;
    if (snprintf(s_pendAddr, sizeof(s_pendAddr), "%s", addr) >=
        (int)sizeof(s_pendAddr)) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "the address is too long");
        return -1;
    }
    if ((colon = strrchr(s_pendAddr, ':')) != NULL) {
        long n = strtol(colon + 1, NULL, 10);
        *colon = 0;
        if (n >= 1 && n <= 65535)
            port = (u16)n;
    }
    npSessionInit(0, name);
    if (npLocalIdentity(&id) != 0) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "cannot read the ROM identity");
        return -1;
    }
    if (netInit() != 0) {
        sysLogPrintf(LOG_ERROR, "netplay: netInit failed");
        snprintf(s_statusMsg, sizeof(s_statusMsg), "network init failed");
        return -1;
    }
    if (s_sanNameOn) {
        /* Gate B (F6 class): non-ASCII bytes in the identity string on
         * the wire -- the server's parser must ASCII-clamp them and
         * refuse with a clean ASCII reason (a refused connect, not a
         * crash). */
        id.romName[1] = (char)0xFF;
        id.romName[2] = (char)0xFE;
        sysLogPrintf(LOG_NOTE,
            "NET-SAN: injecting non-ASCII identity bytes (test)");
    }
    sysLogPrintf(LOG_NOTE, "netplay: joining %s:%u (start via %s) ...",
                 s_pendAddr, (unsigned)port, s_startVia);
    if (netClientConnect(s_pendAddr, port, &id) != 0) {
        netDeinit();
        snprintf(s_statusMsg, sizeof(s_statusMsg), "cannot connect to %s",
                 s_pendAddr);
        return -1;
    }
    s_pend = NP_PEND_JOIN;
    s_pendPort = port;
    s_pendStart = enet_time_get();
    npSetStatus("joining %s:%u ...", s_pendAddr, (unsigned)port);
    return 0;
}

/* Advance a pending start (game thread, after netPoll). */
static void npPendPump(void)
{
    if (s_pend == NP_PEND_HOST) {
        if (netServerPeerConnected()) {
            npGoLive(NP_ROLE_HOST);
            npSetStatus("2P session live: hosting%.0s%u", "", 0);
            sysLogPrintf(LOG_NOTE,
                "netplay: client connected (ROM identity matched) — 2P "
                "session live, this machine hosts");
        }
    } else if (s_pend == NP_PEND_JOIN) {
        int st = netClientState();
        if (st == NET_CLIENT_CONNECTED) {
            npGoLive(NP_ROLE_CLIENT);
            npSetStatus("2P session live: joined %s:%u", s_pendAddr,
                        (unsigned)s_pendPort);
            sysLogPrintf(LOG_NOTE,
                "netplay: joined %s:%u — 2P session live, this machine is "
                "the client", s_pendAddr, (unsigned)s_pendPort);
        } else if (st == NET_CLIENT_REFUSED) {
            char why[160];
            snprintf(why, sizeof(why), "refused by the host: %s",
                     netGetRefuseReason());
            npPendFail(why);
        } else if (st == NET_CLIENT_DISCONNECTED ||
                   enet_time_get() - s_pendStart >= 30000) {
            npPendFail("the host did not answer");
        }
    }
}

/* Cancel a pending start or end a live session (the UI's Stop/Leave). */
void netplayStop(void)
{
    if (s_pend != NP_PEND_NONE) {
        if (s_pend == NP_PEND_JOIN)
            netClientStop();
        netDeinit();
        s_pend = NP_PEND_NONE;
        snprintf(s_statusMsg, sizeof(s_statusMsg), "stopped");
        sysLogPrintf(LOG_NOTE, "netplay: pending session cancelled");
        return;
    }
    if (s_active) {
        netplayDeactivate("left by the player");
        snprintf(s_statusMsg, sizeof(s_statusMsg), "left the session");
    }
}

/* 0 idle, 1 hosting/waiting, 2 joining, 3 live (host), 4 live (client).
 * `out` gets the one-line status. */
int netplayStatus(char *out, int n)
{
    int st = 0;
    if (s_active)
        st = (s_role == NP_ROLE_HOST) ? 3 : 4;
    else if (s_pend == NP_PEND_HOST)
        st = 1;
    else if (s_pend == NP_PEND_JOIN)
        st = 2;
    if (out && n > 0) {
        if (st == 3)
            snprintf(out, (size_t)n, "Hosting: %s joined",
                     s_peerName[0] ? s_peerName : "a player");
        else if (st == 4)
            snprintf(out, (size_t)n, "Joined %s",
                     s_peerName[0] ? s_peerName : "the host");
        else if (st == 1)
            snprintf(out, (size_t)n, "Waiting for a player (port %u)",
                     (unsigned)s_pendPort);
        else if (st == 2)
            snprintf(out, (size_t)n, "Joining %s ...", s_pendAddr);
        else
            snprintf(out, (size_t)n, "%s", s_statusMsg[0] ? s_statusMsg : "Not connected");
    }
    return st;
}

/* The env-var start (main.c, before the game thread): the same two
 * start functions the UI calls, then a blocking wait on this thread
 * (host 60 s, client 30 s) so a harness run has a live session from the
 * first frame. */
int netplayPreGame(void)
{
    const char *v = getenv("GE_NET_HOST");
    const char *j = getenv("GE_NET_JOIN");
    int isHost = (v && *v && strcmp(v, "0") != 0);
    u16 port;
    u32 limit;

    if (!isHost && !(j && *j))
        return -1;   /* no session: local 1P game (the common case) */

    if (isHost && j && *j)
        sysLogPrintf(LOG_WARNING,
            "netplay: both GE_NET_HOST and GE_NET_JOIN are set — hosting "
            "(GE_NET_JOIN ignored)");

    s_startVia = "env";
    port = npPortFromEnv();
    if (isHost) {
        if (netplayStartHost(port, NULL) != 0)
            return -1;
        limit = 60000;
    } else {
        if (netplayStartJoin(j, port, NULL) != 0)
            return -1;
        limit = 30000;
    }
    {
        u32 start = enet_time_get();
        while (s_pend != NP_PEND_NONE) {
            netPoll();
            npPendPump();
            if (s_pend == NP_PEND_NONE)
                break;
            videoPumpEvents();   /* keep the window alive during the wait */
            sysSleep(2000);      /* 2 ms */
            if (enet_time_get() - start >= limit) {
                sysLogPrintf(LOG_WARNING,
                    "netplay: no %s in %us — continuing as a local game",
                    isHost ? "client" : "answer from the server",
                    (unsigned)(limit / 1000));
                netplayStop();
                return -1;
            }
        }
    }
    return s_active ? 0 : -1;
}

int netplayActive(void)
{
    return s_active;
}

/* R4 (D1091): the host's current stage announce syncid (MISSION_END carries it). */
u64 netplayStageSyncId(void)
{
    return s_stageSeq;
}

int netplayIsHost(void)
{
    return s_active && s_role == NP_ROLE_HOST;
}

void netplayDeactivate(const char *why)
{
    int wasHost;

    if (!s_active)
        return;
    /* D1171 (D1116): what this side WAS, taken before the session is torn down.
     * netCoopOrphanBegin() is asked after s_active goes 0 and netplayIsHost()
     * is session-scoped, so the role has to be captured here. */
    wasHost = (s_role == NP_ROLE_HOST);
    s_active = 0;
    s_remoteHave = 0;
    s_nameSent = 0;
    s_peerName[0] = 0;
    s_stageAnnounced = 0;
    s_announcedStage = -1;
    s_matchEndSent = 0;
    s_prevGameOver = 0;
    s_clientHaveSync = 0;
    s_clientSyncId = 0;
    s_followPending = 0;
    s_followStage = -1;
    s_followExitIssued = 0;
    s_hostTitleBeacons = 0;
    s_hostEverAnnounced = 0;
    s_hostSeed = 0;
    s_hostSeedPending = 0;
    s_hostLoads = s_hostLoadsAnnounced = 0;
    s_cliSeed = 0;
    /* D1169: a new session starts with no launch in flight on this side. */
    s_launchGatePendingStage = -1;
    s_launchGatePendingMs = 0;
    s_launchRunningStage = -1;
    s_launchRunningMs = 0;
    /* D1171: an abandoned HOST that still has the co-op stage loaded keeps its
     * co-op gates until that stage is left (netCoopOrphanTick releases it);
     * every other drop resets co-op exactly as before. The feat/coop-chaos
     * latch did the opposite -- it refused the host -- and that is what left an
     * orphaned host running the retail music switch with co-op state in it
     * (## D1116): the host is the machine that owns the simulation. */
    if (!netCoopOrphanBegin(wasHost))
        netCoopReset();
    inputNetSessionState(0);
    sysLogPrintf(LOG_WARNING,
        "netplay: session inactive (%s) — the local game continues (the "
        "net seat goes neutral)", why);
    netDeinit();
}

/* ------------------------------------------------------------------ */
/* wire: MOVE (C->S)                                                   */
/* ------------------------------------------------------------------ */

/* Payload max: 2 (seq) + 2 (dirty) + 2 + 1 + 1 + 8 + 8 + 1 + 14
 * (D1074: POS is 3 x f32 + a u16 tile ordinal) + 2 (R2 ACK) = 41 bytes. */
#define NP_MOVE_BUF (NET_MSG_OVERHEAD + 42)

static size_t npMoveEncode(u8 *buf, size_t cap, u16 seq, u16 dirty,
                           const struct netplaySample *s)
{
    if (cap < NP_MOVE_BUF)
        return 0;
    memcpy(buf, NET_MAGIC, NET_MAGIC_LEN);
    buf[8]  = (u8)(NET_MSG_MOVE >> 8);
    buf[9]  = (u8)(NET_MSG_MOVE & 0xff);
    {
        size_t off = NET_MSG_OVERHEAD;
        buf[off]     = (u8)(seq >> 8);
        buf[off + 1] = (u8)(seq & 0xff);
        buf[off + 2] = (u8)(dirty >> 8);
        buf[off + 3] = (u8)(dirty & 0xff);
        off += 4;
        if (dirty & NET_MOVE_BUTTON) {
            buf[off]     = (u8)(s->button >> 8);
            buf[off + 1] = (u8)(s->button & 0xff);
            off += 2;
        }
        if (dirty & NET_MOVE_STICKX)
            buf[off++] = (u8)s->stickX;
        if (dirty & NET_MOVE_STICKY)
            buf[off++] = (u8)s->stickY;
        if (dirty & NET_MOVE_AIM) {
            npF32BEout(buf + off, s->aimX);
            npF32BEout(buf + off + 4, s->aimY);
            off += 8;
        }
        if (dirty & NET_MOVE_CAM) {
            npF32BEout(buf + off, s->camYawDeg);
            npF32BEout(buf + off + 4, s->camPitchDeg);
            off += 8;
        }
        if (dirty & NET_MOVE_CROUCH)
            buf[off++] = (u8)(s->crouch & 1);
        if (dirty & NET_MOVE_POS) {
            npF32BEout(buf + off, s->pos[0]);
            npF32BEout(buf + off + 4, s->pos[1]);
            npF32BEout(buf + off + 8, s->pos[2]);
            buf[off + 12] = (u8)(s->tile >> 8);      /* D1074 tile ordinal */
            buf[off + 13] = (u8)(s->tile & 0xff);
            off += 14;
        }
        if (dirty & NET_MOVE_ACK) {   /* R2 (D1078) */
            buf[off]     = (u8)(s->ack >> 8);
            buf[off + 1] = (u8)(s->ack & 0xff);
            off += 2;
        }
        buf[10] = (u8)((off - NET_MSG_OVERHEAD) >> 8);
        buf[11] = (u8)((off - NET_MSG_OVERHEAD) & 0xff);
        return off;
    }
}

void netplayServerOnMove(const u8 *p, u16 n)
{
    struct netplaySample cur;

    if (!s_active || s_role != NP_ROLE_HOST)
        return;
    if (n < 4) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping MOVE: %u byte(s) < the 4-byte header (truncated; "
            "dropped, session kept)", (unsigned)n);
        return;
    }
    {
        u16 seq = (u16)(((u16)p[0] << 8) | (u16)p[1]);
        u16 dirty = (u16)(((u16)p[2] << 8) | (u16)p[3]);
        const u8 *q = p + 4;
        u16 left = (u16)(n - 4);
        int ok = 1;

        /* Decode into a scratch copy; commit to s_remote only on a fully
         * valid packet (parser law: a malformed move is dropped as a
         * whole — a partial commit would apply half a peer's frame). */
        cur = s_remote;
        if (dirty & NET_MOVE_BUTTON) {
            if (left < 2) ok = 0;
            else { cur.button = (u16)(((u16)q[0] << 8) | (u16)q[1]); q += 2; left -= 2; }
        }
        if (ok && (dirty & NET_MOVE_STICKX)) {
            if (left < 1) ok = 0;
            else { cur.stickX = (s8)q[0]; q++; left--; }
        }
        if (ok && (dirty & NET_MOVE_STICKY)) {
            if (left < 1) ok = 0;
            else { cur.stickY = (s8)q[0]; q++; left--; }
        }
        if (ok && (dirty & NET_MOVE_AIM)) {
            if (left < 8) ok = 0;
            else {
                /* F15 class: idempotent clamp — NaN/inf -> the low
                 * bound; a log when the clamp changed the value
                 * (GE_NETSAN evidence, silent in normal play). */
                cur.aimX = npClampLogF(npF32BEin(q), NETPLAY_AIM_MIN,
                                       NETPLAY_AIM_MAX, "MOVE: aimX");
                cur.aimY = npClampLogF(npF32BEin(q + 4), NETPLAY_AIM_MIN,
                                       NETPLAY_AIM_MAX, "MOVE: aimY");
                q += 8; left -= 8;
            }
        }
        if (ok && (dirty & NET_MOVE_CAM)) {
            if (left < 8) ok = 0;
            else {
                cur.camYawDeg = npClampLogF(npF32BEin(q), NETPLAY_YAW_MIN,
                                            NETPLAY_YAW_MAX, "MOVE: camYaw");
                cur.camPitchDeg = npClampLogF(npF32BEin(q + 4),
                                              NETPLAY_PITCH_MIN,
                                              NETPLAY_PITCH_MAX,
                                              "MOVE: camPitch");
                q += 8; left -= 8;
            }
        }
        if (ok && (dirty & NET_MOVE_CROUCH)) {
            if (left < 1) ok = 0;
            else { cur.crouch = (u8)(q[0] & 1); q++; left--; }
        }
        if (ok && (dirty & NET_MOVE_POS)) {
            if (left < 14) ok = 0;
            else {
                cur.pos[0] = npF32BEin(q);
                cur.pos[1] = npF32BEin(q + 4);
                cur.pos[2] = npF32BEin(q + 8);
                cur.tile = (u16)(((u16)q[12] << 8) | (u16)q[13]);   /* D1074 */
                q += 14; left -= 14;
            }
        }

        if (ok && (dirty & NET_MOVE_ACK)) {   /* R2 (D1078) */
            if (left < 2) ok = 0;
            else { cur.ack = (u16)(((u16)q[0] << 8) | (u16)q[1]); q += 2; left -= 2; }
        }

        if (!ok) {
            sysLogPrintf(LOG_WARNING,
                "NET: dropping MOVE: payload truncated mid-field (dirty=0x%04x, "
                "%u of %u trailing byte(s) present; dropped, session kept)",
                (unsigned)dirty, (unsigned)left, (unsigned)(n - 4));
            return;
        }
        if (left != 0) {
            sysLogPrintf(LOG_WARNING,
                "NET: dropping MOVE: %u trailing byte(s) after the declared "
                "fields (malformed; dropped, session kept)", (unsigned)left);
            return;
        }
        s_remote = cur;
        s_remoteHave = 1;
        if (dirty & NET_MOVE_ACK)
            netChrHostOnAck(cur.ack);   /* R2 (D1078) */
        if (s_moveLastSeqHave && (u16)(seq - s_moveLastSeq) != 1 &&
            (s16)(seq - s_moveLastSeq) > 0)
            s_moveSeqGaps++;
        if (!s_moveLastSeqHave || (s16)(seq - s_moveLastSeq) > 0) {
            s_moveLastSeq = seq;
            s_moveLastSeqHave = 1;
        }
        if (s_moveRxCount == 0)
            s_traceFrame = 0;   /* align the host trace frame with the client's
                                   (its first in-stage frame sends the first MOVE) */
        s_moveRxFrame = s_traceFrame;
        s_moveRxCount++;
        if ((dirty & NET_MOVE_POS) &&
            (!s_remotePosSeqHave || (s16)(seq - s_remotePosSeq) > 0)) {
            /* a POS older than the last taken one (reordered) is stale */
            s_remotePosSeq = seq;
            s_remotePosSeqHave = 1;
            s_remotePosFresh = 1;
        }

        /* Harness bookkeeping (gate A: the damage attribution names the
         * shooter's MOVE seq; gate B: the marker MOVE proves the session
         * kept applying packets after the sanitize burst). */
        if (s_demoOn && (cur.button & NP_PAD_FIRE)) {
            s_lastFireSeq = seq;
            s_lastFireFrame = s_demoFrame;
            s_lastFireCam[0] = cur.camYawDeg;
            s_lastFireCam[1] = cur.camPitchDeg;
        }
        if (s_sanOn &&
            fabsf(cur.camYawDeg - NP_SAN_MARKER_CAM_YAW) < 0.001f) {
            sysLogPrintf(LOG_WARNING,
                "NET-SAN: good MOVE after the sanitize burst applied "
                "(camYaw=%.3f, seq=%u) — the session kept applying "
                "packets", (double)cur.camYawDeg, (unsigned)seq);
        }
    }
}

/* ------------------------------------------------------------------ */
/* wire: STATE (S->C)                                                  */
/* ------------------------------------------------------------------ */

static void npHostPublishState(void)
{
    s32 n = getPlayerCount();
    u8 buf[NET_MSG_OVERHEAD + 4 + NET_PLAYER_CAPACITY * NP_STATE_SIZE];
    size_t off = NET_MSG_OVERHEAD;

    if (n < 1 || n > NET_PLAYER_CAPACITY)
        return;
    /* The P0 envelope: magic + kind (NET_MSG_STATE); the payload length is
     * filled in after the loop. (npMoveEncode on the client side does the
     * same; the parser (netMsgParse) validates every byte before the P1
     * handlers see it.) */
    memcpy(buf, NET_MAGIC, NET_MAGIC_LEN);
    buf[8] = (u8)(NET_MSG_STATE >> 8);
    buf[9] = (u8)(NET_MSG_STATE & 0xff);
    s_stateSeq = (u16)(s_stateSeq + 1);
    buf[off]     = (u8)(s_stateSeq >> 8);
    buf[off + 1] = (u8)(s_stateSeq & 0xff);
    buf[off + 2] = (u8)n;
    buf[off + 3] = 0;
    off += 4;
    for (s32 i = 0; i < n; i++) {
        struct player *p = g_playerPointers[i];
        u8 *e = buf + off;
        u8 flags = 0;

        /* Zero the entry first: a NULL player still gets a fully
         * specified (dead, origin) record, never stack garbage. */
        memset(e, 0, NP_STATE_SIZE);
        e[0] = (u8)i;
        if (p) {
            if (p->bonddead != 0)
                flags |= NET_STATE_DEAD;
            if (p->crouchpos == CROUCH_SQUAT)
                flags |= NET_STATE_CROUCH;
            if (p->insightaimmode != 0)
                flags |= NET_STATE_AIMMODE;
            npF32BEout(e + 2,  npClampF(p->field_488.collision_position.f[0],
                                        -NETPLAY_POS_MAX, NETPLAY_POS_MAX));
            npF32BEout(e + 6,  npClampF(p->field_488.collision_position.f[1],
                                        -NETPLAY_POS_MAX, NETPLAY_POS_MAX));
            npF32BEout(e + 10, npClampF(p->field_488.collision_position.f[2],
                                        -NETPLAY_POS_MAX, NETPLAY_POS_MAX));
            npF32BEout(e + 14, npClampF(p->vv_theta, NETPLAY_YAW_MIN, NETPLAY_YAW_MAX));
            npF32BEout(e + 18, npClampF(p->vv_verta, NETPLAY_PITCH_MIN, NETPLAY_PITCH_MAX));
            npF32BEout(e + 22, npClampF(p->bondhealth, 0.0f, NETPLAY_HP_MAX));
            e[26] = (u8)((u16)p->hands[GUNRIGHT].weaponnum >> 8);
            e[27] = (u8)((u16)p->hands[GUNRIGHT].weaponnum & 0xff);
        }
        /* D1074: the sender's current tile as a u16 ordinal (0xFFFF =
         * none / not found). A NULL player (the zeroed entry) stays 0xFFFF. */
        {
            u16 ord = p ? npTileOrdinal(p->field_488.current_tile_ptr) : NP_TILE_NONE;
            e[28] = (u8)(ord >> 8);
            e[29] = (u8)(ord & 0xff);
        }
        e[1] = flags;
        off += NP_STATE_SIZE;
    }
    buf[10] = (u8)((off - NET_MSG_OVERHEAD) >> 8);
    buf[11] = (u8)((off - NET_MSG_OVERHEAD) & 0xff);
    if (s_sanOn && !s_sanStateFired && n >= 1) {
        /* Gate B: corrupt entry 0's pos.x with an out-of-range float —
         * the client's decoder must clamp it (and log) and keep
         * interpolating. Entry 0's base is right after the 4-byte
         * payload header; pos.x sits at entry offset 2. */
        s_sanStateFired = 1;
        npF32BEout(buf + NET_MSG_OVERHEAD + 4 + 2, 1.0e30f);
    }
    if (s_tileBad && !s_tileBadHostFired && n >= 1 && g_StageNum != 90 && s_traceFrame >= 300) {
        /* D1074 bad-packet gate: corrupt entry 0's tile ordinal (bytes
         * 28..30) to 65534 -- always >= the tile count (the count is
         * capped at 65534), so the client's decoder must drop the hint
         * (log + search fallback) and keep mirroring. */
        s_tileBadHostFired = 1;
        buf[NET_MSG_OVERHEAD + 4 + 28] = 0xFF;
        buf[NET_MSG_OVERHEAD + 4 + 29] = 0xFE;
        sysLogPrintf(LOG_WARNING,
            "NETTILEBAD: corrupted STATE entry 0's tile ordinal to 65534 "
            "(>= the tile count); the client must drop the hint and use "
            "the search fallback");
    }
    netServerSendRawUnreliable(buf, (u32)off);
}

void netplayClientOnState(const u8 *p, u16 n)
{
    if (!s_active || s_role != NP_ROLE_CLIENT)
        return;
    if (n < 4) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping STATE: %u byte(s) < the 4-byte header (truncated; "
            "dropped, session kept)", (unsigned)n);
        return;
    }
    {
        u16 seq = (u16)(((u16)p[0] << 8) | (u16)p[1]);
        int npCount = (int)p[2];
        if (npCount < 1 || npCount > NET_PLAYER_CAPACITY) {
            sysLogPrintf(LOG_WARNING,
                "NET: dropping STATE: %d player(s) declared, max %d "
                "(malformed; dropped, session kept)", npCount, NET_PLAYER_CAPACITY);
            return;
        }
        {
            u16 need = (u16)(4 + npCount * NP_STATE_SIZE);
            if (n != need) {
                sysLogPrintf(LOG_WARNING,
                    "NET: dropping STATE: %u byte(s) present, %u declared by "
                    "the payload (malformed; dropped, session kept)",
                    (unsigned)(n - 4), (unsigned)(need - 4));
                return;
            }
            {
                const u8 *q = p + 4;
                for (int i = 0; i < npCount; i++, q += NP_STATE_SIZE) {
                    int id = (int)q[0];
                    struct npEntry *e;
                    if (id < 0 || id >= NET_PLAYER_CAPACITY) {
                        sysLogPrintf(LOG_WARNING,
                            "NET: dropping STATE: player id %d out of range "
                            "(malformed; dropped, session kept)", id);
                        return;
                    }
                    {
                        struct npState st;
                        st.id = (u8)id;
                        st.flags = q[1];
                        st.pos[0] = npClampLogF(npF32BEin(q + 2),
                                                -NETPLAY_POS_MAX,
                                                NETPLAY_POS_MAX,
                                                "STATE: pos.x");
                        st.pos[1] = npClampLogF(npF32BEin(q + 6),
                                                -NETPLAY_POS_MAX,
                                                NETPLAY_POS_MAX,
                                                "STATE: pos.y");
                        st.pos[2] = npClampLogF(npF32BEin(q + 10),
                                                -NETPLAY_POS_MAX,
                                                NETPLAY_POS_MAX,
                                                "STATE: pos.z");
                        st.yaw = npClampLogF(npF32BEin(q + 14),
                                             NETPLAY_YAW_MIN,
                                             NETPLAY_YAW_MAX, "STATE: yaw");
                        st.pitch = npClampLogF(npF32BEin(q + 18),
                                               NETPLAY_PITCH_MIN,
                                               NETPLAY_PITCH_MAX,
                                               "STATE: pitch");
                        st.health = npClampLogF(npF32BEin(q + 22), 0.0f,
                                                NETPLAY_HP_MAX,
                                                "STATE: health");
                        st.weapon = (u16)(((u16)q[26] << 8) | (u16)q[27]);   /* D1164 (lane #2 F6): the old & 0x3f aliased ids 64..88 onto 0..24 instead of rejecting them - see the apply-side validation */
                        st.tile = (u16)(((u16)q[28] << 8) | (u16)q[29]);   /* D1074 */
                        e = &s_ring[id][seq & 7];
                        e->seq = seq;
                        e->st = st;
                        e->used = 1;
                        s_latest[id] = seq;
                        s_have[id] = 1;
                    }
                }
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* D1063: the respawn ucmd (D1054 piece 5)                             */
/* ------------------------------------------------------------------ */

/* Client -> server: the dead local player asks for a new life.
 * Reliable (a dropped request = the death screen stuck until the
 * session ends); empty payload (the server knows which player it is --
 * the single connected client's remote seat). The server respawns the
 * remote player and broadcasts NET_MSG_RESPAWN_EVT; the request itself
 * never travels back to the client (the event is the confirmation).
 * The game hook (bondview2.c death screen) only calls this while the
 * local player is actually dead, so a second B press before the event
 * lands re-sends harmlessly (the server accepts a request only while
 * its record is still dead). */
void netplayRespawnRequest(void)
{
    u8 buf[NET_MSG_OVERHEAD];
    size_t m;

    if (!s_active || s_role != NP_ROLE_CLIENT)
        return;
    /* D1068: the death screen calls this every frame the button is held;
     * one request per ~0.5 s (the server's event lands in a few ticks). */
    {
        static u32 s_lastReqMs = 0;
        u32 now = (u32)enet_time_get();
        if (s_lastReqMs != 0 && (u32)(now - s_lastReqMs) < 500u)
            return;
        s_lastReqMs = now;
    }

    m = netMsgEncode(buf, sizeof(buf), NET_MSG_RESPAWN_REQ, NULL, 0);
    if (m == 0) {
        sysLogPrintf(LOG_NOTE, "NET: respawn request encode failed");
        return;
    }
    if (netClientSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) == 0) {
        sysLogPrintf(LOG_NOTE,
                     "NET: respawn requested (local player dead; the server's event confirms)");
    } else {
        sysLogPrintf(LOG_NOTE,
                     "NET: respawn request send failed (retry on the next button press)");
    }
}

/* Server: the client's remote player asked for a new life. The server
 * owns that player's state, so it sets the new life itself (the same
 * faithful mp_respawn_handler the host's own death screen runs) and
 * broadcasts the event so the client mirrors it. Parser law: an
 * unexpected payload length is dropped + logged. */
void netplayServerOnRespawnReq(const u8 *payload, u16 payloadLen)
{
    s32 rem;
    struct player *p;

    (void)payload;
    if (!s_active || s_role != NP_ROLE_HOST)
        return;
    if (payloadLen != 0) {
        sysLogPrintf(LOG_NOTE,
                     "NET: RESPAWN_REQ with a %u-byte payload (want 0); dropped",
                     (unsigned)payloadLen);
        return;
    }

    rem = getPlayerCount() - 1;  /* the net seat on the server */
    if (rem < 1 || rem >= NET_PLAYER_CAPACITY) {
        sysLogPrintf(LOG_NOTE, "NET: RESPAWN_REQ with no remote seat; dropped");
        return;
    }

    p = g_playerPointers[rem];
    if (p == NULL || p->prop == NULL) {
        sysLogPrintf(LOG_NOTE, "NET: RESPAWN_REQ before the remote player exists; dropped");
        return;
    }
    if (p->bonddead == 0) {
        /* the client's local machine may have queued the request a frame
         * after the event already respawned it (fast double-press): accept
         * only a live death, ignore the rest. */
        sysLogPrintf(LOG_NOTE, "NET: RESPAWN_REQ while player %d is not dead; ignored", (int)rem);
        return;
    }
    if (!npInStage())
        return;

    set_cur_player(rem);
    mp_respawn_handler();
    set_cur_player(0);
    /* GE_NETAUTH: the server just placed the seat on a spawn pad -- ignore
     * the client's (dead-body) position until it has snapped to it. */
    s_authHold = 30;
    s_authHave = 0;
    s_remotePosFresh = 0;

    netplayServerEmitRespawnEvent(rem);
    sysLogPrintf(LOG_NOTE, "NET: server respawned player %d (ucmd)", (int)rem);
}

/* Wire player ids are the SERVER's seat numbers (0 = the host's player,
 * 1 = the client's). The client's own player is its local seat 0 (input
 * routing: seat 0 is always local), so on the client the first two ids
 * swap. Self-inverse: the same map converts local -> wire. */
static s32 npClientSeatFromWire(s32 id)
{
    return (id == 0 || id == 1) ? (id ^ 1) : id;
}

/* src/game record_damage_kills (GE_ONLINE hook): on a live client session
 * the server's STATE is the only source of the client's health and death
 * (npClientApplyState), so the client's own sim of guards/hazards/the
 * mirror must not subtract health or run the death path locally. */
int netplayClientSuppressLocalDamage(void)
{
    return s_active && s_role == NP_ROLE_CLIENT && npInStage();
}

extern void bondviewKillCurrentPlayer(void);
/* Client, per LOCAL seat: after a mirrored respawn, DEAD echoes in the
 * STATE record are stale (STATE is unreliable and read ~2 seqs behind the
 * latest; RESPAWN_EVT is reliable -- they do not order across channels).
 * The grace counts the frames to keep ignoring DEAD and ends early the
 * moment the record shows the seat alive (D1068: the mirror had no grace,
 * so a stale DEAD echo re-killed the host's respawned player on the
 * client and, being additive-only, nothing ever cleared it). */
#define NP_RESPAWN_GRACE 90
static int s_respGrace[NET_PLAYER_CAPACITY];

/* Server -> peers: "player <playerIndex> is on a new life". Called by
 * the server after respawning the player locally (the remote seat via
 * the REQ handler, or the host's own seat via the game hook).
 * Reliable: the respawn is the one mid-session state transition a peer
 * cannot derive on its own -- a dropped event would leave the peer's
 * mirror of that player dead (its STATE flags carry NET_STATE_DEAD and
 * the pose snaps never apply while dead). No-op outside a host
 * session or for a bad index.
 * D1074: the event carries the host's campaign respawn-pad choice
 * ([playerId u8][pad u16 BE], 0xFFFF = faithful). Both of the host's
 * respawn paths route through this function immediately after their
 * faithful mp_respawn_handler(), so the host decides the pad, applies
 * it locally, and the same pad rides the wire for the client to apply
 * after its mirrored mp_respawn_handler(). */
static u16 npCoopPickRespawnPad(s32 respawnedSeat);
static void npCoopApplyRespawnPad(s32 seat, u16 pad, const char *side);

void netplayServerEmitRespawnEvent(s32 playerIndex)
{
    u8 buf[NET_MSG_OVERHEAD + 3];
    u8 ev[3];
    size_t m;
    u16 pad = NP_RESPAWN_PAD_NONE;

    if (!s_active || s_role != NP_ROLE_HOST)
        return;
    if (playerIndex < 0 || playerIndex >= NET_PLAYER_CAPACITY)
        return;

    if (netCoopActive()) {
        pad = npCoopPickRespawnPad(playerIndex);
        if (pad != NP_RESPAWN_PAD_NONE)
            npCoopApplyRespawnPad(playerIndex, pad, "H");
    }

    ev[0] = (u8)playerIndex;
    ev[1] = (u8)(pad >> 8);
    ev[2] = (u8)(pad & 0xff);
    m = netMsgEncode(buf, sizeof(buf), NET_MSG_RESPAWN_EVT, ev, 3);
    if (m == 0) {
        sysLogPrintf(LOG_NOTE, "NET: respawn event encode failed");
        return;
    }
    netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m);
    sysLogPrintf(LOG_NOTE,
        "NET: server emitted RESPAWN_EVT for player %d (pad=%u%s)",
        (int)playerIndex, (unsigned)pad,
        pad == NP_RESPAWN_PAD_NONE ? " (faithful)" : " (campaign, host-decided)");

    /* D1166 (F3 evidence harness; inert unless GE_NETRESPEVT2=<1..3> is set):
     * re-send the same RESPAWN_EVT <n> times, back to back. The host's own
     * respawn path is already one-event-per-death, so the only way to produce
     * the storm the 500 ms client-side debounce exists for is to emit it on
     * purpose (the reliable channel has no dedupe). Bounded: the knob counts
     * duplicates for the whole run, not per event. GE_ONLINE-only. */
    {
        static int dupParsed = 0;
        static int dup = 0;
        if (!dupParsed) {
            const char *e = getenv("GE_NETRESPEVT2");
            dupParsed = 1;
            if (e != NULL && *e != '\0') {
                long v = strtol(e, NULL, 10);
                if (v >= 1 && v <= 3)
                    dup = (int)v;
                else
                    sysLogPrintf(LOG_WARNING,
                        "NET: GE_NETRESPEVT2='%s' ignored (want 1..3)", e);
            }
        }
        while (dup > 0) {
            dup--;
            if (netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) == 0)
                sysLogPrintf(LOG_WARNING,
                    "NETRESPDUP: re-sent RESPAWN_EVT for player %d (test-only; "
                    "the client must debounce it)", (int)playerIndex);
        }
    }
}

/* Client: the server set player <idx> on a new life; mirror it.
 * Both players are mirrored on the client: wire id 0 is the host's
 * player (local seat 1 here; its death on the client ends when the host
 * respawns), wire id 1 is the client's own player (local seat 0) -- this event IS
 * the client-side respawn of the local seat (the client's death-screen
 * hook only sends the request; it does not respawn locally). The two
 * paths are exclusive by role, so exactly one respawn happens per
 * machine per event. */
void netplayClientOnRespawnEvent(const u8 *payload, u16 payloadLen)
{
    s32 idx;
    s32 saved;
    u16 pad;

    if (!s_active || s_role != NP_ROLE_CLIENT)
        return;
    if (payloadLen != 3) {
        sysLogPrintf(LOG_NOTE,
                     "NET: RESPAWN_EVT with a %u-byte payload (want 3); dropped",
                     (unsigned)payloadLen);
        return;
    }

    idx = (s32)payload[0];
    pad = (u16)(((u16)payload[1] << 8) | (u16)payload[2]);   /* D1074 */
    if (idx < 0 || idx >= NET_PLAYER_CAPACITY) {
        sysLogPrintf(LOG_NOTE, "NET: RESPAWN_EVT for bad player id %d; dropped", (int)idx);
        return;
    }
    idx = npClientSeatFromWire(idx);   /* server id -> this side's seat */
    if (g_playerPointers[idx] == NULL || g_playerPointers[idx]->prop == NULL) {
        sysLogPrintf(LOG_NOTE, "NET: RESPAWN_EVT before player %d exists; dropped", (int)idx);
        return;
    }
    if (!npInStage())
        return;

    /* D1164 (lane #2 F3): the server gates its own respawn on a live death ("RESPAWN_REQ
     * while player %d is not dead; ignored"); this side had no repeat gate at all, so a
     * host re-sending RESPAWN_EVT for its own wire id (reliable channel, no counter, no
     * dedupe) ran the mirrored mp_respawn_handler again - each run relocating this side's
     * own player, then npCoopApplyRespawnPad moving it again to a host-chosen pad. Debounced
     * rather than liveness-gated, deliberately: health/death reach this side as a ~1 RTT
     * stale echo of the host's record by design (see the additive-death note in the apply
     * path), so a bonddead gate here would drop legitimate respawns whenever the host's
     * decision outran its own mirror - and no two-process run is available to me to prove
     * which case is which. A rate limit bounds the repeat without that risk. */
    {
        static u32 s_lastEvtMs[NET_PLAYER_CAPACITY];
        u32 nowEvt = (u32)enet_time_get();
        if (s_lastEvtMs[idx] != 0 && (u32)(nowEvt - s_lastEvtMs[idx]) < 500u) {
            sysLogPrintf(LOG_NOTE,
                "NET: RESPAWN_EVT for player %d within 500 ms of the one already applied; "
                "ignored", (int)idx);
            return;
        }
        s_lastEvtMs[idx] = nowEvt;
    }

    saved = get_cur_playernum();
    set_cur_player(idx);
    mp_respawn_handler();
    set_cur_player(saved);
    s_respGrace[idx] = NP_RESPAWN_GRACE;   /* stale DEAD echoes (either seat) */
    if (idx == 0)
        s_ownSnap = 1;              /* GE_NETAUTH: take the server's spawn pad */

    /* D1074: the same pad on this side (co-op stages only; the faithful
     * pad stands when the event carries 0xFFFF or this is not a co-op
     * stage -- the MP behavior change is limited to co-op). */
    if (netCoopActive())
        npCoopApplyRespawnPad(idx, pad, "C");

    sysLogPrintf(LOG_NOTE,
                 "NET: mirrored respawn event for player %d (wire %d, pad=%u)",
                 (int)idx, (int)payload[0], (unsigned)pad);
}

/* ------------------------------------------------------------------ */
/* wire: player display names (D1065; the D1054 Q6 name sync)         */
/* ------------------------------------------------------------------ */

const char *netplayLocalName(void)
{
    return s_localName;
}

const char *netplayPeerName(void)
{
    return s_peerName;
}

/* Sanitize a name into the fixed NUL-padded field (the F6/D1056 class:
 * a peer/user string is display-only -- non-printable and non-ASCII
 * bytes clamp to '?'; the length is capped by the field). */
static void npNameSet(char *dst, const char *src, size_t cap)
{
    size_t i;
    for (i = 0; i + 1 < cap && src[i] != 0; i++) {
        u8 c = (u8)src[i];
        if (c < 0x20 || c >= 0x7f)
            c = '?';
        dst[i] = (char)c;
    }
    while (i + 1 < cap)
        dst[i++] = 0;
    dst[cap - 1] = 0;
}

/* Send the local display name on the given kind (reliable ch0). Returns
 * 1 once the send landed; 0 retries on a later frame (the reliable
 * channel may not be up on the very first active frame). */
static int npNameSend(u16 kind)
{
    u8 buf[NET_MSG_OVERHEAD + NP_NAME_WIRE_SIZE];
    const void *payload;
    size_t m;
    npNameSet((char *)(buf + NET_MSG_OVERHEAD), s_localName, NP_NAME_WIRE_SIZE);
    payload = buf + NET_MSG_OVERHEAD;
    m = netMsgEncode(buf, sizeof(buf), kind, payload, NP_NAME_WIRE_SIZE);
    if (!m) {
        sysLogPrintf(LOG_WARNING,
            "netplay: could not encode the NAME message; dropped");
        return 0;
    }
    /* netServerSendRaw / netClientSendRaw return 0 on success and -1
     * on failure -- test the failure code, not the success code (a
     * `!send(...)` check inverts the result and retries forever). */
    if (s_role == NP_ROLE_HOST) {
        if (netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) != 0)
            return 0;
    } else {
        if (netClientSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) != 0)
            return 0;
    }
    sysLogPrintf(LOG_NOTE,
        "netplay: sent local display name '%s' (kind %u)",
        s_localName, (unsigned)kind);
    return 1;
}

/* Client -> server: the client's display name (reliable ch0, the fixed
 * 24-byte ASCII field). */
void netplayServerOnName(const u8 *payload, u16 payloadLen)
{
    if (!s_active || s_role != NP_ROLE_HOST)
        return;
    if (payloadLen != NP_NAME_WIRE_SIZE) {
        sysLogPrintf(LOG_NOTE,
            "NET: NAME with a %u-byte payload (want %d); dropped",
            (unsigned)payloadLen, NP_NAME_WIRE_SIZE);
        return;
    }
    npNameSet(s_peerName, (const char *)payload, NP_NAME_WIRE_SIZE);
    sysLogPrintf(LOG_NOTE,
        "netplay: peer (client) display name is '%s'", s_peerName);
}

/* Server -> client: the host's display name (reliable ch0, the fixed
 * 24-byte ASCII field). */
void netplayClientOnNameHost(const u8 *payload, u16 payloadLen)
{
    if (!s_active || s_role != NP_ROLE_CLIENT)
        return;
    if (payloadLen != NP_NAME_WIRE_SIZE) {
        sysLogPrintf(LOG_NOTE,
            "NET: NAME_HOST with a %u-byte payload (want %d); dropped",
            (unsigned)payloadLen, NP_NAME_WIRE_SIZE);
        return;
    }
    npNameSet(s_peerName, (const char *)payload, NP_NAME_WIRE_SIZE);
    sysLogPrintf(LOG_NOTE,
        "netplay: peer (host) display name is '%s'", s_peerName);
}

/* ------------------------------------------------------------------ */
/* D1065 (P3): the stage-lifecycle sync (the server-authoritative end) */
/* ------------------------------------------------------------------ */

static void npU64BEout(u8 *p, u64 v)
{
    int i;
    for (i = 0; i < 8; i++)
        p[i] = (u8)((v >> (56 - 8 * i)) & 0xff);
}

static u64 npU64BEin(const u8 *p)
{
    u64 v = 0;
    int i;
    for (i = 0; i < 8; i++)
        v = (v << 8) | (u64)p[i];
    return v;
}

/* Host: broadcast STAGE_END (the current stage's syncid). */
static void npHostSendStageEnd(void)
{
    u8 buf[NET_MSG_OVERHEAD + NP_STAGE_END_PAYLOAD];
    size_t m;
    npU64BEout(buf + NET_MSG_OVERHEAD, s_stageSeq);
    m = netMsgEncode(buf, sizeof(buf), NET_MSG_STAGE_END,
                     buf + NET_MSG_OVERHEAD, NP_STAGE_END_PAYLOAD);
    if (!m || netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) != 0) {
        sysLogPrintf(LOG_WARNING,
            "netplay: STAGE_END could not be sent (peer gone?); the host "
            "stays on the results screen");
        return;
    }
    sysLogPrintf(LOG_NOTE,
        "netplay: STAGE_END broadcast to '%s' (syncid %llu) — the server's "
        "match ended (g_gameOverFlag nonzero); the client returns to title",
        netplayPeerName(), (unsigned long long)s_stageSeq);
}

/* D1079: send STAGE_START for `stage` (the current announce's syncid, mode,
 * difficulty and RNG seed). Returns 0 on success. */
static int npHostSendStageStart(s32 stage)
{
    u8 buf[NET_MSG_OVERHEAD + NP_STAGE_START_PAYLOAD];
    size_t m;

    buf[NET_MSG_OVERHEAD] = (u8)(stage & 0xff);
    npU64BEout(buf + NET_MSG_OVERHEAD + 1, s_stageSeq);
    /* D1073: [mode u8][difficulty u8] -- 1 = campaign co-op */
    buf[NET_MSG_OVERHEAD + 9] = (u8)(netCoopRequested() ? 1 : 0);
    buf[NET_MSG_OVERHEAD + 10] = (u8)netCoopDifficulty();
    /* D1079: [seed u32 BE] the stage RNG seed (0 = none) */
    buf[NET_MSG_OVERHEAD + 11] = (u8)(s_hostSeed >> 24);
    buf[NET_MSG_OVERHEAD + 12] = (u8)(s_hostSeed >> 16);
    buf[NET_MSG_OVERHEAD + 13] = (u8)(s_hostSeed >> 8);
    buf[NET_MSG_OVERHEAD + 14] = (u8)s_hostSeed;
    m = netMsgEncode(buf, sizeof(buf), NET_MSG_STAGE_START,
                     buf + NET_MSG_OVERHEAD, NP_STAGE_START_PAYLOAD);
    if (m && netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) == 0)
        return 0;
    return -1;
}

/* D1166 (F4 evidence harness; inert unless GE_NETSTAGESTORM=<2..64> is set):
 * announce the CURRENT stage again <n> times with a fresh syncid each time,
 * ~0.25 s apart. A fresh syncid per packet is exactly the shape the front-end
 * follow path cannot latch on (the in-stage path latches via s_followPending),
 * so the client must take at most ONE launch per second and still converge to
 * the stage afterwards. GE_ONLINE-only. */
static void npStageStormTick(void)
{
    static int parsed = 0;
    static int left = 0;
    static u32 wait = 0;

    if (!parsed) {
        const char *e = getenv("GE_NETSTAGESTORM");
        parsed = 1;
        if (e != NULL && *e != '\0') {
            long v = strtol(e, NULL, 10);
            if (v >= 2 && v <= 64) {
                left = (int)v;
                sysLogPrintf(LOG_WARNING,
                    "NETSTORM: armed %d extra STAGE_START announces with fresh "
                    "syncids ~15 frames apart (test-only: the client front end "
                    "must launch at most once per second)", left);
            } else {
                sysLogPrintf(LOG_WARNING, "NETSTORM: GE_NETSTAGESTORM='%s' ignored (want 2..64)", e);
            }
        }
    }
    if (left <= 0 || !netServerPeerConnected())
        return;
    if (++wait < 15)
        return;
    wait = 0;
    left--;
    s_stageSeq++;
    if (npHostSendStageStart(g_StageNum) == 0)
        sysLogPrintf(LOG_WARNING,
            "NETSTORM: announced stage %d again (syncid %llu) — the client must "
            "debounce this launch request",
            (int)g_StageNum, (unsigned long long)s_stageSeq);
}

/* Host, once per frame while in a stage: the gate-harness time-shorten,
 * the once-per-stage STAGE_START announce, and the end-edge broadcast.
 * The 0->nonzero edge of g_gameOverFlag is the authoritative end --
 * every end path (the timeout crossing, the kill limit, YOLT) runs
 * through mpCalculateAwards(), which sets the flag. */
static void npClientFollowTick(void);
static void npHostStageSync(void)
{
    /* The title stage is not a match: during the boot transition
     * (current_menu == MENU_INVALID before the stage load settles) the
     * hook is already "in stage" while g_StageNum is still LEVELID_TITLE
     * -- announcing that would waste a syncid and let the client
     * "confirm" a stage it will be told to leave a moment later. */
    if (g_StageNum == LEVELID_TITLE) {
        s_prevGameOver = g_gameOverFlag;
        /* D1079: the host left its stage (or is between two): the next stage
         * gets a fresh announce even when it is the same id, and the client
         * is told where the host is (a title beacon, stage 90). */
        s_stageAnnounced = 0;
        s_announcedStage = -1;
        if (s_hostEverAnnounced && netServerPeerConnected() && ++s_beaconFrame >= 60) {
            s_beaconFrame = 0;
            npHostSendStageStart(LEVELID_TITLE);
        }
        return;
    }

    /* Wait for the stage's own entry: the MP stage load (src/game/lv.c)
     * runs lvlSetMpTime(get_mp_timelimit()) during the player setup, and
     * that is the only writer of g_MpTime after the initial value. The
     * player count is not a usable marker -- the GE_FORCE2P harness forces
     * it before that entry runs, and a write at count>0 gets clobbered
     * (seen in the loopback: 900 back to 36000 within ~90 frames). The
     * first MP play tick (D_80048394 > 0) happens in the manage loop,
     * i.e. after the load and its entry have run, so the shorten lands
     * after the last clobber. */
    if (s_gateTime > 0 && !s_gateTimeHave && D_80048394 > 0) {
        g_MpTime = s_gateTime;
        s_gateTimeHave = 1;
        sysLogPrintf(LOG_WARNING,
            "netplay: GE_NETGATE_TIME applied — g_MpTime = %d frame(s) "
            "(the natural timeout end will fall inside the run)",
            (int)g_MpTime);
    }

    if (!s_stageAnnounced || g_StageNum != s_announcedStage) {
        if (netServerPeerConnected()) {
            s_stageSeq++;
            /* D1079 RNG sync: the announce normally lands BEFORE this side's
             * own stage load reaches the seed hook (the client starts loading
             * on it), so pick the seed now and let the load use it; if the
             * load already ran (a peer that joined mid-stage), send the seed
             * it used. */
            if (s_hostLoads == s_hostLoadsAnnounced) {
                s_hostSeed = randomGetNext() | 1u;
                s_hostSeedPending = 1;
            }
            s_hostLoadsAnnounced = s_hostLoads;
            s_announcedStage = g_StageNum;
            s_stageAnnounced = 1;
            s_matchEndSent = 0;
            s_prevGameOver = g_gameOverFlag;
            s_beaconFrame = 0;
            if (npHostSendStageStart(g_StageNum) != 0) {
                sysLogPrintf(LOG_WARNING,
                    "netplay: STAGE_START could not be sent (peer gone?); "
                    "will retry next frame");
                s_stageAnnounced = 0;
            } else {
                s_hostEverAnnounced = 1;
                sysLogPrintf(LOG_NOTE,
                    "netplay: STAGE_START announced to '%s': stage %d "
                    "(syncid %llu) mode %d diff %d seed %08x", netplayPeerName(),
                    (int)g_StageNum, (unsigned long long)s_stageSeq,
                    netCoopRequested() ? 1 : 0, netCoopDifficulty(),
                    (unsigned)s_hostSeed);
            }
            /* A peer that joins after the match already ended gets the
             * end immediately (it returns to title; the host stays on
             * the results screen). */
            if (g_gameOverFlag != 0)
                npHostSendStageEnd();
        }
    } else if (!s_matchEndSent && g_gameOverFlag == 0 && netServerPeerConnected() &&
               ++s_beaconFrame >= 60) {
        /* D1079 beacon: the same announce again (same syncid) about once a
         * second, so a client that missed it, or sits in another stage,
         * converges. Not while the match is over (the client is on its
         * results screen and must not be pulled back into the stage). */
        s_beaconFrame = 0;
        (void)npHostSendStageStart(g_StageNum);
    }

    /* D1166 F4 harness (inert unless GE_NETSTAGESTORM is set). */
    if (s_stageAnnounced && g_gameOverFlag == 0)
        npStageStormTick();

    if (s_stageAnnounced && !s_matchEndSent &&
        g_gameOverFlag != 0 && s_prevGameOver == 0) {
        s_matchEndSent = 1;
        npHostSendStageEnd();
    }
    s_prevGameOver = g_gameOverFlag;
}

/* D1079: runs every frame on a client session. Executes the follow: the
 * game's own stage exit (bossSetLoadedStage(LEVELID_TITLE) only queues the
 * switch; the boss loop performs it at its own safe point), then, settled at
 * the front end, the same launch path the first stage load used. */
static void npClientFollowTick(void)
{
    if (!s_followPending) {
        s_followExitIssued = 0;
        s_followSettle = 0;
        return;
    }
    if (g_StageNum != LEVELID_TITLE) {
        /* D1169 (2) -- the measured hang mechanism, refused as a class rather
         * than only at the decision sites: a stage load this side started is
         * not a stage to tear down. The hung run issued
         * `bossSetLoadedStage(LEVELID_TITLE)` into a stage load its own
         * front-end launch had just started (trace: `launching co-op stage 9`
         * -> `leaving stage 9 (bossSetLoadedStage(TITLE))` -> the load's own
         * seed/setup hooks -> `back at the front end` -> a THIRD launch ->
         * `kernel heartbeat: no frame rendered for 8013 ms`). A follow naming
         * that same stage is satisfied by the launch already running; a follow
         * naming another stage waits out the window (the beacon re-sends the
         * host's stage about once a second, so deferring costs at most the
         * slowest stage load). */
        if (s_launchRunningStage >= 0 && s_launchRunningStage == (s32)g_StageNum &&
            (u32)(enet_time_get() - s_launchRunningMs) < NP_LAUNCH_PENDING_MS) {
            static u32 s_deferNoted;
            if (s_followStage == (s32)g_StageNum) {
                sysLogPrintf(LOG_NOTE,
                    "netplay: follow request for stage %d dropped -- this side's "
                    "own launch of that stage is still running (leaving it mid-load "
                    "is the D1169 hang)", (int)g_StageNum);
                s_followPending = 0;
                s_followStage = -1;
                s_followSettle = 0;
            } else if ((s_deferNoted++ & 127u) == 0) {
                sysLogPrintf(LOG_NOTE,
                    "netplay: follow to stage %d deferred while this side's launch "
                    "of stage %d is still running (retry each frame)",
                    (int)s_followStage, (int)g_StageNum);
            }
            return;
        }
        if (g_MainStageNum < 0 && !s_followExitIssued) {
            s_followExitIssued = 1;
            sysLogPrintf(LOG_NOTE,
                "netplay: leaving stage %d (bossSetLoadedStage(TITLE)) to follow the host",
                (int)g_StageNum);
            bossSetLoadedStage(LEVELID_TITLE);
        }
        s_followSettle = 0;
        return;
    }
    /* at the front end */
    s_followExitIssued = 0;
    if (s_followStage < 0) {
        s_followPending = 0;
        return;
    }
    if (g_MainStageNum >= 0 || current_menu == NP_MENU_RUN_STAGE) {
        s_followSettle = 0;
        return;
    }
    if (++s_followSettle < 90)   /* ~1.5 s: let the front end finish its own init */
        return;
    /* D1169 (3): the follow tick's launch is a launch request too, and it was
     * the one the latch did not cover -- the hung run's THIRD launch came from
     * here, with the follow flag still set from an announce this side had
     * already acted on through the front-end path. Same idempotence test: a
     * launch of this stage is already running here. */
    if (s_launchRunningStage == s_followStage &&
        (u32)(enet_time_get() - s_launchRunningMs) < NP_LAUNCH_PENDING_MS) {
        sysLogPrintf(LOG_NOTE,
            "netplay: follow launch for stage %d dropped -- this side already "
            "launched it and that load is still running", (int)s_followStage);
        s_followPending = 0;
        s_followStage = -1;
        s_followSettle = 0;
        return;
    }
    sysLogPrintf(LOG_NOTE,
        "netplay: following the host into stage %d", (int)s_followStage);
    (void)netplayLaunchMpStage(s_followStage);
    s_followPending = 0;
    s_followStage = -1;
    s_followSettle = 0;
}

/* D1079 (called from src/game/lv.c right before bodiesReset, GE_ONLINE only):
 * the stage RNG sync. Host: pick a seed from its own stream and re-seed with
 * it (announced in STAGE_START). Client: apply the host's seed. Inert unless a
 * co-op session is live. */
void netCoopStageSeedRng(s32 stage)
{
    if (!s_active || !netCoopRequested() || stage == LEVELID_TITLE)
        return;   /* the front end's own load must not eat the seed */
    if (s_role == NP_ROLE_HOST) {
        s_hostLoads++;
        if (!s_hostSeedPending)
            s_hostSeed = randomGetNext() | 1u;   /* no announce yet: announced after the load */
        s_hostSeedPending = 0;
        randomSetSeed(s_hostSeed);
        sysLogPrintf(LOG_NOTE, "netplay: stage RNG seeded %08x (host)", (unsigned)s_hostSeed);
    } else {
        if (s_cliSeed != 0) {
            randomSetSeed(s_cliSeed);
            sysLogPrintf(LOG_NOTE, "netplay: stage RNG seeded %08x (from the host)",
                         (unsigned)s_cliSeed);
            s_cliSeed = 0;
        } else {
            sysLogPrintf(LOG_WARNING,
                "netplay: no host RNG seed for this stage load (setup guards may differ in body/head)");
        }
    }
}

/* Client: the host announced the stage it runs (and re-sends the same
 * announce about once a second as a beacon, D1079). */
void netplayClientOnStageStart(const u8 *payload, u16 payloadLen)
{
    s32 stageId;
    u64 syncId, prevSync;
    int isBeacon;
    int inRealStage;
    int prevCoopMode, prevCoopDiff;

    if (!s_active || s_role != NP_ROLE_CLIENT)
        return;

    /* D1169: this side entered the stage the launch latch was holding, so that
     * launch is no longer in flight and a fresh announce of the same stage is back
     * to being what it is — a beacon. */
    if (s_launchGatePendingStage >= 0 && g_StageNum == s_launchGatePendingStage)
        s_launchGatePendingStage = -1;
    if (payloadLen != NP_STAGE_START_PAYLOAD) {
        sysLogPrintf(LOG_NOTE,
            "NET: STAGE_START with a %u-byte payload (want %d); dropped",
            (unsigned)payloadLen, NP_STAGE_START_PAYLOAD);
        return;
    }
    stageId = (s32)payload[0];
    syncId = npU64BEin(payload + 1);
    /* D1073: the mode + difficulty precede any stage load on this side. */
    if (payload[9] > 1 || payload[10] > 3) {
        sysLogPrintf(LOG_NOTE,
            "NET: STAGE_START with mode %u / difficulty %u out of range; dropped",
            (unsigned)payload[9], (unsigned)payload[10]);
        s_clientHaveSync = 0;
        return;
    }
    /* D1079: the same announce again = the host's ~1 Hz beacon. */
    isBeacon = (s_clientHaveSync && syncId == s_clientSyncId);
    inRealStage = npInStage() && g_StageNum != LEVELID_TITLE;

    if (isBeacon) {
        /* Converge without re-running the announce side effects. */
        if (stageId == LEVELID_TITLE) {
            /* The host is in the front end. Leave our stage once it has
             * said so a few beacons in a row (the host's own stage swap
             * passes through the title for a moment). */
            if (inRealStage && !s_endApplied && g_gameOverFlag == 0 &&
                ++s_hostTitleBeacons >= 3 && !s_followPending) {
                sysLogPrintf(LOG_NOTE,
                    "netplay: the host returned to the front end -- leaving stage %d",
                    (int)g_StageNum);
                s_followPending = 1;
                s_followStage = -1;
            }
        } else {
            s_hostTitleBeacons = 0;
            if (inRealStage && stageId != g_StageNum && !s_followPending) {
                sysLogPrintf(LOG_NOTE,
                    "netplay: beacon: the host is in stage %d, this side in %d -- following",
                    (int)stageId, (int)g_StageNum);
                s_followPending = 1;
                s_followStage = stageId;
            }
        }
        return;
    }

    if (stageId == LEVELID_TITLE) {
        /* a title announce only ever rides the beacon of an earlier announce;
         * a first one (client joined while the host sits in the front end)
         * has nothing to load */
        return;
    }
    prevSync = s_clientSyncId;
    s_clientSyncId = syncId;
    s_clientHaveSync = 1;
    s_hostTitleBeacons = 0;
    s_cliSeed = ((u32)payload[11] << 24) | ((u32)payload[12] << 16) |
                ((u32)payload[13] << 8) | (u32)payload[14];
    /* D1169 (3): what this side's loaded stage actually IS, read BEFORE the
     * announce overwrites it. netCoopClientSet() is the writer, so the
     * mode-differs test below has always compared the announce with itself and
     * could never have fired; the captured pair is what makes the idempotence
     * gate able to tell "same stage, same setup" from a real re-setup. */
    prevCoopMode = netCoopRequested();
    prevCoopDiff = netCoopDifficulty();
    netCoopClientSet((int)payload[9], (int)payload[10]);
    if (inRealStage && (stageId != g_StageNum ||
                        (prevSync != 0 && prevSync != syncId && !s_endApplied))) {
        /* D1169 (1) -- the cure the last entry named. A fresh syncid for a
         * stage this side is already in, with the same mode and difficulty, is
         * not a reason to leave that stage: it is the same place wearing a new
         * number. Leaving it is what killed the client twice (the teardown +
         * re-entry from the front end). The idempotence test is the one the
         * beacon path already applies, with the setup comparison the finding
         * asked for: a host that re-announces the same stage under a different
         * mode/difficulty IS still followed, because that stage has to be
         * loaded again to be set up differently. A host that genuinely restarts
         * the same stage ends the match first (STAGE_END, D1070) or passes
         * through the front end (the title-beacon path, whose follow names no
         * stage), so refusing here strands this side nowhere: it is already in
         * the stage the announce names. */
        if (stageId == g_StageNum && prevCoopMode == (payload[9] != 0) &&
            prevCoopDiff == (int)payload[10]) {
            sysLogPrintf(LOG_NOTE,
                "netplay: STAGE_START for stage %d with a fresh syncid while this "
                "side is already in stage %d (mode %d, difficulty %d unchanged); "
                "staying put -- leaving a stage because of an announce that names "
                "it is the D1169 hang", (int)stageId, (int)g_StageNum,
                prevCoopMode, prevCoopDiff);
            return;
        }
        /* D1079: the host moved on (next stage, a different one than we
         * were launched into, or the same stage under a different setup):
         * leave ours the game's own way, then load the host's. */
        sysLogPrintf(LOG_NOTE,
            "netplay: STAGE_START stage %d != this side's stage %d (or its setup) "
            "-- leaving it and following the host", (int)stageId, (int)g_StageNum);
        s_followPending = 1;
        s_followStage = stageId;
        return;
    }
    if (inRealStage && prevCoopMode != (payload[9] != 0))
        sysLogPrintf(LOG_WARNING,
            "netplay: STAGE_START mode %u differs from this side's loaded "
            "stage (mode %d); the mode applies from the next stage load",
            (unsigned)payload[9], netCoopRequested() ? 1 : 0);
    if (g_StageNum == LEVELID_TITLE && current_menu != NP_MENU_RUN_STAGE) {
        /* D1164 (lane #2 F4): a STAGE_START whose syncid this side has not seen is "not a
         * beacon", so a host (or a peer posing as one) could send a fresh syncid per packet
         * and each one would drive a front-end stage launch - the only follow path without a
         * latch (the in-stage follow path uses s_followPending). Debounced at one launch
         * request per second: far slower than any honest host's stage changes, which are
         * separated by a full stage load. */
        {
            u32 nowL = (u32)enet_time_get();

            /* D1169 (1): the in-flight case — the measured hang. */
            if (s_launchGatePendingStage == (s32)stageId &&
                (u32)(nowL - s_launchGatePendingMs) < NP_LAUNCH_PENDING_MS) {
                sysLogPrintf(LOG_NOTE,
                    "netplay: STAGE_START launch request for stage %d while that "
                    "launch is already in flight here; ignored (a second load over a "
                    "half-loaded stage is what stops this side rendering)",
                    (int)stageId);
                return;
            }
            /* D1169 (2): already there — the idempotence test the in-stage follow gate
             * already applies as `stageId != g_StageNum`. */
            if (g_StageNum == (s32)stageId) {
                sysLogPrintf(LOG_NOTE,
                    "netplay: STAGE_START for stage %d, which this side is already "
                    "in; treated as a beacon", (int)stageId);
                return;
            }
            if (s_launchGateLastMs != 0 && (u32)(nowL - s_launchGateLastMs) < 1000u) {
                sysLogPrintf(LOG_NOTE,
                    "netplay: STAGE_START launch request for stage %d within 1 s of the one "
                    "already taken; ignored", (int)stageId);
                return;
            }
            s_launchGateLastMs = nowL;
            s_launchGatePendingStage = (s32)stageId;
            s_launchGatePendingMs = nowL;
        }
        /* D1067: at the front end (the UI-started session): follow the
         * host into its MP stage through the front end's own start path. */
        sysLogPrintf(LOG_NOTE,
            "netplay: the host started stage %d — launching it here", (int)stageId);
        (void)netplayLaunchMpStage(stageId);
        return;
    }
    if (!inRealStage) {
        /* loading (menu RUN_STAGE) or a stage switch in flight: follow once
         * we are settled at the front end */
        sysLogPrintf(LOG_NOTE,
            "netplay: the host is running stage %d; this side is switching stages "
            "-- will follow", (int)stageId);
        s_followPending = 1;
        s_followStage = stageId;
        return;
    }
    sysLogPrintf(LOG_NOTE,
        "netplay: stage sync confirmed: stage %d (syncid %llu) — the host's "
        "match end (STAGE_END) is authoritative; this side's local end "
        "limits are zeroed",
        (int)stageId, (unsigned long long)s_clientSyncId);
}

/* Client: the server's match ended. Return to title through the game's
 * own stage switch. */
void netplayClientOnStageEnd(const u8 *payload, u16 payloadLen)
{
    u64 syncId;

    if (!s_active || s_role != NP_ROLE_CLIENT)
        return;
    if (payloadLen != NP_STAGE_END_PAYLOAD) {
        sysLogPrintf(LOG_NOTE,
            "NET: STAGE_END with a %u-byte payload (want %d); dropped",
            (unsigned)payloadLen, NP_STAGE_END_PAYLOAD);
        return;
    }
    syncId = npU64BEin(payload);
    if (s_clientHaveSync && syncId != s_clientSyncId) {
        sysLogPrintf(LOG_WARNING,
            "netplay: STAGE_END syncid %llu != the announced %llu (stale or "
            "foreign end) — processing anyway (ending beats hanging)",
            (unsigned long long)syncId,
            (unsigned long long)s_clientSyncId);
    }
    if (!npInStage()) {
        sysLogPrintf(LOG_NOTE,
            "netplay: STAGE_END while already at title; ignored");
        return;
    }
    s_clientHaveSync = 0;
    if (s_endApplied) {
        sysLogPrintf(LOG_NOTE,
            "netplay: STAGE_END (syncid %llu) after this side's own end; "
            "already in the end-of-match flow", (unsigned long long)syncId);
        return;
    }
    /* D1070: enter the game's OWN end-of-match path -- the one the host's
     * pause-menu Exit and the limits run (mpCalculateAwards: music, control
     * lock, g_gameOverFlag = 1 and the awards/results screen over the synced
     * scores) -- instead of dropping straight to title. The results screen's
     * A/Start press then runs the game's own MENU_FINISHED -> title step
     * (npEndFlowTick marks the mirror seat finished so one press suffices). */
    s_endApplied = 1;
    sysLogPrintf(LOG_NOTE,
        "netplay: the server ended the match (syncid %llu) — entering the "
        "game's end-of-match flow (results screen)",
        (unsigned long long)syncId);
    s_endPending = 1;   /* run from the game's own tick (netplayEndTick): the music/sfx
                         * calls inside mpCalculateAwards deadlock when issued from
                         * the net poll (client hang, 2026-10-21 first run) */
}

/* R4 (D1091): the client applies the host's MISSION_END on the game thread
 * (the poll thread only stored it). Sets the end-state globals + the frozen
 * statuses, marks the end applied (so the title-beacon follow does not exit a
 * second time) and leaves the stage the same way npClientFollowTick does; the
 * front-end router then enters the solo report. The beacon follow remains the
 * fallback when no MISSION_END arrives. */
static void npCoopMissionEndTick(void)
{
    NetCoopEnd e;

    if (s_role != NP_ROLE_CLIENT || !netCoopMissionEndTake(&e))
        return;
    if (!npInStage() || g_StageNum == LEVELID_TITLE || !netCoopActive()) {
        sysLogPrintf(LOG_NOTE,
            "netcoop: MISSION_END while not in a co-op stage; ignored (the beacon follow handles the exit)");
        return;
    }
    if (s_clientHaveSync && e.syncid != s_clientSyncId) {
        sysLogPrintf(LOG_WARNING,
            "netcoop: MISSION_END syncid %llu != the announced %llu; ignored",
            (unsigned long long)e.syncid, (unsigned long long)s_clientSyncId);
        return;
    }
    netCoopMissionEndApply(&e);
    s_endApplied = 1;
    s_followPending = 1;
    s_followStage = -1;
}

/* src/game/lv.c lvlManageMpGame (inert GE_ONLINE hook arm, top of the
 * function = the context the host's own limit/Exit paths call
 * mpCalculateAwards from). */
void netplayEndTick(void)
{
    if (!s_endPending)
        return;
    s_endPending = 0;
    if (!npInStage() || g_gameOverFlag != 0)
        return;
    {
        s32 saved = get_cur_playernum();
        set_cur_player(0);
        mpCalculateAwards(FALSE);
        set_cur_player(saved);
    }
    sysLogPrintf(LOG_NOTE,
        "netplay: entered the game's end-of-match flow (mpCalculateAwards ran)");
}

/* ------------------------------------------------------------------ */
/* D1067: the client-side MP stage launch, the Bond default, the       */
/* host-authoritative MP score tables                                  */
/* ------------------------------------------------------------------ */

extern void init_mp_options_for_scenario(s32 numplayers);   /* front.c */
static int netplayLaunchMpStageInner(s32 stageId);

/* Load MP stage `stageId` for the 2-player session through the front
 * end's own start path, the way the MP setup's START tab does
 * (front.c: selected_stage + briefingpage = -1 +
 * frontChangeMenu(MENU_RUN_STAGE, 1)). The client calls it on
 * STAGE_START; the host harness/UI calls it to start a match. */
static int s_ownLaunch;   /* D1081: set while the follow path itself starts a stage */

/* D1081 client stage lock: called from src/game/front.c frontChangeMenu. In a
 * live client session the host picks the mission, so a MENU_RUN_STAGE request
 * that is not our own follow launch is dropped (the host beacon, D1079, pulls
 * the client to the host's stage). */
s32 netplayClientStartLocked(s32 isRunStage)
{
    static int s_noted;
    if (!isRunStage || s_ownLaunch || !s_active || s_role != NP_ROLE_CLIENT)
        return 0;
    if ((s_noted++ & 63) == 0)
        sysLogPrintf(LOG_NOTE,
            "netplay: stage start ignored -- the host picks the mission in a live session (client lock, D1081)");
    return 1;
}

int netplayLaunchMpStage(s32 stageId)
{
    int rc;
    netCoopReportClear();   /* R4 (D1091): a new stage supersedes the co-op report */
    if (netCoopRequested())
        netCoopRunBegin();   /* D1171: from this stage load this side is inside a co-op run */
    /* D1169 (2): this side has now started a load of this stage. The client's
     * follow tick consults this so it cannot tear the load down; on the host it
     * is recorded and never read (the follow path is client-only). */
    s_launchRunningStage = stageId;
    s_launchRunningMs = (u32)enet_time_get();
    s_ownLaunch = 1;
    rc = netplayLaunchMpStageInner(stageId);
    s_ownLaunch = 0;
    return rc;
}

/* D1094: a netplay launch clears selected_folder_num (D479: no Bond file's
 * options in a net match). Keep the player's folder and put it back when the
 * front end is reached again, or the solo menus (mission select, the mission
 * complete best time) dereference fileGetSaveForFoldernum(-1) == NULL. */
static s32 s_folderSaved = -1;

static void npFolderClear(void)
{
    if (selected_folder_num >= 0)
        s_folderSaved = selected_folder_num;
    selected_folder_num = -1;
}

static int netplayLaunchMpStageInner(s32 stageId)
{
    s32 i, n = mpStagesCount(), idx = -1;
    struct mp_stage_setup *tbl = mpStagesTable();

    for (i = 0; i < n; i++) {
        if (tbl[i].stage_id == stageId) { idx = i; break; }
    }
    /* D1073: a co-op session launches a campaign stage through the same
     * front-end start path; the setup load then takes the 1P arm via
     * netCoopSoloSetup(). Campaign ids shared with the MP table (Facility,
     * Statue, ...) take this path too (D1078). */
    if (netCoopRequested() && netCoopStageIsCampaign(stageId)) {
        gamemode = GAMEMODE_MULTI;
        npFolderClear();
        init_mp_options_for_scenario(2);
        MP_stage_selected = 0;
        selected_stage = stageId;
        set_selected_difficulty((DIFFICULTY)netCoopDifficulty());
        briefingpage = -1;
        frontChangeMenu(MENU_RUN_STAGE, 1);
        sysLogPrintf(LOG_NOTE,
            "netplay: launching co-op stage %d difficulty %d (solo setup, 2P)",
            (int)stageId, netCoopDifficulty());
        return 0;
    }
    if (idx < 0) {
        sysLogPrintf(LOG_WARNING,
            "netplay: stage %d is not in this build's MP stage table — "
            "cannot launch it", (int)stageId);
        return -1;
    }
    gamemode = GAMEMODE_MULTI;
    npFolderClear();                 /* no Bond file's options (D479) */
    init_mp_options_for_scenario(2);
    MP_stage_selected = idx;
    selected_stage = stageId;
    briefingpage = -1;
    frontChangeMenu(MENU_RUN_STAGE, 1);
    sysLogPrintf(LOG_NOTE,
        "netplay: launching MP stage %d (table index %d) for the 2P "
        "session", (int)stageId, (int)idx);
    return 0;
}

/* Both seats are Bond (maintainer 2026-10-21, "both can just be Bond by
 * default"): the MP character table index 0 is Bond; the setup's default
 * would give seat 1 Natalya. Re-pinned every frame of a live session, so
 * the MP character select (and init_mp_options_for_scenario's default)
 * cannot change what the stage load reads. Syncing a chosen character is
 * a residual (D1067). */
static void npPinBondChars(void)
{
    /* D1081: init_mp_options_for_scenario only seeds player_handicap[i] = 5
     * ("Health +0 (Normal)", damage modifier 1.0) while player_char[i] is
     * still -1 -- and the pin below has already set it to 0 by launch time,
     * so the seeding was skipped and player_handicap stayed 0 = table[0]
     * "Health -10 (Hero)": every hit on a player was x10 (GE_NETCOOPDMG
     * showed amt 0.0625 -> dmg 0.625). Co-op: both seats Normal. */
    if (netCoopRequested() && (player_handicap[0] != 5 || player_handicap[1] != 5)) {
        sysLogPrintf(LOG_NOTE,
            "netplay: co-op seats pinned to Normal health handicap (was %d/%d)",
            (int)player_handicap[0], (int)player_handicap[1]);
        player_handicap[0] = 5;
        player_handicap[1] = 5;
    }
    if (player_char[0] != 0 || player_char[1] != 0) {
        sysLogPrintf(LOG_NOTE,
            "netplay: both seats pinned to Bond (MP character 0; was %d/%d)",
            (int)player_char[0], (int)player_char[1]);
        player_char[0] = 0;
        player_char[1] = 0;
    }
}

/* ---- SCORES --------------------------------------------------------- */

static u8   s_scoresLast[NET_PLAYER_CAPACITY * NP_SCORES_PER_PLAYER + 1];
static int  s_scoresLastLen = 0;     /* 0 = nothing sent this stage */
static u32  s_scoresSince = 0;       /* in-stage frames since the last send */

static void npS32BEout(u8 *p, s32 v)
{
    p[0] = (u8)((u32)v >> 24);
    p[1] = (u8)((u32)v >> 16);
    p[2] = (u8)((u32)v >> 8);
    p[3] = (u8)((u32)v);
}

/* A peer-supplied count is display-only but is clamped like every peer
 * value: no negative or absurd score reaches the end-of-match screen. */
static s32 npS32BEin(const u8 *p)
{
    s32 v = (s32)(((u32)p[0] << 24) | ((u32)p[1] << 16) |
                  ((u32)p[2] << 8) | (u32)p[3]);
    if (v < 0) v = 0;
    if (v > 99999) v = 99999;
    return v;
}

/* The greppable evidence line: host "SENT" and client "APPLIED" print the
 * same matrix in the SERVER's seat numbering (the client un-swaps), so a
 * diff of the two lines proves the sync. */
static void npScoresLog(const char *tag, const s32 kc[][NET_PLAYER_CAPACITY],
                        int n, const s32 *kcount)
{
    char line[256];
    int o = 0, a, b;
    line[0] = 0;
    for (a = 0; a < n && o < (int)sizeof(line) - 24; a++) {
        o += snprintf(line + o, sizeof(line) - (size_t)o, "p%d[k=%d", a,
                      (int)kcount[a]);
        for (b = 0; b < n && o < (int)sizeof(line) - 12; b++)
            o += snprintf(line + o, sizeof(line) - (size_t)o, " %d",
                          (int)kc[a][b]);
        o += snprintf(line + o, sizeof(line) - (size_t)o, "] ");
    }
    sysLogPrintf(LOG_NOTE, "NET-SCORES %s: %s", tag, line);
}

/* Host: encode the live tables; send when changed or on the refresh
 * cadence. */
static void npHostScores(void)
{
    u8 buf[NET_MSG_OVERHEAD + 1 + NET_PLAYER_CAPACITY * NP_SCORES_PER_PLAYER];
    u8 *w = buf + NET_MSG_OVERHEAD;
    s32 n = getPlayerCount();
    s32 kc[NET_PLAYER_CAPACITY][NET_PLAYER_CAPACITY];
    s32 kcount[NET_PLAYER_CAPACITY];
    s32 i, j;
    int len, changed;
    size_t m;

    if (n < 1)
        return;
    if (n > NET_PLAYER_CAPACITY)
        n = NET_PLAYER_CAPACITY;
    memset(kc, 0, sizeof(kc));
    memset(kcount, 0, sizeof(kcount));
    *w++ = (u8)n;
    for (i = 0; i < n; i++) {
        struct player_data *d = &g_playerPlayerData[i];
        npS32BEout(w, d->kill_count);               w += 4;
        npS32BEout(w, d->killed_gg_owner_count);    w += 4;
        for (j = 0; j < NET_PLAYER_CAPACITY; j++) {
            npS32BEout(w, d->kill_counts[j]);       w += 4;
            kc[i][j] = d->kill_counts[j];
        }
        npS32BEout(w, d->flag_counter);             w += 4;
        *w++ = d->have_token_or_goldengun;
        *w++ = d->order_out_in_yolt;
        kcount[i] = d->kill_count;
    }
    len = (int)(w - (buf + NET_MSG_OVERHEAD));
    changed = (len != s_scoresLastLen) ||
              memcmp(buf + NET_MSG_OVERHEAD, s_scoresLast, (size_t)len) != 0;
    s_scoresSince++;
    if (!changed && s_scoresSince < NP_SCORES_REFRESH)
        return;
    if (!netServerPeerConnected())
        return;
    m = netMsgEncode(buf, sizeof(buf), NET_MSG_SCORES,
                     buf + NET_MSG_OVERHEAD, (u16)len);
    if (!m || netServerSendRaw(NET_CHANNEL_RELIABLE, buf, (u32)m) != 0)
        return;   /* retry next frame */
    memcpy(s_scoresLast, buf + NET_MSG_OVERHEAD, (size_t)len);
    s_scoresLastLen = len;
    s_scoresSince = 0;
    if (changed)
        npScoresLog("SENT", (const s32 (*)[NET_PLAYER_CAPACITY])kc, (int)n,
                    kcount);
}

/* Client: apply the host's tables. Both the player index and the
 * kill_counts[victim] dimension go through the seat swap. */
void netplayClientOnScores(const u8 *p, u16 len)
{
    s32 n, b, wire;
    s32 kc[NET_PLAYER_CAPACITY][NET_PLAYER_CAPACITY];
    s32 kcount[NET_PLAYER_CAPACITY];

    if (!s_active || s_role != NP_ROLE_CLIENT || !npInStage())
        return;
    if (g_StageNum == LEVELID_TITLE)
        return;   /* the stage load would zero them; the host refreshes */
    if (len < 1) {
        sysLogPrintf(LOG_NOTE, "NET: SCORES with an empty payload; dropped");
        return;
    }
    n = (s32)p[0];
    if (n < 1 || n > NET_PLAYER_CAPACITY ||
        (int)len != 1 + n * NP_SCORES_PER_PLAYER) {
        sysLogPrintf(LOG_NOTE,
            "NET: SCORES with a bad shape (n=%d, %u bytes); dropped",
            (int)n, (unsigned)len);
        return;
    }
    if (n > getPlayerCount())
        n = getPlayerCount();
    memset(kc, 0, sizeof(kc));
    memset(kcount, 0, sizeof(kcount));
    for (wire = 0; wire < n; wire++) {
        const u8 *q = p + 1 + wire * NP_SCORES_PER_PLAYER;
        s32 loc = npClientSeatFromWire(wire);
        struct player_data *d;
        if (loc < 0 || loc >= NET_PLAYER_CAPACITY)
            continue;
        d = &g_playerPlayerData[loc];
        d->kill_count = (int)npS32BEin(q);
        d->killed_gg_owner_count = (int)npS32BEin(q + 4);
        for (b = 0; b < NET_PLAYER_CAPACITY; b++) {
            s32 lb = npClientSeatFromWire(b);
            s32 v = npS32BEin(q + 8 + 4 * b);
            if (lb >= 0 && lb < NET_PLAYER_CAPACITY)
                d->kill_counts[lb] = (int)v;
            kc[wire][b] = v;
        }
        d->flag_counter = (int)npS32BEin(q + 24);
        d->have_token_or_goldengun = q[28];
        d->order_out_in_yolt = q[29];
    }
    /* Read the LOCAL tables back through the seat swap (wire a = local
     * npClientSeatFromWire(a), both dimensions): the evidence line is what
     * the client's own end-of-match screen will read, in the server's
     * numbering, so it must equal the host's SENT line. Logged on change
     * only (the host's refresh re-applies the same values). */
    {
        static char last[256];
        s32 a, c;
        for (a = 0; a < n; a++) {
            s32 la = npClientSeatFromWire(a);
            kcount[a] = g_playerPlayerData[la].kill_count;
            for (c = 0; c < n; c++)
                kc[a][c] = g_playerPlayerData[la].kill_counts[npClientSeatFromWire(c)];
        }
        {
            char line[256];
            int o = 0, x, y;
            line[0] = 0;
            for (x = 0; x < n && o < (int)sizeof(line) - 24; x++) {
                o += snprintf(line + o, sizeof(line) - (size_t)o, "p%d[k=%d", x,
                              (int)kcount[x]);
                for (y = 0; y < n && o < (int)sizeof(line) - 12; y++)
                    o += snprintf(line + o, sizeof(line) - (size_t)o, " %d",
                                  (int)kc[x][y]);
                o += snprintf(line + o, sizeof(line) - (size_t)o, "] ");
            }
            if (strcmp(line, last) != 0) {
                memcpy(last, line, sizeof(last));
                sysLogPrintf(LOG_NOTE, "NET-SCORES APPLIED: %s", line);
            }
        }
    }
}

/* GE_NETKILLTEST=<in-stage frame> (host harness, inert unless set): at
 * that frame the host's player kills the remote seat through the game's
 * own record_damage_kills (the real kill booking: victim = the client's
 * player, killer = the host's), so the SCORES sync has a genuine
 * kill_counts change to carry. */
extern void record_damage_kills(f32 damage_amount, f32 vectorx, f32 vectorz,
                                s32 playerid, s32 affects_armor);
static void npKillTestTick(void)
{
    if (s_killTestFrame < 0 || s_killTestDone || getPlayerCount() < 2)
        return;
    if (++s_killTestTick < (u32)s_killTestFrame)
        return;
    s_killTestDone = 1;
    {
        s32 saved = get_cur_playernum();
        set_cur_player(1);
        record_damage_kills(100000.0f, 0.0f, 1.0f, 0, 1);
        set_cur_player(saved);
    }
    sysLogPrintf(LOG_WARNING,
        "NET-SCORES: GE_NETKILLTEST: the host's player killed the remote "
        "seat (record_damage_kills, frame %u)", (unsigned)s_killTestTick);
}

/* The interpolation target: ~2 seqs behind the latest (the ~3-tick delay);
 * a loss (the wanted seq never arrived, or its slot was cycled) falls
 * back to the latest. */
static int npFindTarget(int id, struct npState *out)
{
    struct npEntry *e;
    u16 want = (u16)(s_latest[id] - 2);

    e = &s_ring[id][want & 7];
    if (e->used && e->seq == want) {
        *out = e->st;
        return 1;
    }
    e = &s_ring[id][s_latest[id] & 7];
    if (e->used && e->seq == s_latest[id]) {
        *out = e->st;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* the per-frame game-thread work                                      */
/* ------------------------------------------------------------------ */

/* Fill this frame's controller ring. Seat 0 = the local fixed point (the
 * same bytes the local input path wrote — architecture note §3); seat 1
 * = the sanitized remote move (host) or neutral (client / inert);
 * seats 2-3 = absent. */
/* D1068: GE_NETRESPTEST auto respawn press: A held while the local seat
 * is on the death screen (the game's own 0xB000 respawn read). */
static u16 npRespPress(void)
{
    struct player *p = g_playerPointers[0];
    if (!s_respPress || !p || !p->prop || !p->bonddead)
        return 0;
    return 0x8000;
}

static void npFillSample(struct contsample *s)
{
    OSContPad mirror[MAXCONTROLLERS];
    int remoteLive = s_active && s_role == NP_ROLE_HOST && s_remoteHave;

    osContMirrorSampleGet(mirror);
    s->pads[0] = mirror[0];
    s->pads[0].errno = 0;
    s->pads[0].button |= npRespPress();
    if (remoteLive) {
        s->pads[1].button  = s_remote.button;
        /* D1096: in co-op the partner's watch is local to the partner's
         * process. Fed to the host's sim, START opens a second watch for the
         * partner's seat there, and the watch is not seat-safe: an open watch
         * clears the global room-draw flag (lv.c sub_GAME_7F0BD8FC -> bg.c, the
         * host's world vanished) and reads PLAYER_1's pad (the host's own
         * controls froze into the watch). */
        if (netCoopActive())
            s->pads[1].button &= (u16)~START_BUTTON;
        s->pads[1].stick_x = s_remote.stickX;
        s->pads[1].stick_y = s_remote.stickY;
        /* GE_NETAUTH: while the client's authoritative position is
         * fresh the body is pinned to it (npHostApplyRemotePos), so the
         * movement-integrating stick is not fed to the host sim (it would
         * only walk the body one frame away from the pin and back).
         * Buttons stay: fire/use/weapon/crouch run on the host. A stale
         * pin (no POS for >45 frames) falls back to feeding the stick. */
        if (s_netauth && s_authHave && s_authAge <= 45 && s_authHold == 0) {
            s->pads[1].stick_x = 0;
            s->pads[1].stick_y = 0;
        }
        s->pads[1].errno   = 0;
    } else {
        s->pads[1].button  = 0;
        s->pads[1].stick_x = 0;
        s->pads[1].stick_y = 0;
        /* Present-but-idle: the seat is virtual-connected (input.c), so
         * errno 0 (a CONT_NO_RESPONSE_ERROR would read as unplugged). */
        s->pads[1].errno   = 0;
    }
    for (int i = 2; i < MAXCONTROLLERS; i++) {
        s->pads[i].button  = 0;
        s->pads[i].stick_x = 0;
        s->pads[i].stick_y = 0;
        s->pads[i].errno   = CONT_NO_RESPONSE_ERROR;
    }
}

/* Host: apply the accumulated remote move to the remote player's
 * outside-path state (the F2 list: the camera is set from the absolute
 * wire angle; crouch from the stance; the aim level is injected into the
 * PD hook for the net seat). The pads themselves were filled in
 * npFillSample. */
static void npHostApplyRemote(void)
{
    struct player *p;

    if (s_role != NP_ROLE_HOST || !s_remoteHave)
        return;
    /* The aim injection runs every frame (the hook is only consulted in
     * game states anyway); the camera/crouch writes gate on a live stage
     * player. */
    inputNetRemoteAimSet(1, s_remote.aimX, s_remote.aimY);
    p = g_playerPointers[1];
    if (!p || !p->prop || !npInStage())
        return;
    /* Already clamped by the decoder (idempotent). The yaw stays
     * unwrapped, matching the port's own accumulator convention. */
    p->vv_theta  = s_remote.camYawDeg;
    p->vv_verta  = s_remote.camPitchDeg;
    p->crouchpos = s_remote.crouch ? CROUCH_SQUAT : CROUCH_STAND;
}

/* Move a player's collision position the way the game's own relocations
 * keep it consistent (mp_respawn_handler -> change_player_pos_to_target +
 * prop->stan; bondviewCalcUpdatePlayerCollision -> bondviewUpdatePlayerRoom):
 * the stan tile and room membership follow the position. Writing only the
 * coordinates left current_tile_ptr(_for_portals) on the old tile -- the
 * camera's portal root (an all-black view outside the map) and the
 * collision walk origin (door-frame snags). */
extern void bondviewUpdatePlayerRoom(struct player *player);
static void npRelocate(struct player *p, const coord3d *to, int snap, StandTile *hint)
{
    struct collision434 *c = &p->field_488;
    StandTile *tile = c->current_tile_ptr;
    StandTile *before = tile;
    coord3d q = *to;

    /* D1074: a valid hint wins -- it is the SENDER's own current tile (the
     * wire-carrying case) or the harness's anchor tile, so the receiver
     * reproduces the sender's exact (position, tile) state and its
     * collision walk settles on the same floor instead of re-deriving a
     * lower/phantom tile from the search. A hint that fails the bounds
     * test takes the existing search path exactly as before (a valid
     * wire hint already passed the same test at validation, so this only
     * bites the no-hint and the harness paths). */
    if (hint != NULL && stanTestPointWithinTileBoundsMaybe(hint, q.f[0], q.f[2])) {
        tile = hint;
    } else if (snap || tile == NULL || !stanTestPointWithinTileBoundsMaybe(tile, q.f[0], q.f[2])) {
        StandTile *found = stanFindTileBelowPos(&q, NULL, NULL);
        if (found != NULL)
            tile = found;          /* else keep the old tile (never NULL it) */
    }
    c->collision_position = q;
    c->pos = q;
    c->pos3 = q;
    c->current_tile_ptr = tile;
    c->current_tile_ptr_for_portals = tile;
    p->prop->pos = q;
    p->prop->stan = tile;
    if (snap)
        p->bondprevpos = q;    /* no walk velocity across a teleport */
    if (tile != NULL && (snap || tile != before))
        bondviewUpdatePlayerRoom(p);
}

/* D1074: the campaign respawn pad (co-op stages only; the host decides).
 * The pad is chosen from the stage's FULL pad list -- the NULL-terminated
 * g_CurrentSetup.pads array (the game's own walk, prop.c's setup rebase:
 * entries until plink == NULL; the terminator entry keeps a NULL plink
 * after the rebase, which only touches in-list entries) -- not the
 * startpad table. The pick: the pad nearest the LIVING teammate that is
 * >= 100 units (XZ) away and has a non-NULL stan; ties break by pad
 * index (strict < keeps the lower index). With no living teammate (or
 * outside a co-op stage, or no pad list) the faithful respawn pad stands
 * (NP_RESPAWN_PAD_NONE). */
static u16 npCoopPickRespawnPad(s32 respawnedSeat)
{
    PadRecord *pads = g_CurrentSetup.pads;
    s32 teammate;
    struct player *m;
    f32 mx, mz, bestD;
    u16 best = NP_RESPAWN_PAD_NONE;
    s32 i;

    if (!netCoopActive() || pads == NULL)
        return NP_RESPAWN_PAD_NONE;
    teammate = respawnedSeat ^ 1;
    m = g_playerPointers[teammate];
    if (m == NULL || m->prop == NULL || m->bonddead != 0)
        return NP_RESPAWN_PAD_NONE;   /* no living teammate: faithful pad */
    mx = m->field_488.collision_position.f[0];
    mz = m->field_488.collision_position.f[2];
    bestD = 1.0e30f;
    for (i = 0; pads[i].plink != NULL; i++) {
        f32 dx = pads[i].pos.x - mx;
        f32 dz = pads[i].pos.z - mz;
        f32 d = sqrtf(dx * dx + dz * dz);

        if (pads[i].stan == NULL || d < 100.0f)
            continue;
        if (d < bestD) {             /* strict <: ties keep the lower pad index */
            bestD = d;
            best = (u16)i;
        }
    }
    return best;
}

/* Snap the respawned seat onto the chosen pad (the pad's stan as the
 * npRelocate hint, so the tile follows). Called by both roles in the
 * same handler after their mirrored mp_respawn_handler(). A pad index
 * that is not in the local pad list (or has no stan) keeps the faithful
 * placement -- drop + log, never a trap. The log carries a stable
 * per-seat identity: the wire id (the server's seat number, comparable
 * across the two processes), never the local g_playerPointers index
 * (the D1058 shuffle caveat). */
static void npCoopApplyRespawnPad(s32 seat, u16 pad, const char *side)
{
    PadRecord *pads = g_CurrentSetup.pads;
    struct player *p;
    s32 wire;
    s32 i;
    coord3d to;

    if (pad == NP_RESPAWN_PAD_NONE)
        return;
    p = g_playerPointers[seat];
    if (p == NULL || p->prop == NULL || pads == NULL)
        return;
    for (i = 0; i < (s32)pad; i++)
        if (pads[i].plink == NULL)
            break;
    if (i != (s32)pad || pads[i].stan == NULL) {
        sysLogPrintf(LOG_WARNING,
            "COOP-RESPAWN side=%s seat=%d wire=%d: pad %u from the wire is not "
            "in the local pad list (or has no stan); the faithful respawn pad "
            "stands", side, (int)seat,
            (s_role == NP_ROLE_HOST) ? seat : npClientSeatFromWire(seat),
            (unsigned)pad);
        return;
    }
    wire = (s_role == NP_ROLE_HOST) ? seat : npClientSeatFromWire(seat);
    to.x = pads[i].pos.x;
    to.y = p->eyeheight + stanGetPositionYValue(pads[i].stan, to.x, to.z);
    to.z = pads[i].pos.z;
    npRelocate(p, &to, 1, pads[i].stan);
    sysLogPrintf(LOG_NOTE,
        "COOP-RESPAWN side=%s seat=%d wire=%d pad=%u pos=(%.0f,%.0f,%.0f) -- the "
        "campaign respawn pad (nearest >= 100 from the living teammate, "
        "host-decided)",
        side, (int)seat, wire, (unsigned)pad,
        (double)to.x, (double)to.y, (double)to.z);
}

/* GE_NETAUTH, host: adopt the client's authoritative own position.
 * Validation (a hostile or buggy client must not teleport the body):
 * finite and in range; displacement vs the last accepted position (or the
 * host's current body on the first sample) under a generous speed cap
 * (NP_AUTH_SPEED units/frame over the frames elapsed + a slack); the
 * point must resolve to a tile (npRelocate keeps the old tile when it does
 * not). A rejected POS is logged once and counted; the host sim keeps the
 * body (stick fed again once the pin goes stale), and the client snaps
 * back to the host record on a >512 gap. While fresh (<=45 frames) the
 * body is re-pinned every frame, pre-tick, so a stale button cannot walk
 * it off the authoritative position. */
#define NP_AUTH_SPEED 60.0f
#define NP_AUTH_SLACK 150.0f
static void npHostApplyRemotePos(void)
{
    struct player *p;

    if (!s_netauth || s_role != NP_ROLE_HOST || !s_remoteHave || !npInStage())
        return;
    p = g_playerPointers[1];
    if (!p || !p->prop)
        return;
    s_authAge++;
    s_authFramesSince++;
    if (s_authHold > 0) {
        s_authHold--;
        s_remotePosFresh = 0;
        return;
    }
    if (s_remotePosFresh) {
        const f32 *q = s_remote.pos;
        const f32 *ref = s_authHave ? s_authPos : p->field_488.collision_position.f;
        int ok = 1;
        u32 frames = s_authFramesSince > 60 ? 60 : (s_authFramesSince ? s_authFramesSince : 1);
        f32 d = 0.0f;

        s_remotePosFresh = 0;
        for (int k = 0; k < 3; k++)
            if (!isfinite(q[k]) || fabsf(q[k]) > NETPLAY_POS_MAX)
                ok = 0;
        if (ok) {
            f32 dx = q[0] - ref[0], dy = q[1] - ref[1], dz = q[2] - ref[2];
            d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (d > NP_AUTH_SPEED * (f32)frames + NP_AUTH_SLACK)
                ok = 0;
        }
        if (!ok) {
            s_authRejects++;
            if (!s_authRejectLogged) {
                s_authRejectLogged = 1;
                sysLogPrintf(LOG_WARNING,
                    "NET: rejected the client's position (%.1f,%.1f,%.1f): "
                    "%.1f units from the last accepted over %u frame(s) "
                    "(cap %.0f/frame); further rejects counted, not logged",
                    (double)q[0], (double)q[1], (double)q[2], (double)d,
                    (unsigned)frames, (double)NP_AUTH_SPEED);
            }
        } else {
            f32 spd = d / (f32)frames;
            if (spd > s_authMaxSpeed)
                s_authMaxSpeed = spd;
            s_authPos[0] = q[0]; s_authPos[1] = q[1]; s_authPos[2] = q[2];
            s_authTileHint =
                npTileValidateHint(s_remote.tile, q[0], q[2],
                                   "the client's POS tile");   /* D1074 */
            s_authHave = 1;
            s_authAge = 0;
            s_authFramesSince = 0;
        }
    }
    if (s_authHave && s_authAge <= 45) {
        coord3d to;
        const f32 *cp = p->field_488.collision_position.f;
        f32 dx = s_authPos[0] - cp[0], dz = s_authPos[2] - cp[2];
        to.f[0] = s_authPos[0]; to.f[1] = s_authPos[1]; to.f[2] = s_authPos[2];
        /* D1074: the validated tile of the last accepted POS rides the pin
         * as npRelocate's hint, so the held (position, tile) pair is the
         * client's own, not a fresh search at the held position. */
        npRelocate(p, &to, (dx * dx + dz * dz) > 200.0f * 200.0f,
                   s_authTileHint);
    }
}

/* D1069: full-screen own view: in a live online stage the local seat 0
 * renders full-screen and the mirrored remote seat's view is never drawn
 * (it is still simulated). Seat 0 is the local seat on both sides. */
int netplayFullViewLocal(s32 playernum)
{
    return s_active && npInStage() && getPlayerCount() == 2 && playernum == 0;
}

static int npBodyOk(const struct player *p);
/* D1070: the renderer's truth about the remote body. The ONSCREEN flag of
 * the remote seat's prop is set by the body tick (chrTick: posIsOnScreen +
 * the matrix/display-list build) during the LOCAL seat's iteration of
 * lvlRender, i.e. it is exactly "this frame's local view drew the remote
 * body". It is sampled in the hide hook, which runs at the end of each
 * seat's iteration (seat 0 = the local view; seat 1's iteration re-runs the
 * ticks from the hidden camera and must not be sampled). */
static u32  s_visFrames = 0;      /* in-stage frames sampled */
static u32  s_visOn = 0;          /* ... remote body drawn (ONSCREEN) */
static u32  s_visBodyOk = 0;      /* ... remote body registered + enabled */
static int  s_visNow = 0;
static s32  s_seatViewStage = -1;   /* D1117: the stage whose mirror-seat viewport stays hidden */
static u32  s_faceN = 0, s_faceOn = 0;   /* NP_VW window: frames / remote drawn */
static f32  s_visMinDist = 1.0e9f;
static f32  s_visDist = 0.0f;

/* Why-not-drawn mask, re-running posIsOnScreen's stages against the local
 * view at the end of its iteration: 1 = no room of the remote prop is in the
 * rendered/walked set, 2 = fogged out, 4 = outside the view cone
 * (sub_GAME_7F054C58), 8 = outside the screen box. 0 = every stage passes. */
static u32 s_visWhy = 0;
static f32 s_visView[3];
static f32 s_visAim = 0.0f;   /* degrees between the local view's horizontal forward and the direction to the remote */
static void npVisWhy(struct player *r)
{
    extern u8 portBgRoomWalkSeen(s32 roomID);
    extern s32 fogPositionIsVisibleThroughFog(coord3d *pos, f32 range);
    extern bool sub_GAME_7F054C58(coord3d *coord, f32 arg1);
    extern bool camIsPosInScreen(coord3d *vec_scale, f32 norm_scale);
    extern void chraiGetPropRoomIds(PropRecord *self, s32 *roomids);
    extern f32 getinstsize(Model *arg0);
    s32 ids[8];
    s32 *rp;
    int seen = 0;
    f32 sz;

    s_visWhy = 0;
    {
        struct player *l = g_playerPointers[0];
        const f32 *v = l->field_488.applied_view.f;
        f32 dx = r->prop->pos.x - l->field_488.pos.x, dz = r->prop->pos.z - l->field_488.pos.z;
        f32 dl = sqrtf(dx * dx + dz * dz), vl = sqrtf(v[0] * v[0] + v[2] * v[2]);
        s_visAim = (dl > 1.0f && vl > 0.001f) ? (dx * v[0] + dz * v[2]) / (dl * vl) : -9.0f; /* cos of the aim error */
        s_visView[0] = v[0]; s_visView[1] = v[1]; s_visView[2] = v[2];
    }
    if (!r->prop->chr || !r->prop->chr->model)
        return;
    sz = getinstsize(r->prop->chr->model);
    chraiGetPropRoomIds(r->prop, ids);
    for (rp = ids; *rp >= 0; rp++)
        if (portBgRoomWalkSeen(*rp)) { seen = 1; break; }
    if (!seen) { s_visWhy = 1; return; }
    if (!fogPositionIsVisibleThroughFog(&r->prop->pos, sz)) s_visWhy |= 2;
    if (!sub_GAME_7F054C58(&r->prop->pos, sz))               s_visWhy |= 4;
    if (!camIsPosInScreen(&r->prop->pos, sz))                s_visWhy |= 8;
}

static void npVisSample(void)
{
    struct player *l = g_playerPointers[0], *r = g_playerPointers[1];
    if (!l || !r || !l->prop || !r->prop)
        return;
    s_visFrames++;
    s_visNow = (r->prop->flags & PROPFLAG_ONSCREEN) != 0;
    if (s_visNow) s_visOn++;
    if (npBodyOk(r)) s_visBodyOk++;
    npVisWhy(r);
    if (s_visWarp && s_traceFrame >= NP_VW_FROM && s_traceFrame <= NP_VW_TO) {
        s_faceN++;
        if (s_visNow) s_faceOn++;
    }
    {
        f32 dx = r->field_488.collision_position.f[0] - l->field_488.collision_position.f[0];
        f32 dz = r->field_488.collision_position.f[2] - l->field_488.collision_position.f[2];
        s_visDist = sqrtf(dx * dx + dz * dz);
        if (s_visDist < s_visMinDist) s_visMinDist = s_visDist;
    }
}

/* D1117 measurement first, cure after it: GE_NETSEATVIEW=<anything> (inert
 * unset, GE_ONLINE-only, logs its own arming, changes nothing an honest run
 * does) prints every hidden->shown flip of a seat's view while a stage is
 * loaded. That flip is the observable half of "the game went split screen on
 * host's view" (D1117): netplayHideSeatView's gate is session-scoped, so the
 * peer dropping un-hid the mirror seat's viewport under a live co-op stage. */
int netplayHideSeatView(s32 playernum)
{
    static int s_knob = -1;
    static signed char s_lastHidden[4] = { -1, -1, -1, -1 };
    int live = s_active && npInStage() && getPlayerCount() == 2;
    int hidden;

    /* D1117: the hide is stage-scoped, not session-scoped. The mirror seat is
     * present-but-idle once the peer is gone (netplaySeat1Sample keeps feeding
     * it a virtual idle pad), so a viewport for it is a second screen for a seat
     * nobody is in -- the maintainer's "then the game went split screen on
     * host's view". The latch arms while the session is live and is released
     * when the stage is left, so a later solo run of the same stage is not
     * hidden. */
    if (g_StageNum == LEVELID_TITLE)
        s_seatViewStage = -1;
    if (live && g_StageNum != LEVELID_TITLE)
        s_seatViewStage = g_StageNum;
    if (!live && s_seatViewStage >= 0 && npInStage() &&
        g_StageNum == s_seatViewStage && getPlayerCount() == 2)
        live = 1;                     /* orphaned mid-stage: the seat view stays hidden */
    hidden = live && playernum != 0;

    if (s_knob < 0) {
        const char *e = getenv("GE_NETSEATVIEW");
        s_knob = (e != NULL && *e != '\0') ? 1 : 0;
        if (s_knob)
            sysLogPrintf(LOG_WARNING,
                "SEATVIEW: GE_NETSEATVIEW armed -- logging every hidden->shown seat-view "
                "flip while a stage is loaded (test-only observation)");
    }
    if (s_knob && playernum >= 0 && playernum < 4) {
        if (hidden == 0 && s_lastHidden[playernum] == 1 &&
            npInStage() && g_StageNum != LEVELID_TITLE)
            sysLogPrintf(LOG_NOTE,
                "SEATVIEW: seat %d's view went hidden -> shown while stage %d is loaded "
                "(session active %d, co-op requested %d)", playernum, (int)g_StageNum,
                s_active, netCoopRequested());
        s_lastHidden[playernum] = (signed char)hidden;
    }
    if (live && playernum == 0)
        npVisSample();
    return hidden;
}

/* D1069: the mirror body's walk animation (bondviewRemotePlayerTick's
 * body-anim select) reads the seat's speedforwards / speedsideways /
 * speedtheta, NOT bondprevpos. The client sim runs the remote seat with
 * neutral input, so those are 0 and the pose freezes. The mirror's real
 * ground velocity (EMA of the per-frame displacement the server record
 * produces) is converted back into the stick-scale speeds and handed to the
 * anim select through netplayMirrorMotion (an inert GE_ONLINE hook there). */
extern f32 g_GlobalTimerDelta;                /* src/game/lv.c */
/* Ground units per tick at speedforwards == 1: self-calibrated from the LOCAL
 * seat's own sim (EMA of |displacement/dt| / |speedforwards| while it walks
 * straight at full stick), so no constant to get wrong across regions / speed boosts. */
static f32   s_mirK = 1.7f;   /* measured 1.7 on stage 27 (D1069); the EMA below refines it */
static f32   s_calPrev[3];
static int   s_calHave = 0;
static void npCalibrateK(struct player *p)
{
    const f32 *c = p->field_488.collision_position.f;
    f32 dt = g_GlobalTimerDelta < 0.5f ? 0.5f : g_GlobalTimerDelta;

    if (s_calHave && fabsf(p->speedforwards) > 0.9f && fabsf(p->speedsideways) < 0.1f) {
        f32 dx = c[0] - s_calPrev[0], dz = c[2] - s_calPrev[2];
        f32 r = sqrtf(dx * dx + dz * dz) / dt / fabsf(p->speedforwards);
        if (r > 1.2f && r < 4.0f)      /* blocked/sliding or snap samples fall outside */
            s_mirK += (r - s_mirK) * 0.02f;
    }
    s_calPrev[0] = c[0]; s_calPrev[1] = c[1]; s_calPrev[2] = c[2];
    s_calHave = 1;
}
#define NP_MIR_K s_mirK
static f32   s_mirVel[NET_PLAYER_CAPACITY][2];   /* EMA x,z displacement per tick */
static f32   s_mirFwd[NET_PLAYER_CAPACITY];
static f32   s_mirSide[NET_PLAYER_CAPACITY];

static void npMirrorVel(s32 i, const f32 *before, const f32 *after, int snap)
{
    f32 dt = g_GlobalTimerDelta < 0.5f ? 0.5f : g_GlobalTimerDelta;
    f32 vx = snap ? 0.0f : (after[0] - before[0]) / dt;
    f32 vz = snap ? 0.0f : (after[2] - before[2]) / dt;
    struct player *p = g_playerPointers[i];
    f32 tx, tz;

    s_mirVel[i][0] += (vx - s_mirVel[i][0]) * 0.3f;
    s_mirVel[i][1] += (vz - s_mirVel[i][1]) * 0.3f;
    /* facing from the (just-set) yaw: theta_transform = (-sin, 0, cos) */
    tx = -sinf(p->vv_theta * 0.01745329252f);
    tz =  cosf(p->vv_theta * 0.01745329252f);
    {
        f32 fw = s_mirVel[i][0] * tx + s_mirVel[i][1] * tz;
        f32 sd = -s_mirVel[i][0] * tz + s_mirVel[i][1] * tx;
        f32 m = sqrtf(fw * fw + sd * sd) / NP_MIR_K;
        if (m > 1.0f) {     /* keep the direction; the stick-scale speed caps at 1 */
            fw /= m * NP_MIR_K; sd /= m * NP_MIR_K;
            s_mirFwd[i] = fw; s_mirSide[i] = sd;
        } else {
            s_mirFwd[i] = fw / NP_MIR_K; s_mirSide[i] = sd / NP_MIR_K;
        }
    }
}

/* Called by the body-anim select for every non-current player. */
void netplayMirrorMotion(s32 index)
{
    struct player *p;
    if (!s_active || s_role != NP_ROLE_CLIENT || index <= 0 || index >= NET_PLAYER_CAPACITY)
        return;
    p = g_playerPointers[index];
    if (!p)
        return;
    p->speedforwards = s_mirFwd[index];
    p->speedsideways = s_mirSide[index];
    p->speedtheta = 0.0f;
}

/* Client: interpolate the server-recorded state into the player structs
 * (the port-net bwalkUpdateRemote pattern: ~3-tick lerp, snap on a large
 * delta or the first sample). */
static void npClientApplyState(void)
{
    s32 n = getPlayerCount();
    int i;

    if (n < 1 || n > NET_PLAYER_CAPACITY)
        return;
    for (i = 0; i < n; i++) {
        struct npState t;
        struct player *p;
        coord3d *cp;
        int local = (i == 0);
        int grace;

        s32 w = npClientSeatFromWire(i);   /* the server's id for local seat i */

        if (!s_have[w] || !npFindTarget(w, &t))
            continue;
        p = g_playerPointers[i];
        if (!p || !p->prop)
            continue;
        cp = &p->field_488.collision_position;
        f32 mbefore[3] = { cp->f[0], cp->f[1], cp->f[2] };

        /* D1068: the post-respawn grace (both seats): DEAD in the record is
         * stale until a STATE sample shows the seat alive. */
        grace = 0;
        if (s_respGrace[i] > 0) {
            if (t.flags & NET_STATE_DEAD) {
                s_respGrace[i]--;
                grace = 1;
            } else {
                s_respGrace[i] = 0;
            }
        }

        /* Position: snap on a large delta (respawn, room teleport, the
         * first sample after a long silence), else advance 1/3 of the
         * remaining distance toward the target per frame (~3-tick
         * convergence). */
        {
            int force = fabsf(t.pos[0] - cp->f[0]) > 512.0f ||
                fabsf(t.pos[1] - cp->f[1]) > 512.0f ||
                fabsf(t.pos[2] - cp->f[2]) > 512.0f;
            coord3d to;
            f32 before[3] = { cp->f[0], cp->f[1], cp->f[2] };
            int ownAuth = local && s_netauth;
            if (ownAuth && s_ownSnap && !(t.flags & NET_STATE_DEAD)) {
                /* respawn / stage start: the server's pad choice wins */
                force = 1;
                s_ownSnap = 0;
                s_posSuppress = 20;
            }
            if (ownAuth && !force && !(t.flags & NET_STATE_DEAD) && s_traceFrame < 120) {
                /* D1073: the first snap can land on a record from before the
                 * host placed this seat (a solo stage loads slower than an MP
                 * one), leaving the client on its own local-seat-0 pad while
                 * the host's record is another pad; the host then adopts the
                 * client's POS and both bodies end up on one pad. Early in
                 * the stage a large gap re-takes the host's pad. */
                f32 gx = t.pos[0] - cp->f[0], gz = t.pos[2] - cp->f[2];
                if (gx * gx + gz * gz > 50.0f * 50.0f) {
                    force = 1;
                    s_posSuppress = 20;
                }
            }
            if (ownAuth && !force) {
                /* client-authoritative own movement: no lerp (the local
                 * sim's collision-correct position is what the server
                 * adopts); only a snap (above) moves it. */
                s_traceCorr[i] = 0.0f;
                s_traceGap[i] = sqrtf((t.pos[0] - cp->f[0]) * (t.pos[0] - cp->f[0]) +
                                      (t.pos[2] - cp->f[2]) * (t.pos[2] - cp->f[2]));
                s_traceRec[i][0] = t.pos[0]; s_traceRec[i][1] = t.pos[1]; s_traceRec[i][2] = t.pos[2];
                goto own_pos_done;
            }
            if (force) {
                to.f[0] = t.pos[0];
                to.f[1] = t.pos[1];
                to.f[2] = t.pos[2];
            } else {
                const f32 k = 1.0f / 3.0f;
                to.f[0] = cp->f[0] + (t.pos[0] - cp->f[0]) * k;
                to.f[1] = cp->f[1] + (t.pos[1] - cp->f[1]) * k;
                to.f[2] = cp->f[2] + (t.pos[2] - cp->f[2]) * k;
            }
            /* Physics + render position + stan/room in one step.
             * D1074: the sender's tile (validated above the wire: in-range +
             * the within-tile bounds test for `to`) rides as npRelocate's
             * hint, so the mirror body keeps the sender's own tile instead
             * of re-deriving a lower/phantom floor from the search. */
            {
                StandTile *hint = npTileValidateHint(t.tile, to.f[0], to.f[2],
                                                     "the STATE tile");
                npRelocate(p, &to, force, hint);
            }
            {
                f32 dx = cp->f[0] - before[0], dy = cp->f[1] - before[1], dz = cp->f[2] - before[2];
                s_traceCorr[i] = sqrtf(dx * dx + dy * dy + dz * dz);
                s_traceGap[i] = sqrtf((t.pos[0] - cp->f[0]) * (t.pos[0] - cp->f[0]) +
                                      (t.pos[2] - cp->f[2]) * (t.pos[2] - cp->f[2]));
                s_traceRec[i][0] = t.pos[0]; s_traceRec[i][1] = t.pos[1]; s_traceRec[i][2] = t.pos[2];
                if (s_traceCorr[i] > 0.01f)
                    s_corrCount++;
            }
        }
        own_pos_done:

        if (local) {
            npCalibrateK(p);
            /* Local player: the live mouse/stick owns the camera here —
             * the server echo is our own camera ~1 RTT stale. Correct
             * only small drift (the non-deterministic integrator parts);
             * a large delta means the echo is just stale — do not fight
             * the live input. */
            f32 dy = t.yaw - p->vv_theta;
            f32 dp = t.pitch - p->vv_verta;
            if (!s_netauth) {   /* GE_NETAUTH: the live camera is the authority */
                if (fabsf(dy) < 5.0f)
                    p->vv_theta += dy * 0.25f;
                if (fabsf(dp) < 5.0f)
                    p->vv_verta += dp * 0.25f;
            }
        } else {
            /* Remote: the client's local sim does not drive this player's
             * camera (neutral input) — set it from the server directly. */
            p->vv_theta = t.yaw;
            p->vv_verta = t.pitch;
            /* Zero the remote's animation velocity (PD zeroes the remote's
             * shot speed): the game derives the walk-anim velocity from
             * pos - bondprevpos, so park bondprevpos on the new position. */
            /* D1069: bondprevpos is NOT what animates the body (see
             * netplayMirrorMotion); keep the previous position there so
             * distance_traveled etc. see the real movement, and derive the
             * anim speeds from the displacement. A snap frame has no
             * velocity (prevpos = new pos). */
            {
                int snapped = fabsf(cp->f[0] - mbefore[0]) > 200.0f ||
                              fabsf(cp->f[2] - mbefore[2]) > 200.0f;
                const f32 *pv = snapped ? cp->f : mbefore;
                p->bondprevpos.f[0] = pv[0];
                p->bondprevpos.f[1] = pv[1];
                p->bondprevpos.f[2] = pv[2];
                npMirrorVel(i, mbefore, cp->f, snapped);
            }
            /* The server's live aim/weapon state (the client's local sim
             * never equips for the remote seat). */
            p->insightaimmode = (t.flags & NET_STATE_AIMMODE) != 0;
            /* D1164 (lane #2 F6): validate instead of aliasing. ITEM_IDS runs to 88
             * (src/bondconstants.h:4228); the two wire bytes carry 0..65535, and masking
             * with 0x3f mapped the item end of the enum (GOLDENEYEKEY through TOKEN) onto
             * valid low ids - an honest host carrying one mirrored the wrong weapon, and a
             * hostile one got any in-range weapon on this side's mirror body. Out of range
             * now means this side's mirrored weapon is left alone. */
            if ((u32)t.weapon <= (u32)ITEM_IDS_MAX)
                p->hands[GUNRIGHT].weaponnum = (ITEM_IDS)t.weapon;
            else if (!s_weaponRejectLogged) {
                s_weaponRejectLogged = 1;
                sysLogPrintf(LOG_NOTE,
                    "NET: STATE weapon id %u is outside ITEM_IDS (max %d); this side's "
                    "mirrored weapon left alone", (unsigned)t.weapon, (int)ITEM_IDS_MAX);
            }
        }

        if (!local) {
            /* Health / crouch / death are the SERVER's record:
             * authoritative for the remote player, but a ~1 RTT stale
             * echo of the client's OWN state for the local player --
             * applying it would flicker the local stance/health back.
             * Death is additive wherever applied (the server can add
             * it; clearing it is the P3 respawn ucmd -- a stale "alive"
             * echo must not resurrect a player on the death screen). */
            if (!grace)
                p->bondhealth = t.health;
            p->crouchpos = (t.flags & NET_STATE_CROUCH) ? CROUCH_SQUAT : CROUCH_STAND;
            /* D1068: the mirror dies through the game's own kill path
             * (death anim, previous_collision_info, weapons off, the
             * lifetime books) under set_cur_player -- the same way the
             * local seat does -- not a bare bonddead=1. Edge only: the
             * death sequence advances bonddead 1 -> 2 itself, and a
             * level write every frame would reset it. */
            if ((t.flags & NET_STATE_DEAD) && !grace && !p->bonddead) {
                s32 saved = get_cur_playernum();
                set_cur_player(i);
                bondviewKillCurrentPlayer();
                set_cur_player(saved);
                sysLogPrintf(LOG_NOTE, "NET: server killed the mirrored player (seat %d)", (int)i);
            }
        } else {
            /* The client's OWN player: damage and death are server-side
             * (the host's sim of the remote seat takes the hits), so the
             * server record is authoritative downward. Health only lowers
             * (a stale echo never undoes local state; a respawn resets it
             * via the event). Death runs the game's own kill path (death
             * cam, fade, the "press start" respawn screen whose request
             * goes to the server) -- unless a respawn just landed: STATE
             * (unreliable) and RESPAWN_EVT (reliable) do not order across
             * channels, so a pre-respawn DEAD echo can arrive after it. */
            if (!grace && !p->bonddead) {
                if (t.health < p->bondhealth)
                    p->bondhealth = t.health;
                if ((t.flags & NET_STATE_DEAD) || p->bondhealth <= 0.0f) {
                    s32 saved = get_cur_playernum();
                    set_cur_player(i);
                    bondviewKillCurrentPlayer();
                    set_cur_player(saved);
                    sysLogPrintf(LOG_NOTE, "NET: server killed the local player (seat %d)", (int)i);
                }
            }
        }
    }
}

/* Client: capture the local fixed point and send the delta move. */
static void npClientSendMove(void)
{
    struct netplaySample cap;

    if (s_role != NP_ROLE_CLIENT)
        return;
    if (!npInStage()) {
        s_ownSnap = 1;   /* D1069: the next stage start takes the host's spawn first */
        return;
    }
    inputNetLocalSampleGet(&cap);
    cap.button |= npRespPress();
    cap.ack = netChrClientAck();   /* R2 (D1078): the newest guard SNAP applied */
    {
        struct player *me = g_playerPointers[0];
        if (me && me->prop) {
            cap.pos[0] = me->field_488.collision_position.f[0];
            cap.pos[1] = me->field_488.collision_position.f[1];
            cap.pos[2] = me->field_488.collision_position.f[2];
            /* D1074: my own current tile as a u16 ordinal (0xFFFF when
             * absent) -- the host adopts it with my POS. */
            cap.tile = npTileOrdinal(me->field_488.current_tile_ptr);
        } else {
            cap.pos[0] = s_lastSent.pos[0];
            cap.pos[1] = s_lastSent.pos[1];
            cap.pos[2] = s_lastSent.pos[2];
            cap.tile = s_lastSent.tile;
        }
    }

    if (s_sanOn && !s_sanFired) {
        /* Gate B: send two deliberately malformed MOVEs (an
         * out-of-range float, then a NaN) through the normal sender
         * path, then a good MOVE carrying the marker camera. Each
         * advances the wire seq; the last also becomes the new
         * delta-compression base. */
        s_sanFired = 1;
        u8 buf[NP_MOVE_BUF];
        size_t len;
        struct netplaySample bad = cap;
        union { f32 f; u32 i; } nanU;

        bad.aimX = 1.0e30f;
        bad.aimY = 0.0f;
        s_moveSeq = (u16)(s_moveSeq + 1);
        len = npMoveEncode(buf, sizeof(buf), s_moveSeq, NET_MOVE_AIM, &bad);
        if (len)
            netClientSendRawUnreliable(buf, (u32)len);

        nanU.i = 0x7FC00000u;   /* IEEE NaN (all-ones exponent) */
        bad.aimX = nanU.f;
        s_moveSeq = (u16)(s_moveSeq + 1);
        len = npMoveEncode(buf, sizeof(buf), s_moveSeq, NET_MOVE_AIM, &bad);
        if (len)
            netClientSendRawUnreliable(buf, (u32)len);

        cap.camYawDeg = NP_SAN_MARKER_CAM_YAW;
        s_moveSeq = (u16)(s_moveSeq + 1);
        len = npMoveEncode(buf, sizeof(buf), s_moveSeq,
                           (u16)(NET_MOVE_BUTTON | NET_MOVE_STICKX |
                                  NET_MOVE_STICKY | NET_MOVE_AIM |
                                  NET_MOVE_CAM | NET_MOVE_CROUCH),
                           &cap);
        if (len) {
            netClientSendRawUnreliable(buf, (u32)len);
            s_lastSent = cap;
        }
        sysLogPrintf(LOG_NOTE,
            "NET-SAN: sent the sanitize burst (bad aim 1e+30, NaN, then a "
            "good MOVE with the marker camYaw=%.3f)",
            (double)NP_SAN_MARKER_CAM_YAW);
    }
    {
        u16 dirty = 0;
        if (cap.button != s_lastSent.button)
            dirty |= NET_MOVE_BUTTON;
        if (cap.stickX != s_lastSent.stickX)
            dirty |= NET_MOVE_STICKX;
        if (cap.stickY != s_lastSent.stickY)
            dirty |= NET_MOVE_STICKY;
        if (fabsf(cap.aimX - s_lastSent.aimX) > 1e-4f ||
            fabsf(cap.aimY - s_lastSent.aimY) > 1e-4f)
            dirty |= NET_MOVE_AIM;
        if (fabsf(cap.camYawDeg - s_lastSent.camYawDeg) > 1e-3f ||
            fabsf(cap.camPitchDeg - s_lastSent.camPitchDeg) > 1e-3f)
            dirty |= NET_MOVE_CAM;
        if (cap.crouch != s_lastSent.crouch)
            dirty |= NET_MOVE_CROUCH;
        if (cap.ack != s_lastSent.ack)
            dirty |= NET_MOVE_ACK;
        if (s_netauth) {
            /* the own position: on change, and in every full keyframe
             * (<=30 frames apart even when nothing changed -- a dropped
             * stop / button-release packet is healed by the next one) */
            int keyframe = 0;
            /* D1069: no POS until the own player has snapped to the host's
             * first STATE record for it (stage start / respawn): the host
             * owns the spawn pad; the client sim's own pick is a different
             * pad (or the same one -> the two players spawn inside each
             * other, and the host rejects the far POS at stage start). */
            /* ...and none while the sim is still placing the seat at its own
             * pad every frame (the stage-start hold) and the apply has to
             * re-snap it to the host's pad: that frame's sim position is the
             * wrong pad, not the player's. */
            if (s_ownSnap || s_traceCorr[0] > 50.0f)
                ;
            else if (s_posSuppress > 0)
                s_posSuppress--;
            else if (fabsf(cap.pos[0] - s_lastSent.pos[0]) > 0.05f ||
                     fabsf(cap.pos[1] - s_lastSent.pos[1]) > 0.05f ||
                     fabsf(cap.pos[2] - s_lastSent.pos[2]) > 0.05f ||
                     cap.tile != s_lastSent.tile)   /* D1074: a tile change resends the POS */
                dirty |= NET_MOVE_POS;
            if (++s_sendKeyCount >= 30) {
                keyframe = 1;
                dirty = (u16)(NET_MOVE_BUTTON | NET_MOVE_STICKX | NET_MOVE_STICKY |
                              NET_MOVE_AIM | NET_MOVE_CAM | NET_MOVE_CROUCH | NET_MOVE_ACK |
                              ((s_posSuppress > 0 || s_ownSnap || s_traceCorr[0] > 50.0f) ? 0 : NET_MOVE_POS));
            }
            if (keyframe)
                s_sendKeyCount = 0;
        }
        if (dirty) {
            u8 buf[NP_MOVE_BUF];
            size_t len;
            s_moveSeq = (u16)(s_moveSeq + 1);
            len = npMoveEncode(buf, sizeof(buf), s_moveSeq, dirty, &cap);
            if (len) {
                f32 keep[3] = { s_lastSent.pos[0], s_lastSent.pos[1], s_lastSent.pos[2] };
                u16 keepTile = s_lastSent.tile;   /* D1074 */
                netClientSendRawUnreliable(buf, (u32)len);
                s_lastSent = cap;
                if (!(dirty & NET_MOVE_POS)) {   /* an unsent pos stays dirty */
                    s_lastSent.pos[0] = keep[0];
                    s_lastSent.pos[1] = keep[1];
                    s_lastSent.pos[2] = keep[2];
                    s_lastSent.tile = keepTile;
                }
            }
        }
    }

    if (s_tileBad && !s_tileBadClientFired && s_netauth && s_traceFrame >= 120 && g_StageNum != 90) {
        /* D1074 bad-packet gate: one MOVE whose POS tile ordinal is
         * corrupted to 65534 (always >= the tile count) -- the host's
         * decoder must drop the hint (log + search fallback) and keep
         * the session. The position itself is the real one, so the
         * adoption path (and the auth speed window) behave normally. */
        u8 buf[NP_MOVE_BUF];
        size_t len;

        s_tileBadClientFired = 1;
        s_moveSeq = (u16)(s_moveSeq + 1);
        len = npMoveEncode(buf, sizeof(buf), s_moveSeq, NET_MOVE_POS, &cap);
        if (len >= NET_MSG_OVERHEAD + 4 + 14) {
            size_t toff = NET_MSG_OVERHEAD + 4 + 12;

            buf[toff] = 0xFF;
            buf[toff + 1] = 0xFE;
            netClientSendRawUnreliable(buf, (u32)len);
            sysLogPrintf(LOG_WARNING,
                "NETTILEBAD: sent a MOVE whose POS tile ordinal is corrupted "
                "to 65534 (>= the tile count); the host must drop the hint "
                "and use the search fallback");
        }
    }
}

/* ------------------------------------------------------------------ */
/* GE_NETDEMO: the scripted synthetic seat moves (the D1056 gate A)    */
/* ------------------------------------------------------------------ */

/* D1076 (R1 piece 0): the stuck -> USE harness (GE_NETDEMO_USE=1). Called from
 * npDemoTick after the walk script chose this frame's pad. */
static void npDemoUseTick(struct player *p0, u16 *button, s8 *stickY)
{
    const f32 *cp = p0->field_488.collision_position.f;
    int room = p0->field_488.current_tile_ptr ? (int)p0->field_488.current_tile_ptr->room : -1;
    char side = (s_role == NP_ROLE_HOST) ? 'H' : 'C';
    int ost = 0, onscr = 0;

    if (room != s_useRoom) {
        sysLogPrintf(LOG_WARNING, "NETUSE side=%c f=%u room %d->%d pos=%.1f,%.1f,%.1f",
                     side, (unsigned)s_demoFrame, s_useRoom, room,
                     (double)cp[0], (double)cp[1], (double)cp[2]);
        s_useRoom = room;
    }
    if (s_useMode == 1) {            /* TURN toward the door, no B */
        f32 d = p0->vv_theta - s_useFace;
        while (d > 180.0f) d -= 360.0f;
        while (d < -180.0f) d += 360.0f;
        p0->vv_theta = s_useFace;
        *button = 0; *stickY = 0;
        netCoopDoorProbe(s_useDoor, &ost, &onscr);
        if (ost != 0 || netCoopDoorOpenPosition(s_useDoor) >= 0.5f) {   /* D1076 A2: the other seat got there first */
            sysLogPrintf(LOG_WARNING, "NETUSE side=%c f=%u abort press door=%d: no longer closed (openstate=%d)",
                         side, (unsigned)s_demoFrame, s_useDoor, ost);
            s_useMode = 0; s_useWinF = 0;
            return;
        }
        if ((s_demoFrame - s_useModeF >= 2 && d < 15.0f && d > -15.0f) || s_demoFrame - s_useModeF >= 60) {
            netCoopDoorProbe(s_useDoor, &ost, &onscr);
            s_useState0 = ost; s_useOnscr = onscr;
            sysLogPrintf(LOG_WARNING,
                "NETUSE side=%c f=%u press door=%d after %u turn frames (yaw err %.1f%s): openstate=%d onscreen=%d",
                side, (unsigned)s_demoFrame, s_useDoor, (unsigned)(s_demoFrame - s_useModeF), (double)d,
                (s_demoFrame - s_useModeF >= 60) ? ", GAVE UP waiting" : "", ost, onscr);
            s_useMode = 2; s_useModeF = s_demoFrame; s_usePresses++;
        }
        return;
    }
    if (s_useMode == 2) {            /* PRESS: hold B until the door's openstate changes or 30 frames */
        p0->vv_theta = s_useFace;
        netCoopDoorProbe(s_useDoor, &ost, &onscr);
        *button = NP_PAD_B; *stickY = 0;
        if (ost != s_useState0 || s_demoFrame - s_useModeF >= 30) {
            int changed = (ost != s_useState0);
            if (changed) s_usePressOpened++;
            sysLogPrintf(LOG_WARNING,
                "NETUSE side=%c f=%u release door=%d after %u frames: openstate %d->%d %s (presses=%u changed=%u)",
                side, (unsigned)s_demoFrame, s_useDoor, (unsigned)(s_demoFrame - s_useModeF),
                s_useState0, ost, changed ? (side == 'H' ? "CHANGED" : "OBSERVED-CHANGE") : "no change", (unsigned)s_usePresses, (unsigned)s_usePressOpened);
            s_useMode = 3; s_useModeF = s_demoFrame;
        }
        return;
    }
    if (s_useMode == 3) {            /* COOLDOWN: stand still */
        *button = 0; *stickY = 0;
        if (s_demoFrame - s_useModeF >= NP_USE_COOLDOWN) {
            s_useMode = 0; s_useWinF = 0;
        }
        return;
    }
    if (s_useWinF == 0) {
        s_useWinF = s_demoFrame; s_useWinPos[0] = cp[0]; s_useWinPos[1] = cp[2];
        return;
    }
    if (s_demoFrame - s_useWinF >= NP_USE_WINDOW) {
        f32 dx = cp[0] - s_useWinPos[0], dz = cp[2] - s_useWinPos[1];
        f32 prog = sqrtf(dx * dx + dz * dz);
        if (prog < NP_USE_MINMOVE) {
            f32 dpos[3], ddist = 0.0f;
            int dord = netCoopDoorNearest(cp, dpos, &ddist);
            int dst = 0, donscr = 0;
            if (dord >= 0) {
                /* D1076 A2: only a door that is closed and stationary is a press
                 * target (retail: a second B on an opening door closes it). An
                 * opening/open/closing door is a pass-through: keep walking. */
                netCoopDoorProbe(dord, &dst, &donscr);
                if (dst != 0 || netCoopDoorOpenPosition(dord) >= 0.5f) {
                    sysLogPrintf(LOG_WARNING,
                        "NETUSE side=%c f=%u stall: door=%d not closed (openstate=%d pos=%.3f): no press, walking on",
                        side, (unsigned)s_demoFrame, dord, dst, (double)netCoopDoorOpenPosition(dord));
                    dord = -2;
                }
            }
            if (dord == -2) {
                ;   /* pass-through: leave the heading alone */
            } else if (dord >= 0) {
                /* (1) a door in interact range: turn to face it first, then press */
                f32 face = (f32)(atan2((double)(dpos[0] - cp[0]), (double)(-(dpos[2] - cp[2]))) * (180.0 / NP_PI)) + 180.0f;   /* D1070: the engine's forward is the opposite of the atan2 bearing */
                if (face > 180.0f) face -= 360.0f;
                s_useYawOff = face - s_useBaseYaw;
                s_useFace = face; s_useDoor = dord;
                s_useMode = 1; s_useModeF = s_demoFrame;
                sysLogPrintf(LOG_WARNING,
                    "NETUSE side=%c f=%u stall: door=%d dist=%.0f bearing=%.1f (turning first) at %.1f,%.1f,%.1f room=%d",
                    side, (unsigned)s_demoFrame, dord, (double)ddist, (double)face,
                    (double)cp[0], (double)cp[1], (double)cp[2], room);
            } else {
                /* (2) no door in range: turn ~90 degrees (alternating) and keep walking */
                s_useYawOff += 90.0f * (f32)s_useTurnSign;
                sysLogPrintf(LOG_WARNING,
                    "NETUSE side=%c f=%u stall: no door in range, turn=%d at %.1f,%.1f,%.1f room=%d",
                    side, (unsigned)s_demoFrame, 90 * s_useTurnSign, (double)cp[0], (double)cp[1], (double)cp[2], room);
                s_useTurnSign = -s_useTurnSign;
            }
        }
        s_useWinF = s_demoFrame; s_useWinPos[0] = cp[0]; s_useWinPos[1] = cp[2];
    }
}

/* Runs once per frame from netplayFrameHook (game thread, the snapshot
 * path) while a demo session is live and a stage runs. Seat 0 is local
 * on both sides, so the script drives the local player's real sim
 * (movement via the pad fixed point — the walk channel of the seat's
 * control style, D1057: the default port style (NaturalPitch SOLITARE)
 * walks from the digital C-up, not the analog stick; aim via the
 * camera writes the port's own paths use)
 * and, on the client, what the client's MOVE capture sends.
 *
 * Host's local player: walks forward and sweeps the camera slowly,
 * firing on a sparse duty cycle (a moving target).
 * Client's local player: chases the remote (the host's player, as the
 * client interpolates it from the STATE), aims the camera at it — the
 * engine's view convention is forward =
 * (cos p*sin t, sin p, -cos p*cos t) with f[1] up (bondview2.c's
 * cutscene look-at math) — and fires on a duty cycle once in range.
 */
static void npDemoTick(void)
{
    struct player *p0 = g_playerPointers[0];
    u16 button = 0;
    s8 stickY = NP_STICK_FWD;

    if (!p0 || !p0->prop)
        return;
    s_demoFrame++;

    /* D1057: pick the walk channel the active control style consumes.
     * GE's 1.2/SOLITARE (ct 1) and 1.4/GOODNIGHT (ct 3) — the port's
     * default (Input.NaturalPitch=1) — walk from the digital C-up
     * (bondview2.c bondviewProcessInput: digitalStepForward <-
     * U_JPAD|U_CBUTTONS); in that style the stick's Y is the pitch
     * channel, so the original stick-only script left the scripted
     * players frozen at spawn. The 1.1/HONEY (ct 0) and 1.3/KISSY
     * (ct 2) styles walk from the analog stick. ct >= 4 is the
     * dual-controller family, whose walk comes from the second pad
     * (seat + playerCount) this fixed point does not own; the gate runs
     * under the default single-pad style. */
    {
        s32 ct = p0->cur_player_control_type_0;
        if (ct == 1 || ct == 3) {
            stickY = 0;
            button |= NP_PAD_CUP;
        }
    }

    if (s_demoWalk) {
        /* Divergence-test script: the client walks forward continuously;
         * every 75 frames it turns (alternating +70/-40 degrees, so it
         * works along walls and through openings instead of pinning on
         * the first one). The host stands still. */
        if (s_role == NP_ROLE_CLIENT || s_demoWalk2) {
            u32 leg = s_demoFrame / 75;
            f32 yaw = 0.0f;
            for (u32 k = 0; k < leg; k++)
                yaw += (k & 1) ? -40.0f : 70.0f;
            s_useBaseYaw = yaw;
            p0->vv_theta = yaw + (s_demoUse ? s_useYawOff : 0.0f);
            p0->vv_verta = 0.0f;
        } else {
            button = 0;
            stickY = 0;
        }
    } else if (s_role == NP_ROLE_CLIENT) {
        struct player *remote = g_playerPointers[1];
        if (remote && remote->prop) {
            f32 dx = remote->field_488.collision_position.f[0] -
                p0->field_488.collision_position.f[0];
            f32 dy = remote->field_488.collision_position.f[1] -
                p0->field_488.collision_position.f[1];
            f32 dz = remote->field_488.collision_position.f[2] -
                p0->field_488.collision_position.f[2];
            f32 hd = sqrtf(dx * dx + dz * dz);
            if (hd > 1.0f) {
                /* Aim the camera at the remote player (the inverse of
                 * the engine's forward convention above); the forward
                 * stick then walks the local player toward where it
                 * looks. */
                p0->vv_theta =
                    (f32)(atan2((double)dx, (double)(-dz)) * (180.0 / NP_PI));
                p0->vv_verta =
                    (f32)(atan2((double)dy, (double)hd) * (180.0 / NP_PI));
            }
            if (s_demoFrame >= 120 &&
                sqrtf(hd * hd + dy * dy) < 800.0f &&
                (s_demoFrame % 90) < 4)
                button |= NP_PAD_FIRE;
        }
    } else {
        /* Host's local player (the target): a slow sweep, sparse fire. */
        p0->vv_theta += 0.15f;
        if (p0->vv_theta > 180.0f)  p0->vv_theta -= 360.0f;
        if (p0->vv_theta < -180.0f) p0->vv_theta += 360.0f;
        p0->vv_verta = 0.0f;
        if ((s_demoFrame % 120) < 4)
            button |= NP_PAD_FIRE;
    }

    /* D1070 GE_NETVISWARP: stand and aim at the remote seat. */
    if (s_visWarp && s_traceFrame + 60 >= NP_VW_WARP && s_traceFrame <= NP_VW_TO) {
        struct player *remote = g_playerPointers[1];
        button = 0;
        stickY = 0;
        if (remote && remote->prop) {
            f32 dx = remote->field_488.collision_position.f[0] - p0->field_488.collision_position.f[0];
            f32 dy = remote->field_488.collision_position.f[1] - p0->field_488.collision_position.f[1];
            f32 dz = remote->field_488.collision_position.f[2] - p0->field_488.collision_position.f[2];
            f32 hd = sqrtf(dx * dx + dz * dz);
            if (hd > 1.0f) {
                /* The engine's forward is the OPPOSITE of the formula the
                 * old client-aim branch uses (probe 2026-10-21: with this
                 * +180 the remote body at 120-200 units is drawn in 100% of
                 * the frames at horizon pitch; without it, in none). */
                p0->vv_theta = (f32)(atan2((double)dx, (double)(-dz)) * (180.0 / NP_PI)) + 180.0f;
                if (p0->vv_theta > 180.0f) p0->vv_theta -= 360.0f;
                /* The body's origin is at its feet and the eye is ~160 units
                 * above them, so the horizontal pitch puts the feet below
                 * the screen bottom at this range (the game's own cull
                 * test, correct on the N64 too): sweep the pitch -40..0
                 * every 120 frames so the body crosses the view centre. */
                p0->vv_verta = -40.0f + 40.0f * (f32)(s_traceFrame % 120u) / 120.0f;
                (void)dy;
            }
        }
    }

    /* D1070 GE_NETENDTEST: the scripted end. The actor opens its pause menu
     * on the Exit-confirm "yes" state and presses A (the game's own Exit ->
     * mpCalculateAwards branch); every side then presses A on the results
     * screen (held 6 frames every 60) until the stage leaves. */
    if (s_endTest > 0) {
        int actor = s_endClientQuits ? (s_role == NP_ROLE_CLIENT) : (s_role == NP_ROLE_HOST);
        if (actor && g_gameOverFlag == 0) {
            if (s_traceFrame == (u32)s_endTest) {
                p0->mpmenuon = TRUE;
                p0->mpmenumode = MENU_EXIT_CONFIRM;
                p0->mpquitconfirm = 1;
                sysLogPrintf(LOG_WARNING,
                    "NET-ENDTEST side=%c f=%u pause menu on Exit-confirm, pressing A",
                    s_role == NP_ROLE_HOST ? 'H' : 'C', (unsigned)s_traceFrame);
            }
            if (s_traceFrame >= (u32)s_endTest + 2 && s_traceFrame < (u32)s_endTest + 8) {
                button = NP_PAD_A;
                stickY = 0;
            }
        } else if (g_gameOverFlag != 0 && s_endLogged &&
                   s_demoFrame > s_endResultsFrame + 60 &&
                   ((s_demoFrame - s_endResultsFrame) % 60) < 6) {
            button = NP_PAD_A;
            stickY = 0;
        }
    }

    /* D1076 (R1 piece 0): stuck -> USE (walk scripts only; the pad fixed point
     * below takes whatever it leaves in button/stickY). */
    if (s_demoUse && s_demoWalk && !(s_role == NP_ROLE_CLIENT && s_demoFrame < 90))   /* D1076 A2: stagger the client by 90 frames so the seats don't stall in lockstep */
        npDemoUseTick(p0, &button, &stickY);

    /* The crouch duty (exercises the crouch relay): squat 20 of every
     * 200 frames. */
    p0->crouchpos = (!s_demoWalk && (s_demoFrame % 200) < 20) ? CROUCH_SQUAT : CROUCH_STAND;

    /* The pad fixed point: the style's walk input + the fire bit (the
     * local sim consumes it; on the client the MOVE capture sees it). */
    netplayDemoSeat0Pad(button, 0, stickY);

    /* Host: server-side damage to the local player — the gate's
     * attribution evidence (the only other player is the remote seat, so
     * a local health drop is the remote's; the shooter's MOVE seq is
     * recorded with it). */
    if (s_role == NP_ROLE_HOST) {
        f32 hp = p0->bondhealth;
        if (s_prevHealthHave && hp < s_prevHealth - 0.01f) {
            sysLogPrintf(LOG_WARNING,
                "NETPLAY-GATE: server-side damage to the local (host) "
                "player: %.1f -> %.1f (shooter=remote seat 1; last fire "
                "MOVE seq=%u @ demo frame %u, remote cam %.1f/%.1f)",
                (double)s_prevHealth, (double)hp,
                (unsigned)s_lastFireSeq, (unsigned)s_lastFireFrame,
                (double)s_lastFireCam[0], (double)s_lastFireCam[1]);
        }
        s_prevHealth = hp;
        s_prevHealthHave = 1;
    }

    /* The wire-driven position evidence, every 100 in-stage frames. */
    if (s_demoFrame % 100 == 0) {
        struct player *remote = g_playerPointers[1];
        if (remote && remote->prop) {
            f32 *cp = remote->field_488.collision_position.f;
            if (s_remotePos100Have) {
                if (s_role == NP_ROLE_HOST) {
                    sysLogPrintf(LOG_WARNING,
                        "NETPLAY-GATE: remote player (wire-driven) pos "
                        "%.1f,%.1f,%.1f d100=(%.1f,%.1f,%.1f) frames=%u",
                        (double)cp[0], (double)cp[1], (double)cp[2],
                        (double)(cp[0] - s_remotePos100[0]),
                        (double)(cp[1] - s_remotePos100[1]),
                        (double)(cp[2] - s_remotePos100[2]),
                        (unsigned)s_demoFrame);
                } else {
                    sysLogPrintf(LOG_WARNING,
                        "NETPLAY-GATE: client interpolation of the "
                        "remote (host) player pos %.1f,%.1f,%.1f "
                        "frames=%u",
                        (double)cp[0], (double)cp[1], (double)cp[2],
                        (unsigned)s_demoFrame);
                }
            }
            s_remotePos100[0] = cp[0];
            s_remotePos100[1] = cp[1];
            s_remotePos100[2] = cp[2];
            s_remotePos100Have = 1;
        }
    }
}

/* D1068: per-player death/respawn state, one greppable RSP-* line per
 * transition and every 60 in-stage frames (GE_NETTRACE / GE_NETRESPTEST).
 * wire = the server's seat id (compare across the two processes); the
 * body-visibility fields are the ones the renderer and the MP player tick
 * gate a player body on (bodyModel + prop->chr + PROPFLAG_ENABLED + a
 * registered room; ONSCREEN is a per-view result, logged only). */
static int  s_rspPrevDead[NET_PLAYER_CAPACITY];
static int  s_rspPrevInit = 0;
static u32  s_rspSince[NET_PLAYER_CAPACITY];   /* frames in the current alive/dead state */
static u32  s_rspDeaths[NET_PLAYER_CAPACITY];
static u32  s_rspRespawns[NET_PLAYER_CAPACITY];
static u32  s_rspFails = 0;

static int npBodyOk(const struct player *p)
{
    if (!p || !p->prop)
        return 0;
    return p->bodyModel != NULL && p->prop->chr != NULL &&
           (p->prop->flags & PROPFLAG_ENABLED) != 0 && p->prop->rooms[0] != 0xFF;
}

static void npRspLine(const char *tag, s32 i, s32 wire, const struct player *p)
{
    sysLogPrintf(LOG_WARNING,
        "RSP-%s side=%c wire=%d local=%d f=%u dead=%d hp=%.1f cam=%d dfin=%d rfin=%d "
        "newdie=%d body=%d chr=%d flags=0x%02x room=%d anim=%d since=%u deaths=%u respawns=%u",
        tag, s_role == NP_ROLE_HOST ? 'H' : 'C', (int)wire, (int)i,
        (unsigned)s_traceFrame, (int)p->bonddead, (double)p->bondhealth,
        (int)p->cameramode, (int)p->deathanimfinished, (int)p->redbloodfinished,
        (int)p->startnewbonddie, p->bodyModel != NULL, p->prop->chr != NULL,
        (unsigned)p->prop->flags, (int)(s8)p->prop->rooms[0],
        (p->bodyModel != NULL && p->bodyModel->anim != NULL),
        (unsigned)s_rspSince[i], (unsigned)s_rspDeaths[wire & 1], (unsigned)s_rspRespawns[wire & 1]);
}

static void npRspTick(void)
{
    s32 n = getPlayerCount();

    if (!s_respOn || n < 1 || n > NET_PLAYER_CAPACITY)
        return;
    if (!s_rspPrevInit) {
        for (s32 i = 0; i < NET_PLAYER_CAPACITY; i++) {
            s_rspPrevDead[i] = 0;
            s_rspSince[i] = 0;
            s_rspDeaths[i] = 0;
            s_rspRespawns[i] = 0;
        }
        s_rspFails = 0;
        s_rspPrevInit = 1;
    }
    for (s32 i = 0; i < n; i++) {
        struct player *p = g_playerPointers[i];
        s32 wire = (s_role == NP_ROLE_HOST) ? i : npClientSeatFromWire(i);
        int dead;
        if (!p || !p->prop)
            continue;
        dead = p->bonddead != 0;
        s_rspSince[i]++;
        if (dead != s_rspPrevDead[i]) {
            if (dead) s_rspDeaths[wire & 1]++; else s_rspRespawns[wire & 1]++;
            s_rspSince[i] = 0;
            npRspLine(dead ? "DEATH" : "RESPAWN", i, wire, p);
            s_rspPrevDead[i] = dead;
        }
        if ((s_traceFrame % 60u) == 0)
            npRspLine("STATE", i, wire, p);
        /* the invariant: a player alive for >120 frames has a visible,
         * registered body (and, on the client, agrees with the server
         * record's alive/dead flag). */
        if (!dead && s_rspSince[i] == 121 && s_traceFrame > 200) {
            if (!npBodyOk(p)) {
                s_rspFails++;
                npRspLine("FAIL-BODY", i, wire, p);
            }
        }
        if (s_role == NP_ROLE_CLIENT && s_rspSince[i] == 241 && s_traceFrame > 300) {
            struct npState t;
            if (s_have[wire] && npFindTarget(wire, &t) &&
                ((t.flags & NET_STATE_DEAD) != 0) != dead) {
                s_rspFails++;
                npRspLine("FAIL-DEADMISMATCH", i, wire, p);
            }
        }
    }
}

/* GE_NETRESPTEST (host): 12 scripted kills alternating the victim -- the
 * host's player kills the client seat (even steps), the client seat kills
 * the host's player (odd steps). Each kill goes through the game's own
 * record_damage_kills; the next one is issued 240 frames after the
 * victim is alive again (the respawn is the auto press). */
static void npRespTestTick(void)
{
    s32 victim, killer;
    struct player *vp;

    if (s_respTestFrame < 0 || s_respStep >= 12 || getPlayerCount() < 2)
        return;
    s_respTestTick++;
    if (s_respTestTick < (u32)s_respTestFrame)
        return;
    victim = (s_respStep & 1) ? 0 : 1;
    killer = victim ^ 1;
    vp = g_playerPointers[victim];
    if (!vp || !vp->prop)
        return;
    if (s_respWait > 0) {           /* waiting for the victim's respawn */
        if (!vp->bonddead) {
            if (++s_respWait > 240) {
                s_respWait = 0;
                s_respStep++;
            }
        }
        return;
    }
    if (vp->bonddead)
        return;
    {
        s32 saved = get_cur_playernum();
        set_cur_player(victim);
        record_damage_kills(100000.0f, 0.0f, 1.0f, killer, 1);
        set_cur_player(saved);
    }
    sysLogPrintf(LOG_WARNING,
        "RSP-KILL step=%d victim_wire=%d killer_wire=%d f=%u",
        s_respStep, (int)victim, (int)killer, (unsigned)s_traceFrame);
    s_respWait = 1;
}

/* D1070: host-side half of the GE_NETVISWARP test (see s_visWarp). */
static void npVisWarpTick(void)
{
    struct player *h = g_playerPointers[0], *c = g_playerPointers[1];
    static const f32 ring[4] = { 120.0f, 80.0f, 170.0f, 220.0f };
    static const f32 dir[8][2] = { {1,0},{-1,0},{0,1},{0,-1},
                                   {0.7071f,0.7071f},{-0.7071f,0.7071f},{0.7071f,-0.7071f},{-0.7071f,-0.7071f} };

    if (!s_visWarp || s_role != NP_ROLE_HOST || s_traceFrame != NP_VW_WARP ||
        !h || !c || !h->prop || !c->prop || getPlayerCount() != 2)
        return;
    {
        const f32 *cp = c->field_488.collision_position.f;
        int k, ok = 0;
        coord3d to;
        /* D1071: the original warp moved the CLIENT's seat up next to the
         * HOST's player. That assumes the host stands on a stan floor it can
         * share -- false on Caverns, where the host's demo walks it onto a
         * catwalk that is object-collision only (NO stan tile; its own
         * current_tile_ptr is a stale lower cliff ledge). A seat teleported
         * next to the host there finds no supporting tile and falls through
         * to the phantom lower-floor plane, ending up ~436 units below the
         * host's body and in a different room -> room-culled (bodyok=0, why=1).
         * Invert it: anchor on the CLIENT's seat (a real stan floor: it is
         * standing there) and move the HOST's body (the one the client must
         * draw) down next to it. Both then share the client's room and floor. */
        StandTile *ct = c->field_488.current_tile_ptr;
        StandTile *anchorTile = NULL;   /* D1074: the tile `to` lands on */
        f32 anchorFloorY = ct ? stanGetPositionYValue(ct, cp[0], cp[2]) : -1.0e9f;
        f32 dbgY = 0.0f;
        for (k = 0; k < 32 && !ok; k++) {
            coord3d q;
            f32 y = 0.0f;
            StandTile *t;
            q.f[0] = cp[0] + dir[k & 7][0] * ring[k >> 3];
            q.f[1] = cp[1];
            q.f[2] = cp[2] + dir[k & 7][1] * ring[k >> 3];
            /* Same-tile branch: a point on the client's own (real) tile is a
             * floor the seat can stand on. Still check the height -- the tile
             * can be a slope, and "same tile" is not "same height". */
            if (ct && stanTestPointWithinTileBoundsMaybe(ct, q.f[0], q.f[2]) &&
                fabsf(stanGetPositionYValue(ct, q.f[0], q.f[2]) - anchorFloorY) < 30.0f) {
                to = q;                         /* same tile: the anchor's height */
                anchorTile = ct;
                ok = 1;
                break;
            }
            t = stanFindTileBelowPos(&q, NULL, &y);
            if (k == 0) dbgY = y;
            if (t != NULL && fabsf(y - anchorFloorY) < 30.0f) {
                to.f[0] = q.f[0]; to.f[1] = cp[1]; to.f[2] = q.f[2];
                anchorTile = t;
                ok = 1;
            }
        }
        if (!ok) {
            sysLogPrintf(LOG_WARNING,
                "NETVISWARP-FAIL: no floor within 30 of the client seat's floor (%.0f) "
                "80-220 units away (client tile %p r=%d, first probe y=%.0f); "
                "leaving the seats where the demo put them",
                (double)anchorFloorY, (void *)ct, ct ? (int)ct->room : -1, (double)dbgY);
            return;
        }
        /* Move the HOST's body (the one the client must draw) next to the
         * client's seat. The client's remote-seat sync force-snaps on a >512
         * axis delta, so the cross-floor teleport lands immediately. */
        {
            const f32 *hp = h->field_488.collision_position.f;
            f32 fx = hp[0], fy = hp[1], fz = hp[2];
            /* D1074: the anchor tile (the client's own tile or the probed
             * tile `to` was found on) rides the relocate as the hint, so
             * the host body keeps the floor it was placed on instead of
             * re-searching. */
            npRelocate(h, &to, 1, anchorTile);
            sysLogPrintf(LOG_WARNING,
                "NETVISWARP: host body moved next to the client seat: "
                "(%.0f,%.0f,%.0f) -> (%.0f,%.0f,%.0f)",
                (double)fx, (double)fy, (double)fz,
                (double)to.f[0], (double)to.f[1], (double)to.f[2]);
        }
    }
}

/* GE_NETTRACE=<N>: one line per player every N in-stage frames.
 * wire = the server's seat id (the identity to compare across the two
 * processes -- never `local`). */
static void npTraceTick(void)
{
    s32 n = getPlayerCount();

    s_traceFrame++;
    npVisWarpTick();
    npRspTick();
    /* D1076 (R1 piece 1): NETPAIR lines, one per player per 60 STATE seqs,
     * stamped with the bucket base of the host's published seq (host) / the
     * last host seq applied (client): the matrix pairs on this, not on each
     * side's own in-stage frame (a late client stage entry shifts that). */
    if (s_traceN > 0 && getPlayerCount() >= 1 && getPlayerCount() <= NET_PLAYER_CAPACITY) {
        u32 seq = (s_role == NP_ROLE_HOST) ? (u32)s_stateSeq : (u32)s_latest[0];
        u32 bucket = seq / 60u;
        if (s_pairBucket != bucket && s_traceFrame >= 2) {
            s_pairBucket = bucket;
            for (s32 i = 0; i < getPlayerCount(); i++) {
                struct player *p = g_playerPointers[i];
                s32 wire = (s_role == NP_ROLE_HOST) ? i : npClientSeatFromWire(i);
                const f32 *cp;
                if (!p || !p->prop)
                    continue;
                cp = p->field_488.collision_position.f;
                sysLogPrintf(LOG_WARNING,
                    "NETPAIR side=%c wire=%d f=%u hseq=%u pos=%.1f,%.1f,%.1f",
                    s_role == NP_ROLE_HOST ? 'H' : 'C', (int)wire, (unsigned)s_traceFrame,
                    (unsigned)(bucket * 60u), (double)cp[0], (double)cp[1], (double)cp[2]);
            }
        }
    }
    if (s_traceN <= 0 || (s_traceFrame % (u32)s_traceN) != 0)
        return;
    if (n < 1 || n > NET_PLAYER_CAPACITY)
        return;
    for (s32 i = 0; i < n; i++) {
        struct player *p = g_playerPointers[i];
        s32 wire = (s_role == NP_ROLE_HOST) ? i : npClientSeatFromWire(i);
        const f32 *cp;
        int troom = -1;
        if (!p || !p->prop)
            continue;
        cp = p->field_488.collision_position.f;
        if (p->field_488.current_tile_ptr)
            troom = (int)p->field_488.current_tile_ptr->room;
        if (s_role == NP_ROLE_HOST) {
            sysLogPrintf(LOG_WARNING,
                "NETTRACE side=H wire=%d who=%s local=%d f=%u pos=%.1f,%.1f,%.1f "
                "troom=%d rroom=%d hp=%.2f dead=%d yaw=%.1f moveage=%u moverx=%u "
                "seqgaps=%u authage=%u rejects=%u maxspd=%.2f "
                "spf=%.2f sps=%.2f anim=%x",
                (int)wire, wire == 0 ? "host" : "client", (int)i,
                (unsigned)s_traceFrame, (double)cp[0], (double)cp[1], (double)cp[2],
                troom, (int)p->registeredroom, (double)p->bondhealth,
                (int)(p->bonddead != 0), (double)p->vv_theta,
                (unsigned)(s_traceFrame - s_moveRxFrame), (unsigned)s_moveRxCount,
                (unsigned)s_moveSeqGaps, (unsigned)s_authAge,
                (unsigned)s_authRejects, (double)s_authMaxSpeed,
                (double)p->speedforwards, (double)p->speedsideways,
                (unsigned)p->players_cur_animation);
        } else {
            sysLogPrintf(LOG_WARNING,
                "NETTRACE side=C wire=%d who=%s local=%d f=%u pos=%.1f,%.1f,%.1f "
                "troom=%d rroom=%d hp=%.2f dead=%d yaw=%.1f rec=%.1f,%.1f,%.1f "
                "gap=%.1f corr=%.2f ncorr=%u spf=%.2f sps=%.2f anim=%x mirfwd=%.2f mirk=%.2f",
                (int)wire, wire == 0 ? "host" : "client", (int)i,
                (unsigned)s_traceFrame, (double)cp[0], (double)cp[1], (double)cp[2],
                troom, (int)p->registeredroom, (double)p->bondhealth,
                (int)(p->bonddead != 0), (double)p->vv_theta,
                (double)s_traceRec[i][0], (double)s_traceRec[i][1], (double)s_traceRec[i][2],
                (double)s_traceGap[i], (double)s_traceCorr[i], (unsigned)s_corrCount,
                (double)p->speedforwards, (double)p->speedsideways,
                (unsigned)p->players_cur_animation, (double)s_mirFwd[i], (double)s_mirK);
        }
    }
    /* D1070: the renderer's truth about the remote body (see npVisSample). */
    if (n == 2 && g_playerPointers[1] && g_playerPointers[1]->prop) {
        struct player *r = g_playerPointers[1];
        sysLogPrintf(LOG_WARNING,
            "NETVIS side=%c stage=%d f=%u frames=%u on=%u bodyok=%u now=%d "
            "dist=%.0f mind=%.0f rflags=0x%02x rrm=%d rpos=%.0f,%.0f,%.0f "
            "warp=%d facen=%u faceon=%u why=%u aimcos=%.2f view=%.2f,%.2f,%.2f lpos=%.0f,%.0f,%.0f vth=%.1f",
            s_role == NP_ROLE_HOST ? 'H' : 'C', (int)g_StageNum,
            (unsigned)s_traceFrame, (unsigned)s_visFrames, (unsigned)s_visOn,
            (unsigned)s_visBodyOk, s_visNow, (double)s_visDist,
            (double)s_visMinDist, (unsigned)r->prop->flags,
            (int)(s8)r->prop->rooms[0],
            (double)r->field_488.collision_position.f[0],
            (double)r->field_488.collision_position.f[1],
            (double)r->field_488.collision_position.f[2],
            s_visWarp, (unsigned)s_faceN, (unsigned)s_faceOn, (unsigned)s_visWhy, (double)s_visAim, (double)s_visView[0], (double)s_visView[1], (double)s_visView[2],
            (double)g_playerPointers[0]->field_488.pos.x, (double)g_playerPointers[0]->field_488.pos.y,
            (double)g_playerPointers[0]->field_488.pos.z, (double)g_playerPointers[0]->vv_theta);
    }
}

s32 netplay_playback_handler(void *samples, s32 curlast)
{
    s32 slot = (curlast + 1) % CONTSAMPLE_LEN;
    struct contsample *s = &((struct contsample *)samples)[slot];

    npFillSample(s);
    if (s_active) {
        if (s_role == NP_ROLE_HOST) {
            npHostApplyRemote();
            npHostApplyRemotePos();
            if (npInStage())
                npHostPublishState();
        } else {
            npClientSendMove();
            npClientApplyState();
        }
        if (npInStage())
            npTraceTick();
    }
    return slot;
}

/* The net seat's pad sample for the NORMAL controller ring (seat 1):
 * the host fills it with the accumulated remote move; the client (and
 * the inert session) yield neutral-but-present. libultra.c applies it
 * over its snapshot while the session is live (this is the fallback
 * path — the playback ring is the primary one while a stage runs). */
void netplaySeat1Sample(void *out)
{
    OSContPad *p = (OSContPad *)out;

    if (s_active && s_role == NP_ROLE_HOST && s_remoteHave) {
        p->button  = s_remote.button;
        p->stick_x = s_remote.stickX;
        p->stick_y = s_remote.stickY;
        p->errno   = 0;
    } else {
        p->button  = 0;
        p->stick_x = 0;
        p->stick_y = 0;
        /* Present-but-idle: the seat is virtual (errno 0, not
         * CONT_NO_RESPONSE_ERROR, which would read as unplugged). */
        p->errno   = 0;
    }
}

/* D1070: the end-of-match flow, both roles, every frame in a stage.
 *  - results reached: log once per stage (NET-RESULTS) with the synced kill
 *    counts;
 *  - the mirror seat is finished for the game's "all players finished -> title"
 *    rule: on the client always (its mirror never presses; the host runs its
 *    own press for the client seat), on the host only when the session is gone
 *    (a seat with no human behind it);
 *  - client-initiated end: the client's own pause-menu Exit runs
 *    mpCalculateAwards locally; that is NOT the server's end -- the client
 *    leaves the session (the host keeps playing, the seat goes neutral) and
 *    finishes its own results screen -> title;
 *  - NET-MENU: the in-stage -> title transition (both back at the front end). */
static void npEndFlowTick(void)
{
    int inStage = npInStage() && g_StageNum != LEVELID_TITLE;
    s32 n = getPlayerCount();

    if (s_active)
        s_endHadSession = 1;
    if (inStage && !s_endPrevInStage) {
        s_endApplied = 0;
        s_endLogged = 0;
        /* D1095: a co-op launch from the briefing kept the page for the
         * briefing's last redraw; the stage runs with -1 (no solo save) */
        if (netCoopRequested())
            briefingpage = -1;
    }
    if (!inStage && s_endPrevInStage && selected_folder_num < 0 && s_folderSaved >= 0) {
        selected_folder_num = s_folderSaved;   /* D1094 */
        sysLogPrintf(LOG_NOTE, "netplay: front end: restored save folder %d", (int)s_folderSaved);
    }
    if (!inStage && s_endPrevInStage && s_endHadSession) {
        sysLogPrintf(LOG_WARNING,
            "NET-MENU side=%c back at the front end (left the stage; results %s)",
            s_role == NP_ROLE_HOST ? 'H' : 'C', s_endLogged ? "shown" : "NOT shown");
    }
    s_endPrevInStage = inStage;
    if (!inStage || !s_endHadSession || n != 2)
        return;

    if (s_active && s_role == NP_ROLE_CLIENT && !s_endApplied && g_gameOverFlag != 0) {
        /* the local pause menu's Exit -> awards (not the server's end) */
        s_endApplied = 1;
        sysLogPrintf(LOG_WARNING,
            "NET-CLIENT-QUIT side=C this side ended its own match -- leaving "
            "the session (the host keeps playing; the seat for this player "
            "goes neutral)");
        netplayDeactivate("this side quit the match");
    }
    if (g_gameOverFlag != 0 && !s_endLogged) {
        struct player_data *a = &g_playerPlayerData[0], *b = &g_playerPlayerData[1];
        s_endLogged = 1;
        s_endResultsFrame = s_demoFrame;
        sysLogPrintf(LOG_WARNING,
            "NET-RESULTS side=%c stage=%d gameover=%d kills seat0=%d seat1=%d "
            "(local seat numbering)",
            s_role == NP_ROLE_HOST ? 'H' : 'C', (int)g_StageNum,
            (int)g_gameOverFlag, (int)a->kill_count, (int)b->kill_count);
    }
    if (g_gameOverFlag != 0 && g_playerPointers[1] &&
        ((s_role == NP_ROLE_CLIENT) || !s_active))
        g_playerPointers[1]->mpmenumode = MENU_FINISHED;
}

/* Per-frame maintenance (libultra.c, game thread, every frame): poll
 * ENet, detect a mid-game disconnect (the session goes inert — the
 * local game keeps running with the net seat neutral), and maintain the
 * playback-seam registration. The seam owns the game's input while a
 * stage runs: the game then reads the playback ring (this session's
 * handler fills it), not the normal ring. A RAMROM demo replay active
 * at the same time loses the seam for the duration of the stage (the
 * netplay session is live and wanted; pathological combination —
 * documented). */
void netplayFrameHook(void)
{
    int seamWanted = s_active && npInStage();
    static int s_inStagePrev = 0;

    if (seamWanted && !s_inStagePrev) {
        /* a new stage: drop the previous stage's authority/trace state; the
         * client takes the server's spawn pad (the pad choice is indexed by
         * local seat, so the two sides start the seats on swapped pads). */
        s_traceFrame = 0;
        s_pairBucket = 0xFFFFFFFFu;
        s_useWinF = 0; s_usePressUntil = 0; s_useCoolUntil = 0; s_useRoom = -2; s_useYawOff = 0.0f; s_useTurnSign = 1; s_useMode = 0;   /* D1076 */
        s_rspPrevInit = 0;
        for (int k = 0; k < NET_PLAYER_CAPACITY; k++)
            s_respGrace[k] = 0;
        s_moveRxCount = 0;
        s_authHave = 0;
        s_authTileHint = NULL;   /* D1074: the previous stage's tile is void */
        s_remote.tile = NP_TILE_NONE;
        s_authAge = 9999;
        s_authHold = 0;
        s_remotePosFresh = 0;
        s_remotePosSeqHave = 0;
        s_authFramesSince = 0;
        s_ownSnap = 1;
        s_posSuppress = 0;
        s_sendKeyCount = 0;
        s_scoresLastLen = 0;
        s_scoresSince = 0;
        s_tileBadHostFired = 0;   /* D1074: one bad tile per stage per side */
        s_tileBadClientFired = 0;
        /* D1074: the stage tile table (rebuilds only if stan_prefix
         * changed) + the optional ordinal round-trip check. */
        npTileTableEnsure();
        netChrStageReset();   /* R2 (D1078): the previous stage's guard snapshots are void */
    }
    /* D1074 harness: the in-stage edge also fires in the front end (stage 90,
     * a hosted lobby), so run the round-trip check once per real stage load
     * (the tile table's stan_prefix changing). */
    if (s_tileCheck && seamWanted && g_StageNum != 90) {
        static void *s_checkedPrefix = NULL;

        npTileTableEnsure();
        if (s_tilesValid && (void *)s_tilesPrefix != s_checkedPrefix) {
            s_checkedPrefix = (void *)s_tilesPrefix;
            npTileCheckRun();
        }
    }
    if (s_inStagePrev && !seamWanted) {
        npTileTableFree();   /* D1074: stage end: free the tile table */
        netCoopDoorStageEnd();   /* D1076: ... and the door ordinal table */
    }
    s_inStagePrev = seamWanted;

    netPoll();
    npPendPump();   /* D1067: finish a UI-started host/join */
    netmenuHarnessTick();   /* D1067: GE_NETUI_* (inert unless set) */

    if (s_active)
        npPinBondChars();

    if (s_active) {
        if (s_role == NP_ROLE_CLIENT && netClientState() == NET_CLIENT_DISCONNECTED)
            netplayDeactivate("the server closed the connection");
        else if (s_role == NP_ROLE_HOST && !netServerPeerConnected())
            netplayDeactivate("the client left");
    }

    /* D1065: the one-shot display-name exchange (retried until the
     * reliable send lands; at title or in a stage -- the name must
     * exist before any game-facing output names a seat). */
    if (s_active && !s_nameSent) {
        if (npNameSend(s_role == NP_ROLE_HOST ? NET_MSG_NAME_HOST
                                              : NET_MSG_NAME))
            s_nameSent = 1;
    }

    /* D1065: the server-authoritative stage lifecycle. Host: announce
     * the stage + watch the end edge. Client: zero the local end limits
     * every frame -- the host's STAGE_END is the only end (a local end
     * racing the server's would desync the stage switch). */
    if (s_active && s_role == NP_ROLE_HOST && npInStage()) {
        if (g_StageNum != LEVELID_TITLE)
            npHostScores();   /* D1070: the final scores ride ahead of STAGE_END */
        npHostStageSync();
        if (g_StageNum != LEVELID_TITLE) {
            npKillTestTick();
            npRespTestTick();
        }
    } else if (s_active && s_role == NP_ROLE_HOST && g_StageNum == LEVELID_TITLE) {
        npHostStageSync();   /* D1079: the title beacon (the host is in the front-end menus) */
    } else if (s_active && s_role == NP_ROLE_CLIENT && npInStage()) {
        g_MpTime = 0;
        g_MpPoint = 0;
    }
    if (s_active && s_role == NP_ROLE_CLIENT)
        npClientFollowTick();   /* D1079: leave/load to follow the host's stage */
    /* D1072 H3 (port-side route, no src/game fence): a campaign has no MP
     * time/kill limit. lvlManageMpGame's time block, "one minute left" and
     * kill-limit end all key on g_MpTime > 0 / g_MpPoint > 0, which the stage
     * load set from the MP options (lv.c lvlSetMpTime/Point); zeroed every
     * frame on the host too (the client already does, above). */
    if (s_active && netCoopActive()) {
        g_MpTime = 0;
        g_MpPoint = 0;
    }

    if (seamWanted && !s_seamOn) {
        joySetPlaybackFunc((contplaybackfunc)netplay_playback_handler, -1);
        joySetContDataIndex(1);   /* CONTDATA_PLAYBACK (src/joy.c) */
        s_seamOn = 1;
    } else if (!seamWanted && s_seamOn) {
        joySetPlaybackFunc(0, -1);
        joySetContDataIndex(0);   /* CONTDATA_REGULAR */
        s_seamOn = 0;
    }

    npEndFlowTick();

    /* D1171 (D1116): the orphan latch and the co-op run scope are deliberately
     * NOT session-scoped -- they exist precisely for the frames after the
     * session is gone -- so they are serviced unconditionally, outside every
     * `if (s_active)` block below. */
    netCoopOrphanTick();
    /* D1171: netCoopProbeFrame() is not only the GE_NETCOOPPROBE log -- it owns
     * coopAiFrameTick(), the co-op AI target clock (D1081) -- so it must keep
     * running for an orphaned host, whose netCoopActive() is still true by the
     * latch. A co-op stage whose AI clock froze at the moment a peer left would
     * be exactly the mid-stage gate flip this fix is about. The call moved out
     * of the `if (s_active)` block; netCoopProbeFrame() gates itself on
     * netCoopActive(), so solo play is unaffected and no session state is used. */
    netCoopProbeFrame();

    if (s_demoOn && npInStage() && (s_active || s_endTest))
        npDemoTick();

    if (s_active) {
        /* R4 (D1091): objective statuses (host send / client reset) + the client's MISSION_END */
        netCoopMissionFrame(s_role == NP_ROLE_HOST, npInStage() && g_StageNum != LEVELID_TITLE);
        npCoopMissionEndTick();
    }
    if (s_active) {
        if (npInStage() && g_StageNum != LEVELID_TITLE)
            netCoopDoorFrame(s_role == NP_ROLE_HOST);   /* D1076 (R1): door diff/keyframe/probe */
        if (npInStage() && g_StageNum != LEVELID_TITLE && netCoopActive()) {
            netChrFrame(s_role == NP_ROLE_HOST);   /* R2 (D1078): guard snapshot send / apply */
            netObjFrame(s_role == NP_ROLE_HOST);   /* R3 (D1084): object snapshot probe */
        }
        /* D1171: netCoopProbeFrame() moved out of this block -- see netplayFrameHook. */
        /* D1073: GE_NETHASH. Host stamps the last published STATE seq; the
         * client the last host seq it applied. */
        netHashFrame(s_role == NP_ROLE_HOST ? (unsigned)s_stateSeq
                                            : (unsigned)s_latest[0],
                     s_role == NP_ROLE_HOST, npInStage());
    }
}

#pragma pop_macro("errno")

