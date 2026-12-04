/*
 * Input: SDL2 keyboard/mouse/gamepad -> N64 controller state (Phase 3, D118).
 *
 * The game reads controllers via osContStartReadData / osContGetReadData
 * (src/joy.c). libultra.c's SI section calls into this module once per
 * controller poll: inputUpdate() refreshes SDL + accumulates the mouse-aim
 * delta, then inputComputePad() produces the 16-bit button mask + stick for
 * one controller. This is the single source of controller state on PC --
 * the old contSnapshotFromKeyboard() now delegates here.
 *
 * Deliberately NOT a full port of pd_port/port/src/input.c (1551 lines): GE's
 * menu/config code never calls that module's VK/bind-string API, so this is a
 * focused implementation matching port/include/input.h plus the two helpers
 * libultra.c needs.
 *
 * ------------------------------------------------------------------------
 * BINDING SCHEME (documented in docs/internals.md sec F "D118")
 *
 * GE's default "1.1" control style: analog stick = move/strafe, the four
 * C-buttons = aim/turn/look (DIGITAL on N64), R = aim mode, Z = fire.
 *
 * Keyboard + mouse (controller 0, migrated PC defaults):
 *   W/S/A/D or arrows .. movement / strafe
 *   mouse motion ....... look (mode-aware -- see MOUSE-LOOK below)
 *   left mouse ......... fire; right mouse / LShift .. aim
 *   Q .................. next weapon; E .. dedicated use
 *   R .................. dedicated reload; LCtrl .. independent crouch
 *   Enter / Tab ........ Start
 *
 * Xbox / SDL_GameController (controller 0 merges pad 0 with kbd/mouse;
 * pads 1-3 -> controllers 1-3):
 *   left stick ........ analog stick   (move / strafe)
 *   right stick ....... C-buttons      (digital, 50% threshold -- aim)
 *   right trigger ..... Z trigger      (fire)
 *   left trigger ...... R trigger      (aim mode)
 *   A ................. use/interact (in-game); accept (menus)
 *   X ................. reload (in-game); accept (menus)
 *   B ................. cycle inventory gadgets (in-game); cancel (menus)
 *   Y ................. next weapon (in-game); cancel (menus)
 *   stick clicks ...... crouch (in-game)
 *   LB ................ aim (alternate to LT); RB reserved (no HD assets)
 *   D-pad ............ N64 D-pad
 *   Start ............ Start; Back opens the PC options overlay
 *
 * MOUSE-LOOK (mode-aware, no src/ changes)
 *   GE's aim model (bondview2.c bondviewProcessInput / MoveData) is
 *   mode-dependent, so the mouse->pad mapping is too:
 *
 *   - Hipfire (!insightaimmode): yaw = analog stick-X ("natural turn");
 *     pitch = DIGITAL C-up/C-down (stick-Y here is move fwd/back and does
 *     not pitch). Mouse Y emits a C-button on polls where it moved.
 *   - Aim mode (R / RMB held): yaw AND pitch are analog -- the stick pushed
 *     past +/-60 gives proportional (stick-60)/10 aim speed. Mouse X/Y push
 *     the stick into the 61..80 band. We emit NO C-buttons in this mode
 *     because there they mean crouch / lean / zoom (this was D118c:
 *     aim + look-down -> crouch).
 *
 *   "aim button held" is read from our own RMB/LShift state -- exact for
 *   the default hold-to-aim scheme; a toggle-aim scheme would need a read
 *   of slotPlayer()->insightaimmode (still no logic change).
 *
 *   GE's native pitch is inverted ("flight" style: C-up -> look down). We
 *   hide that: mouse-down looks down by default, MouseInvertY flips it.
 *
 *   Tunable via ge007.ini [Input]: MouseAimSpeed (aim mode), MouseTurnSpeed
 *   (hipfire yaw), MouseInvertY, MouseEnabled. Residual: in hipfire, yaw
 *   (analog) and pitch (digital) still feel different (D118a) -- a fully
 *   analog hipfire pitch needs an #ifdef PORT hook in bondview.c (TODO).
 * ------------------------------------------------------------------------
 */

#include "camtrace.h"   /* D1216 */
#include "port_math.h"   /* real system math decls; see header for why */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "platform.h"
#include "system.h"
#include "config.h"
#include "input.h"
#include "mpbots.h"
#include "envflag.h"
#include "optionsoverlay.h"
#include "video.h"
#include "net/netplay.h"   /* D1056: the netplay session's input-side seam (GE_ONLINE) */
/* D194 absolute aim: read-only access to the live camera (struct player).
 * Game header pulled in through the same shim path every other compiled game
 * file uses; we only READ vv_theta/vv_verta/speedtheta/speedverta/aspect. */
#include "player.h"
#include "language.h"  /* j_text_trigger (control-type mirror) */
#include "gun.h"  /* native weapon flags + dedicated reload entry points */
#include "bondinv.h" /* inventory list for the Xbox-style gadget cycle */

/* D194 spazz diagnosis: game ticks batched into the current poll (lv.h).
 * Read-only; declared locally to avoid pulling lv.h's wider dependency set. */
extern s32 g_ClockTimer;
extern s32 lvlGetControlsLockedFlag(void); /* same gate as bondviewProcessInput */
extern int gameScriptedCameraActive(void);
extern bool bond_interact_object(void); /* chrprop.c: use target, no reload fallback */
extern s32 g_PlayerIsInTank;            /* bondview.c: tank state (D407) */
extern s32 g_BondCanEnterTank;          /* bondview.c: tank board gate (D407) */
extern s32 g_EnterTankAudioState;      /* bondview2.c: tank entry/running state (D407) */
/* gun.c: native weapon-switch entry points (not exposed in gun.h). */
extern ITEM_IDS get_next_weapon_in_cycle_for_hand(GUNHAND hand, s32 direction);
extern void gunRequestHandWeaponChange(enum GUNHAND hand, s32 nextWeapon, s32 cycleDirection);

/* N64 button bits (from PR/os.h -- duplicated here to avoid pulling os.h,
 * whose `u8 errno;` field collides with <errno.h>'s macro). */
#define GE_CONT_A      0x8000
#define GE_CONT_B      0x4000
#define GE_CONT_G      0x2000  /* Z trigger */
#define GE_CONT_START  0x1000
#define GE_CONT_UP     0x0800
#define GE_CONT_DOWN   0x0400
#define GE_CONT_LEFT   0x0200
#define GE_CONT_RIGHT  0x0100
#define GE_CONT_L      0x0020
#define GE_CONT_R      0x0010
#define GE_CONT_E      0x0008  /* C-up    */
#define GE_CONT_D      0x0004  /* C-down  */
#define GE_CONT_C      0x0002  /* C-left  */
#define GE_CONT_F      0x0001  /* C-right */

#define MAX_PADS            4
#define STICK_DEADZONE      7500   /* 25 %; D546 (was 7000 = 23 %) */
#define STICK_MAX          80

/* Front-end pointer mode: GE's menu cursor ("crosshair") is stick-driven
 * (front.c frontUpdateControlStickPosition reads joyGetStickX/Y and
 * integrates a screen position). During a running stage current_menu ==
 * MENU_RUN_STAGE (11, src/bondconstants.h enum MENU); every other value is
 * a front-end / briefing / debrief / cheat screen where the mouse should
 * feel like a pointer, not a look-axis. We read the game global directly
 * (enum MENU is ABI int) -- UI-context only, no logic change.
 * MENU_INVALID (-1) means the front end never ran (bare -level_XX boot):
 * treat that as in-game so direct-launch mouse-look is unaffected. */
extern int current_menu;
#define GE_MENU_RUN_STAGE  11
#define GE_MENU_INVALID    (-1)
/* D169: the front-end cursor lives in the game's virtual-screen field, which
 * is 440x330 in the front end -- not the 320x240 the pointer P-controller
 * assumed. Read the live field so the mouse pointer can reach the whole
 * mission-select grid. These are plain non-static engine accessors
 * (src/game/bondview.c) and globals (src/game/front.c); UI geometry only, no
 * logic change. */
extern float getPlayer_c_screenwidth(void);
extern float getPlayer_c_screenheight(void);
extern float getPlayer_c_screenleft(void);
extern float getPlayer_c_screentop(void);
extern float cursor_h_pos, cursor_v_pos;

/* D194/D238 -- natural-pitch control scheme.
 *
 * GE's hipfire pitch is structurally digital: bondviewProcessInput's default
 * (1.1/HONEY) scheme reads pitch only from C-up/C-down (see D166), so the
 * port emulates continuous pitch by duty-cycling that button -- an
 * approximation that can never fully match yaw's genuinely continuous,
 * unbounded analog mapping, which is the root of the "vertical feels slower"
 * complaint. GE's own 1.2/SOLITARE scheme (cur_player_get/set_control_type,
 * src/game/options.c; dispatch in bondviewProcessInput, bondview2.c ~5192-
 * 5450) gives BOTH pitch and yaw continuous analog stick control in hipfire
 * (canNaturalTurn/canNaturalPitch) -- at the cost of moving movement
 * (forward/back/strafe) from the analog stick onto digital step buttons
 * (digitalStepForward/Back/Left/Right, fed from C-buttons/D-pad). This is an
 * ORIGINAL, player-selectable GE control style (not new game logic) -- we
 * select it from the port the same way the options menu would
 * (cur_player_set_control_type), and remap WASD/gamepad accordingly so
 * movement keeps working under it. No src/ edits; no behavior invented that
 * GE didn't already support. Escape hatch: Input.NaturalPitch=0 reverts to
 * the 1.1/HONEY default with the D166 digital-pitch-pulse hack. */
extern int cur_player_get_control_type(void);
extern void cur_player_set_control_type(int type);

/* D194 absolute aim: live camera/projection accessors (src/fr.c, src/game/,
 * port/src/video.c). All are plain reads of state owned by the game thread,
 * sampled from inputComputePad which already runs in that same context
 * (contSnapshotFromKeyboard <- osContStartReadData <- joy.c) -- no new
 * cross-thread access, and nothing here writes. */
extern f32 viGetFovY(void);
extern s16 viGetViewWidth(void);
extern s16 viGetViewHeight(void);
extern s16 viGetViewLeft(void);
extern s16 viGetViewTop(void);
extern s16 getWidth320or440(void);   /* CFB width the viewport rect lives in (320 NTSC) */
extern s16 getHeight330or240(void);  /* CFB height (240 NTSC) */
extern f32 portScaleFovY(f32 fovy, s32 isTitleScreen);
extern s32 lvlGetCurrentStageToLoad(void);
#define CONTROLLER_CONFIG_HONEY_    0
#define CONTROLLER_CONFIG_SOLITARE_ 1
#define CONTROLLER_CONFIG_GOODNIGHT_ 3   /* 1.4: SOLITARE movement, swapped button roles (bondview2.c) */
#define TRIG_THRESHOLD     (30 * 256)
#define RSTICK_THRESHOLD   0x4000
/* Mouse-look tuning. GE's aim model is mode-dependent (bondview2.c
 * bondviewProcessInput):
 *   - Hipfire (!insightaimmode): yaw = analog stick-X ("natural turn"),
 *     pitch = DIGITAL C-up/C-down only (stick-Y is move fwd/back here).
 *   - Aim mode (R held):          yaw AND pitch = analog stick pushed past
 *     +/-60 -> proportional (stick-60)/10. C-up/C-down mean crouch/lean/
 *     zoom in this mode, NOT aim -- so we must NOT emit them while aiming
 *     (that was D118c: aim + mouse-down -> crouch).
 * GE's native pitch is inverted ("flight" style): C-up -> look down. We
 * hide that so mouse-down looks down by default; MouseInvertY flips it. */
#define MOUSE_TURN_GAIN     6.0   /* hipfire: raw px this poll -> stick-X counts */
#define MOUSE_PITCH_THRESH  1.5   /* hipfire: px/poll before a C-button fires  */
#define AIM_MOVE_THRESH     0.3   /* aim mode: px/poll before the stick moves   */
#define HIP_PITCH_FULL      6.0   /* hipfire pitch: |px/poll| for a solid C hold (D166) */

/* D194(a) -- aim-mode response curve.
 *
 * bondviewPlayerControlStuff (bondview2.c) turns an aim-mode stick value
 * into turn speed as `(stick_x - 60) / 10.0`, clamped to 1.0 -- i.e. the
 * game's own proportional band is stick in [61,70]; anything from 71 up to
 * whatever AimBand allows (60+AimBand, up to 100) clamps to the exact same
 * max speed as 70. The old code aimed for the port's [61, 60+AimBand] range
 * (up to [61,80]) as if it were all proportional, so a config'd AimBand>10
 * bought nothing, and AIM_GAIN=4.0 reached the (effectively already-maxed)
 * top of that range by ~5 px/poll -- "near bang-bang", matching the D194(a)
 * complaint. Fix: curve-map px/poll onto the game's REAL proportional range
 * [61,70] (independent of AimBand, which still acts as an extra ceiling for
 * anyone who wants to cap below the game's own max), with a configurable
 * gamma so slow motions land near the low end instead of jumping to nearly
 * full speed immediately. */
#define AIM_STICK_MIN        61
#define AIM_STICK_GAME_MAX   70    /* bondview2.c: (stick-60)/10 saturates at stick=70 */
#define AIM_FULL_SPEED_PX    20.0  /* px/poll (at MouseAimSpeed=100) that reaches AIM_STICK_GAME_MAX */

/* D194 GEPD-style aim mapping. While RMB is held (cursor grabbed/hidden),
 * mouse MOVEMENT rotates the view by the same screen angle swept: a
 * sweep across the rendered viewport width sweeps the full horizontal FOV,
 * height <-> fovy. The crosshair stays locked at screen centre and stop
 * moving holds the view where it is (the game's own speed decay coasts it to
 * rest). Because the scale is angle-per-pixel of the CURRENT fovy, scope
 * zooms automatically become finer control. No target, no chase, no
 * snap-back: placement is cumulative and path-dependent, exactly like GEPD.
 */
/* D194 GEPD-mirror aim constants (MouseInjectorPlugin/games/goldeneye.c): */
#define AIM_ABS_DEAD_PX       2.0    /* per-poll px below this is jitter, not aim */
#define GEPD_CROSSHAIR_LIMIT  5.159373283  /* crosshair pos units at the screen edge (GEPD 0x40A51996) */
#define GEPD_EDGE_THRESHOLD   0.72f        /* |pos|/limit beyond which the view scrolls */
#define GEPD_SCROLL_SPEED     475.0        /* GEPD: (ratio-threshold)*475*timestep per tick */
#define GEPD_BASE_FOV         90.0f        /* unzoomed FOV (our native); GEPD uses its 60 override */

/* D194(b) -- mouse sensitivity coupled to frame/poll rate.
 *
 * MOUSE_TURN_GAIN/AIM_GAIN above treat "px accumulated since the last
 * inputComputePad(0) drain" as a fixed per-poll unit, but the real interval
 * between drains drifts with render/scene load (D193 measured a rock-steady
 * 60 sim ticks/s in the idle case, but the drain itself piggybacks on
 * whatever cadence calls contSnapshotFromKeyboard() -- 1-2x per rendered
 * frame per D165's comment -- so a hitch or a variable-length frame changes
 * how much real time one "poll" of accumulated px represents). Net effect:
 * the same physical hand motion emits a different turn rate depending on
 * how ragged the poll cadence is, which reads as "sensitivity changes with
 * movement/frame rate" (the user's own words).
 *
 * Fix: measure real elapsed time since the last drain with a monotonic
 * clock and rescale the accumulated px by (dtRef / dtActual) before it
 * hits MOUSE_TURN_GAIN/AIM_GAIN, where dtRef is the nominal 1/60s tick
 * (matches D193's measured steady-state sim rate) -- so "px this poll"
 * always means "px for a nominal 1/60s tick" regardless of how long that
 * tick actually took in real time. Clamped both directions so one big
 * stall (level load, GC pause) can't fling the view. Menu-cursor paths
 * (D165/D169's P-controller, which has its own poll-count-based settling
 * design) are deliberately NOT touched by this -- gameplay look only. */
#define MOUSE_DT_REF        (1.0 / 60.0)
#define MOUSE_DT_SCALE_MIN  0.25   /* cap correction for an abnormally long poll gap */
#define MOUSE_DT_SCALE_MAX  4.0    /* cap correction for an abnormally short poll gap */

/* Item 1 (D165) — front-end 1:1 pointer. front.c frontUpdateControlStickPosition
 * INTEGRATES the stick as a velocity into a screen-pixel cursor position
 * (cursor_h_pos += (stickx*0.075 +/- 0.5) * delta, deadzone +/-5, clamp +/-70,
 * cursor clamped into the ~320x240 virtual screen rect minus a 20px margin).
 * Feeding it mouse *velocity* therefore gives velocity^2 feel. Instead we run a
 * P-controller: keep our own estimate of where the game cursor is (menuEst*,
 * integrated with the SAME recurrence as front.c), accumulate a target from
 * mouse motion, and emit stick = clamp(GAIN*(target-est)). The estimate re-syncs
 * to the real cursor whenever the target is held at a screen edge. */
#define MENU_CURSOR_LO      20.0
#define MENU_CURSOR_HI_H    300.0
#define MENU_CURSOR_HI_V    220.0
/* D345: after a front-end screen change, re-assert the 1:1 pointer for a few
 * frames if the mouse was used within this many ms (see inputComputePad). */
#define MENU_POINTER_REASSERT_MS 1500.0
#define MENU_CURSOR_MID_H   160.0
#define MENU_CURSOR_MID_V   120.0

static void applyGrab(int want);
static void reconcileGrab(int menuMode);
static void applyCursorVisibility(void);
static void overlayFrontEndCrosshair(void);

static int numControllers = 1;
static int connectedMask   = 0x1;   /* controller 0 always present */

static SDL_GameController *pads[MAX_PADS];

/* Local multiplayer controller assignment (issue #99 / D416).
 * Input.MPMode: 0 Auto, 1 PadsOnly, 2 KbmP1.
 *  - Auto: 2+ pads -> pads are P1..PN and keyboard/mouse is ignored in a
 *    match; exactly 1 pad -> keyboard/mouse is P1 and the pad is P2.
 *  - PadsOnly: pads are P1..PN always (1 pad = MP stays locked, as stock).
 *  - KbmP1: keyboard/mouse is P1, pads are P2.. even with 2+ pads.
 * The shift applies only while a 2+ player stage is running; front-end menus
 * keep the pad on controller 0, so nothing changes for solo play or menus.
 * The reported controller mask still counts the shifted slots so the game's
 * own "needs 2 controllers" gates open. */
static int mpInputMode = 0;
static int nRealPads   = 0;
extern s32 getPlayerCount(void);

static int inputMpSplit(void)
{
    return current_menu == GE_MENU_RUN_STAGE && getPlayerCount() >= 2;
}

/* DNEW-mp-1 (issue #99): pad SEATS. pads[] is indexed by seat, not by SDL
 * device index. A seat is taken in connection order (boot: SDL device order)
 * and keyed by the pad's SDL instance id, so a rescan keeps every still-attached
 * pad in its seat. Outside a split-screen match the seats are compacted (P1..PN
 * dense, which the game's joyGetControllerCount needs: it counts contiguous
 * connected bits). During a match a vacated seat stays reserved and its mask bit
 * stays set, so an unplug neither shifts the other players' pads nor tells the
 * game a controller vanished, and a re-plugged pad takes the first free seat,
 * i.e. back into its old one. Compaction runs lazily once the match is over.
 * Seat -> controller slot: slot = seat, or seat + 1 when keyboard/mouse is P1.
 * The routing decision (keyboard/mouse P1 or not) counts the match's sticky
 * seats for the same reason: an Auto-mode unplug from 2 pads to 1 must not flip
 * the keyboard onto P1 and shift every pad by one slot mid-match. */
static SDL_JoystickID padInst[MAX_PADS] = { -1, -1, -1, -1 };
static int s_matchSeatMask = 0;     /* seats occupied at any point this match */
static int s_seatCompactOwed = 0;   /* a seat was vacated in a match */

enum { MPR_KBMP1 = 1, MPR_PADSP1 = 2 };
static int s_netplaySession = 0;   /* set by inputNetSessionState() below */
static int mpRoute(void)
{
    /* A netplay session's split stage has ONE local player (seat 0; seat 1
     * is the net seat, fed by netplay.c). Every local device routes to
     * seat 0 as in 1P -- the local-split rules would park the pad or the
     * keyboard on slot 1, where the net seat's sample overwrites it. */
    if (s_netplaySession || mpBotsPadsEnabled()) return 0;
    /* In a match, count the seats used at any point this match (the sticky
     * mask only grows), so an unplug never changes the routing. */
    int n = nRealPads;
    if (inputMpSplit()) {
        n = 0;
        for (int s = 0; s < MAX_PADS; ++s) n += (s_matchSeatMask >> s) & 1;
    }
    if ((mpInputMode == 2 && n >= 1) || (mpInputMode == 0 && n == 1))
        return MPR_KBMP1;
    return n >= 2 ? MPR_PADSP1 : 0;
}
static int inputMpKbmP1(void)
{
    return (mpRoute() & MPR_KBMP1) != 0;
}
/* Pads own P1 (2+ pads, not KbmP1): the keyboard/mouse block is skipped. */
static int inputMpPadsOwnP1(void)
{
    return inputMpSplit() && (mpRoute() & MPR_PADSP1) != 0;
}
static SDL_GameController *slotPad(int idx)
{
    if (idx < 0 || idx >= MAX_PADS) return NULL;
    if (inputMpSplit() && inputMpKbmP1()) return idx == 0 ? NULL : pads[idx - 1];
    return pads[idx];
}

/* D416 per-slot input: the controller poll runs on the scheduler thread, where
 * g_CurrentPlayer is whichever player the game thread last selected -- wrong
 * for a split-screen slot. While a slot is being polled (s_slot >= 0) in a
 * 2+ player stage, every player-struct access in this file goes through
 * slotPlayer(), which resolves the player that owns the slot (player N reads
 * controller N, as on the N64). Outside a poll, or in solo, it is exactly
 * g_CurrentPlayer. */
static int s_slot = -1;
static struct player *slotPlayer(void)
{
    if (s_slot >= 0 && s_slot < 4 && inputMpSplit() && g_playerPointers[s_slot])
        return g_playerPointers[s_slot];
    return g_CurrentPlayer;
}

/* D511: Video.CrosshairHealthColor input -- health + armour of the player whose
 * crosshair is being built (gunDrawSight runs on that player's game thread). */
float portCrosshairHealthRatio(void)
{
    struct player *p = g_CurrentPlayer;
    if (!p) return 1.0f;
    float r = p->bondhealth + p->bondarmour;
    return r < 0.0f ? 0.0f : (r > 2.0f ? 2.0f : r);
}

/* In a 2+ player stage this file never calls a game entry point that acts on
 * g_CurrentPlayer (bond_interact_object, reload, gadget cycle, control-type
 * setter): the poll thread is not the game thread, so re-pointing the
 * current-player globals from here races the game tick (first attempt did,
 * and hung the game in bondinvCycleForward after a respawn). Match play
 * routes use/reload through the native B button instead, and reads/writes
 * the slot player's fields directly. */
static int padTriggerPct;               /* defined (with its default) further down */
static u32 padActPrev[MAX_PADS];        /* D469: per-slot previous action-held bitset (edges track through menus too) */
static int padSelectPrev[MAX_PADS];     /* Select (BACK) edge per pad (D472: was one shared flag) */
static int s_ovOwner = -1;              /* D472: pad that opened the F10 overlay (-1 = keyboard/none) */

/* D472: the pad that drives the F10 overlay: the opener while it is attached,
 * else the lowest attached pad (keyboard-opened, or the owner detached), else 0. */
int inputOverlayOwnerPad(void)
{
    if (s_ovOwner >= 0 && s_ovOwner < MAX_PADS && pads[s_ovOwner]) return s_ovOwner;
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i]) return i;
    return 0;
}

/* ------------------------------------------------------------------------
 * D469: data-driven gamepad action table + presets + per-seat rebinding.
 *
 * Sources are SDL controller buttons plus the two analog triggers treated as
 * digital (padTriggerPct). Each action is bound to up to two sources, written
 * in the ini as SDL names joined by a comma ("a,x", "righttrigger", "none").
 * Input.PadPreset: 0 = 1.1 Jinx (the pre-D469 hard-wired mapping; default),
 * 1 = 1.2 Christmas, 2 = 1.3 Frost (D498: D394 stick roles, same buttons),
 * 3 = Custom (the per-seat Input.Pad.* strings), 4 = 1.4 Elektra (D498).
 * Seat 0 keys are
 * Input.Pad.<Action>; seats 1..3 are Input.Pad2/3/4.<Action>. Seat = pads[]
 * index (D448), not the controller slot.
 *
 * Not rebindable (menu lockout guard): menu accept/cancel (A,X -> native A;
 * B,Y -> native B outside a playable stage), D-pad -> N64 D-pad, sticks,
 * Back (opens the overlay). Start is forced back to `start` if a Custom table
 * leaves it unbound. Threading: the poll thread reads an immutable published
 * table (atomic pointer) rebuilt into a spare buffer only when the config
 * signature changes; no strtok.
 * ------------------------------------------------------------------------ */
enum { PS_A, PS_B, PS_X, PS_Y, PS_LB, PS_RB, PS_LS, PS_RS, PS_START,
       PS_DUP, PS_DDOWN, PS_DLEFT, PS_DRIGHT, PS_LT, PS_RT, PS_COUNT };
#define PSM(s)        (1u << (s))
#define PS_TRIGGERS   (PSM(PS_LT) | PSM(PS_RT))
static const struct { const char *name; int btn; } kPadSrc[PS_COUNT] = {
    [PS_A] = { "a", SDL_CONTROLLER_BUTTON_A },
    [PS_B] = { "b", SDL_CONTROLLER_BUTTON_B },
    [PS_X] = { "x", SDL_CONTROLLER_BUTTON_X },
    [PS_Y] = { "y", SDL_CONTROLLER_BUTTON_Y },
    [PS_LB] = { "leftshoulder", SDL_CONTROLLER_BUTTON_LEFTSHOULDER },
    [PS_RB] = { "rightshoulder", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
    [PS_LS] = { "leftstick", SDL_CONTROLLER_BUTTON_LEFTSTICK },
    [PS_RS] = { "rightstick", SDL_CONTROLLER_BUTTON_RIGHTSTICK },
    [PS_START] = { "start", SDL_CONTROLLER_BUTTON_START },
    [PS_DUP] = { "dpup", SDL_CONTROLLER_BUTTON_DPAD_UP },
    [PS_DDOWN] = { "dpdown", SDL_CONTROLLER_BUTTON_DPAD_DOWN },
    [PS_DLEFT] = { "dpleft", SDL_CONTROLLER_BUTTON_DPAD_LEFT },
    [PS_DRIGHT] = { "dpright", SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
    [PS_LT] = { "lefttrigger", -1 },
    [PS_RT] = { "righttrigger", -1 },
};

enum { PA_FIRE, PA_AIM, PA_USE, PA_RELOAD, PA_CROUCH, PA_NEXTWPN, PA_PREVWPN,
       PA_GADGET, PA_START, PA_COUNT };
/* Jinx 1.1 (D394) = def. Fire/Aim analog triggers act in any state; every
 * digital source only acts while a stage is playable (facePlayable). */
static const struct { const char *key; const char *label; const char *def; } kPadAct[PA_COUNT] = {
    [PA_FIRE]    = { "Fire",       "Fire",             "righttrigger" },
    [PA_AIM]     = { "Aim",        "Aim",              "lefttrigger,leftshoulder" },
    [PA_USE]     = { "Use",        "Use / action",     "a" },
    [PA_RELOAD]  = { "Reload",     "Reload",           "x" },
    [PA_CROUCH]  = { "Crouch",     "Crouch",           "leftstick,rightstick" },
    [PA_NEXTWPN] = { "NextWeapon", "Next weapon",      "y" },
    [PA_PREVWPN] = { "PrevWeapon", "Previous weapon",  "none" },
    [PA_GADGET]  = { "Gadget",     "Cycle gadget",     "b" },
    [PA_START]   = { "Start",      "Start / pause",    "start" },
};

/* D643 (#145 b/c, #149): Original control scheme = a STRICT virtual N64
 * controller. Each native N64 button is bound to up to two pad sources
 * (Input.N64Pad[N].<Button>), and a press emits exactly that bit in every
 * context (stage, menu, watch, tank) -- no port action (dedicated use/reload,
 * crouch, gadget cycle, prev-weapon) is injected; the game's own code decides
 * what A/B/Z/... mean (B = "use if usable else reload" lives in lv.c).
 * Defaults follow the Nintendo Switch Online N64 convention. The right stick
 * stays digital C-buttons (fixed, in addition to any C source bound here). */
enum { NB_A, NB_B, NB_Z, NB_R, NB_L, NB_CU, NB_CD, NB_CL, NB_CR, NB_START,
       NB_DU, NB_DD, NB_DL, NB_DR, NB_COUNT };
static const struct { const char *key; const char *def; unsigned bit; } kN64Btn[NB_COUNT] = {
    [NB_A]     = { "A",      "a",                        GE_CONT_A },
    [NB_B]     = { "B",      "x",                        GE_CONT_B },
    [NB_Z]     = { "Z",      "righttrigger",             GE_CONT_G },
    [NB_R]     = { "R",      "lefttrigger,rightshoulder", GE_CONT_R },
    [NB_L]     = { "L",      "leftshoulder",             GE_CONT_L },
    [NB_CU]    = { "CUp",    "none",                     GE_CONT_E },
    [NB_CD]    = { "CDown",  "none",                     GE_CONT_D },
    [NB_CL]    = { "CLeft",  "none",                     GE_CONT_C },
    [NB_CR]    = { "CRight", "none",                     GE_CONT_F },
    [NB_START] = { "Start",  "start",                    GE_CONT_START },
    [NB_DU]    = { "DUp",    "dpup",                     GE_CONT_UP },
    [NB_DD]    = { "DDown",  "dpdown",                   GE_CONT_DOWN },
    [NB_DL]    = { "DLeft",  "dpleft",                   GE_CONT_LEFT },
    [NB_DR]    = { "DRight", "dpright",                  GE_CONT_RIGHT },
};
typedef struct { u32 mask[PA_COUNT]; u32 n64[NB_COUNT]; } PadBinds;
typedef struct { PadBinds seat[MAX_PADS]; } PadTable;

static int  padPreset[MAX_PADS] = {0};           /* D518: per-seat (Input.PadPreset[2/3/4]) */
/* D194/D238: 1 = force GE's own 1.2/SOLITARE
 * control style for continuous analog pitch;
 * 0 = legacy 1.1/HONEY + D166 digital pulse.
 * (D498: declared here so the stick-style helpers below can read it.) */
static int naturalPitchMode = 1;                 /* Input.NaturalPitch */
static int controlScheme = 0;                    /* D513 Input.ControlScheme: 0 Modern (port forces the style), 1 OG (the game's own selection is honoured) */
/* D513 accessor (#145): watchsettings.c gates D564's pin of the game's own
 * "Look up/down" value on this: in the Modern scheme the port's Invert
 * look rows own the inversion; in Original the game's watch setting is
 * the live control (the game honours it in bondview2's stick-pitch path),
 * so it must stay user-settable there. */
int inputControlScheme(void) { return controlScheme; }
/* D645: Original scheme -- F10 "Invert look" mirrors the game's own
 * "Look up/down" (watchsettings.c keeps the two in sync both ways). */
static int padLookInvertY = 0;                   /* Input.PadLookInvertY: 1 = invert the look stick's Y (right stick in SOLITARE roles, left stick in HONEY roles -- #145) */
int inputPadLookInvert(void) { return padLookInvertY; }
void inputSetPadLookInvert(int v) { padLookInvertY = v ? 1 : 0; }
static char padStr[MAX_PADS][PA_COUNT][32];      /* Input.Pad[N].<Action> */
static char padStrKey[MAX_PADS][PA_COUNT][40];
static char n64Str[MAX_PADS][NB_COUNT][32];      /* D643 Input.N64Pad[N].<Button> */
static char n64StrKey[MAX_PADS][NB_COUNT][40];
static int n64StickFeel = 1;                     /* D643 Input.N64StickFeel (Original only): 1 accurate, 0 the Modern deadzone/rescale */
static PadTable padTabBuf[2];
static void *padTabPub;                         /* published PadTable*; pointer-sized/aligned for SDL_Atomic{Get,Set}Ptr (D599) */
static unsigned padTabSig = 0;
static int padTabValid = 0;

/* Parse "a,x" / "none" into a source mask (no strtok). *bad counts unknown names. */
static u32 padParseMask(const char *s, int *bad)
{
    u32 m = 0;
    while (s && *s) {
        while (*s == ' ' || *s == ',') s++;
        const char *e = s;
        while (*e && *e != ',' && *e != ' ') e++;
        size_t n = (size_t)(e - s);
        if (n) {
            int hit = 0;
            for (int i = 0; i < PS_COUNT; i++)
                if (strlen(kPadSrc[i].name) == n && !SDL_strncasecmp(s, kPadSrc[i].name, n)) {
                    m |= PSM(i);
                    hit = 1;
                    break;
                }
            if (!hit && !(n == 4 && !SDL_strncasecmp(s, "none", 4)) && bad) (*bad)++;
        }
        s = e;
    }
    return m;
}

static void padBuildBinds(PadBinds *b, int seat, int custom, int *bad)
{
    for (int a = 0; a < PA_COUNT; a++)
        b->mask[a] = padParseMask(custom ? padStr[seat][a] : kPadAct[a].def, bad);
    if (!b->mask[PA_START]) b->mask[PA_START] = PSM(PS_START);   /* lockout guard: keep a pause path */
    for (int n = 0; n < NB_COUNT; n++) b->n64[n] = 0;
}

/* D643: the Original table. Port actions are zeroed (nothing may inject
 * use/reload/crouch/gadget/weapon-cycle); n64[] carries the buttons. Guards:
 * Start unbound -> default; A and B both unbound -> both default (menu lockout). */
static void padBuildN64(PadBinds *b, int seat, int *bad)
{
    for (int a = 0; a < PA_COUNT; a++) b->mask[a] = 0;
    for (int n = 0; n < NB_COUNT; n++) b->n64[n] = padParseMask(n64Str[seat][n], bad);
    if (!b->n64[NB_START]) b->n64[NB_START] = padParseMask(kN64Btn[NB_START].def, NULL);
    if (!b->n64[NB_A] && !b->n64[NB_B]) {
        b->n64[NB_A] = padParseMask(kN64Btn[NB_A].def, NULL);
        b->n64[NB_B] = padParseMask(kN64Btn[NB_B].def, NULL);
    }
}

/* D498: preset 3 is Custom; 4 = 1.4 Elektra is a fixed mapping, not custom.
 * D518: per seat -- editing another player's preset must not touch this one. */
static int padPresetCustom(int seat) { return padPreset[seat] == 3; }
/* D516: in Original the D498 port presets are not offered (the game's own
 * styles are); the stored preset is ignored (plain N64 layout) unless it is
 * Custom, whose binds still apply (edited in Ext only). Ext: exactly padPreset. */
static int padPresetEff(int seat) { return (controlScheme && padPreset[seat] != 3) ? 0 : padPreset[seat]; }

/* D498: stick style for the active preset. 1.2 Christmas / 1.3 Frost force
 * HONEY and 1.4 Elektra forces SOLITARE (for mouse and keyboard too, since
 * the game runs one control style per player). 1.1 Jinx (the default) and
 * Custom keep Input.NaturalPitch, so the NaturalPitch=0 escape hatch still
 * works exactly as before D498. D518: per seat. */
static int stickSolitare(int seat) {
    if (padPresetEff(seat) == 1 || padPresetEff(seat) == 2) return 0;
    if (padPresetEff(seat) == 4) return 1;
    return naturalPitchMode;
}
/* D513: which stick mapping the port emits for the active player. Modern:
 * exactly stickSolitare() (the port forces the style, D498 pins included).
 * OG: follow the game's own live style -- 1.2 SOLITARE and 1.4 GOODNIGHT use
 * the natural-look (stick = look, C-buttons = move) roles; 1.1 / 1.3 and the
 * 2.x dual-controller styles use the HONEY roles for the first pad. In OG the
 * game really runs a 2.x style and reads its second stick from controller
 * playernum + playerCount (bondview2.c ~4997-5003, faithful to the N64): the
 * port only maps this pad, so with one pad that second stick is idle, as on an
 * N64. Buttons pass through as N64 buttons (no 1.3/1.4 role permutation:
 * faithful). With no
 * player yet (front end) it falls back to the Modern value, which menus
 * ignore anyway. */
static int styleIsSolitare(int seat)
{
    if (!controlScheme) return stickSolitare(seat);
    struct player *p = slotPlayer();
    if (!p) return stickSolitare(seat);
    int t = p->cur_player_control_type_0;
    return t == CONTROLLER_CONFIG_SOLITARE_ || t == CONTROLLER_CONFIG_GOODNIGHT_;
}
/* D498: 1.3 Frost / 1.4 Elektra swap the two sticks (never in menus). */
static int stickSwap(int seat) { return padPresetEff(seat) == 2 || padPresetEff(seat) == 4; }

/* Signature of everything the table depends on (presets only unless a seat is Custom). */
static unsigned padComputeSig(void)
{
    int anyCustom = 0;
    unsigned h = 2166136261u;
    h = (h ^ (unsigned)controlScheme) * 16777619u;   /* D643 */
    if (controlScheme)
        for (int s = 0; s < MAX_PADS; s++)
            for (int n = 0; n < NB_COUNT; n++)
                for (const char *p = n64Str[s][n]; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
    for (int s = 0; s < MAX_PADS; s++) {
        h ^= (unsigned)padPreset[s] * 16777619u;
        if (padPresetCustom(s)) anyCustom = 1;
    }
    if (anyCustom)
        for (int s = 0; s < MAX_PADS; s++)
            for (int a = 0; a < PA_COUNT; a++)
                for (const char *p = padStr[s][a]; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
    return h;
}

/* Poll thread: rebuild into the spare buffer and publish atomically. */
static const PadTable *padTabGet(void)
{
    static SDL_SpinLock rebuildLock;   /* callers on several threads (poll, overlay, UI) */
    unsigned sig = padComputeSig();
    if (!padTabValid || sig != padTabSig) {
        SDL_AtomicLock(&rebuildLock);
        if (padTabValid && padComputeSig() == padTabSig) {   /* another thread just rebuilt */
            SDL_AtomicUnlock(&rebuildLock);
            return (const PadTable *)SDL_AtomicGetPtr((void **)&padTabPub);
        }
        PadTable *cur = (PadTable *)SDL_AtomicGetPtr((void **)&padTabPub);
        PadTable *spare = (cur == &padTabBuf[0]) ? &padTabBuf[1] : &padTabBuf[0];
        int bad = 0;
        for (int s = 0; s < MAX_PADS; s++) {
            padBuildBinds(&spare->seat[s], s, padPresetCustom(s), &bad);
            if (controlScheme) padBuildN64(&spare->seat[s], s, &bad);   /* D643 */
        }
        SDL_AtomicSetPtr((void **)&padTabPub, spare);
        padTabSig = sig;
        padTabValid = 1;
        sysLogPrintf(LOG_INFO, "input: pad table rebuilt (presets %d/%d/%d/%d%s, %d unknown name(s))",
                     padPreset[0], padPreset[1], padPreset[2], padPreset[3],
                     padPresetCustom(0) || padPresetCustom(1) || padPresetCustom(2) || padPresetCustom(3) ? " custom" : "", bad);   /* D498, D518 */
        SDL_AtomicUnlock(&rebuildLock);
        return spare;
    }
    return (const PadTable *)SDL_AtomicGetPtr((void **)&padTabPub);
}

/* Current raw source state of a pad (digital buttons + triggers). */
static u32 padReadRaw(SDL_GameController *pad)
{
    u32 raw = 0;
    if (!pad) return 0;
    for (int i = 0; i < PS_LT; i++)
        if (SDL_GameControllerGetButton(pad, (SDL_GameControllerButton)kPadSrc[i].btn)) raw |= PSM(i);
    int trigPt = padTriggerPct * 327;   /* % of the 0..32767 trigger travel */
    if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > trigPt) raw |= PSM(PS_LT);
    if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > trigPt) raw |= PSM(PS_RT);
    return raw;
}

static u32 padActHeld(const PadBinds *b, u32 raw)
{
    u32 h = 0;
    for (int a = 0; a < PA_COUNT; a++)
        if (raw & b->mask[a]) h |= 1u << a;
    return h;
}

typedef struct { int facePlayable; int slotNative; int southpaw; int tank; int orig; } PadMapCtx;   /* orig: D643 */
typedef struct { unsigned button; int crouch; int gadgetEdge; u32 actHeld; } PadMapOut;

/* The pure mapping: raw source bits + bindings + previous action state ->
 * N64 button mask / crouch / gadget edge. buttonIn is whatever the keyboard
 * / stick code already put in the mask (the southpaw swap acts on it exactly
 * as the pre-D469 inline code did). No SDL, no game state: GE_PADMAPTEST. */
static void padMapPure(const PadBinds *b, u32 raw, u32 actPrev, unsigned buttonIn,
                       const PadMapCtx *c, PadMapOut *o)
{
    unsigned button = buttonIn;
    if (c->orig) {   /* D643: strict virtual N64 pad; same in every context, no port actions, no southpaw swap */
        for (int n = 0; n < NB_COUNT; n++)
            if (raw & b->n64[n]) button |= kN64Btn[n].bit;
        o->button = button;
        o->crouch = 0;
        o->gadgetEdge = 0;
        o->actHeld = 0;
        return;
    }
    u32 held = padActHeld(b, raw);
    if (raw & b->mask[PA_FIRE] & PS_TRIGGERS) button |= GE_CONT_G;
    if (raw & b->mask[PA_AIM] & PS_TRIGGERS)  button |= GE_CONT_R;
    if (c->southpaw) {   /* Wave A: swap fire/grenade after the raw trigger edges */
        unsigned t = button;
        button = (t & ~(GE_CONT_G | GE_CONT_R))
               | ((t & GE_CONT_G) ? GE_CONT_R : 0)
               | ((t & GE_CONT_R) ? GE_CONT_G : 0);
    }
    o->crouch = 0;
    o->gadgetEdge = 0;
    u32 edge = held & ~actPrev;
    if (c->facePlayable) {
        if (held & (1u << PA_CROUCH)) o->crouch = 1;
        if (c->slotNative && (edge & ((1u << PA_USE) | (1u << PA_RELOAD)))) button |= GE_CONT_B;
        if (edge & (1u << PA_GADGET)) o->gadgetEdge = 1;
        if (edge & (1u << PA_NEXTWPN)) button |= GE_CONT_A;
        if (edge & (1u << PA_PREVWPN)) button |= GE_CONT_A | GE_CONT_G;   /* same backward-cycle idiom as the mouse wheel */
        if (raw & b->mask[PA_AIM] & ~PS_TRIGGERS)  button |= GE_CONT_R;   /* digital sources (LB aim): playable only, after the swap */
        if (raw & b->mask[PA_FIRE] & ~PS_TRIGGERS) button |= GE_CONT_G;
    } else if (c->tank) {
        /* D495: driving the tank. The native A (change weapon) and B (exit,
         * sent by the locked use path in inputComputePadSlot) follow the
         * player's bindings like on foot, instead of the fixed menu faces
         * (A/X = A, B/Y = B): with the default preset X switched the tank
         * weapon and Y left the tank. */
        if (edge & ((1u << PA_NEXTWPN) | (1u << PA_PREVWPN))) button |= GE_CONT_A;
        if (raw & b->mask[PA_AIM] & ~PS_TRIGGERS)  button |= GE_CONT_R;
        if (raw & b->mask[PA_FIRE] & ~PS_TRIGGERS) button |= GE_CONT_G;
    } else {
        if (raw & (PSM(PS_A) | PSM(PS_X))) button |= GE_CONT_A;   /* menu lockout guard: fixed native accept/cancel */
        if (raw & (PSM(PS_B) | PSM(PS_Y))) button |= GE_CONT_B;
    }
    if (held & (1u << PA_START)) button |= GE_CONT_START;
    if (raw & PSM(PS_DUP))    button |= GE_CONT_UP;
    if (raw & PSM(PS_DDOWN))  button |= GE_CONT_DOWN;
    if (raw & PSM(PS_DLEFT))  button |= GE_CONT_LEFT;
    if (raw & PSM(PS_DRIGHT)) button |= GE_CONT_RIGHT;
    o->button = button;
    o->actHeld = held;
}

/* Legacy reference: the pre-D469 inline pad block, transcribed verbatim from
 * release/v0.4.1 (input.c, trigger/face-button section) onto raw source bits.
 * Used ONLY by GE_PADMAPTEST to prove preset 0 is byte-identical. */
static void padMapLegacy(u32 raw, u32 prevA, u32 prevB, u32 prevX, u32 prevY, unsigned buttonIn,
                         const PadMapCtx *c, PadMapOut *o)
{
    unsigned button = buttonIn;
    int crouchNow = 0, gadget = 0;
    if (raw & PSM(PS_RT)) button |= GE_CONT_G;
    if (raw & PSM(PS_LT)) button |= GE_CONT_R;
    if (c->southpaw) {
        int t = button;
        button = (t & ~(GE_CONT_G | GE_CONT_R))
               | ((t & GE_CONT_G) ? GE_CONT_R : 0)
               | ((t & GE_CONT_R) ? GE_CONT_G : 0);
    }
    int padA = !!(raw & PSM(PS_A)), padX = !!(raw & PSM(PS_X));
    int padB = !!(raw & PSM(PS_B)), padY = !!(raw & PSM(PS_Y));
    if (c->facePlayable) {
        if ((raw & PSM(PS_LS)) || (raw & PSM(PS_RS))) crouchNow = 1;
        if (c->slotNative) {
            if ((padA && !prevA) || (padX && !prevX)) button |= GE_CONT_B;
        }
        if (padB && !prevB) gadget = 1;
        if (padY && !prevY) button |= GE_CONT_A;
    } else {
        if (padA || padX) button |= GE_CONT_A;
        if (padB || padY) button |= GE_CONT_B;
    }
    if (c->facePlayable && (raw & PSM(PS_LB))) button |= GE_CONT_R;
    if (raw & PSM(PS_START)) button |= GE_CONT_START;
    if (raw & PSM(PS_DUP))    button |= GE_CONT_UP;
    if (raw & PSM(PS_DDOWN))  button |= GE_CONT_DOWN;
    if (raw & PSM(PS_DLEFT))  button |= GE_CONT_LEFT;
    if (raw & PSM(PS_DRIGHT)) button |= GE_CONT_RIGHT;
    o->button = button;
    o->crouch = crouchNow;
    o->gadgetEdge = gadget;
    o->actHeld = 0;
}

/* Seat that feeds controller slot idx (pads[] index; D448/D416). */
static int padSeatForSlot(int idx)
{
    if (idx < 0) idx = 0;
    if (idx >= MAX_PADS) idx = MAX_PADS - 1;
    if (inputMpSplit() && inputMpKbmP1() && idx > 0) return idx - 1;
    return idx;
}

/* D401: per-pad haptics (N64 Rumble Pak -> SDL_GameControllerRumble).
 * padRumbleOn is detected when the pad opens (inputOpenPads); gRumbleScale
 * is the single global Input.RumbleScale config value (0 = silent,
 * 1 = full), applied to every pad. */
static int padRumbleOn[MAX_PADS];

/* D471: controller family per seat, for button NAMES in the PC menus (no
 * glyphs). Detected once when a pad is seated; 0 = Xbox-style (default,
 * also Steam Deck / unknown), 1 = PlayStation, 2 = Nintendo. SDL's default
 * GAMECONTROLLER_USE_BUTTON_LABELS=1 means BUTTON_A is the button printed
 * "A" on a Nintendo pad, so only shoulders/triggers/Back/Start differ there. */
enum { PADFAM_XBOX = 0, PADFAM_PS = 1, PADFAM_NINTENDO = 2 };
static u8 padFamily[MAX_PADS];

static void padDetectFamily(int seat)
{
    padFamily[seat] = PADFAM_XBOX;
#if SDL_VERSION_ATLEAST(2, 0, 12)
    switch (SDL_GameControllerGetType(pads[seat])) {
    case SDL_CONTROLLER_TYPE_PS3:
    case SDL_CONTROLLER_TYPE_PS4:
#if SDL_VERSION_ATLEAST(2, 0, 14)
    case SDL_CONTROLLER_TYPE_PS5:
#endif
        padFamily[seat] = PADFAM_PS; break;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
#if SDL_VERSION_ATLEAST(2, 24, 0)
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
#endif
        padFamily[seat] = PADFAM_NINTENDO; break;
    default: break;
    }
#endif
}
static float gRumbleScale = 0.5f;

static int mouseEnabled   = 1;
static int mouseGrabbed    = 1;     /* released while the window is unfocused */

/* D287: SDL's mouse-mode and cursor calls belong on the window's thread (the
 * host thread that created it and pumps its events). Controller polls run on
 * the scheduler thread (osContStartReadData -> inputComputePad ->
 * reconcileGrab), so they called SDL_SetRelativeMouseMode / SDL_ShowCursor
 * concurrently with the host thread's own focus/click handling. On Windows
 * relative mode starts/stops SDL's raw-input thread and re-clips the cursor;
 * two threads flipping it at once (clicking back into the window after being
 * unfocused) can wedge. Callers now only record the wanted state; the host
 * thread applies it in inputApplyMouseRequests() from videoPumpEvents(). The
 * logical state (mouseGrabbed, deltas) still updates immediately. */
static SDL_SpinLock s_mouseReqLock;
static int s_reqRelative = -1, s_reqCursor = -1;    /* -1: nothing pending */
static int s_appRelative = -1, s_appCursor = -1;    /* host thread only */

static void mouseRequestRelative(int on)
{
    SDL_AtomicLock(&s_mouseReqLock);
    s_reqRelative = on ? 1 : 0;
    SDL_AtomicUnlock(&s_mouseReqLock);
}

static void mouseRequestCursor(int show)
{
    SDL_AtomicLock(&s_mouseReqLock);
    s_reqCursor = show ? 1 : 0;
    SDL_AtomicUnlock(&s_mouseReqLock);
}

/* D555 (reworked 2026-10-06): Input.CrosshairCursor -- while the F10 overlay /
 * PC Options is open the OS cursor is HIDDEN and optionsoverlay.c draws the
 * game's own crosshair sprite at the mouse position, last in its display list
 * (so it is above the card). Off: the OS arrow over the overlay, as before. */
static int cfgCrosshairCursor = 1;
int inputCrosshairCursorOn(void) { return cfgCrosshairCursor; }
static int s_cursorShown = -1;   /* host thread only: last SDL_ShowCursor state applied */

/* Host thread only (videoPumpEvents, inputInit). */
void inputApplyMouseRequests(void)
{
    SDL_AtomicLock(&s_mouseReqLock);
    const int rel = s_reqRelative, cur = s_reqCursor;
    s_reqRelative = s_reqCursor = -1;
    SDL_AtomicUnlock(&s_mouseReqLock);

    if (rel >= 0 && rel != s_appRelative) {
        s_appRelative = rel;
        SDL_SetRelativeMouseMode(rel ? SDL_TRUE : SDL_FALSE);
        if (rel) {
            SDL_GetRelativeMouseState(NULL, NULL);   /* drain the accumulated jump */
        }
    }
    if (cur >= 0) s_appCursor = cur;
    if (s_appCursor >= 0) {
        /* D555: with the crosshair pointer on, the overlay draws its own
         * pointer, so the OS cursor stays hidden while it is open. */
        const int show = s_appCursor == 1 && !(cfgCrosshairCursor && optionsOverlayIsOpen());
        if (show != s_cursorShown) {
            s_cursorShown = show;
            SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE);
        }
    }
}

/* WI-1: Quake-style click-to-lock cursor capture. The cursor is free until
 * you click in the game window; ESC (or focus loss, or opening a menu) frees
 * it again. Re-entering a stage while still "armed" re-locks automatically so
 * unpausing / starting a level does not need a click.
 * D239/D192: the legacy always-grab mode (former Input.MouseCaptureMode=0)
 * is removed -- it felt wrong on the file-select menu and its front-end
 * pointer could not reach the outer grid cells. Click-to-lock is the only
 * mode now; existing ini files setting the old key are ignored.
 * Controller input is entirely independent of all of this. */
/* D594: on macOS the FOCUS_GAINED-driven click-to-lock is unreliable (AppKit
 * key-window; no focus events over ssh), so start armed like PD's MLOCK_ON --
 * the mouse is locked by default in-stage (see reconcileGrab()). */
#ifdef PLATFORM_MACOS
static int captureArmed     = 1;   /* D594: PD MLOCK_ON default (see reconcileGrab) */
#else
static int captureArmed     = 0;   /* user has clicked to lock (capture mode) */
#endif
static int windowFocused    = 1;
static int mouseAimSpeed  = 16;     /* aim-mode sensitivity, percent (B3: 50 -> 25 M-29 -> 16; still overshot at 25) */
static int gepdSens       = 38;     /* D194 Input.GepdSens: GEPD SENSITIVITY setting, range 1..500
                                        (D304: widened from 1..80 to match Input.MouseTurnSpeed)
                                        (20 -> 25 "a bit slow" -> 30 user-calibrated match point
                                        -> 38: user asked defaults ~20-35% faster than that) */
static int aimBand        = 20;     /* aim mode: usable stick range above the 60 gate */
/* D407: mouse->stick gain multiplier (%, 100 = unchanged) applied ONLY while
 * aiming in tank. In-tank aim must use the legacy velocity-stick path (the
 * game's turret code reads raw stick deflection only), whose px->screen feel
 * differs from the direct-write on-foot models; this knob lets the user dial
 * the turret to taste without touching on-foot aim. */
static int tankAimScale   = 100;
/* D194/D238: default 100 -> 40 (M-123 user calibration). The old gain
 * (MOUSE_TURN_GAIN=6 stick/px) saturated the game's quadratic natural-turn
 * curve at ~13 px/poll, i.e. hipfire ran at full 315 deg/s for any normal
 * movement while GEPD aim mode moves proportionally -- "too fast when I
 * leave that mode". At 40% (2.4 stick/px) the mid-speed view rate matches
 * the GEPD reticle's angular pace at GepdSens=30; flicks still reach full
 * turn speed, only later. */
static int sensLink       = 1;     /* F10 overlay: keep aim/turn sens at the
                                      stock 38:50 ratio (default on) */
static int mouseTurnSpeed = 50;     /* hipfire yaw sensitivity, percent
                                        (40 = M-123 match point at GepdSens=30; 50 = the user's
                                        "~20-35% faster" default request, same +25% as gepdSens) */
static int mouseInvertY   = 0;      /* 1 = mouse-down looks up */
static int mouseYScale    = 100;    /* extra vertical (pitch) sensitivity, % */
static int mouseSmoothing = 0;      /* 0 = raw; 1..90 = low-pass strength (%) */
static int mouseRawInput  = 0;      /* 1 = bypass OS pointer accel for aim    */
static int mouseDtDecouple = 1;     /* D194(b): normalize look sensitivity by real
                                      * elapsed poll time instead of raw px/poll.
                                      * Escape hatch: 0 = prior (coupled) behaviour. */
static int mouseSensitivity = 100;  /* D238: single master sensitivity, percent --
                                      * multiplies BOTH MouseAimSpeed and MouseTurnSpeed
                                      * so one number tunes overall feel; the two legacy
                                      * knobs stay as an independent per-mode trim on
                                      * top of it (both default 100/16 => unchanged
                                      * unless the user also touches those). */
static int aimCurveGamma  = 160;    /* D194(a): aim-mode response curve exponent x100
                                      * (100 = linear, >100 = more low-speed control /
                                      * less bang-bang, <100 = more twitchy). */
static int aimAbsolute      = 1;    /* D194: 1 = GEPD-style aim while RMB is held --
                                      * crosshair locked at centre, mouse MOVEMENT
                                      * rotates the view 1:1 in screen angle; 0 =
                                      * legacy velocity stick from mouse delta. */
static int mouseDirectLook  = 1;    /* WI-1 (GEPD-INPUT-PLAN.md #89): 1 = hipfire
                                      * writes vv_theta/vv_verta directly (see
                                      * hipDirectCompute), same linear-in-px model
                                      * as aim mode; 0 = legacy stick-curve path
                                      * (MOUSE_TURN_GAIN), kept as an escape hatch. */

/* Input.PdMouseAim -- use the Perfect Dark port's mouse-aim model instead of
 * GEPD's. Mirrors fgsfdsfgs/perfect_dark exactly (bondmove.c/bondgun.c): PD
 * accumulates the mouse delta into a position (`swivelpos`, clamped [-1,1])
 * and then pushes that POSITION into the game's crosshair integrator as its
 * INPUT, with a near-zero crosshair damp (`bgunSwivelWithDamp(x, y, 0.01f)`).
 *
 * The near-zero damp is the whole point. GE's aim path uses the weapon's
 * CrosshairSpeed (~0.8) -- a value chosen for the analog stick, where the
 * integrator does the smoothing. With a mouse that slow integrator is what
 * makes the drawn crosshair step: the port writes once per input poll while
 * the game damps once per sim tick, so the displayed value is write*damp^k
 * with k varying (findings D332). At damp 0.01 the input dominates and k stops
 * mattering -- PD never had this bug because it never gave the mouse a slow
 * damp.
 *
 * In this mode the port only ACCUMULATES; the game's own integrator does the
 * rest, driven by the port-supplied turn through a #ifdef PORT hook in
 * sub_GAME_7F067FBC (gunfire.c). Default off: it changes aim feel, so it is
 * opt-in. */
static int pdMouseAim = 0;

/* D337 -- aim mode, folded (user decision 2026-09-24):
 *   Input.AimMode 0 = N64 (default): the N64 aim model -- crosshair travels,
 *       camera edge-scrolls -- with the mouse fed through the game's own
 *       crosshair integrator at PD's mouse damp (D332 / PR #96). Same range,
 *       edge-scroll and bullet mapping as the old GEPD overwrite, without its
 *       poll-vs-tick step jitter.
 *   Input.AimMode 1 = Centred (PC, opt-in, #104): the mouse turns the camera
 *       and the crosshair stays centred. Not an N64 behaviour; kept for players
 *       who asked for FPS-style aiming.
 * Input.AimLegacyGepd=1 (hidden, one release) restores the old GEPD overwrite
 * for the N64 mode. GE_PDMOUSEAIM=0/1 still forces the integration at launch.
 * Legacy keys: Input.AimStyle 2 (Centred) migrates to AimMode 1; AimStyle 0/1
 * and Input.PdMouseAim map to the default N64 mode. */
enum { AIMMODE_N64 = 0, AIMMODE_CENTRED = 1 };
static int aimMode = AIMMODE_N64;
static int aimLegacyGepd = 0;
static int aimStyleLegacy = 0;   /* Input.AimStyle (D333, superseded) */

static int aimModeGet(void)
{
    if (aimStyleLegacy == 2 && aimMode == AIMMODE_N64) {   /* one-time migration */
        aimMode = AIMMODE_CENTRED;
    }
    aimStyleLegacy = 0;
    pdMouseAim = 0;
    /* D422: every slot gets the configured mode (the aim state is per slot;
     * padDirectCompute is stateless and acts on slotPlayer()). */
    return aimMode;
}

/* D337: which device drove aim last. PD picks its crosshair damp per input
 * device; the mouse integration must not swallow a gamepad's stick aim just
 * because the mouse happens to be grabbed. Set by mouse motion, cleared by a
 * deflected pad stick (inputComputePad). */
static int s_aimDevMouse = 0;

/* D1051: same idea as s_aimDevMouse, but per seat -- gyro can drive any
 * polled slot's aim (unlike the mouse, which only ever owns slot 0, D416),
 * so one flag isn't enough. Set while gyroApply is actively turning that
 * seat's aim through the PD integrator; cleared when a deflected stick hands
 * aim back (gyroApply's stickActive path) or aim is released. Read by
 * portMouseAimPdGetTurn to decide whether that seat's hook pickup fires. */
static int s_aimDevGyro[4];
#define GYRODEV (s_aimDevGyro[(s_slot > 0 && s_slot < 4) ? s_slot : 0])

/* D338: Input.AimRange -- how far the N64-mode crosshair can travel.
 *   0 = PC (default, the GEPD/mouse-injector feel): the crosshair reaches the
 *       screen edge, camera edge-scroll from 72% of the way there.
 *   1 = N64: the original stick limits. N64 aim turns the crosshair by
 *       stick*0.65/80 per tick, so full deflection settles at 65% of the
 *       half-width whatever the weapon damp, and the camera starts turning past
 *       stick 60/80 -- 75% of that range (~49% of the half-width). */
static int aimRange = 0;
static double aimRangeScale(void)   { return aimRange ? 0.65 : 1.0; }
static double aimEdgeThreshold(void) { return aimRange ? 0.75 : (double)GEPD_EDGE_THRESHOLD; }

/* D422: FOV of the player that owns the polled slot. In a split-screen
 * stage the poll thread's viGetFovY() is whichever player the game thread
 * last set up (bondview2 viSetFovY(g_CurrentPlayer->zoominfovy)), so read the
 * slot player's own zoominfovy there. Solo: exactly viGetFovY(), as before. */
static f32 slotFovY(void)
{
    if (inputMpSplit() && s_slot >= 0) {
        struct player *p = slotPlayer();
        if (p != NULL && p->zoominfovy > 0.0f)
            return p->zoominfovy;
    }
    return viGetFovY();
}

static int pdMouseAimEnabled(void)
{
    const char *e = GE_ENVSTR("GE_PDMOUSEAIM");
    if (e) return atoi(e) != 0;
    return aimModeGet() == AIMMODE_N64 && !aimLegacyGepd;
}

/* D194 GEPD-aim state. Touched ONLY in inputComputePad (game thread), the
 * same confinement as every other static here. The per-poll grabbed delta
 * drives the view, so there is no free-running angle accumulator for
 * multi-tick catch-up (D193) to double-consume; the frac carry only dithers
 * this poll's stick quantization. */
/* D194 GEPD-mirror aim state: the crosshair position accumulator in game
 * units (±GEPD_CROSSHAIR_LIMIT at the screen edge). Written straight into
 * slotPlayer()->crosshair_x/y_pos + gun_azimuth_angle/turning each tick;
 * bondview2's damped crosshair update keeps running and is simply
 * overwritten each tick (GEPD model, D194). */
/* D422: the aim accumulators are per controller slot (seat), so any slot can
 * own a centred / GEPD aim state (online-ready input layer). Only the
 * keyboard/mouse block touches them today, and it runs for slot 0 only, so
 * solo reads/writes exactly slot 0 as before. AIMS = the slot being polled;
 * off the poll (s_slot == -1, game thread) it is slot 0, as before. */
struct aimSlotState {
    double crossX, crossY;   /* was s_gepdCrossX/Y */
    int gepdHeldPrev;        /* aim held last tick -> adopt on entry */
    int aimHeldPrev;         /* was s_aimHeldPrev */
    int centreClearTicks;    /* was s_centreClearTicks */
};
static struct aimSlotState s_aimSt[4];
#define AIMS (s_aimSt[(s_slot > 0 && s_slot < 4) ? s_slot : 0])
static int aimGepdAccumulate(double dxPx, double dyLook);
static void aimGepdEdgeScroll(void);
static int aimGepdCompute(double dxPx, double dyLook);
static int hipDirectCompute(double dxPx, double dyLook);
static double s_hipThetaDegOut;   /* D428: yaw degrees the last hipDirectCompute applied */
static void swayFeedTheta(double deg);
static int padDirectCompute(int dx, int dy);   /* D404: pad twin of the above */
static int gyroSample(int idx, SDL_GameController *pad, double *yawDeg, double *pitchDeg);   /* D1048 */
static int gyroApply(double yawDeg, double pitchDeg, int stickActive);
static int gyroMode;   /* defined with the gyro settings below */
/* D194: bondview2's "look-ahead" pitch centreing (docentreupdown) arms during
 * hip-fire walking whenever the pitch strays from the horizon target, and --
 * once armed -- keeps pulling vv_verta back to it even in aim mode, EXCEPT
 * while a manual pitch stick (|stick_y|>60) is present. That reads as "the
 * gun always tries to return to centre" the moment the mouse stops. Port-
 * side fix: on entering aim with the spring armed, emit a minimal 2-tick
 * pitch nudge in the direction of current motion so the game's own rule
 * (manual input clears docentreupdown) disarms it; aiming is then free and
 * holds when the mouse stops. No game logic touched -- this is just what
 * stick we choose to present. */
/* (s_aimHeldPrev / s_centreClearTicks live in AIMS since D422.) */
/* D194: always 0 since the free-cursor experiment was reverted (aim uses
 * grabbed relative deltas). Kept because reconcileGrab(),
 * applyCursorVisibility() and the mouse-button mask still branch on it --
 * with it pinned to 0 they take exactly the pre-D194 paths. */
static int    s_absAimSuspend = 0;

static int aimAbsCompute(double dxPx, double dyPx, int *outSx, int *outSy);  /* D194 */
static Uint64 s_lastLookPollCounter = 0;  /* D194(b): monotonic clock, gameplay-look drain only */

/* Gamepad tuning -- defaults reproduce the old hardcoded constants exactly.
 * Wave A (v0.5.0 controller/input wave, docs/dev/CONTROLLER-INPUT-PLAN.md):
 * per-stick deadzone splits the single Input.PadDeadzone into a left (movement)
 * and a right (look) value (padDeadzone stays registered so old inis load; the
 * unset L/R values migrate from it once in inputInit). The look knobs
 * (sens X/Y, smoothing) are feel-only and identity at their defaults. */
#define PAD_DZ_UNSET (-1)   /* C init for padDeadzoneL/R: "not in ini -> migrate" */
static int padDeadzoneL    = PAD_DZ_UNSET;    /* left (movement) stick deadzone, raw 0..32767 */
static int padDeadzoneR    = PAD_DZ_UNSET;    /* right (look) stick deadzone, raw 0..32767 */
static int padDeadzone     = STICK_DEADZONE;  /* legacy shared deadzone (Input.PadDeadzone) */
static int padLookSensX    = 100;             /* right-stick look: horizontal sensitivity, % (100 = native) */
static int padLookSensY    = 100;             /* right-stick look: vertical (pitch) sensitivity, % */
static int padSouthpaw     = 0;               /* 1 = swap fire (G) / grenade (R) trigger actions */
static int padLookSmooth   = 0;               /* right-stick look low-pass strength, 0-10 (0 = off, 10 = max) */
static int padTriggerPct   = 25;              /* trigger press point, % of travel (~30*256) */
/* padLookInvertY: declared with the D513 accessors above (D645). */
static int inputDefaultsRev = 0;              /* D546: 1 once the deadzone default migration ran */
/* Per-pad look-smoothing EMA state (Wave A item 5), one X/Y pair per pad. Reset
 * on hot-unplug (inputRescanPads) so a smoothed value can't stick after the
 * stick snaps back; the low-pass otherwise recentres it toward 0 on its own. */
static double padSmSX[MAX_PADS] = {0};
static double padSmSY[MAX_PADS] = {0};

/* Smoothed mouse delta carried between polls when mouseSmoothing > 0. */
static double mouseSmDX = 0.0, mouseSmDY = 0.0;

/* Raw relative-mouse delta accumulated since the last inputComputePad(0).
 * NOT a persistent aim accumulator: mouse-look is a displacement device and
 * GE's aim is a rate device, so we consume the whole delta each poll and
 * reset -- stop moving and the stick/ C-button releases immediately. */
static double mouseDX = 0.0;
static double mouseDY = 0.0;

/* Mouse-wheel -> weapon cycle (D223): directional, like a normal PC shooter.
 * The port forces CONTROLLER_CONFIG_HONEY (bondview.c:1484), so GE's default
 * scheme applies (bondview2.c:5177-5179): invButtons = A_BUTTON,
 * shootButtons = Z_TRIG, and the cycle signals are (bondview2.c:5337-5346):
 *   forward  = fresh A edge while Z is NOT held
 *   backward = Z fresh edge while A IS held (the N64 "hold A, tap Z" trick)
 * moveData.triggerOn (bondview2.c:5419) requires A to be released, so the
 * synthesized Z edge in the backward sequence can never fire a shot.
 *
 * wheelFwd:  remaining polls of the A pulse (clean press+release edge).
 * wheelBack: 2 = present A-only next poll; 1 = present A+Z next poll (the
 *            fresh-Z-edge-while-A-held poll). A must already read "held"
 *            oldbuttons-wise before Z's edge, hence the two-poll sequence. */
#define WHEEL_FWD_POLLS 2
static int wheelFwd  = 0;
static int wheelBack = 0;

/* Item 1 (D165) — front-end pointer P-controller state. */
static int    hipfirePitchSpeed = 100; /* D166: hipfire pitch pulse rate, percent */
static int    menuPrevActive = 0;
static double hipPitchPhase = 0.0;              /* D166: hipfire pitch pulse phase 0..1     */
static int    lastMenuMouseX = -1, lastMenuMouseY = -1;  /* WI-2: last abs cursor seen in a menu */
/* D345: carry pointer ownership across front-end screen changes. The game
 * teleports cursor_h/v_pos on some transitions (file select -> mode select
 * calls setCursorPOSforMode(0), front.c:2516); the absolute write below only
 * fires while the OS mouse moves, so with an idle mouse the snap persists
 * until the next movement. lastMenuId detects the change; transitionFrames is
 * a short countdown during which a recent-mouse re-assert is allowed;
 * lastAbsWrite is the perf-counter stamp of the last absolute write (mouse
 * recency). */
static int    menuPointerLastMenuId = -1;
static int    menuPointerTransitionFrames = 0;
static Uint64 menuPointerLastAbsWrite = 0;


/* ------------------------------------------------------------------------ */

static void padDetectRumble(int i)
{
    padRumbleOn[i] = 0;
    /* D401: haptics detection (PD pattern, pd_port input.c:320-324).
     * SDL_GameControllerHasRumble() landed in SDL 2.0.18 even though
     * SDL_GameControllerRumble() is from 2.0.9. */
#if SDL_VERSION_ATLEAST(2, 0, 18)
    padRumbleOn[i] = SDL_GameControllerHasRumble(pads[i]);
#else
    padRumbleOn[i] = SDL_JoystickIsHaptic(SDL_GameControllerGetJoystick(pads[i]));
    if (!padRumbleOn[i]) {
        /* At least on Windows some controllers report no haptics but
         * rumble will still function: assume it's supported for a
         * known controller type. */
        const SDL_GameControllerType ctype = SDL_GameControllerGetType(pads[i]);
        padRumbleOn[i] = ctype && (ctype != SDL_CONTROLLER_TYPE_VIRTUAL);
    }
#endif
}

static int padSeatOf(SDL_JoystickID inst)
{
    for (int s = 0; s < MAX_PADS; ++s) {
        if (pads[s] && padInst[s] == inst) return s;
    }
    return -1;
}

/* Seat table maintenance (DNEW-mp-1, see padInst above). Called at boot and on
 * every rescan: drops detached pads, compacts outside a match, opens any new
 * controller into the first free seat, then rebuilds the controller mask. */
static void inputOpenPads(void)
{
    const int inMatch = inputMpSplit();

    /* 1. drop pads that are gone (the handle of a detached pad is dead) */
    for (int s = 0; s < MAX_PADS; ++s) {
        if (pads[s] && !SDL_GameControllerGetAttached(pads[s])) {
            sysLogPrintf(LOG_NOTE, "input: seat %d pad detached%s", s,
                         inMatch ? " (seat kept for the match)" : "");
#if SDL_VERSION_ATLEAST(2, 0, 12)
            SDL_GameControllerSetPlayerIndex(pads[s], -1);   /* D471: LED off */
#endif
            SDL_GameControllerClose(pads[s]);
            pads[s] = NULL;
            padInst[s] = -1;
            padRumbleOn[s] = 0;
            padFamily[s] = PADFAM_XBOX;
            if (inMatch) s_seatCompactOwed = 1;
        }
    }

    /* 2. outside a match, seats are dense in their existing order */
    if (!inMatch) {
        int d = 0;
        for (int s = 0; s < MAX_PADS; ++s) {
            if (!pads[s]) continue;
            if (s != d) {
                pads[d] = pads[s];           pads[s] = NULL;
                padInst[d] = padInst[s];     padInst[s] = -1;
                padRumbleOn[d] = padRumbleOn[s]; padRumbleOn[s] = 0;
                padFamily[d] = padFamily[s]; padFamily[s] = PADFAM_XBOX;   /* D471 */
                sysLogPrintf(LOG_NOTE, "input: pad '%s' moved seat %d -> %d",
                             SDL_GameControllerName(pads[d]), s, d);
            }
            d++;
        }
        s_seatCompactOwed = 0;
    }

    /* 3. open new controllers into the first free seat */
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; ++i) {
        if (!SDL_IsGameController(i)) {
            continue;
        }
        if (padSeatOf(SDL_JoystickGetDeviceInstanceID(i)) >= 0) {
            continue;   /* already seated */
        }
        int seat = -1;
        for (int s = 0; s < MAX_PADS; ++s) {
            if (!pads[s]) { seat = s; break; }
        }
        if (seat < 0) {
            break;      /* all seats taken */
        }
        pads[seat] = SDL_GameControllerOpen(i);
        if (pads[seat]) {
            padInst[seat] = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[seat]));
            padDetectRumble(seat);
            padDetectFamily(seat);   /* D471 */
            sysLogPrintf(LOG_NOTE, "input: opened gamepad %d '%s' as seat %d (rumble %s)",
                         i, SDL_GameControllerName(pads[seat]), seat, padRumbleOn[seat] ? "yes" : "no");
        }
    }

    /* 4. controller mask: seat bits, shifted up one when keyboard/mouse is P1 */
    int seatMask = 0;
    nRealPads = 0;
    for (int s = 0; s < MAX_PADS; ++s) {
        if (pads[s]) { seatMask |= 1 << s; nRealPads++; }
    }
    if (inMatch) {
        s_matchSeatMask |= seatMask;   /* reserved seats stay "connected, idle" */
        seatMask = s_matchSeatMask;
    } else {
        s_matchSeatMask = seatMask;
    }
    connectedMask = 0x1 | seatMask;
    if (inputMpKbmP1()) {
        /* keyboard/mouse is controller 0; seat s is controller s + 1 */
        connectedMask = (0x1 | (seatMask << 1)) & ((1 << MAX_PADS) - 1);
    }
#if SDL_VERSION_ATLEAST(2, 0, 12)
    /* D471 (PD-port parity): the pad's player LED shows its player number;
     * seat s is player s + 1 when keyboard/mouse is P1. Re-applied on every
     * (re)scan, so compaction and MP-mode changes pick it up. */
    for (int s = 0; s < MAX_PADS; ++s)
        if (pads[s]) SDL_GameControllerSetPlayerIndex(pads[s], s + (inputMpKbmP1() ? 1 : 0));
#endif
    {   /* D416 test harness: GE_MPVIRT=<n> reports n extra idle controllers
         * (1..3) so the MP menu unlocks and a 2P+ stage loads with no pads. */
        const char *v = getenv("GE_MPVIRT");
        int n = v ? atoi(v) : 0;
        if (n > 0) {
            if (n > MAX_PADS - 1) n = MAX_PADS - 1;
            connectedMask |= (1 << (n + 1)) - 1;
        }
    }
#ifdef GE_ONLINE
    /* D1067: a live netplay session has a second (network) player -- report
     * controller 1 as connected so the MP setup offers 2 players with one
     * local pad (the setup requires joyGetControllerCount() > players).
     * netplay.c fills that seat's sample (libultra.c); inputNetSessionState
     * requests the rescan on every session change. */
    if (s_netplaySession)
        connectedMask |= 0x3;
#endif
    numControllers = 1;
    for (int i = 1; i < MAX_PADS; ++i) {
        if (connectedMask & (1 << i)) {
            numControllers = i + 1;
        }
    }
}

/* ------------------------------------------------------------------------
 * Scripted input (test harness, port-only). GE_INPUTSCRIPT lets a headless
 * run walk the front-end / pause menus with no human at the keyboard.
 *
 *   GE_INPUTSCRIPT="120:START;180:A;240:A;600:SDOWN;900:SNONE,A"
 *
 * Each entry is `<frame>:<tok>[,<tok>...]`. Buttons (A B Z START L R UP DOWN
 * LEFT RIGHT CUP CDOWN CLEFT CRIGHT) pulse for INPUTSCRIPT_PULSE controller
 * reads from <frame>. Analog-stick tokens (SUP SDOWN SLEFT SRIGHT) are
 * SUSTAINED: the stick stays deflected until a later entry changes it; SNONE
 * re-centres it. CHOLD/CREL hold/release GEPD crouch (D377);
 * UHOLD/UREL and RELOADHOLD/RELOADREL exercise dedicated use/reload (D378).
 * MLB<n>/MRB<n> (D597) press/release the sustained mouse buttons (n=1 press,
 * 0 release; slot 0 only): headless fire for the D595-class regression.
 * "Frame" = count of controller-0 reads since launch (roughly
 * 2 per rendered frame -- watch GE_INPUTLOG to calibrate). Unset env => no
 * effect; when set it is the ONLY controller-0 input source.
 *
 * GE_INPUTSCRIPT_P1 / _P2 / _P3 do the same for slots 1-3 (split-screen
 * seats), so a headless run can drive players 2-4 behind GE_MPVIRT/
 * GE_STARTMP with no physical pads:
 *   GE_INPUTSCRIPT_P1="600:ZHOLD;900:SUP;1200:SNONE,A"
 * Same entry syntax; "frame" = count of THAT controller's reads since
 * launch. Slots 1-3 have no mouse path, so mouse tokens (MDX/MDY) and
 * CHOLD/CREL are ignored there (one warning per script if they appear).
 * Unset => the seat stays idle exactly as before.
 *
 * GE_INPUTSCRIPT_MS=1 (abpad, tools_pc/abpad): every slot's "frame" is
 * instead milliseconds since SDL init (SDL_GetTicks), and buttons pulse for
 * INPUTSCRIPT_PULSE_MS. Read rates vary across the intro and menus, so a
 * read count can't be lined up with a wall-clock reference (1964). */
#define INPUTSCRIPT_MAX       64
#define INPUTSCRIPT_PULSE     6
#define INPUTSCRIPT_PULSE_MS  50

static int scriptMsMode(void)
{
    static int ms = -1;
    if (ms < 0) ms = GE_ENVFLAG("GE_INPUTSCRIPT_MS") ? 1 : 0;
    return ms;
}

struct scriptEntry { long frame; unsigned mask; int sx, sy; int hasStick;
                     int hasMouse, mdx, mdy, mlb, mrb; int hasHold, hold; /* D337/D597 mouse tokens */
                     int hasZHold, zhold;                          /* D207: sustained fire */
                     int hasCHold; unsigned chold;                 /* abpad: sustained C buttons (1.2 walk/strafe) */
                     int hasCrouch, crouch;                       /* D377: free-crouch QA */
                     int hasUse, use, hasReload, reload; };        /* D378: split-action QA */
/* Per-slot state. Slot 0 is the original GE_INPUTSCRIPT harness (byte-for-
 * byte unchanged); slots 1-3 are GE_INPUTSCRIPT_P1..P3 for split-screen test
 * seats (virtual or physical pads). */
struct scriptSlot {
    struct scriptEntry entries[INPUTSCRIPT_MAX];
    int count;        /* -1 = not parsed yet, 0 = parsed empty */
    long frame;       /* controller reads for this slot since launch */
    int curSX, curSY; /* stick set by the last scriptApply() for this slot */
    int mouseOn, mdx, mdy, mlb, mrb;   /* sustained scripted mouse (slot 0 only) */
    int hold, zhold, crouch, use, reload;  /* latest sustained holds */
    unsigned chold;          /* latest sustained C-button mask */
    int ignoredWarned;       /* P1..P3: warned once about mouse/crouch tokens */
};
static struct scriptSlot scriptSlots[4] = {
    { .count = -1 }, { .count = -1 }, { .count = -1 }, { .count = -1 },
};

static const char *scriptTag(int slot)
{
    if (slot == 0) return "GE_INPUTSCRIPT";
    return slot == 1 ? "GE_INPUTSCRIPT_P1" : slot == 2 ? "GE_INPUTSCRIPT_P2"
                                                       : "GE_INPUTSCRIPT_P3";
}

static const char *scriptEnv(int slot)
{
    if (slot == 0) return getenv("GE_INPUTSCRIPT");
    return slot == 1 ? getenv("GE_INPUTSCRIPT_P1")
         : slot == 2 ? getenv("GE_INPUTSCRIPT_P2") : getenv("GE_INPUTSCRIPT_P3");
}

/* Apply one token to `e`. Buttons: A B Z START L R UP DOWN LEFT RIGHT CUP
 * CDOWN CLEFT CRIGHT (D-pad/C-buttons). Analog stick: SUP SDOWN SLEFT SRIGHT
 * (full +/-80 deflection -- moves menu cursors). */
static void scriptApplyToken(struct scriptEntry *e, const char *s, int n,
                             int slot)
{
    struct { const char *k; unsigned v; } btn[] = {
        {"A",GE_CONT_A}, {"B",GE_CONT_B}, {"Z",GE_CONT_G}, {"START",GE_CONT_START},
        {"L",GE_CONT_L}, {"R",GE_CONT_R}, {"UP",GE_CONT_UP}, {"DOWN",GE_CONT_DOWN},
        {"LEFT",GE_CONT_LEFT}, {"RIGHT",GE_CONT_RIGHT},
        {"CUP",GE_CONT_E}, {"CDOWN",GE_CONT_D}, {"CLEFT",GE_CONT_C}, {"CRIGHT",GE_CONT_F},
    };
    for (size_t i = 0; i < sizeof(btn)/sizeof(btn[0]); ++i) {
        if ((int)strlen(btn[i].k) == n && SDL_strncasecmp(btn[i].k, s, n) == 0) {
            e->mask |= btn[i].v;
            return;
        }
    }
    /* D337: sustained scripted mouse (px per poll) and aim hold, for headless
     * aim-model measurements: MDX<n> MDY<n> (latest entry wins, 0 stops),
     * RHOLD / RREL (hold / release the game's R aim button). */
    if (n > 3 && (SDL_strncasecmp("MDX", s, 3) == 0 || SDL_strncasecmp("MDY", s, 3) == 0)) {
        if (slot > 0) {   /* no mouse path on slots 1-3: ignore, warn once */
            struct scriptSlot *st = &scriptSlots[slot];
            if (!st->ignoredWarned) {
                st->ignoredWarned = 1;
                sysLogPrintf(LOG_WARNING, "%s: mouse tokens are ignored for slots 1-3 ('%.*s')",
                             scriptTag(slot), n, s);
            }
            return;
        }
        char num[16]; int k = n - 3; if (k > 15) k = 15;
        memcpy(num, s + 3, k); num[k] = 0;
        e->hasMouse = 1;
        if (s[2] == 'X' || s[2] == 'x') e->mdx = atoi(num); else e->mdy = atoi(num);
        return;
    }
    /* D597: sustained scripted mouse buttons: MLB<n> MRB<n> (n=1 press,
     * 0 release; latest entry wins), slot 0 only. Headless fire for the
     * D595-class regression: aim with MDX, MLB1 on an AI -> struck animation
     * with no SIGSEGV. A headless window has no real mouse state, so the
     * bit ORs into the polled mask (see the D337 block in
     * inputComputePadSlot); the game's mouse-button bindings (LMB=IA_FIRE)
     * then drive it like a real press. */
    if (n > 3 && (SDL_strncasecmp("MLB", s, 3) == 0 || SDL_strncasecmp("MRB", s, 3) == 0)) {
        if (slot > 0) {   /* no mouse path on slots 1-3: ignore, warn once */
            struct scriptSlot *st = &scriptSlots[slot];
            if (!st->ignoredWarned) {
                st->ignoredWarned = 1;
                sysLogPrintf(LOG_WARNING, "%s: mouse tokens are ignored for slots 1-3 ('%.*s')",
                             scriptTag(slot), n, s);
            }
            return;
        }
        char num[16]; int k = n - 3; if (k > 15) k = 15;
        memcpy(num, s + 3, k); num[k] = 0;
        e->hasMouse = 1;
        if (s[1] == 'L') e->mlb = atoi(num) != 0; else e->mrb = atoi(num) != 0;   /* MLB/MRB: the L/R is index 1 */
        return;
    }
    if (n == 5 && SDL_strncasecmp("RHOLD", s, 5) == 0) { e->hasHold = 1; e->hold = 1; return; }
    if (n == 5 && SDL_strncasecmp("LHOLD", s, 5) == 0) { e->hasHold = 1; e->hold = 2; return; }
    if (n == 4 && SDL_strncasecmp("RREL", s, 4) == 0)  { e->hasHold = 1; e->hold = 0; return; }
    /* D207: ZHOLD / ZREL hold / release fire (Z) for automatic weapons;
     * independent of RHOLD so aim + fire can be held together. */
    if (n == 5 && SDL_strncasecmp("ZHOLD", s, 5) == 0) { e->hasZHold = 1; e->zhold = 1; return; }
    if (n == 4 && SDL_strncasecmp("ZREL", s, 4) == 0)  { e->hasZHold = 1; e->zhold = 0; return; }
    /* abpad: CUPHOLD/CDOWNHOLD/CLEFTHOLD/CRIGHTHOLD hold C buttons until CNONE
     * (the port forces 1.2 SOLITARE, where C-up/down walk and C-left/right strafe). */
    if (n == 7 && SDL_strncasecmp("CUPHOLD", s, 7) == 0)    { e->hasCHold = 1; e->chold |= GE_CONT_E; return; }
    if (n == 9 && SDL_strncasecmp("CDOWNHOLD", s, 9) == 0)  { e->hasCHold = 1; e->chold |= GE_CONT_D; return; }
    if (n == 9 && SDL_strncasecmp("CLEFTHOLD", s, 9) == 0)  { e->hasCHold = 1; e->chold |= GE_CONT_C; return; }
    if (n == 10 && SDL_strncasecmp("CRIGHTHOLD", s, 10) == 0) { e->hasCHold = 1; e->chold |= GE_CONT_F; return; }
    if (n == 5 && SDL_strncasecmp("CNONE", s, 5) == 0)      { e->hasCHold = 1; e->chold = 0; return; }
    if ((n == 5 && SDL_strncasecmp("CHOLD", s, 5) == 0) ||
        (n == 4 && SDL_strncasecmp("CREL", s, 4) == 0)) {
        if (slot > 0) {   /* no crouch path on slots 1-3: ignore, warn once */
            struct scriptSlot *st = &scriptSlots[slot];
            if (!st->ignoredWarned) {
                st->ignoredWarned = 1;
                sysLogPrintf(LOG_WARNING, "%s: CHOLD/CREL are ignored for slots 1-3 ('%.*s')",
                             scriptTag(slot), n, s);
            }
            return;
        }
        e->hasCrouch = 1; e->crouch = (SDL_strncasecmp("CHOLD", s, 5) == 0);
        return;
    }
    if (n == 5 && SDL_strncasecmp("UHOLD", s, 5) == 0) { e->hasUse = 1; e->use = 1; return; }
    if (n == 4 && SDL_strncasecmp("UREL", s, 4) == 0)  { e->hasUse = 1; e->use = 0; return; }
    if (n == 10 && SDL_strncasecmp("RELOADHOLD", s, 10) == 0) { e->hasReload = 1; e->reload = 1; return; }
    if (n == 9 && SDL_strncasecmp("RELOADREL", s, 9) == 0) { e->hasReload = 1; e->reload = 0; return; }
    e->hasStick = 1;
    if (n == 3 && SDL_strncasecmp("SUP", s, 3) == 0)      { e->sy =  STICK_MAX; return; }
    if (n == 5 && SDL_strncasecmp("SDOWN", s, 5) == 0)    { e->sy = -STICK_MAX; return; }
    if (n == 5 && SDL_strncasecmp("SLEFT", s, 5) == 0)    { e->sx = -STICK_MAX; return; }
    if (n == 6 && SDL_strncasecmp("SRIGHT", s, 6) == 0)   { e->sx =  STICK_MAX; return; }
    if (n == 5 && SDL_strncasecmp("SNONE", s, 5) == 0)    { return; }  /* recentre */
    e->hasStick = 0;
    sysLogPrintf(LOG_WARNING, "%s: unknown token '%.*s'", scriptTag(slot), n, s);
}

static void scriptParse(int slot)
{
    struct scriptSlot *st = &scriptSlots[slot];
    const char *tag = scriptTag(slot);
    st->count = 0;
    const char *env = scriptEnv(slot);
    if (!env || !*env) {
        return;
    }
    const char *p = env;
    while (*p && st->count < INPUTSCRIPT_MAX) {
        char *end = NULL;
        long fr = strtol(p, &end, 10);
        if (end == p || *end != ':') {
            sysLogPrintf(LOG_WARNING, "%s: bad entry near '%s'", tag, p);
            break;
        }
        p = end + 1;
        struct scriptEntry *e = &st->entries[st->count];
        e->frame = fr;
        e->mask = 0;
        e->sx = e->sy = 0;
        e->hasStick = 0;
        e->hasMouse = e->mdx = e->mdy = e->mlb = e->mrb = 0;
        e->hasHold = e->hold = 0;
        e->hasZHold = e->zhold = 0;
        e->hasCHold = 0; e->chold = 0;
        e->hasCrouch = e->crouch = 0;
        e->hasUse = e->use = e->hasReload = e->reload = 0;
        while (*p && *p != ';') {
            const char *tok = p;
            while (*p && *p != ',' && *p != ';') ++p;
            scriptApplyToken(e, tok, (int)(p - tok), slot);
            if (*p == ',') ++p;
        }
        if (*p == ';') ++p;
        st->count++;
    }
    sysLogPrintf(LOG_INFO, "%s: %d entr%s parsed",
                 tag, st->count, st->count == 1 ? "y" : "ies");
}

static int scriptIsActive(int slot)
{
    struct scriptSlot *st = &scriptSlots[slot];
    if (st->count < 0) {
        scriptParse(slot);
    }
    return st->count > 0;
}

/* When a script is loaded it is the SOLE source of controller-0 input: real
 * keyboard/mouse/pad is ignored so headless menu walks are deterministic
 * (a relative-mouse SDL window with no focus otherwise spews phantom deltas).
 * Returns the scripted button mask for the current frame; advances the frame
 * counter (call exactly once per controller-0 read). */
/* Refresh the latest sustained holds for one slot from its entries (latest
 * entry wins). Slot 0's mouse fields are read by the keyboard/mouse path; on
 * slots 1-3 only hold/zhold/use/reload can be set (mouse and crouch tokens
 * are ignored at parse time). */
static void scriptRefreshHolds(int slot)
{
    struct scriptSlot *st = &scriptSlots[slot];
    long bestM = -1, bestH = -1, bestZ = -1, bestC = -1, bestU = -1, bestR = -1, bestCH = -1;
    for (int i = 0; i < st->count; ++i) {
        long d = st->frame - st->entries[i].frame;
        if (d < 0) continue;
        if (st->entries[i].hasMouse && st->entries[i].frame > bestM) {
            bestM = st->entries[i].frame;
            st->mouseOn = 1;
            st->mdx = st->entries[i].mdx;
            st->mdy = st->entries[i].mdy;
            st->mlb = st->entries[i].mlb;   /* D597 */
            st->mrb = st->entries[i].mrb;
        }
        if (st->entries[i].hasHold && st->entries[i].frame > bestH) {
            bestH = st->entries[i].frame;
            st->hold = st->entries[i].hold;
        }
        if (st->entries[i].hasZHold && st->entries[i].frame > bestZ) {
            bestZ = st->entries[i].frame;
            st->zhold = st->entries[i].zhold;
        }
        if (st->entries[i].hasCHold && st->entries[i].frame > bestCH) {
            bestCH = st->entries[i].frame;
            st->chold = st->entries[i].chold;
        }
        if (st->entries[i].hasCrouch && st->entries[i].frame > bestC) {
            bestC = st->entries[i].frame;
            st->crouch = st->entries[i].crouch;
        }
        if (st->entries[i].hasUse && st->entries[i].frame > bestU) {
            bestU = st->entries[i].frame;
            st->use = st->entries[i].use;
        }
        if (st->entries[i].hasReload && st->entries[i].frame > bestR) {
            bestR = st->entries[i].frame;
            st->reload = st->entries[i].reload;
        }
    }
}

/* Input record/replay (test harness, port-only). GE_INPUTRECORD=<file>
 * appends controller 0's final button mask + stick per controller read;
 * GE_INPUTREPLAY=<file> feeds the same stream back read for read (then
 * neutral). Reads are tick-driven, so with -level_XX and a pinned GE_RSEED a
 * replay re-plays a human run (tools_pc/levelbench.sh --replay). D404 centred
 * right-stick look is captured (fields 4-6). D1191: so is keyboard+mouse look
 * (fields 11-15: raw mouse dx/dy, mouse buttons, flags aim|lean<<1|grabbed<<2,
 * the D194 look dt scale), injected where the D337 scripted mouse enters, so
 * smoothing, sensitivity and aim routing re-run on the same inputs. A file
 * without those fields replays as before. F10 overlay polls are not recorded:
 * keep the overlay closed while recording. */
static int s_replayActive;                          /* GE_INPUTREPLAY stream open */
static int s_recPadDX, s_recPadDY, s_recPadDirect;  /* this poll's D404 pad-direct look */
static double s_recGyYaw, s_recGyPitch;             /* D1048: this poll's applied gyro degrees */
static int s_recGyro;
static int padDirectCompute(int dx, int dy);

static FILE *s_rec, *s_rep;
static int s_rrInit, s_repFetched;
static struct { unsigned b; int x, y, pdx, pdy, pd, use, reload; double gyaw, gpitch;
                double mdx, mdy, lscale; unsigned mb, mflags; int hasMouse; } s_repCur;
static double s_recMDX, s_recMDY, s_recLookScale = 1.0;   /* D1191: this poll's keyboard+mouse look */
static unsigned s_recMb, s_recMFlags;
static int s_recUse, s_recReload;   /* this poll's dedicated use/reload (D378) */

static void inputRecordReplayInit(void)
{
    if (s_rrInit) return;
    s_rrInit = 1;
    const char *r = getenv("GE_INPUTRECORD");
    const char *p = getenv("GE_INPUTREPLAY");
    if (p && *p) {
        s_rep = fopen(p, "r");
        s_replayActive = s_rep != NULL;
        sysLogPrintf(LOG_NOTE, "GE_INPUTREPLAY %s: %s", p, s_rep ? "playing" : "cannot open");
    }
    if (r && *r) {
        s_rec = fopen(r, "w");
        if (s_rec) setvbuf(s_rec, NULL, _IOLBF, 0);   /* survive a crash/kill */
        sysLogPrintf(LOG_NOTE, "GE_INPUTRECORD %s: %s", r, s_rec ? "recording" : "cannot open");
    }
}

/* Read this poll's replay line (once per controller-0 poll). */
static void replayFetch(void)
{
    inputRecordReplayInit();
    if (!s_rep || s_repFetched) return;
    s_repFetched = 1;
    char line[256];   /* D1191: 15 fields */
    memset(&s_repCur, 0, sizeof s_repCur);
    int n = 0;
    if (fgets(line, sizeof line, s_rep))
        n = sscanf(line, "%x %d %d %d %d %d %d %d %lf %lf %lf %lf %x %x %lf", &s_repCur.b, &s_repCur.x, &s_repCur.y,
                   &s_repCur.pdx, &s_repCur.pdy, &s_repCur.pd, &s_repCur.use, &s_repCur.reload,
                   &s_repCur.gyaw, &s_repCur.gpitch, &s_repCur.mdx, &s_repCur.mdy,
                   &s_repCur.mb, &s_repCur.mflags, &s_repCur.lscale);
    s_repCur.hasMouse = n >= 15;   /* D1191 */
    if (n < 3) {
        sysLogPrintf(LOG_NOTE, "GE_INPUTREPLAY: end of stream");
        fclose(s_rep);
        s_rep = NULL;
        s_replayActive = 0;
        memset(&s_repCur, 0, sizeof s_repCur);
    }
}

static void inputRecordReplay(unsigned *button, int *sx, int *sy)
{
    replayFetch();
    if (s_replayActive || s_repFetched) {
        *button = s_repCur.b; *sx = s_repCur.x; *sy = s_repCur.y;
        /* D404 centred pad aim turns the camera directly, not via the
         * stick channel: re-apply the recorded deflection, same poll. */
        if (s_repCur.pd) padDirectCompute(s_repCur.pdx, s_repCur.pdy);
        /* D1048: gyro was recorded as the already-integrated degrees (no sensor needed). */
        if (s_repCur.gyaw != 0.0 || s_repCur.gpitch != 0.0)
            gyroApply(s_repCur.gyaw, s_repCur.gpitch, *sx != 0 || *sy != 0);
    }
    s_repFetched = 0;
    if (s_rec) {
        fprintf(s_rec, "%x %d %d %d %d %d %d %d %.5f %.5f %.4f %.4f %x %x %.6f\n", *button, *sx, *sy,
                s_recPadDX, s_recPadDY, s_recPadDirect, s_recUse, s_recReload,
                s_recGyro ? s_recGyYaw : 0.0, s_recGyro ? s_recGyPitch : 0.0,
                s_recMDX, s_recMDY, s_recMb, s_recMFlags, s_recLookScale);
    }
    s_recMDX = s_recMDY = 0.0;
    s_recMb = s_recMFlags = 0;
    s_recLookScale = 1.0;
    s_recPadDX = s_recPadDY = s_recPadDirect = s_recUse = s_recReload = 0;
    s_recGyro = 0;
}

static unsigned scriptApply(int slot, unsigned button)
{
    struct scriptSlot *st = &scriptSlots[slot];
    if (!scriptIsActive(slot)) {
        return button;
    }
    int ms = scriptMsMode();
    if (ms) st->frame = (long)SDL_GetTicks();
    scriptRefreshHolds(slot);   /* D207: refresh sustained holds even off the mouse path (idempotent) */
    unsigned m = 0;
    long bestStickFrame = -1;
    long pulse = ms ? INPUTSCRIPT_PULSE_MS : INPUTSCRIPT_PULSE;
    for (int i = 0; i < st->count; ++i) {
        long d = st->frame - st->entries[i].frame;
        if (d >= 0 && d < pulse) {
            m |= st->entries[i].mask;
        }
        /* sustained stick: the latest-starting entry that carried a stick token */
        if (d >= 0 && st->entries[i].hasStick && st->entries[i].frame > bestStickFrame) {
            bestStickFrame = st->entries[i].frame;
            st->curSX = st->entries[i].sx;
            st->curSY = st->entries[i].sy;
        }
    }
    if (st->hold == 1) m |= GE_CONT_R;   /* D337 RHOLD */
    if (st->hold == 2) m |= GE_CONT_L;   /* D337 LHOLD (Q / "LeanLeft") */
    if (st->zhold) m |= GE_CONT_G;       /* D207 ZHOLD (fire) */
    m |= st->chold;                      /* abpad C-button holds */
    if (!ms) st->frame++;
    return m;
}

static void inputRebuildBinds(void);   /* D214; defined below with keyDown() */
static void inputMigrateBinds(void);   /* D380; after configLoad */
static void inputBindingProbe(void);   /* D383/D384; opt-in, restores ini state */

static int bindsVersion = 0; /* D380/D386: versioned migration of effective ini binds */
static int crouchMode = 1;   /* 0 = hold, 1 = toggle (latched crouch input); D556: toggle by default (existing ini values kept) */

static void padMapSelfTest(void);
int inputInit(void)
{
    if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER)) {
        if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
            sysLogPrintf(LOG_WARNING, "input: SDL_INIT_GAMECONTROLLER failed: %s",
                         SDL_GetError());
        }
    }

    /* D401: make BT PS4/PS5 pads report haptics (PD input.c:696-697). Must
     * be set before the pads below are opened. */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1");
    /* abpad live A/B: GE_PAD_BACKGROUND=1 keeps pad input flowing while the
     * window is unfocused, so one real pad can drive the port and 1964 at once.
     * Off by default (SDL ignores pads in unfocused windows). */
    if (getenv("GE_PAD_BACKGROUND") && getenv("GE_PAD_BACKGROUND")[0] == '1')
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");

    for (int i = 0; i < MAX_PADS; ++i) {
        pads[i] = NULL;
        padInst[i] = -1;
    }
    inputOpenPads();

    inputMigrateBinds();  /* D380: materialise effective GEPD defaults once */
    inputRebuildBinds();   /* D214: parse [Bind] now that configLoad() has run */

    /* Wave A: one-time per-stick deadzone migration. Old inis carry a single
     * Input.PadDeadzone; if the player has not set the new per-stick keys, seed
     * both from it (the C-init sentinel PAD_DZ_UNSET means "not in the ini").
     * Runs before any configSave, so the saved L/R values are always valid. */
    if (padDeadzoneL == PAD_DZ_UNSET) padDeadzoneL = padDeadzone;
    if (padDeadzoneR == PAD_DZ_UNSET) padDeadzoneR = padDeadzone;
    /* D546: one-time move of the untouched old deadzone default (7000 = 23 %)
     * to the standardized 25 % (7500); a value the player set is kept. */
    if (inputDefaultsRev < 1) {
        if (padDeadzone  == 7000) padDeadzone  = STICK_DEADZONE;
        if (padDeadzoneL == 7000) padDeadzoneL = STICK_DEADZONE;
        if (padDeadzoneR == 7000) padDeadzoneR = STICK_DEADZONE;
        inputDefaultsRev = 1;
    }
    if (getenv("GE_BINDPROBE")) inputBindingProbe();

    sysLogPrintf(LOG_INFO, "input: PC bindings, crouch mode %s",
                 crouchMode ? "toggle" : "hold");

    /* Relative mouse mode for mouse-look. Click-to-lock: we start released
     * and wait for a click in the window (video.c -> inputNotifyClick). */
    mouseGrabbed = 0;
    if (mouseEnabled) {
        if (mouseRawInput) {
            /* Feed the raw device delta straight through: no OS pointer
             * acceleration, no warp-based emulation. Must be set before
             * relative mode is enabled. */
            SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "0");
            SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_MODE_WARP, "0");
            sysLogPrintf(LOG_INFO, "input: raw mouse input (no OS pointer accel)");
        }
        mouseRequestRelative(mouseGrabbed);
    }

    applyCursorVisibility();   /* hide the OS cursor if we start focused */
    inputApplyMouseRequests(); /* inputInit runs on the host thread */

    if (GE_ENVFLAG("GE_PADMAPTEST")) padMapSelfTest();   /* D469 */

    sysLogPrintf(LOG_INFO, "input: ready (mask=0x%x, %d controller(s), aimSpeed=%d)",
                 connectedMask, numControllers, mouseAimSpeed);
    return connectedMask;
}

void inputDestroy(void)
{
    for (int i = 0; i < MAX_PADS; ++i) {
        if (pads[i]) {
            SDL_GameControllerClose(pads[i]);
            pads[i] = NULL;
        }
        padInst[i] = -1;
        padRumbleOn[i] = 0;   /* D401: closed */
    }
    if (SDL_WasInit(SDL_INIT_GAMECONTROLLER)) {
        SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
    }
}

/* Poll once per controller-read: refresh SDL device state and integrate the
 * mouse-aim delta into the accumulator. */
/* D450: controller hot-plug. SDL_CONTROLLERDEVICEADDED / REMOVED land on
 * whichever of the two event pumps dequeues them first: video.c's host loop
 * or fast3d's gfx_sdl_handle_events (render thread, every frame), and the
 * latter used to drop them, so a replugged pad was never reopened. Both pumps
 * now only post a request; the rescan runs here, at the top of inputUpdate(),
 * on the thread that is about to read pads[], so a pad is never closed under
 * a reader. */
static SDL_atomic_t s_rescanReq;

void inputRequestRescan(void)
{
    SDL_AtomicSet(&s_rescanReq, 1);
}

/* ------------------------------------------------------------------------
 * D909-2P test harness: GE_FORCE2P forces a 2-player stage load.
 *
 *   GE_FORCE2P=1        force 2 players for any stage load;
 *   GE_FORCE2P=<n>      force 2 players only for loads of stage id <n>
 *                       (33 = Dam; the -level_XX number).
 *
 * A stage load's player count is fixed when bossMainloop (src/boss.c) reads
 * get_selected_num_players() (src/game/front.c:4247), right before
 * init_player_data_ptrs_construct_viewports(). That getter honours
 * selected_num_players only while gamemode == GAMEMODE_MULTI, and a bare
 * -level_XX boot sets gamemode = GAMEMODE_SOLO in the one-shot pre-loop
 * setup (set_solo_and_ptr_briefing, src/game/file.c:124), so at the read
 * both globals must hold (2, MULTI). Dam is 1P-only in the MP stage table
 * (front.c multi_stage_setups), so the menu cannot offer it; this harness
 * writes the two globals instead.
 *
 * The write is made from bossMainloop's one #ifdef PORT call right before
 * the read (src/boss.c), on the game thread. NOT from this file's
 * scheduler-thread per-poll path: the pre-loop solo clobber and the read sit
 * < 1 ms apart on the game thread -- inside one 16.7 ms vsync poll gap --
 * so a scheduler-side write always loses the race (verified live: the first
 * poll fired while g_StageNum was still LEVELID_TITLE and the read saw
 * SOLO). Env-gated: unset => no read, no write (inert). Same class as the
 * GE_MPVIRT mask override above and the GE_STARTMP harness (src/game/lv.c,
 * #ifdef PORT). The globals are declared locally, this file's style for
 * game state, to avoid pulling front.h/lv.h in here; gamemode is the game's
 * GAMEMODE enum (src/game/bondconstants.h:1523, GAMEMODE_MULTI == 1)
 * written as an int.
 * ------------------------------------------------------------------------ */
extern s32 g_StageNum;            /* src/boss.c:105: the stage the load loop is about to consume */
extern s32 gamemode;              /* src/game/front.c:291 (GAMEMODE) */
extern s32 selected_num_players;  /* src/game/front.c:756 */

static int s_force2pOn = -1;      /* -1 unread, 0 off, 1 on */
static int s_force2pStage = -1;   /* -1 = any stage (the plain "1" form) */
static int s_force2pLogged;

void inputForceNumPlayers(void)
{
    if (s_force2pOn < 0) {
        const char *v = getenv("GE_FORCE2P");
        s_force2pOn = (v && *v && strcmp(v, "0") != 0) ? 1 : 0;
        if (s_force2pOn)
            s_force2pStage = (strcmp(v, "1") == 0) ? -1 : (int)strtol(v, NULL, 10);
    }
    if (!s_force2pOn)
        return;
    if (s_force2pStage >= 0 && g_StageNum != s_force2pStage)
        return;
    if (selected_num_players == 2 && gamemode == 1 /* GAMEMODE_MULTI */)
        return;
    selected_num_players = 2;
    gamemode = 1;
    if (!s_force2pLogged) {
        s_force2pLogged = 1;
        sysLogPrintf(LOG_NOTE, "GE_FORCE2P: 2 players forced (stage %d)",
                     s_force2pStage < 0 ? (int)g_StageNum : s_force2pStage);
    }
}

void inputUpdate(void)
{
    if (SDL_AtomicSet(&s_rescanReq, 0)) inputRescanPads();   /* D450 */
    SDL_GameControllerUpdate();
    if (s_seatCompactOwed && !inputMpSplit()) {
        inputOpenPads();   /* DNEW-mp-1: match over -> compact the seats */
    }

    /* D287: skip until the host thread has actually enabled relative mode
     * (a benign racy read of a host-thread int), so the few ms between the
     * logical grab and its application do not read absolute cursor motion. */
    if (!mouseEnabled || !mouseGrabbed || s_appRelative != 1) {
        return;
    }

    int dx = 0, dy = 0;
    SDL_GetRelativeMouseState(&dx, &dy);

    /* Raw px; per-mode sensitivity is applied in inputComputePad(). Accumulate
     * in case inputUpdate() is polled more than once between pad reads. */
    mouseDX += dx;
    mouseDY += dy;
}

/* D643 Input.N64StickFeel=1 (Original): the stick as a bare N64 pot. Linear
 * 32767 -> STICK_MAX (80, the N64 range), a small centre deadzone and nothing
 * else (no deadzone rescale, look sensitivity or smoothing). The ~7.6% centre
 * (2500/32767) is an assumption of typical N64 stick dead-centre jitter --
 * confirm against 1964 / the N64 manual. */
#define N64_STICK_DZ 2500
static int scaleAxis(int v, int dz);
static int scaleAxisN64(int v)
{
    if (v > -N64_STICK_DZ && v < N64_STICK_DZ) return 0;
    int out = (int)((long)v * STICK_MAX / 32767);
    if (out >  STICK_MAX) out =  STICK_MAX;
    if (out < -STICK_MAX) out = -STICK_MAX;
    return out;
}
/* Modern/legacy deadzone scaling, or the accurate N64 response in Original. */
static int padStickAxis(int v, int dz)
{
    return (controlScheme && n64StickFeel) ? scaleAxisN64(v) : scaleAxis(v, dz);
}

static int scaleAxis(int v, int dz)
{
    if (dz < 0) dz = 0;
    if (dz > 30000) dz = 30000;
    if (v > -dz && v < dz) {
        return 0;
    }
    if (v < 0) v += dz; else v -= dz;
    int out = (int)((long)v * STICK_MAX / (32767 - dz));
    if (out >  STICK_MAX) out =  STICK_MAX;
    if (out < -STICK_MAX) out = -STICK_MAX;
    return out;
}

static int keyDown(const Uint8 *ks, SDL_Scancode sc)
{
    return ks && sc != SDL_SCANCODE_UNKNOWN && ks[sc];
}

/* ------------------------------------------------------------------------
 * D214 — keyboard rebinding (PD parity: config-string driven, no UI).
 *
 * Each gameplay action maps to a comma-separated list of SDL scancode names
 * (as printed by SDL_GetScancodeName: "W", "Up", "Left Ctrl", "Space", ...).
 * The defaults reproduce the previously-hardcoded FPS layout exactly, so a
 * fresh or [Bind]-less ini changes nothing. Parsed once in inputInit(), after
 * configLoad(). D385: buttons 1..5 share these slots with keyboard keys.
 * ---------------------------------------------------------------------- */
enum {
    IA_FORWARD, IA_BACK, IA_STRAFE_L, IA_STRAFE_R, IA_TURN_L, IA_TURN_R,
    IA_FIRE, IA_AIM, IA_ACTION, IA_CANCEL, IA_LEAN_L, IA_START,
    /* Reload and crouch use the port's dedicated action/stance paths in
     * playable stages; the native B/C-down buttons have other meanings. */
    IA_RELOAD, IA_CROUCH, IA_COUNT
};

static const struct { const char *key; const char *def; } kBindDefs[IA_COUNT] = {
    [IA_FORWARD]  = { "Input.Bind.Forward",     "W,Up"          },
    [IA_BACK]     = { "Input.Bind.Back",        "S,Down"        },
    [IA_STRAFE_L] = { "Input.Bind.StrafeLeft",  "A"             },
    [IA_STRAFE_R] = { "Input.Bind.StrafeRight", "D"             },
    [IA_TURN_L]   = { "Input.Bind.TurnLeft",    "Left"          },
    [IA_TURN_R]   = { "Input.Bind.TurnRight",   "Right"         },
    [IA_FIRE]     = { "Input.Bind.Fire",        "Left Ctrl"     },
    [IA_AIM]      = { "Input.Bind.Aim",         "Left Shift"    },
    [IA_ACTION]   = { "Input.Bind.Action",      "Space,Z,E"     },
    [IA_CANCEL]   = { "Input.Bind.Cancel",      "X,R,F,Escape"  },
    [IA_LEAN_L]   = { "Input.Bind.LeanLeft",    "Q"             },
    [IA_START]    = { "Input.Bind.Start",       "Return,Tab"    },
    [IA_RELOAD]   = { "Input.Bind.Reload",      ""              },
    [IA_CROUCH]   = { "Input.Bind.Crouch",      ""              },
};

/* Legacy pre-D380 N64 defaults (kBindDefs above) are only a migration
 * signature. The single PC layout is the GEPD/mouse default: Q = A
 * button (accept/next weapon), E = B button (use/cancel/reload),
 * R = dedicated reload, Ctrl = crouch). The preset is the effective default
 * for a one-time ini conversion only. On disk, every Bind key now stores
 * its actual effective value; `NONE` explicitly unbinds even a preset key.
 * Fire loses its Left Ctrl key (Mouse 1 fires; Ctrl crouches), LeanLeft unbound.
 * NULL entries retain their old defaults (movement etc.). */
static const char *const kGepdPreset[IA_COUNT] = {
    [IA_FIRE]   = "Mouse 1",
    [IA_AIM]    = "Mouse 3,Left Shift",
    [IA_ACTION] = "Q",
    [IA_CANCEL] = "E",
    [IA_LEAN_L] = "",
    [IA_RELOAD] = "R",
    [IA_CROUCH] = "Left Ctrl",
};
/* D416: crouch state is per controller slot (slot 0 only in solo). */
static int s_crouchLatchA[4], s_crouchHeldPrevA[4], s_crouchAppliedA[4];
static struct player *s_crouchPlayerA[4];
#define CSLOT() (s_slot > 0 && s_slot < 4 ? s_slot : 0)
#define s_crouchLatch    (s_crouchLatchA[CSLOT()])
#define s_crouchHeldPrev (s_crouchHeldPrevA[CSLOT()])
#define s_crouchApplied  (s_crouchAppliedA[CSLOT()])   /* port-owned stance; not the native C-down crouch */
#define s_crouchPlayer   (s_crouchPlayerA[CSLOT()])
static int s_useHeldPrev = 0, s_reloadHeldPrev = 0;

/* GEPD-style crouch operates on the game's existing stance field, without
 * holding the aim button. The game interpolates ducking_height_offset from
 * crouchpos (bondview2.c:7038-7074). Only undo a stance we applied; preserve
 * auto-crouch in tight spaces (autocrouchpos is a separate minimum). */
static void inputDropCrouch(void)
{
    /* The engine can take over the stance (tank, respawn, etc.) between
     * polls; do not undo its new value or write into a different player. */
    if (s_crouchApplied && slotPlayer() == s_crouchPlayer &&
        slotPlayer()->crouchpos == CROUCH_SQUAT)
        slotPlayer()->crouchpos = CROUCH_STAND;
    s_crouchApplied = 0;
    s_crouchPlayer = NULL;
}

#define BIND_MAX_KEYS INPUT_BIND_SLOTS
static char         g_bindStr[IA_COUNT][64];
static int          s_legacyBindWarned[IA_COUNT];
static int g_bind[IA_COUNT][BIND_MAX_KEYS];

/* Formerly LMB/RMB were unconditional, even for a NONE keyboard bind. Move
 * that effective behaviour into the two visible slots on first v2 load.
 * If both slots are already occupied, preserve both user keys and log the
 * mouse default that could not fit; never keep an invisible active third. */
static void migrateMouseDefault(int a, int button)
{
    char old[sizeof(g_bindStr[0])];
    snprintf(old, sizeof(old), "%s", g_bindStr[a]);
    char name[16];
    snprintf(name, sizeof(name), "Mouse %d", button);
    if (strstr(old, name)) return;
    const char *first = old;
    const char *comma = strchr(old, ',');
    if (comma && strchr(comma + 1, ',')) {
        sysLogPrintf(LOG_WARNING, "input: %s has extra legacy keys; cannot add %s in two slots",
                     kBindDefs[a].key, name);
        return;
    }
    if (comma && strncmp(old, "NONE,", 5) != 0 &&
        SDL_strcasecmp(comma + 1, "NONE") != 0) {
        sysLogPrintf(LOG_WARNING, "input: %s already has two keys; rebind a slot to restore %s",
                     kBindDefs[a].key, name);
        return;
    }
    if (SDL_strcasecmp(first, "NONE") == 0 || !*old) first = "";
    else if (comma && strncmp(old, "NONE,", 5) == 0) first = comma + 1;
    else if (comma) {
        /* A trailing NONE slot is empty; preserve the first key. */
        char *end = strchr(old, ',');
        *end = 0;
        first = old;
    }
    if (strlen(name) + (*first ? 1 + strlen(first) : 0) >= sizeof(g_bindStr[a])) {
        sysLogPrintf(LOG_WARNING, "input: %s too long to add %s; unchanged",
                     kBindDefs[a].key, name);
        return;
    }
    strcpy(g_bindStr[a], name);
    if (*first) {
        strcat(g_bindStr[a], ",");
        strcat(g_bindStr[a], first);
    }
}

static void inputMigrateBinds(void)
{
    if (bindsVersion >= 3) return;
    if (bindsVersion == 2) {
        /* D386: D385 called SDL button 2 "right" in its default, but SDL
         * button 2 is middle; button 3 is right. Only fix the exact old
         * default, never overwrite a user's custom Aim assignment. */
        if (strcmp(g_bindStr[IA_AIM], "Mouse 2,Left Shift") == 0)
            snprintf(g_bindStr[IA_AIM], sizeof(g_bindStr[IA_AIM]),
                     "Mouse 3,Left Shift");
    }
    if (bindsVersion == 0) {
        for (int a = 0; a < IA_COUNT; a++) {
            const char *preset = kGepdPreset[a];
            if (preset && strcmp(g_bindStr[a], kBindDefs[a].def) == 0)
                snprintf(g_bindStr[a], sizeof(g_bindStr[a]), "%s", preset);
        }
    }
    if (bindsVersion < 2) {
        migrateMouseDefault(IA_FIRE, SDL_BUTTON_LEFT);
        migrateMouseDefault(IA_AIM, SDL_BUTTON_RIGHT);
    }
    bindsVersion = 3;
    configSave();
    sysLogPrintf(LOG_INFO, "input: migrated binds to visible PC keyboard/mouse slots");
}

static void inputRebuildBinds(void)
{
    for (int a = 0; a < IA_COUNT; a++) {
        for (int k = 0; k < BIND_MAX_KEYS; k++) {
            g_bind[a][k] = SDL_SCANCODE_UNKNOWN;
        }
        /* D380: ini values ARE the effective bindings, not hidden defaults.
         * NONE is an explicit unbind (PD-port convention). */
        const char *def = SDL_strcasecmp(g_bindStr[a], "NONE") == 0 ? "" : g_bindStr[a];
        /* D384: do not silently activate invisible 3rd/4th keys in the
         * two-slot UI. Preserve the old ini text until the user edits this
         * particular action, at which point only its visible pair is saved. */
        const char *second = strchr(def, ',');
        if (second && strchr(second + 1, ',') && !s_legacyBindWarned[a]) {
            s_legacyBindWarned[a] = 1;
            sysLogPrintf(LOG_WARNING, "input: %s has legacy extra keys (ignored; edit this action to remove)",
                         kBindDefs[a].key);
        }
        char buf[64];
        strncpy(buf, def, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        /* An empty bind or NONE is intentionally unbound, not a typo. */
        int hadInput = (def == g_bindStr[a] && g_bindStr[a][0] != 0);

        int n = 0, valid = 0;
        for (char *tok = strtok(buf, ","); tok && n < BIND_MAX_KEYS; tok = strtok(NULL, ",")) {
            while (*tok == ' ' || *tok == '\t') tok++;
            char *end = tok + strlen(tok);
            while (end > tok && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
            if (!*tok) continue;
            /* Explicit NONE preserves an empty slot before later keys. */
            if (SDL_strcasecmp(tok, "NONE") == 0) { n++; continue; }
            int sc;
            if (!SDL_strncasecmp(tok, "Mouse ", 6) &&
                tok[6] >= '1' && tok[6] <= '5' && tok[7] == 0) {
                sc = INPUT_BIND_MOUSE(tok[6] - '0');
            } else if (!strncmp(tok, "SC:", 3)) {
                char *endnum;
                long id = strtol(tok + 3, &endnum, 10);
                sc = *endnum == 0 && id > 0 && id < SDL_NUM_SCANCODES
                    ? (SDL_Scancode)id : SDL_SCANCODE_UNKNOWN;
            } else {
                sc = SDL_GetScancodeFromName(tok);
            }
            if (sc == SDL_SCANCODE_UNKNOWN) {
                sysLogPrintf(LOG_WARNING, "input: %s: unknown binding '%s'",
                             kBindDefs[a].key, tok);
                continue;
            }
            g_bind[a][n++] = sc;
            valid++;
        }
        /* v0.4.0 M3: an intentionally-empty string (a preset or default
         * that leaves an action unbound, e.g. GEPD Fire) is silent --
         * only a non-empty string that produced no valid keys warns. */
        if (valid == 0 && hadInput) {
            sysLogPrintf(LOG_WARNING, "input: %s has no valid keys; action unbound",
                         kBindDefs[a].key);
        }
    }
}

/* Re-derive binds after an F10 input option or future key capture
 * (optionsoverlay rowSetCommit hook, scheduler thread).
 * g_bind is read per-frame by the game thread's actHeld(): a mid-poll
 * rebuild can at worst drop or add one scancode for one frame (the
 * D214 startup-rebuild is the same thread-pairing, just at boot).
 * Also drops the crouch latch on a layout/mode change. */
void inputBindingsApply(void)
{
    s_crouchLatch = 0;
    s_crouchHeldPrev = 0;
    inputDropCrouch();
    inputRebuildBinds();
    sysLogPrintf(LOG_INFO, "input: PC bindings, crouch %s applied",
                 crouchMode ? "toggle" : "hold");
}

/* D384/D385: the UI edits two honest keyboard/mouse slots. Legacy extra ini tokens
 * remain unmodified on disk until this action is explicitly edited; they
 * cannot fire invisibly while only two slots are displayed. */
static int bindingAction(const char *key)
{
    if (!key) return -1;
    for (int a = 0; a < IA_COUNT; a++)
        if (!strcmp(kBindDefs[a].key, key)) return a;
    return -1;
}

const char *inputBindingSlot(const char *key, int slot)
{
    int a = bindingAction(key);
    if (a < 0 || slot < 0 || slot >= BIND_MAX_KEYS ||
        g_bind[a][slot] == SDL_SCANCODE_UNKNOWN) return "NONE";
    if (g_bind[a][slot] > SDL_NUM_SCANCODES &&
        g_bind[a][slot] <= INPUT_BIND_MOUSE(5)) {
        static const char *names[] = { "Mouse 1", "Mouse 2", "Mouse 3", "Mouse 4", "Mouse 5" };
        return names[g_bind[a][slot] - INPUT_BIND_MOUSE(1)];
    }
    const char *name = SDL_GetScancodeName((SDL_Scancode)g_bind[a][slot]);
    if (name && *name && !strchr(name, ',')) return name;
    /* Rare SDL names contain commas (e.g. keypad comma), which the ini
     * treats as separators. The stable numeric fallback remains bindable. */
    static _Thread_local char fallback[16];
    snprintf(fallback, sizeof(fallback), "SC:%d", (int)g_bind[a][slot]);
    return fallback;
}

int inputBindingSetSlot(const char *key, int slot, int sc)
{
    int a = bindingAction(key);
    if (a < 0 || slot < 0 || slot >= BIND_MAX_KEYS ||
        sc < SDL_SCANCODE_UNKNOWN || sc == SDL_NUM_SCANCODES ||
        sc > INPUT_BIND_MOUSE(5)) return 0;
    int slots[BIND_MAX_KEYS];
    memcpy(slots, g_bind[a], sizeof(slots));
    if (sc != SDL_SCANCODE_UNKNOWN) {
        for (int i = 0; i < BIND_MAX_KEYS; i++)
            if (i != slot && slots[i] == sc) slots[i] = SDL_SCANCODE_UNKNOWN;
    }
    slots[slot] = sc;
    char buf[sizeof(g_bindStr[0])] = {0};
    int used = 0;
    for (int i = 0; i < BIND_MAX_KEYS; i++) {
        if (slots[i] == SDL_SCANCODE_UNKNOWN) {
            /* Only serialize holes before a later bound slot. */
            int later = 0;
            for (int j = i + 1; j < BIND_MAX_KEYS; j++)
                if (slots[j] != SDL_SCANCODE_UNKNOWN) later = 1;
            if (!later) continue;
            if (used + 5 + (used != 0) >= (int)sizeof(buf)) return 0;
            if (used) buf[used++] = ',';
            memcpy(buf + used, "NONE", 4);
            used += 4;
            buf[used] = 0;
            continue;
        }
        const char *name;
        char fallback[32];
        if (slots[i] > SDL_NUM_SCANCODES) {
            snprintf(fallback, sizeof(fallback), "Mouse %d", slots[i] - SDL_NUM_SCANCODES);
            name = fallback;
        } else name = SDL_GetScancodeName((SDL_Scancode)slots[i]);
        if (!name || !*name || strchr(name, ',')) {
            snprintf(fallback, sizeof(fallback), "SC:%d", (int)slots[i]);
            name = fallback;
        }
        int len = (int)strlen(name);
        if (used + len + (used != 0) >= (int)sizeof(buf)) return 0;
        if (used) buf[used++] = ',';
        memcpy(buf + used, name, len);
        used += len;
        buf[used] = 0;
    }
    snprintf(g_bindStr[a], sizeof(g_bindStr[a]), "%s", used ? buf : "NONE");
    inputBindingsApply();
    return 1;
}

int inputBindingResetKey(const char *key)
{
    int a = bindingAction(key);
    if (a < 0) return 0;
    const char *def = kGepdPreset[a] ? kGepdPreset[a] : kBindDefs[a].def;
    snprintf(g_bindStr[a], sizeof(g_bindStr[a]), "%s", def);
    return 1;
}

/* Isolated boot probe: validate multi-slot persistence without writing ini.
 * The entire original binding is restored before gameplay begins. */
static void inputBindingProbe(void)
{
    const char *key = "Input.Bind.Crouch";
    int a = bindingAction(key), ok = a >= 0;
    char saved[sizeof(g_bindStr[0])];
    if (!ok) return;
    memcpy(saved, g_bindStr[a], sizeof(saved));
    ok &= inputBindingSetSlot(key, 1, SDL_SCANCODE_KP_COMMA);
    ok &= g_bind[a][1] == SDL_SCANCODE_KP_COMMA;
    ok &= inputBindingSetSlot(key, 0, SDL_SCANCODE_UNKNOWN);
    ok &= g_bind[a][0] == SDL_SCANCODE_UNKNOWN && g_bind[a][1] == SDL_SCANCODE_KP_COMMA;
    ok &= strstr(g_bindStr[a], "NONE,") == g_bindStr[a];
    ok &= inputBindingSetSlot(key, 1, SDL_SCANCODE_UNKNOWN);
    ok &= strcmp(g_bindStr[a], "NONE") == 0;
    memcpy(g_bindStr[a], saved, sizeof(saved));
    inputBindingsApply();
    /* Mouse buttons are real, serializable bindings; duplicate assignment
     * clears the other visible slot rather than leaving a hidden action. */
    key = "Input.Bind.Fire";
    a = bindingAction(key);
    memcpy(saved, g_bindStr[a], sizeof(saved));
    ok &= inputBindingSetSlot(key, 0, INPUT_BIND_MOUSE(5));
    ok &= strcmp(inputBindingSlot(key, 0), "Mouse 5") == 0;
    ok &= inputBindingSetSlot(key, 1, INPUT_BIND_MOUSE(5));
    ok &= g_bind[a][0] == 0 && g_bind[a][1] == INPUT_BIND_MOUSE(5);
    ok &= strcmp(g_bindStr[a], "NONE,Mouse 5") == 0;
    memcpy(g_bindStr[a], saved, sizeof(saved));
    inputBindingsApply();
    sysLogPrintf(ok ? LOG_INFO : LOG_ERROR,
                 "GE_BINDPROBE: %s (2 slots, mouse 1-5, sparse/comma, ini restored)",
                 ok ? "PASS" : "FAIL");
}

static int actHeld(const Uint8 *ks, int act)
{
    /* Front-end mouse clicks stay fixed UI controls. Click-to-lock while
     * playing cannot fire a newly rebound button until the grab succeeds.
     * D594: the in-stage test must match the file-wide `menuMode` semantics
     * (RUN_STAGE *or* INVALID). A forced-level start (-level_NN) leaves
     * current_menu at MENU_INVALID, so the old strict ==RUN_STAGE check
     * silently disabled every mouse-driven action (fire, aim) in that path --
     * the reason mouse look worked but the mouse button never did. PD has no
     * such gate; a real front-end menu is a specific MENU_ id (menuMode 1),
     * so it still stays a UI control. */
    int inStage = (current_menu == GE_MENU_RUN_STAGE ||
                   current_menu == GE_MENU_INVALID);
    Uint32 mb = mouseEnabled && mouseGrabbed && inStage &&
                !optionsOverlayIsOpen()
              ? SDL_GetMouseState(NULL, NULL) : 0;
    for (int k = 0; k < BIND_MAX_KEYS; k++) {
        int code = g_bind[act][k];
        if (code > SDL_NUM_SCANCODES && code <= INPUT_BIND_MOUSE(5)) {
            if (mb & SDL_BUTTON(code - SDL_NUM_SCANCODES)) return 1;
        } else if (code > SDL_SCANCODE_UNKNOWN && code < SDL_NUM_SCANCODES &&
                   keyDown(ks, (SDL_Scancode)code)) return 1;
    }
    return 0;
}

/* Direct use/reload and modern face buttons share the same game-state gate.
 * In watch, pause, tank, front end or scripted cameras use native menu bits. */
static int inputCanUseGameplayActions(int menuMode)
{
    return !menuMode && slotPlayer() && !slotPlayer()->bonddead &&
           slotPlayer()->outside_watch_menu && !slotPlayer()->pause_state &&
           !slotPlayer()->mpmenuon && !g_PlayerIsInTank &&
           !lvlGetControlsLockedFlag() && !gameScriptedCameraActive();
}

/* D394: the Xbox B gadget cycle has no N64 button equivalent (native A
 * deliberately skips IDs >= ITEM_BOMBCASE). Select the next owned,
 * equippable inventory gadget using the game's normal weapon-switch path;
 * never conjure a missing item or touch the N64 game logic. The first press
 * from a gun selects the lowest gadget; the next press wraps the list. */
static void inputCycleGadget(void)
{
    if (inputMpSplit()) return;   /* D419: acts on g_CurrentPlayer; solo only */
    struct player *p = slotPlayer();
    if (!p || !p->ptr_inventory_first_in_cycle) return;

    int current = get_next_weapon_in_cycle_for_hand(GUNRIGHT, 1);
    int first = -1, next = -1;
    InvItem *head = p->ptr_inventory_first_in_cycle;
    InvItem *item = head;
    do {
        if (item->type == INV_ITEM_WEAPON) {
            int id = item->type_inv_item.type_weap.weapon;
            if (id >= ITEM_BOMBCASE && id <= ITEM_WATCHMAGNETATTRACT) {
                if (first < 0 || id < first) first = id;
                if (id > current && (next < 0 || id < next)) next = id;
            }
        }
        item = item->next;
    } while (item && item != head);

    if (next < 0) next = first;
    if (next >= 0 && next != current) {
        gunRequestHandWeaponChange(GUNRIGHT, next, 1);
        gunRequestHandWeaponChange(GUNLEFT, ITEM_UNARMED, 1);
    }
}

/* Fill button mask + stick for controller idx. Returns the 16-bit mask. */
static unsigned inputComputePadSlot(int idx, signed char *stick_x, signed char *stick_y);
unsigned inputComputePad(int idx, signed char *stick_x, signed char *stick_y)
{
    unsigned r;
    if (idx > 0 && inputMpSplit() && idx >= getPlayerCount()) {   /* D416: no player owns this slot */
        if (stick_x) *stick_x = 0;
        if (stick_y) *stick_y = 0;
        return 0;
    }
    s_slot = idx;
    r = inputComputePadSlot(idx, stick_x, stick_y);
    s_slot = -1;
    return r;
}

static unsigned inputComputePadSlot(int idx, signed char *stick_x, signed char *stick_y)
{
    unsigned button = 0;
    int sx = 0, sy = 0;
    int crouchNow = 0;

    /* D194/D238: self-correcting every poll -- cheap (plain field writes,
     * see options.c cur_player_set_control_type), and re-asserts itself if
     * anything else ever calls the setter (menu, save load) in between. */
    if ((idx == 0 || inputMpSplit()) && slotPlayer() != NULL &&
        (idx == 0 || idx < getPlayerCount())) {   /* D416: each slot rewrites only its own player's style */
        int wantSolitare = stickSolitare(idx) ? CONTROLLER_CONFIG_SOLITARE_ : CONTROLLER_CONFIG_HONEY_;   /* D498, D518 */
        struct player *sp = slotPlayer();
        if (controlScheme) {
            /* D513 OG controls: the port never writes the style; the game's own
             * selection (watch / save / MP setup) stands. Log each change once. */
            static int lastStyle[4] = { -1, -1, -1, -1 };
            if (idx < 4 && sp->cur_player_control_type_0 != lastStyle[idx]) {
                lastStyle[idx] = sp->cur_player_control_type_0;
                char dual[80] = "";
                if (lastStyle[idx] >= 4)
                    snprintf(dual, sizeof(dual), "; dual-controller style: second stick read from controller %d", idx + (int)getPlayerCount());
                sysLogPrintf(LOG_INFO, "input: original control style, slot %d style %d (%s)%s", idx, lastStyle[idx],
                             styleIsSolitare(idx) ? "natural-look roles" : "1.1 roles", dual);
            }
        } else if (!inputMpSplit()) {
            if (cur_player_get_control_type() != wantSolitare)
                cur_player_set_control_type(wantSolitare);
        } else if (sp->cur_player_control_type_0 != wantSolitare) {
            /* mirror of options.c cur_player_set_control_type on the slot's own player */
            sp->cur_player_control_type_0 = wantSolitare;
            sp->cur_player_control_type_1 = wantSolitare;
            sp->cur_player_control_type_2 = (float)wantSolitare;
            sp->neg_vspacing_for_control_type_entry = -((j_text_trigger ? 14 : 10) * wantSolitare);
            sp->has_set_control_type_data = TRUE;
        }
    }

    if (idx < 0 || idx >= MAX_PADS) {
        if (stick_x) *stick_x = 0;
        if (stick_y) *stick_y = 0;
        return 0;
    }

    /* F10 options overlay: while it is open, controller 0 is fully swallowed
     * (neutral pad, no stick) and the nav keys / wheel / gamepad drive the
     * overlay instead. Mirrors the WI-1 "cursor free in a stage -> withhold
     * input" pattern. Controllers 1-3 are untouched. */
    if (idx == 0 && !optionsOverlayIsOpen()) s_ovOwner = -1;   /* D472: ownership lasts one open */

    /* D472: a non-zero owner pad is swallowed too (neutral) while the overlay
     * is open; pad 0 below still hosts the overlay tick. */
    if (idx != 0 && optionsOverlayIsOpen() && idx == inputOverlayOwnerPad()) {
        padActPrev[idx] = pads[idx] ? padActHeld(&padTabGet()->seat[padSeatForSlot(idx)], padReadRaw(pads[idx])) : 0;
        if (stick_x) *stick_x = 0;
        if (stick_y) *stick_y = 0;
        return 0;
    }

    if (idx == 0 && optionsOverlayIsOpen()) {
        const Uint8 *overlayKs = SDL_GetKeyboardState(NULL);
        /* D469: pad use/reload/edge state follows the bound actions, not fixed A/X/B/Y */
        u32 ovHeld = pads[0] ? padActHeld(&padTabGet()->seat[0], padReadRaw(pads[0])) : 0;
        s_useHeldPrev = actHeld(overlayKs, IA_CANCEL) || (ovHeld & (1u << PA_USE));
        s_reloadHeldPrev = actHeld(overlayKs, IA_RELOAD) || (ovHeld & (1u << PA_RELOAD));
        s_crouchLatch = 0;
        s_crouchHeldPrev = 0;
        inputDropCrouch();
        padActPrev[0] = ovHeld;
        /* D472: the OWNER pad's Select closes the overlay; every pad's edge is
         * tracked here and on the open path alike, so a button held across
         * the transition cannot immediately re-toggle it. */
        {
            int own = inputOverlayOwnerPad();
            int closeNow = 0;
            for (int i = 0; i < MAX_PADS; i++) {
                int selNow = pads[i] ? SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_BACK) : 0;
                if (i == own && selNow && !padSelectPrev[i]) closeNow = 1;
                padSelectPrev[i] = selNow;
            }
            if (closeNow) optionsOverlayToggle();
        }
        optionsOverlayHandleInput();
        /* D567: only while the mouse is the active input -- with a pad (Deck) the
         * untouched OS pointer sits at 0,0 and dragged the front end's own
         * crosshair to the top-left corner; it now stays where it was. */
        if (mouseEnabled && current_menu != GE_MENU_RUN_STAGE && current_menu != GE_MENU_INVALID &&
            optionsOverlayMouseActive()) {
            overlayFrontEndCrosshair();   /* D519: the game cursor tracks the mouse (D555: the overlay pointer is drawn exactly over it) */
            /* D544: the OS cursor stays visible (inputSuspendForOverlay) -- the crosshair
             * draws under the overlay box, so it alone could not point at F10 rows. */
        }
        if (stick_x) *stick_x = 0;
        if (stick_y) *stick_y = 0;
        return 0;
    }

    /* ---- keyboard + mouse: controller 0 only (not when pads own P1, D416) ---- */
    if (idx == 0 && !inputMpPadsOwnP1()) {
        const Uint8 *ks = SDL_GetKeyboardState(NULL);
        Uint32 mb = mouseEnabled ? SDL_GetMouseState(NULL, NULL) : 0;
        int menuMode = (current_menu != GE_MENU_RUN_STAGE &&
                        current_menu != GE_MENU_INVALID);

        /* D345: detect front-end screen changes (any current_menu flip,
         * including into the F10 overlay's parent state)
         * and open a short re-assert window. Runs every poll so the
         * countdown drains even when the pointer block below is skipped
         * (mouse disabled, unfocused window, legacy velocity mode). */
        if ((int)current_menu != menuPointerLastMenuId) {
            menuPointerLastMenuId = (int)current_menu;
            menuPointerTransitionFrames = 3;   /* this poll + two more */
        }
        if (menuPointerTransitionFrames > 0) menuPointerTransitionFrames--;

        /* D194: aim mode drives the view from GRABBED relative deltas (see
         * aimAbsCompute) -- the cursor stays hidden and clipped to the window
         * for the whole hold. The earlier free-cursor experiment (suspend the
         * grab, read absolute position) is reverted: the visible cursor could
         * leave the window and OS micro-jitter read as view jitter.
         * s_absAimSuspend therefore stays 0; the readers that honour it
         * (reconcileGrab/applyCursorVisibility/button mask) behave exactly as
         * pre-D194. */
        s_absAimSuspend = 0;
        reconcileGrab(menuMode);
        /* D337 harness: scripted sustained mouse replaces the real deltas and
         * behaves as a grabbed mouse (headless windows are never focused). */
        if (scriptIsActive(0)) {
            scriptRefreshHolds(0);
            if (scriptSlots[0].mouseOn) {
                mouseDX = (double)scriptSlots[0].mdx;
                mouseDY = (double)scriptSlots[0].mdy;
                {
                    /* D1188 (GE_INPUTSCRIPT_MOUSERATE=1): MDX/MDY are px per
                     * 1/60 s of real time, like a hand moving at a steady
                     * speed, not px per poll (polls are not evenly spaced). */
                    static int rate = -1;
                    static Uint64 last = 0;
                    if (rate < 0) rate = getenv("GE_INPUTSCRIPT_MOUSERATE") != NULL;
                    if (rate) {
                        const Uint64 now = SDL_GetPerformanceCounter();
                        const double dt = last ? (double)(now - last) / (double)SDL_GetPerformanceFrequency() : 1.0 / 60.0;
                        last = now;
                        mouseDX *= dt * 60.0;
                        mouseDY *= dt * 60.0;
                    }
                }
                mouseGrabbed = 1;
                /* D597: scripted sustained mouse buttons (MLB/MRB) OR into the
                 * polled mask; a headless window has no real mouse state. */
                if (scriptSlots[0].mlb) mb |= SDL_BUTTON(1);
                if (scriptSlots[0].mrb) mb |= SDL_BUTTON(2);
            }
        }
        /* D1191: a recorded keyboard+mouse look replays here, like the D337
         * script above; recording takes the same values at the same point. */
        replayFetch();
        if (s_replayActive && s_repCur.hasMouse) {
            mouseDX = s_repCur.mdx;
            mouseDY = s_repCur.mdy;
            mb = s_repCur.mb;
            mouseGrabbed = (s_repCur.mflags & 4) != 0;
        }
        s_recMDX = mouseDX; s_recMDY = mouseDY; s_recMb = mb;
        s_recMFlags = mouseGrabbed ? 4u : 0u;
        /* D196: the F10 options overlay forces the OS cursor visible via
         * inputSuspendForOverlay() but nothing re-hides it on close unless
         * reconcileGrab() happens to re-grab (only true if you had already
         * clicked-to-lock in a stage). Re-assert the correct visibility
         * every poll here -- this line is unreachable while the overlay is
         * open (early return above), so it only fires once it has closed. */
        applyCursorVisibility();

        /* Click-to-lock, in a stage, cursor free: the mouse buttons must not
         * reach the game (no phantom fire) -- the first click only re-locks
         * (handled in video.c -> inputNotifyClick). Menus keep their buttons. */
        /* ...but not while an aim hold has the cursor out for absolute aim:
         * then the buttons are intentional (RMB is the hold itself, LMB fires). */
        if (!mouseGrabbed && !menuMode && !s_absAimSuspend) {
            mb = 0;
        }

        /* GE default control (1.1): stick Y = move fwd/back, stick X = turn,
         * C-left/right = sidestep, C-up/down = look. FPS layout: W/S move,
         * A/D strafe (C-buttons), mouse X turns (stick X), mouse Y looks. */
        /* D194/D238 natural-pitch mode (GE's own 1.2/SOLITARE style) reads
         * forward/back from digital C-up/C-down instead of the analog stick
         * (bondview2.c: digitalStepForward/Back <- U/D_JPAD|U/D_CBUTTONS),
         * because the stick's Y axis is what carries continuous analog
         * pitch there instead. Strafe and turn are unchanged -- both
         * schemes read them the same way. */
        /* D345(d): natural pitch is an in-stage aim scheme -- the N64 front
         * end navigates on the analog stick only, so in menus W/S (and the
         * Up/Down arrows) must emit stick even with NaturalPitch=1, or no
         * front-end screen (file select, cheat) can be
         * driven vertically from the keyboard. Watch/pause keeps the C-button
         * mapping: it is current_menu==RUN_STAGE (menuMode 0), N64-style. */
        if (styleIsSolitare(idx) && !menuMode) {   /* D498, D513, D518 */
            if (actHeld(ks, IA_FORWARD)) button |= GE_CONT_E;   /* C-up = forward   */
            if (actHeld(ks, IA_BACK))    button |= GE_CONT_D;   /* C-down = back    */
        } else {
            if (actHeld(ks, IA_FORWARD))  sy =  STICK_MAX;
            if (actHeld(ks, IA_BACK))     sy = -STICK_MAX;
        }
        if (actHeld(ks, IA_STRAFE_L)) button |= GE_CONT_C;   /* strafe left  */
        if (actHeld(ks, IA_STRAFE_R)) button |= GE_CONT_F;   /* strafe right */
        if (actHeld(ks, IA_TURN_L))   sx = -STICK_MAX;       /* keyboard turn */
        if (actHeld(ks, IA_TURN_R))   sx =  STICK_MAX;
        if (sx) s_aimDevMouse = 0;   /* D337: keyboard stick turn is the active aim device */

        if (actHeld(ks, IA_FIRE))
            button |= GE_CONT_G;
        /* aimButton = the Aim bind (emits the game's R);
         * aimHeld = "the game is in aim mode" for routing the mouse. D337: the
         * game's aim buttons in 1.1/1.2 are L|R (bondview2.c aimButtons), so Q
         * ("LeanLeft", sends L) is a second aim button -- it used to leave the
         * mouse on the hipfire camera path, the accidental "centred aim" #104
         * found. Routing also follows the game's own insightaimmode, which
         * covers the Aim Control "Toggle" option and gamepad aim. The R emit
         * stays tied to the physical button so Toggle still sees edges. */
        int aimButton = actHeld(ks, IA_AIM);
        int leanAim = actHeld(ks, IA_LEAN_L);
        if (s_replayActive && s_repCur.hasMouse) {   /* D1191 */
            aimButton = (s_repCur.mflags & 1) != 0;
            leanAim = (s_repCur.mflags & 2) != 0;
        }
        s_recMFlags |= (aimButton ? 1u : 0u) | (leanAim ? 2u : 0u);
        int aimHeld = aimButton || leanAim ||
                      (slotPlayer() != NULL && slotPlayer()->insightaimmode);
        int aimRisingEdgeAim = aimHeld && !AIMS.aimHeldPrev;
        if (aimRisingEdgeAim && slotPlayer() && slotPlayer()->docentreupdown)
            AIMS.centreClearTicks = 2;   /* see D194 centre-spring note above */
        if (!aimHeld) {
            AIMS.centreClearTicks = 0;
            /* GEPD adopts the game's current crosshair pos every non-aim
             * frame so re-entry starts where the game left it. */
            AIMS.gepdHeldPrev = 0;
            if (slotPlayer()) {
                if (pdMouseAimEnabled()) {
                    /* D338: the accumulator is in GEPD units (±LIMIT = edge);
                     * adopt through the game's screen mapping (offset =
                     * pos*(1-damp), gunfire.c) and the aim-range scale, so aim
                     * entry starts exactly where the crosshair is drawn. */
                    double k = (1.0 - (double) slotPlayer()->guncrossdamp) / 0.99
                             * GEPD_CROSSHAIR_LIMIT / aimRangeScale();
                    AIMS.crossX = (double) slotPlayer()->crosshair_x_pos * k;
                    AIMS.crossY = (double) slotPlayer()->crosshair_y_pos * k;
                } else {
                    AIMS.crossX = (double) slotPlayer()->crosshair_x_pos / aimRangeScale();
                    AIMS.crossY = (double) slotPlayer()->crosshair_y_pos / aimRangeScale();
                }
            }
        }
        AIMS.aimHeldPrev = aimHeld;
        if (aimRisingEdgeAim && slotPlayer() && slotPlayer()->docentreupdown
            && configGetInputLog()) {
            sysLogPrintf(LOG_NOTE,
                "GE_INPUTLOG absaim centre-spring armed at aim entry; nudging to clear");
        }
        if (aimButton)
            button |= GE_CONT_R;
        if (actHeld(ks, IA_ACTION))
            button |= GE_CONT_A;
        if (wheelFwd > 0) {             /* wheel up: fresh A edge = cycle forward */
            button |= GE_CONT_A;
            wheelFwd--;
        } else if (wheelBack > 0) {     /* wheel down: A+Z together, not staggered.
             * D223 follow-up: staggering (A alone for a poll, THEN adding Z) races
             * the real game-tick rate -- if the two states land in separate ticks,
             * the "A alone" tick is itself a fresh A edge with no Z held, which
             * the game's own weaponForwardOffset formula reads as a genuine
             * cycle-FORWARD request (bondview2.c weaponForwardOffset/
             * weaponBackOffset, both control-scheme sites) *before* the
             * correcting backward tick runs -- so depending on real-time
             * poll/tick alignment (D117-class nondeterminism) a single wheel-down
             * notch could silently do a stray forward step, or forward-then-back
             * (net a skipped slot on wrap). Presenting A and Z together from the
             * very first poll means whichever single tick samples the 0->(A|Z)
             * transition sees them rising simultaneously; weaponForwardOffset
             * requires Z NOT held, so it's unambiguous -- only backward fires,
             * every time, regardless of tick timing. moveData.triggerOn (actual
             * fire) is separately gated off while A/invButtons is held, so this
             * doesn't risk an accidental shot either. */
            button |= GE_CONT_A | GE_CONT_G;
            wheelBack--;
        }
        /* D378/D393: GE's B tap calls bond_interact_object(), then reloads
         * only when no target was found (lv.c:796). E and pad A use the same
         * interaction with NO fallback; R and pad X only reload. Their
         * combined edges prevent a held input from repeatedly using a door.
         * In menus/watch/tank the pad keeps native accept/cancel buttons. */
        SDL_GameController *slot0Pad = slotPad(0);
        u32 slot0Held = (slot0Pad && !controlScheme) ? padActHeld(&padTabGet()->seat[padSeatForSlot(0)], padReadRaw(slot0Pad)) : 0;
        int padUse = (slot0Held & (1u << PA_USE)) != 0;       /* D469: bound actions (Jinx 1.1: A / X) */
        int padReload = (slot0Held & (1u << PA_RELOAD)) != 0;
        int useNow = scriptIsActive(0) ? scriptSlots[0].use : (actHeld(ks, IA_CANCEL) || padUse);
        int reloadNow = scriptIsActive(0) ? scriptSlots[0].reload : (actHeld(ks, IA_RELOAD) || padReload);
        replayFetch();
        if (s_replayActive) { useNow = s_repCur.use; reloadNow = s_repCur.reload; }
        s_recUse = useNow; s_recReload = reloadNow;
        int playable = inputCanUseGameplayActions(menuMode);
        /* D407: on the N64 the B bit also drives bondview2.c's tank
         * handlers (board when g_BondCanEnterTank, exit while
         * g_PlayerIsInTank). The D378/D393 split above routes E/pad A to a
         * dedicated interact call without presenting B, which left tank
         * board/exit dead on PC (the tank blocks movement but can never be
         * entered -- Runway, Streets). Present B only in the tank states so
         * E keeps its no-reload-fallback semantics everywhere else.
         * In the tank states the dedicated interact call is ALSO skipped:
         * on the N64 the use/reload fallback (lv.c:796) runs on the B bit
         * AFTER the board handler in the same tick, so pre-activating the
         * tank prop on the input side (propobjInteract ->
         * RUNTIMEBITFLAG_ACTIVATED, propobj.c) reorders the N64 sequence
         * and flaps g_BondCanEnterTank between input sampling and the
         * board check (user: still can't board, 2026-09-28). */
        int tankState = (g_PlayerIsInTank == 1 || g_BondCanEnterTank != 0);
        /* D407 (cont.): board-animation lockout. The game's B-tap handler
         * (bondview2.c) is a toggle: while g_PlayerIsInTank is set, a B tap
         * is the EXIT path. Boarding commits a ~45-frame (0.75 s) sit blend
         * during which g_EnterTankAudioState stays TANK_RUN_STATE_NOT_RUNNING;
         * only once it finishes does the engine SFX start. A key bounce or a
         * player re-pressing E in that silent window ("nothing is happening")
         * hits the exit a few frames later and silently cancels the whole
         * animation -- 2026-09-28 playtest: every attempt was a
         * board->exit microcycle, so no seat, no engine, and the tank camera
         * transition reverted ("tries to do something, cancels out"). An N64
         * player simply presses once and waits; give the keyboard the same
         * guarantee in the port layer: suppress B from E while the entry
         * animation is running. Once seated, E = exit again. */
        static int s_tankBoardLock = 0;
        s_tankBoardLock = (g_PlayerIsInTank == 1 &&
                           g_EnterTankAudioState == TANK_RUN_STATE_NOT_RUNNING);
        if (playable) {
            if (useNow && !s_useHeldPrev && !tankState && inputMpSplit()) {
                button |= GE_CONT_B;   /* D419: native use (+ reload fallback); no cross-thread game call in a match */
            } else if (useNow && !s_useHeldPrev && !tankState) {
                bool empty = bond_interact_object();
                if (configGetInputLog()) sysLogPrintf(LOG_NOTE, "GE_INPUTLOG dedicated use (no target=%d)", empty);
            }
        } else if ((scriptIsActive(0) ? scriptSlots[0].use : actHeld(ks, IA_CANCEL)) && !tankState) {
            /* A on the pad is still native accept outside playable stages.
             * D407: NOT in tank states -- there B must come only from the
             * locked edge path below. This mapping is level-triggered on E;
             * in-tank (playable=false) it would re-present B on any E press,
             * bypassing the board-animation lockout and re-edging the game's
             * own exit toggle (2026-09-28: unprobed board->exit microcycles). */
            button |= GE_CONT_B;
        }
        if (useNow && !s_useHeldPrev && tankState && !s_tankBoardLock)
            button |= GE_CONT_B;
        if (reloadNow && !s_reloadHeldPrev && playable && inputMpSplit()) {
            button |= GE_CONT_B;
        } else if (reloadNow && !s_reloadHeldPrev && playable) {
            attempt_reload_item_in_hand(GUNRIGHT);
            attempt_reload_item_in_hand(GUNLEFT);
            if (configGetInputLog()) sysLogPrintf(LOG_NOTE, "GE_INPUTLOG dedicated reload (no use)");
        }
        s_useHeldPrev = useNow;
        s_reloadHeldPrev = reloadNow;
        crouchNow = actHeld(ks, IA_CROUCH);
        if (actHeld(ks, IA_LEAN_L))
            button |= GE_CONT_L;
        if (actHeld(ks, IA_START))
            button |= GE_CONT_START;

        /* Mouse-look. Mode-dependent (see the tuning-constants comment):
         *   aim mode  -> push the analog stick past +/-60 for proportional
         *                yaw + pitch; emit NO C-buttons (they mean crouch here).
         *   hipfire   -> yaw on analog stick-X; pitch on digital C-up/C-down.
         * "look down" convention: mouse-down looks down by default; GE's
         * native pitch is inverted so hipfire down = C-up (GE_CONT_E) and
         * aim-mode down = +stick_y. MouseInvertY flips both. */
        if (mouseEnabled) {
            double invert = mouseInvertY ? -1.0 : 1.0;

            /* Optional exponential low-pass (mouseSmoothing = blend % of the
             * previous poll). Off (0) => edx/edy are the raw deltas. */
            double edx = mouseDX, edy = mouseDY;
            if (mouseSmoothing > 0) {
                double a = mouseSmoothing / 100.0;
                if (a > 0.90) a = 0.90;
                mouseSmDX = mouseSmDX * a + edx * (1.0 - a);
                mouseSmDY = mouseSmDY * a + edy * (1.0 - a);
                edx = mouseSmDX;
                edy = mouseSmDY;
            }
            edy *= mouseYScale / 100.0;

            double dyLook = edy * invert;   /* >0 => look down */
            if (!menuMode && (fabs(edx) > 0.01 || fabs(dyLook) > 0.01))
                s_aimDevMouse = 1;          /* D337: mouse is the active aim device */

            /* D194(b): gameplay-look-only dt normalization -- see the
             * MOUSE_DT_REF comment above. Computed unconditionally (so the
             * clock stays warm across mode switches) but only ever applied
             * below, inside the aimHeld/hipfire branches. */
            double lookDtScale = 1.0;
            {
                Uint64 now = SDL_GetPerformanceCounter();
                if (s_lastLookPollCounter != 0) {
                    double freq = (double)SDL_GetPerformanceFrequency();
                    double dtActual = (double)(now - s_lastLookPollCounter) / freq;
                    {
                        /* D1188: look-poll cadence in gameplay, logged every
                         * ~10 s (GE_INPUTLOG): the rescale below is only
                         * right if this is steady. */
                        static unsigned h[6], n;
                        static double sum;
                        const double ms = dtActual * 1000.0;
                        h[ms < 4 ? 0 : ms < 7 ? 1 : ms < 10 ? 2 : ms < 14 ? 3 : ms < 20 ? 4 : 5]++;
                        sum += ms;
                        if (++n >= 1200) {
                            if (configGetInputLog())
                                sysLogPrintf(LOG_NOTE, "D1188 look polls: avg %.2f ms | <4:%u 4-7:%u 7-10:%u 10-14:%u 14-20:%u >20:%u",
                                             sum / n, h[0], h[1], h[2], h[3], h[4], h[5]);
                            memset(h, 0, sizeof(h)); n = 0; sum = 0.0;
                        }
                    }
                    if (dtActual > 0.0005) {   /* ignore sub-ms jitter / double polls */
                        lookDtScale = MOUSE_DT_REF / dtActual;
                        if (lookDtScale < MOUSE_DT_SCALE_MIN) lookDtScale = MOUSE_DT_SCALE_MIN;
                        if (lookDtScale > MOUSE_DT_SCALE_MAX) lookDtScale = MOUSE_DT_SCALE_MAX;
                    }
                }
                s_lastLookPollCounter = now;
            }
            if (!mouseDtDecouple) lookDtScale = 1.0;
            if (s_replayActive && s_repCur.hasMouse) lookDtScale = s_repCur.lscale;   /* D1191 */
            s_recLookScale = lookDtScale;
            portCamTrace('P', "%.2f %.2f %.4f", edx, dyLook, lookDtScale);   /* D1216 */

            if (configGetInputLog() && !menuMode && (aimHeld || fabs(edx) > 0.01 || fabs(dyLook) > 0.01)) {
                sysLogPrintf(LOG_NOTE, "GE_INPUTLOG lookdt scale=%.3f raw=(%.2f,%.2f)",
                             lookDtScale, edx, dyLook);
            }

            if (menuMode) {
                /* Front-end menu pointer.
                 *
                 * front.c frontUpdateControlStickPosition() is the game's cursor
                 * integrator: it reads joyGetStickX/Y, applies a +/-5 deadband,
                 * clamps the stick to +/-70, then does
                 *   cursor_h_pos += (stick*0.075 +/- 0.5) * timerDelta
                 * and clamps cursor_h/v_pos into [screenleft+20 ..
                 * screenleft+screenwidth-20] x [screentop+20 ..
                 * screentop+screenheight-20]. That integrator caps the cursor at
                 * ~5.75 virtual px per poll, so feeding it a stick derived from
                 * an absolute mouse position (D165/D169 P-controller) is
                 * unavoidably laggy/floaty and desyncs from the real cursor.
                 *
                 * With click-to-lock the front end has a
                 * real free OS cursor, so we know exactly where the pointer is.
                 * Write cursor_h/v_pos DIRECTLY from the absolute mouse position
                 * whenever the mouse moved, and emit a zero stick so the game's
                 * integrator adds nothing (stick 0 -> deadband). When the mouse
                 * is idle we leave the cursor alone and let the keyboard stick
                 * (WASD/arrows, added above) drive it through the game as usual.
                 * cursor_h/v_pos are the plain front.c UI globals every menu
                 * hit-test already reads -- no logic change, just where the
                 * pointer is placed. */
                double loH = MENU_CURSOR_LO, hiH = MENU_CURSOR_HI_H;
                double loV = MENU_CURSOR_LO, hiV = MENU_CURSOR_HI_V;
                {
                    double sw = getPlayer_c_screenwidth(),  sh = getPlayer_c_screenheight();
                    double sl = getPlayer_c_screenleft(),   st = getPlayer_c_screentop();
                    if (sw > 200.0 && sw < 2000.0 && sh > 150.0 && sh < 2000.0) {
                        loH = sl + 20.0;  hiH = sl + sw - 20.0;
                        loV = st + 20.0;  hiV = st + sh - 20.0;
                    }
                }

                int haveAbs = 0;
                if (!mouseGrabbed) {
                    int mx = 0, my = 0;
                    SDL_GetMouseState(&mx, &my);
                    SDL_Window *w = SDL_GetMouseFocus();
                    int ww = 0, wh = 0;
                    if (w) SDL_GetWindowSize(w, &ww, &wh);
                    if (ww > 0 && wh > 0) {
                        haveAbs = 1;
                        if (!menuPrevActive) {
                            /* just entered a menu: adopt the current pointer as
                             * the baseline, don't yank the cursor this frame */
                            lastMenuMouseX = mx;
                            lastMenuMouseY = my;
                        }
                        /* D345: re-assert right after a screen change when the
                         * mouse was the recent navigation device (click-to-
                         * enter). A stale idle mouse (WASD/arrow navigation)
                         * keeps the cede-to-keyboard behaviour: no yank. */
                        Uint64 pcNow = SDL_GetPerformanceCounter();
                        int mouseRecent = (menuPointerLastAbsWrite != 0) &&
                            ((double)(pcNow - menuPointerLastAbsWrite) /
                             (double)SDL_GetPerformanceFrequency() * 1000.0) <
                            MENU_POINTER_REASSERT_MS;
                        if ((mx != lastMenuMouseX || my != lastMenuMouseY) ||
                            (menuPointerTransitionFrames > 0 && mouseRecent)) {
                            double fx = (double)mx / (double)ww;
                            double fy = (double)my / (double)wh;
                            /* D447: Video.AspectMode = Original draws into a
                             * letter/pillarboxed rect; map across that rect. */
                            {
                                double rx0, ry0, rx1, ry1;
                                videoGetOutputRectFrac(&rx0, &ry0, &rx1, &ry1);
                                if (rx1 > rx0 && ry1 > ry0) {
                                    fx = (fx - rx0) / (rx1 - rx0);
                                    fy = (fy - ry0) / (ry1 - ry0);
                                }
                            }
                            /* D335: under native widescreen the front end is
                             * pillarboxed to a centred 4:3 region
                             * (front.c menu_jump_constructor_handler), so map
                             * the pointer across that region, not the window. */
                            {
                                extern f32 portNativeAspect(void);
                                f32 na = portNativeAspect();
                                if (na > (4.0f / 3.0f)) {
                                    double vis = (4.0 / 3.0) / (double)na;   /* visible width fraction */
                                    fx = (fx - (1.0 - vis) * 0.5) / vis;
                                }
                            }
                            if (fx < 0.0) fx = 0.0; else if (fx > 1.0) fx = 1.0;
                            if (fy < 0.0) fy = 0.0; else if (fy > 1.0) fy = 1.0;
                            cursor_h_pos = (float)(loH + fx * (hiH - loH));
                            cursor_v_pos = (float)(loV + fy * (hiV - loV));
                            sx = 0;   /* pointer owns the cursor this poll */
                            sy = 0;
                            menuPointerLastAbsWrite = pcNow;
                        }
                        lastMenuMouseX = mx;
                        lastMenuMouseY = my;
                    }
                }

                if (configGetInputLog()) {
                    sysLogPrintf(LOG_NOTE,
                        "GE_INPUTLOG menuptr abs=%d cursor=(%.1f,%.1f) stick=(%d,%d)",
                        haveAbs, (double)cursor_h_pos, (double)cursor_v_pos, sx, sy);
                }
            } else if (slotPlayer() != NULL &&
                       (!slotPlayer()->outside_watch_menu ||
                        slotPlayer()->pause_state != 0)) {
                /* D330 (#103): in-stage watch / pause -- the mouse drives
                 * nothing. menuMode is 0 here (current_menu is still
                 * RUN_STAGE) and hipDirectCompute declines on this same gate,
                 * so the legacy stick fallbacks below used to turn mouse
                 * motion into stick deflection (and an RMB hold ran the GEPD
                 * aim writes, which GEPD itself gates on !watch): a ~15 px flick
                 * crossed the watch's +/-0x2E left/right threshold, which on
                 * a selected option means "pick OFF/ON" (options.c
                 * game_option_toggle_input) and otherwise flips watch pages,
                 * while mouse Y scrolled the rows. Auto-aim / look-ahead
                 * "wouldn't stay on". Keyboard and pad still drive the watch
                 * exactly as before. */
            } else if (aimHeld) {
                /* D194 GEPD-mirror aim: direct crosshair/camera writes, no
                 * look stick (see aimGepdCompute). Keyboard turn (sx/sy set
                 * above) still works. Otherwise fall through to the legacy
                 * velocity stick below.
                 * D407 follow-up: in-tank the game aims the turret from raw
                 * stick deflection ONLY (bondview2.c HONEY/SOLITARE branch:
                 * |stick_x|/|stick_y| > 60 -> aimTurn/speedVerta), so the
                 * direct-write models must be bypassed there and the legacy
                 * velocity stick emitted instead. */
                int tankAimStick = (g_PlayerIsInTank == 1);
                if (!tankAimStick && aimModeGet() == AIMMODE_CENTRED) {
                    /* D333: FPS-style centred aim -- the camera takes the
                     * mouse (same path as hipfire, which also declines on
                     * the watch/pause/cutscene gates) and no stick is
                     * emitted, so the crosshair settles at centre. */
                    hipDirectCompute(edx * lookDtScale, dyLook * lookDtScale);
                } else if (!tankAimStick && pdMouseAimEnabled()) {
                    /* PD model: accumulate only. The game's own integrator is
                     * driven by the port-supplied turn through the
                     * sub_GAME_7F067FBC hook (see Input.PdMouseAim above). */
                    aimGepdAccumulate(edx, dyLook);
                    /* Edge-scroll belongs to the aim position, not to the
                     * crosshair model -- without this the camera stops
                     * following the crosshair at the screen edge. */
                    aimGepdEdgeScroll();
                } else if (tankAimStick || !aimGepdCompute(edx * lookDtScale, dyLook * lookDtScale)) {
                double aimEdx = edx * lookDtScale, aimDyLook = dyLook * lookDtScale;
                double aimSens = (mouseAimSpeed / 100.0) * (mouseSensitivity / 100.0);
                if (tankAimStick) aimSens *= tankAimScale / 100.0;   /* D407 */
                double gamma = aimCurveGamma / 100.0;
                double normX = fabs(aimEdx) * aimSens / AIM_FULL_SPEED_PX;
                double normY = fabs(aimDyLook) * aimSens / AIM_FULL_SPEED_PX;
                if (normX > 1.0) normX = 1.0;
                if (normY > 1.0) normY = 1.0;
                int ceilStick = 60 + aimBand;
                if (ceilStick > AIM_STICK_GAME_MAX) ceilStick = AIM_STICK_GAME_MAX;
                if (fabs(aimEdx) >= AIM_MOVE_THRESH) {
                    int m = AIM_STICK_MIN + (int)(pow(normX, gamma) * (AIM_STICK_GAME_MAX - AIM_STICK_MIN));
                    if (m > ceilStick) m = ceilStick;
                    sx += (aimEdx > 0) ? m : -m;
                }
                if (fabs(aimDyLook) >= AIM_MOVE_THRESH) {
                    int m = AIM_STICK_MIN + (int)(pow(normY, gamma) * (AIM_STICK_GAME_MAX - AIM_STICK_MIN));
                    if (m > ceilStick) m = ceilStick;
                    sy += (aimDyLook > 0) ? m : -m;   /* +stick_y = look down */
                }
                } /* D194: end legacy velocity-aim fallback */

                /* D194 centre-spring clear: a minimal pitch stick for a couple
                 * of ticks -- enough for bondview2's manual-input rule to clear
                 * docentreupdown, small enough (~0.1-0.3 deg) not to read as a
                 * jerk. Only when we are not already pitching this poll. */
                if (AIMS.centreClearTicks > 0 && slotPlayer() &&
                    sy >= -60 && sy <= 60) {
                    sy = (slotPlayer()->speedverta >= 0.0f) ? -61 : 61;
                    AIMS.centreClearTicks--;
                }
            } else {
                double hipEdx = edx * lookDtScale, hipDyLook = dyLook * lookDtScale;
                double hipSens = (mouseTurnSpeed / 100.0) * (mouseSensitivity / 100.0);
                /* WI-1: direct camera write, same linear px->degree model as
                 * aim mode (GEPD's hipfire branch) -- bypasses the N64 stick's
                 * quadratic natural-turn curve entirely (D238/#89: that curve
                 * saturated at ~13 px/poll, making slow motion "almost
                 * unrecognised" and fast motion bang-bang). Falls through to
                 * the legacy stick path below when it declines (disabled, no
                 * player, or a safety gate is closed). */
                /* D426 (#116): in a tank the hull turns from stick X (analogTurn) and stick Y
                 * is drive, so the direct camera write is ignored/overwritten -- emit
                 * mouse X as stick turn (scaled by Input.TankAimScale) and drop Y. */
                int inTankHip = (g_PlayerIsInTank == 1);
                if (!inTankHip && mouseDirectLook && hipDirectCompute(hipEdx, hipDyLook)) {
                    swayFeedTheta(s_hipThetaDegOut);   /* D428: hipfire gun turn-lag */
                    /* Pitch handled inside hipDirectCompute too; nothing left
                     * to do for yaw/pitch this poll. Digital pitch-pulse
                     * (naturalPitchMode==0) still applies below only in the
                     * legacy path, so skip both branches here. */
                } else {
                sx += (int)(hipEdx * hipSens * MOUSE_TURN_GAIN * (inTankHip ? tankAimScale / 100.0 : 1.0));
                if (inTankHip) {
                    /* no pitch/drive from the mouse in a tank */
                } else if (styleIsSolitare(idx)) {   /* D498, D513, D518 */
                    /* D194/D238: SOLITARE gives hipfire pitch the same
                     * continuous analog stick treatment as yaw -- same
                     * formula as the sx line above, so X and Y are, by
                     * construction, symmetric. Forward/back moved to
                     * digital C-up/C-down above, freeing the stick's Y axis
                     * for this. */
                    sy += (int)(hipDyLook * hipSens * MOUSE_TURN_GAIN);
                } else {
                    /* D166 (legacy): hipfire pitch as C-button pulses whose
                     * frequency scales with mouse-Y speed -- fast mouse =
                     * solid hold, slow = sparse taps. Kept as the
                     * Input.NaturalPitch=0 escape hatch. */
                    double sp = fabs(hipDyLook);
                    if (sp >= MOUSE_PITCH_THRESH) {
                        double duty = sp * (hipfirePitchSpeed / 100.0) * (mouseSensitivity / 100.0) / HIP_PITCH_FULL;
                        if (duty > 1.0) duty = 1.0;
                        hipPitchPhase += duty;
                        if (hipPitchPhase >= 1.0) {
                            hipPitchPhase -= 1.0;
                            button |= (hipDyLook > 0) ? GE_CONT_E : GE_CONT_D; /* E=C-up=look down */
                        }
                    } else {
                        hipPitchPhase = 0.0;
                    }
                }
                } /* end mouseDirectLook fallback (WI-1) */
            }
        }

        if (menuMode && mouseEnabled) {
            /* Clicks are select / back in the front end, not fire / aim. */
            button &= ~(GE_CONT_G | GE_CONT_R);
            if (mb & SDL_BUTTON(SDL_BUTTON_LEFT))  button |= GE_CONT_A;
            if (mb & SDL_BUTTON(SDL_BUTTON_RIGHT)) button |= GE_CONT_B;
        }
        /* D384: the PC settings editor MUST NOT navigate using live game
         * binds. Otherwise capturing A/D/C instantly turns that held key
         * into C-left/right or stick input, cycling the selected bind slot
         * and chasing the menu cursor (user repro, bind log). Physical arrow
         * keys and Enter/Escape are fixed menu controls; mouse/pad still
         * work. Scripted QA input remains the sole source when active. */
        menuPrevActive = menuMode;

        mouseDX = 0.0;
        mouseDY = 0.0;
    }

    /* ---- gamepad ---- */
    SDL_GameController *pad = slotPad(idx);
    if (pad) {
        int lx = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX);
        int ly = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY);
        int rx = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTX);
        int ry = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTY);

        /* D282: front-end menus (main menu, file select, mission-select map)
         * share this same stick_x/stick_y channel with in-game look/movement.
         * naturalPitchMode (SOLITARE, default-on) routes that channel to the
         * RIGHT stick for continuous look -- fine in a level, unintuitive in
         * a menu, where the left stick is the expected primary-navigation
         * input on a modern pad/Deck (matches the F10 overlay's own
         * left-stick nav, optionsoverlay.c). Outside a running stage, always
         * source stick_x/stick_y from the left stick, regardless of
         * naturalPitchMode -- a menu-context input remap only, no game-logic
         * change and no effect on in-level control feel. */
        int padMenuMode = (current_menu != GE_MENU_RUN_STAGE &&
                           current_menu != GE_MENU_INVALID);

        /* D498: 1.3 Frost / 1.4 Elektra swap the two sticks; menus never swap. */
        if (!padMenuMode && stickSwap(idx)) { int tx = lx, ty = ly; lx = rx; ly = ry; rx = tx; ry = ty; }   /* D518 */

        if (padMenuMode) {
            int px = padStickAxis(lx, padDeadzoneL);   /* D643: accurate N64 response in Original */
            int py = -padStickAxis(ly, padDeadzoneL);    /* SDL up = negative -> N64 up = positive */
            if (px) sx = px;
            if (py) sy = py;
        } else if (!controlScheme && styleIsSolitare(idx)) {   /* D498, D513, D518; D643: Original never swaps roles (left stick = analog stick, right = C) */
            /* D194/D238: SOLITARE swaps stick roles -- left stick becomes
             * digital-step movement (same analog-for-movement tradeoff as
             * the keyboard remap above), right stick becomes continuous
             * natural look (replacing its old digital-C-button emulation),
             * matching how the mouse now drives look continuously too. */
            if (ly < -RSTICK_THRESHOLD) button |= GE_CONT_E;   /* stick up = forward */
            if (ly >  RSTICK_THRESHOLD) button |= GE_CONT_D;   /* stick down = back  */
            if (lx < -RSTICK_THRESHOLD) button |= GE_CONT_C;   /* strafe left        */
            if (lx >  RSTICK_THRESHOLD) button |= GE_CONT_F;   /* strafe right       */

            /* Wave A (v0.5.0): right-stick look -- per-stick deadzone (right),
             * per-axis sensitivity (% of native, 100 = unchanged, re-clamped to
             * STICK_MAX), and an optional low-pass. All feel-only, identity at
             * their defaults (sens 100%, smoothing off). */
            int rxs = scaleAxis(rx, padDeadzoneR);
            int rys = -scaleAxis(ry, padDeadzoneR);   /* SDL up = negative -> N64 up = positive */
            if (padLookSensX != 100 && rxs) rxs = rxs * padLookSensX / 100;
            if (padLookSensY != 100 && rys) rys = rys * padLookSensY / 100;
            if (rxs >  STICK_MAX) rxs =  STICK_MAX; else if (rxs < -STICK_MAX) rxs = -STICK_MAX;
            if (rys >  STICK_MAX) rys =  STICK_MAX; else if (rys < -STICK_MAX) rys = -STICK_MAX;
            if (idx == 0 && (rxs || rys)) s_aimDevMouse = 0;   /* D337: pad aim active */
            if (padLookSmooth > 0) {
                double a = padLookSmooth * 0.09;   /* 10 -> 0.9 (heaviest); 0 = off */
                padSmSX[idx] = padSmSX[idx] * a + (double)rxs * (1.0 - a);
                padSmSY[idx] = padSmSY[idx] * a + (double)rys * (1.0 - a);
                rxs = (int)lround(padSmSX[idx]);
                rys = (int)lround(padSmSY[idx]);
            }
            if (padLookInvertY) rys = -rys;
            if (idx == 0) { s_recPadDX = rxs; s_recPadDY = rys; s_recPadDirect = 0; }
            if (aimModeGet() == AIMMODE_CENTRED && !(idx == 0 && s_replayActive) &&
                padDirectCompute(rxs, rys)) {
                if (idx == 0) s_recPadDirect = 1;
                /* D404 (resolved by implementation, 2026-09-28): pad CENTRED
                 * aim -- the stick drives the camera directly (crosshair
                 * pinned at centre), the pad-side twin of the mouse CENTRED
                 * branch above, so the Aim-style toggle is no longer inert
                 * on a pad. No look stick is emitted this poll; when
                 * padDirectCompute declines (dead/watch/pause/cutscene) the
                 * legacy stick emission below runs, as the mouse branch
                 * falls back to its legacy path. AIMMODE_N64 keeps today's
                 * behaviour: the deflection feeds the game's crosshair
                 * integrator (travel + edge scroll + spring-back -- the
                 * original controller feel). */
            } else {
                if (rxs) sx = rxs;
                if (rys) sy = rys;
            }
        } else {
            int px = padStickAxis(lx, padDeadzoneL);   /* D643: accurate N64 response in Original */
            int py = -padStickAxis(ly, padDeadzoneL);    /* SDL up = negative -> N64 up = positive */
            /* #145: in the HONEY role the LEFT stick is the look stick (1.1/
             * 1.3 -- and, after the D498/D518 physical swap for 1.3 Frost,
             * this channel carries the physical right stick, the 1.3 look
             * stick). Inverting it, not the right stick (which is the digital
             * movement C-button source in this role), is what makes F10's
             * "Invert look" affect in-game vertical aim under the game's own
             * original styles. The SOLITARE branch above already inverts its
             * (look) right-stick channel. */
            /* D645: not in Original -- there the game's own "Look up/down"
             * (mirrored from this row by watchsettings.c) inverts natively. */
            if (padLookInvertY && !controlScheme) py = -py;
            if (px) sx = px;
            if (py) sy = py;
            if (idx == 0 && (px || py)) s_aimDevMouse = 0;   /* D337: pad aim active */

            if (rx >  RSTICK_THRESHOLD) button |= GE_CONT_F;
            if (rx < -RSTICK_THRESHOLD) button |= GE_CONT_C;
            if (ry >  RSTICK_THRESHOLD) button |= GE_CONT_D;
            if (ry < -RSTICK_THRESHOLD) button |= GE_CONT_E;
        }

        /* D469: triggers/faces/shoulders/Start/D-pad via the data-driven
         * action table (preset 0 == the pre-D469 mapping: RT fire, LT/LB aim,
         * A use, X reload, B gadget, Y next weapon, stick clicks crouch,
         * Start; menus keep native A/X accept + B/Y cancel). Xbox 1.1
         * Jinx-style; RB's remaster HD toggle is unavailable. */
        {
            PadMapCtx pc;
            PadMapOut po;
            pc.facePlayable = (idx == 0 || inputMpSplit()) && inputCanUseGameplayActions(padMenuMode);
            pc.slotNative = (idx > 0 || inputMpPadsOwnP1());
            pc.southpaw = padSouthpaw;
            pc.orig = controlScheme;   /* D643 */
            pc.tank = !pc.facePlayable && idx == 0 && !padMenuMode && g_PlayerIsInTank == 1 &&
                      slotPlayer() && slotPlayer()->outside_watch_menu && !slotPlayer()->pause_state;
            const PadBinds *pb = &padTabGet()->seat[padSeatForSlot(idx)];
            padMapPure(pb, padReadRaw(pad), padActPrev[idx], button, &pc, &po);
            button = po.button;
            if (po.crouch) crouchNow = 1;
            if (po.gadgetEdge) inputCycleGadget();
            padActPrev[idx] = po.actHeld;
        }

        /* Select (BACK) opens the F10 options overlay -- the gamepad
         * equivalent of the F10 key for controller-only machines (Steam
         * Deck). The game never reads BACK, so nothing is withheld. */
        {
            int selNow = SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_BACK);
            /* D472: only opens here (closing is the owner's, in the overlay path) */
            if (selNow && !padSelectPrev[idx] && !optionsOverlayIsOpen()) {
                s_ovOwner = idx;
                optionsOverlayToggle();
            }
            padSelectPrev[idx] = selNow;
        }
    }

    if (idx == 0 && scriptIsActive(0)) crouchNow = scriptSlots[0].crouch;

    /* The GEPD preset's crouch key is independent of aim. Do not turn it
     * into C-down: outside aim C-down moves backwards in 1.2, and inside
     * aim it also zooms on weapons that disable crouch. This is a PC input
     * adapter writing the same stance field the native game adjusts, not
     * a change to the N64 game logic. */
    if (idx == 0 || inputMpSplit()) {
        int stage = current_menu == GE_MENU_RUN_STAGE || current_menu == GE_MENU_INVALID;
        if (!stage) s_crouchLatch = 0;
        if (crouchMode == 1) {
            if (stage && crouchNow && !s_crouchHeldPrev) s_crouchLatch ^= 1;
            s_crouchHeldPrev = crouchNow;
            crouchNow = s_crouchLatch;
        }
        struct player *p = slotPlayer();
        int canCrouch = stage && p && !p->bonddead && p->outside_watch_menu &&
                        !p->pause_state && !p->mpmenuon && !g_PlayerIsInTank &&
                        !lvlGetControlsLockedFlag() &&
                        !gameScriptedCameraActive();
        /* D483/D494 (#136): a weapon with DISABLE_CROUCH (the sniper rifle)
         * makes the native code turn aim-mode C-up/C-down into zoom, so the
         * N64 pad cannot change stance with it out. GEPD's crouch key (the
         * mouse injector, the reference for this preset) writes the stance
         * directly and ignores the flag: Bond crouches and stands freely with
         * the sniper (maintainer A/B on 1964 GEPD, 2026-10-03). Do the same,
         * but never feed C-down for such a weapon (it would zoom out). */
        int weaponBlocks = 0;
        if (canCrouch && (crouchNow || s_crouchApplied))   /* weapon lookup only when it can matter */
            weaponBlocks = bondwalkItemCheckBitflags(p->hands[GUNRIGHT].weaponnum,
                                                     WEAPONSTATBITFLAG_DISABLE_CROUCH);
        if (canCrouch && crouchNow) {
            /* In aim mode the native crouchUp branch runs every tick without
             * C-down, undoing the port stance by one step. Feed the native
             * axis ONLY while aiming; hipfire still crouches by stance alone. */
            if (!weaponBlocks && (p->insightaimmode || (button & (GE_CONT_R | GE_CONT_L))))
                button |= GE_CONT_D;
            p->crouchpos = CROUCH_SQUAT;
            if (!s_crouchApplied && configGetInputLog())
                sysLogPrintf(LOG_NOTE, "GE_INPUTLOG free crouch applied (aim=%d, weapon disables crouch=%d)",
                             p->insightaimmode, weaponBlocks);
            s_crouchApplied = 1;
            s_crouchPlayer = p;
        } else if (!(canCrouch && !weaponBlocks && (button & GE_CONT_D) && p->insightaimmode)) {
            /* If native C-down is still held in aim, let the game retain its
             * own crouch on this tick rather than force a stand. */
            if (s_crouchApplied && configGetInputLog())
                sysLogPrintf(LOG_NOTE, "GE_INPUTLOG free crouch released");
            inputDropCrouch();
        } else {
            s_crouchApplied = 0;
            s_crouchPlayer = NULL;
        }
    }

    /* D541: front-end release hold-off. One physical press can reach the menu
     * through two OR'd sources a few ms apart -- on a Steam Deck in Desktop
     * Mode, Steam's desktop layout types Enter for A (Escape for B) while SDL
     * also reads the raw pad -- and a gap between them is a second edge, so
     * one A press advanced two screens. A menu button only counts as released
     * after ~70 ms up; press edges are untouched. Menus only. */
    if (idx >= 0 && idx < MAX_PADS &&
        current_menu != GE_MENU_RUN_STAGE && current_menu != GE_MENU_INVALID) {
        static Uint32 s_menuBtnDownAt[MAX_PADS][3];
        static const u16 kHoldBits[3] = { GE_CONT_A, GE_CONT_B, GE_CONT_START };
        Uint32 now = SDL_GetTicks();
        for (int k = 0; k < 3; k++) {
            if (button & kHoldBits[k]) s_menuBtnDownAt[idx][k] = now;
            else if (s_menuBtnDownAt[idx][k] && now - s_menuBtnDownAt[idx][k] < 70) button |= kHoldBits[k];
        }
    }

    if (idx == 0 && scriptIsActive(0)) {
        /* D263: apply BEFORE the stick is written out -- scripted stick
         * tokens (SUP/SDOWN/SLEFT/SRIGHT) used to be discarded. */
        button = scriptApply(0, button);
        sx = scriptSlots[0].curSX;
        sy = scriptSlots[0].curSY;
    } else if (idx > 0 && idx <= 3 && scriptIsActive(idx)) {
        /* Per-slot harness (GE_INPUTSCRIPT_P1..P3): same sole-source
         * semantics for a split-screen test seat. Virtual seats behind
         * GE_MPVIRT reach here with button/sx/sy still at their idle zeros
         * (the gamepad block above is guarded by `if (pad)`), so an
         * unscripted seat stays idle exactly as before. */
        button = scriptApply(idx, button);
        sx = scriptSlots[idx].curSX;
        sy = scriptSlots[idx].curSY;
    }

    if (sx > STICK_MAX)  sx = STICK_MAX;
    if (sx < -STICK_MAX) sx = -STICK_MAX;
    if (sy > STICK_MAX)  sy = STICK_MAX;
    if (sy < -STICK_MAX) sy = -STICK_MAX;

    /* D1048: gyro look. Off (the default) is one int compare. A replayed
     * stream carries the recorded degrees instead, applied in inputRecordReplay. */
    if (gyroMode != 0) {
        inputRecordReplayInit();
        /* D1051 review: a deflected stick takes aim back from gyro even on a
         * poll where gyro has no motion and gyroApply never runs (D337, as
         * s_aimDevMouse above). */
        if ((sx || sy) && idx >= 0 && idx < 4) s_aimDevGyro[idx] = 0;
        if (!(idx == 0 && s_replayActive)) {
            double gyaw = 0.0, gpit = 0.0;
            if (gyroSample(idx, slotPad(idx), &gyaw, &gpit) && (gyaw != 0.0 || gpit != 0.0) &&
                gyroApply(gyaw, gpit, sx != 0 || sy != 0) && idx == 0) {
                s_recGyYaw = gyaw; s_recGyPitch = gpit; s_recGyro = 1;
            }
        }
    }

    if (idx == 0) {
        inputRecordReplay(&button, &sx, &sy);
    }

    if (stick_x) *stick_x = (signed char)sx;
    if (stick_y) *stick_y = (signed char)sy;

    /* D337: GE_AIMLOG=1 -- per-poll aim-model trace (the game's own crosshair
     * state), for measuring jitter / range / edge-scroll headlessly. */
    if (idx == 0 && slotPlayer() != NULL && GE_ENVFLAG("GE_AIMLOG") &&
        (current_menu == GE_MENU_RUN_STAGE || current_menu == GE_MENU_INVALID)) {
        sysLogPrintf(LOG_NOTE, "AIMLOG f=%ld aim=%d dev=%d drawx=%.3f cx=%.5f cy=%.5f theta=%.4f verta=%.4f acc=%.4f",
                     scriptSlots[0].frame, (int)slotPlayer()->insightaimmode, s_aimDevMouse,
                     (double)slotPlayer()->crosshair_angle.f[0],
                     (double)slotPlayer()->crosshair_x_pos, (double)slotPlayer()->crosshair_y_pos,
                     (double)slotPlayer()->vv_theta, (double)slotPlayer()->vv_verta, AIMS.crossX);
    }
    if (configGetInputLog() && (button || sx || sy)) {
        sysLogPrintf(LOG_NOTE, "GE_INPUTLOG cont%d: btn=%04x stick=(%d,%d)",
                     idx, button, sx, sy);
    }
    return button;
}

/* D345(b), REMOVED by D1161: inputMenuPointerLive() was exported so that
 * frontoptions.c cursorToItem() -- the crosshair teleporter MENU_PC_OPTIONS had --
 * could skip its snap while the 1:1 menu pointer already owned cursor_h/v_pos. D519
 * deleted that screen (the F10 overlay replaced it) and with it the only caller; the
 * same mouse-recency test lives inline in the menu snap path (mouseRecent, above this
 * function's old home). Deleting an exported helper was a post-D1160 call rather than
 * a release-window one. The D345(b) design record stays in docs/dev/findings.md. */

static void applyGrab(int want)
{
    want = want && mouseEnabled;
    if (want == mouseGrabbed) {
        return;
    }
    mouseGrabbed = want;
    mouseRequestRelative(want);   /* D287: applied on the host thread */
    mouseDX = mouseDY = 0.0;
}

/* Reconcile the SDL grab state with what the current mode wants. Called once
 * per controller-0 poll (menuMode known there) and from the notify hooks. */
static void reconcileGrab(int menuMode)
{
#ifdef PLATFORM_MACOS
    /* D594: the FOCUS_GAINED-driven `windowFocused` gate is unreliable on
     * macOS (AppKit key-window; no focus events over ssh), so a click-to-lock
     * that waits on it never arms and the mouse button + look stay dead. PD
     * keeps the mouse locked by default (MLOCK_ON); match it -- drop only the
     * focus gate. Menus and aim-holds still free the cursor (menuMode /
     * s_absAimSuspend, exactly as on every other platform). */
    int want = captureArmed && !menuMode;
#else
    int want = captureArmed && windowFocused && !menuMode; /* click-to-lock */
#endif
    if (s_absAimSuspend) {
        want = 0;   /* D194: an aim hold wants the free cursor for absolute aim */
    }
    applyGrab(want);
}

/* Hide the OS cursor while the game window is focused (normal PC-game
 * behaviour): in a stage the mouse drives the look axis, and in menus GE draws
 * its own crosshair that now tracks the pointer 1:1 -- a visible OS arrow on
 * top is just clutter. Show it again when focus is lost so the desktop behaves
 * normally. Relative-mouse mode hides the cursor too, but only while grabbed;
 * this covers the free-but-focused states (menus, pre-click stage). */
static void applyCursorVisibility(void)
{
    /* D194: while an aim hold has the cursor out for absolute aim, show it --
     * the user is pointing with it and needs to see where. */
    int hide = windowFocused && mouseEnabled && !s_absAimSuspend;
    mouseRequestCursor(!hide);    /* D287: applied on the host thread */
}

/* video.c focus events. Records focus and lets reconcileGrab() decide. */
void inputSetMouseGrab(int on)
{
    windowFocused = on ? 1 : 0;
    reconcileGrab(0);   /* menuMode re-checked on the next poll anyway */
    applyCursorVisibility();
}

/* A mouse click landed in the game window (video.c): arm + grab. */
void inputNotifyClick(void)
{
    if (mouseEnabled && windowFocused) {
        captureArmed = 1;
        reconcileGrab(0);
    }
}

/* ESC pressed (video.c): release the cursor and report 1 so the caller can
 * swallow the key; reports 0 when there is nothing to release. */
int inputReleaseCapture(void)
{
    if (mouseGrabbed) {
        captureArmed = 0;
        applyGrab(0);
        return 1;
    }
    return 0;
}

/* F10 options overlay: while it owns controller 0 the inputComputePad poll
 * early-returns before reconcileGrab()/applyCursorVisibility(), so whatever
 * grab state was live when F10 was pressed (relative mode + hidden cursor in a
 * stage) would persist and the mouse UI would be unusable. Force the cursor
 * free + visible every poll; the normal reconcile resumes once the overlay
 * closes and the early-return no longer fires. */
/* D471: family of a seat's pad (GE_PADFAMILY=xbox|ps|nintendo overrides,
 * a cached dev knob for headless screenshots). */
int inputPadFamily(int seat)
{
    static int ov = -2;
    if (ov == -2) {
        const char *e = getenv("GE_PADFAMILY");
        ov = !e ? -1 : !SDL_strcasecmp(e, "ps") ? PADFAM_PS
           : !SDL_strcasecmp(e, "nintendo") ? PADFAM_NINTENDO
           : !SDL_strcasecmp(e, "xbox") ? PADFAM_XBOX : -1;
    }
    if (ov >= 0) return ov;
    return (seat >= 0 && seat < MAX_PADS && pads[seat]) ? padFamily[seat] : PADFAM_XBOX;
}

/* D471: expand {A} {B} {X} {Y} {BACK} {START} in a menu help template with
 * the names of the menu pad's family (seat 0, which drives the menus). Xbox
 * expands to exactly the old text. */
void inputPadHelpFmtFam(char *out, size_t n, const char *tmpl, int fam)
{
    static const char *const names[3][6] = {
        { "A", "B", "X", "Y", "BACK", "START" },
        { "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "SHARE", "OPTIONS" },
        { "A", "B", "X", "Y", "MINUS", "PLUS" },
    };
    static const char *const keys[6] = { "{A}", "{B}", "{X}", "{Y}", "{BACK}", "{START}" };
    if (fam < 0 || fam > 2) fam = PADFAM_XBOX;
    size_t o = 0;
    if (n == 0) return;
    while (*tmpl && o + 1 < n) {
        int hit = -1;
        if (*tmpl == '{')
            for (int k = 0; k < 6; k++)
                if (!strncmp(tmpl, keys[k], strlen(keys[k]))) { hit = k; break; }
        if (hit >= 0) {
            for (const char *p = names[fam][hit]; *p && o + 1 < n; p++) out[o++] = *p;
            tmpl += strlen(keys[hit]);
        } else {
            out[o++] = *tmpl++;
        }
    }
    out[o] = 0;
}

void inputPadHelpFmt(char *out, size_t n, const char *tmpl)
{
    inputPadHelpFmtFam(out, n, tmpl, inputPadFamily(optionsOverlayIsOpen() ? inputOverlayOwnerPad() : 0));  /* D472 */
}

/* D471: display name for a binding source token (kPadSrc names) on a seat's
 * pad family; NULL = keep the caller's existing Xbox-style text. */
const char *inputPadSourceFamilyName(int seat, const char *src)
{
    static const struct { const char *src, *ps, *nin; } t[] = {
        { "a", "Cross", NULL }, { "b", "Circle", NULL }, { "x", "Square", NULL }, { "y", "Triangle", NULL },
        { "start", "Options", "Plus" },
        { "leftshoulder", "L1", "L" }, { "rightshoulder", "R1", "R" },
        { "lefttrigger", "L2", "ZL" }, { "righttrigger", "R2", "ZR" },
        { "leftstick", "L3", NULL }, { "rightstick", "R3", NULL },
    };
    int fam = inputPadFamily(seat);
    if (fam == PADFAM_XBOX) return NULL;
    for (size_t k = 0; k < sizeof(t) / sizeof(t[0]); k++)
        if (!strcmp(src, t[k].src)) return fam == PADFAM_PS ? t[k].ps : t[k].nin;
    return NULL;
}

int inputPadButton(int idx, SDL_GameControllerButton b)
{
    if (idx < 0 || idx >= MAX_PADS || !pads[idx]) return 0;
    return SDL_GameControllerGetButton(pads[idx], b);
}

short inputPadAxis(int idx, SDL_GameControllerAxis a)
{
    if (idx < 0 || idx >= MAX_PADS || !pads[idx]) return 0;
    return SDL_GameControllerGetAxis(pads[idx], a);
}

/* D519: on the front end the game's red crosshair is the mouse pointer (D345).
 * While the overlay is open it keeps following the OS mouse so it can be
 * used over the overlay. Unlike the menu-pointer block (which insets the
 * range by 20 px like the game's own clamp) this maps window -> canvas
 * exactly, so the drawn crosshair sits where the overlay hit-tests the click
 * (optionsoverlay.c maps the same OS position). The OS cursor is hidden by the
 * caller so there is one pointer, not two. */
static void overlayFrontEndCrosshair(void)
{
    SDL_Window *w = SDL_GetMouseFocus();
    int mx = 0, my = 0, ww = 0, wh = 0;
    if (!w) return;
    SDL_GetMouseState(&mx, &my);
    SDL_GetWindowSize(w, &ww, &wh);
    if (ww <= 0 || wh <= 0) return;
    double fx = (double)mx / ww, fy = (double)my / wh;
    double rx0, ry0, rx1, ry1;
    videoGetOutputRectFrac(&rx0, &ry0, &rx1, &ry1);
    if (rx1 > rx0 && ry1 > ry0) { fx = (fx - rx0) / (rx1 - rx0); fy = (fy - ry0) / (ry1 - ry0); }
    extern f32 portNativeAspect(void);
    f32 na = portNativeAspect();
    if (na > (4.0f / 3.0f)) { double vis = (4.0 / 3.0) / (double)na; fx = (fx - (1.0 - vis) * 0.5) / vis; }
    double sw = getPlayer_c_screenwidth(), sh = getPlayer_c_screenheight();
    double sl = getPlayer_c_screenleft(),  st = getPlayer_c_screentop();
    if (!(sw > 200.0 && sw < 2000.0 && sh > 150.0 && sh < 2000.0)) return;
    double h = sl + fx * sw, v = st + fy * sh;
    double loH = sl + 20.0, hiH = sl + sw - 20.0, loV = st + 20.0, hiV = st + sh - 20.0;
    cursor_h_pos = (float)(h < loH ? loH : h > hiH ? hiH : h);
    cursor_v_pos = (float)(v < loV ? loV : v > hiV ? hiV : v);
}

/* D555 rework: INVERSE of overlayFrontEndCrosshair's mapping. Where the game's
 * front-end cursor (cursor_h_pos/cursor_v_pos, which frontDrawCursor draws at)
 * lands, as fractions of the UI screen rect (the rect the overlay's full-canvas
 * DL maps to), plus the x scale of the front-end canvas inside it (D335
 * native-widescreen pillarbox: vis, else 1). 0 = not available. */
int inputFrontEndCursorUiFrac(double *fx, double *fy, double *xscale)
{
    double sw = getPlayer_c_screenwidth(), sh = getPlayer_c_screenheight();
    double sl = getPlayer_c_screenleft(),  st = getPlayer_c_screentop();
    if (!(sw > 200.0 && sw < 2000.0 && sh > 150.0 && sh < 2000.0)) return 0;
    double x = ((double)cursor_h_pos - sl) / sw, y = ((double)cursor_v_pos - st) / sh;
    double vis = 1.0;
    extern f32 portNativeAspect(void);
    f32 na = portNativeAspect();
    if (na > (4.0f / 3.0f)) { vis = (4.0 / 3.0) / (double)na; x = x * vis + (1.0 - vis) * 0.5; }
    *fx = x; *fy = y; *xscale = vis;
    return 1;
}

void inputSuspendForOverlay(void)
{
    if (mouseGrabbed) {
        mouseGrabbed = 0;
        mouseRequestRelative(0);
        mouseDX = mouseDY = 0.0;
    }
    /* D544: the OS cursor is always shown while the overlay is open, so the
     * pointer draws OVER the menu (maintainer). The front-end path no longer
     * hides it, which also removes the show/hide race that flickered. */
    mouseRequestCursor(1);
}

void inputPostWheel(int notches)
{
    /* D223: keep the direction. v0.2.1: swapped per user request -- up now
     * cycles to the PREVIOUS weapon, down to the NEXT one (PC convention
     * "scroll down = advance list"). A burst of same-direction notches just
     * re-arms the same pulse; a direction change mid-sequence restarts it
     * (last wins). */
    if (notches > 0)      { wheelBack = 2;              wheelFwd = 0; }
    else if (notches < 0) { wheelFwd = WHEEL_FWD_POLLS; wheelBack = 0; }
}

/* D450: rescan requested by inputRequestRescan() from either SDL event pump
 * on SDL_CONTROLLERDEVICEADDED/REMOVED and performed at the top of
 * inputUpdate(), on the scheduler thread, before pads[] is read. Re-syncs
 * the pad seats (inputOpenPads); `connectedMask` bit 0 (keyboard/mouse) is
 * always kept. The game re-reads the mask through joyCheckStatus (every 120
 * polls and on any errno edge, src/joy.c), so a newly seated pad becomes its
 * own controller channel within ~2 s. */
void inputRescanPads(void)
{
    /* DNEW-mp-1: still-attached pads keep their open handle and seat;
     * inputOpenPads closes only detached ones and seats new ones. */
    for (int i = 0; i < MAX_PADS; ++i) {
        padSmSX[i] = 0.0;     /* Wave A: clear the look-smoothing EMA so a stick
        padSmSY[i] = 0.0;     * snap-back after re-plug can't lag from a stale value */
    }
    inputOpenPads();
    sysLogPrintf(LOG_NOTE, "input: rescanned pads (mask=0x%x, %d controller(s))",
                 connectedMask, numControllers);
}

/* ------------------------------------------------------------------------
 * D401: Rumble Pak -> real gamepad haptics.
 *
 * The game's Rumble-Pak state machine (src/joy.c joyRumblePakInit/Tick;
 * events from gunfire.c / bondview2.c / lv.c / sched.c) drives the
 * osMotor* shims in port/src/libultra.c, which route here. `strength`
 * is 0..1 and `time` is seconds; a 0-strength / 0-duration call stops
 * an active rumble. The global Input.RumbleScale config value (0 = fully
 * silent) scales the strength for every pad. idx is the N64 controller
 * channel 0..3 (MAXCONTROLLERS may be 6 on JPN; out-of-range is a no-op).
 * ------------------------------------------------------------------------ */
int inputRumbleSupported(int idx)
{
    if (idx < 0 || idx >= MAX_PADS) return 0;
    if (inputMpSplit() && inputMpKbmP1()) return idx >= 1 ? padRumbleOn[idx - 1] : 0;
    return padRumbleOn[idx];
}

/* D493: set once inputRumbleStopAll has run at exit, so the still-running
 * game thread cannot start a new rumble after the pads were silenced. */
static SDL_atomic_t s_rumbleStopped;

void inputRumble(int idx, f32 strength, f32 time)
{
    if (SDL_AtomicGet(&s_rumbleStopped)) return;
    if (idx < 0 || idx >= MAX_PADS) return;
    SDL_GameController *rpad = slotPad(idx);
    const int rIdx = (inputMpSplit() && inputMpKbmP1()) ? idx - 1 : idx;
    if (!rpad) return;
    if (gRumbleScale <= 0.f) return;
    if (padRumbleOn[rIdx]) {
        strength *= gRumbleScale;
        if (strength <= 0.f) {
            strength = 0.f;
            time = 0.f;
        } else {
            strength *= 65535.f;
            time *= 1000.f;
        }
        SDL_GameControllerRumble(rpad, (Uint16)strength, (Uint16)strength, (Uint32)time);
    }
}

/* D493: silence every open pad at a clean exit. SDL_GameControllerRumble
 * runs for its duration on the pad itself, so a rumble started just before
 * the window closed kept going after the process ended (seen on a DualSense
 * when quitting mid-firefight). inputDestroy never runs: the host loop exits
 * through exit(0), so this is called from main.c's atexit handler. */
void inputRumbleStopAll(void)
{
    SDL_AtomicSet(&s_rumbleStopped, 1);
    for (int i = 0; i < MAX_PADS; ++i) {
        if (pads[i] && padRumbleOn[i]) {
            SDL_GameControllerRumble(pads[i], 0, 0, 0);
        }
    }
}

f32 inputRumbleGetScale(void)
{
    return gRumbleScale;
}

void inputRumbleSetScale(f32 v)
{
    if (v < 0.f) v = 0.f;
    if (v > 1.f) v = 1.f;
    gRumbleScale = v;
}

int inputConnectedMask(void)
{
    return connectedMask;
}

int inputGetNumControllers(void)
{
    return numControllers;
}

/* D194 absolute (cursor-anchored) aim mode -- GEPD "mouse injector" style.
 *
 * Instead of synthesizing a velocity stick from this poll's mouse delta
 * (which can only ever be one of ten discrete (stick-60)/10 speeds, with a
 * hard 10%-speed floor on the smallest nonzero nudge), drive the game's own
 * aim-speed plant as a closed position loop: the cursor's screen position IS
 * the desired aim direction. On RMB press / every mouse move we record the
 * view angles that would put the point under the cursor at screen center;
 * each poll we emit a stick proportional to the remaining angular error, so
 * the crosshair slews to the cursor and HOLDS there -- stationary cursor =
 * stationary aim (even while walking), no floor jump, no release snap.
 *
 * Returns 1 if it handled this poll (callers must use outSx/outSy); 0 means
 * fall back to the legacy velocity stick (grabbed mouse, menus, gamepad,
 * degenerate geometry).
 */
/* D194 GEPD-mirror aim -- direct crosshair/camera writes.
 *
 * Mirrors MouseInjectorPlugin (games/goldeneye.c) in model:
 *   - mouse motion moves a crosshair POSITION accumulator (not the view),
 *     clamped to ±GEPD_CROSSHAIR_LIMIT (the screen edge);
 *   - the accumulator is written straight into crosshair_x/y_pos and the
 *     gun/arm pose (gun_azimuth_angle/turning) via GEPD's formulas;
 *   - the view only scrolls when the crosshair passes 72% toward the edge:
 *     cam += (ratio-0.72)*475*timestep*(fov/basefov);
 *   - no look stick is emitted while active. bondview2's damped crosshair
 *     auto-centre (caclulate_gun_crosshair_position_rotation) keeps RUNNING
 *     -- exactly like GEPD, which patches nothing there: the per-frame
 *     overwrite simply wins over the damping, and the game derives
 *     crosshair_angle (HUD crosshair + aim ray) and field_FFC (arm/gun
 *     screen offset in gunUpdateAndFire) from our written values. On aim
 *     release we stop writing and the game's damping eases everything back
 *     to centre itself.
 *
 * Sensitivity: Input.GepdSens (GEPD SENSITIVITY setting; default 20 ~= 1:1
 * window-px per crosshair-screen-px at full zoom).
 *
 * Returns 1 if it handled this poll (callers must NOT emit a look stick);
 * 0 means fall back to the legacy velocity stick.
 */
/* Accumulate this poll's mouse delta into the aim position. Shared by both
 * aim models: GEPD pushes the result into crosshair_x/y_pos itself, PD feeds
 * it to the game's integrator as the turn (see Input.PdMouseAim). Returns 0
 * if aim is not usable this poll. */
static int aimGepdAccumulate(double dxPx, double dyLook)
{
    struct player *p = slotPlayer();

    /* Needs the grabbed-cursor relative deltas (capture mode, locked in a
     * stage) and a live player. dxPx/dyLook are this poll's px. */
    if (!aimAbsolute || !mouseGrabbed || p == NULL)
        return 0;

    /* On entry adopt the game's current position (GEPD adopts every
     * non-aim frame; input.c does that in the !aimHeld branch). */
    if (!AIMS.gepdHeldPrev) {
        AIMS.crossX = (double) p->crosshair_x_pos;
        AIMS.crossY = (double) p->crosshair_y_pos;
    }
    AIMS.gepdHeldPrev = 1;

    /* Crosshair position: GEPD crosshairpos += delta/10 * (SENS/292). */
    /* D194/D238: master sensitivity scales aim mode too, so MouseSensitivity
     * moves BOTH hipfire and aim together ("in line"); GepdSens sets the
     * aim-mode offset from that shared baseline. At master=100 this is
     * exactly the M-123-calibrated feel. */
    double sens = (double) gepdSens / 2920.0 * (mouseSensitivity / 100.0);
    AIMS.crossX += dxPx * sens;
    AIMS.crossY += dyLook * sens;      /* +dyLook = look down = crosshair down */
    if (AIMS.crossX >  GEPD_CROSSHAIR_LIMIT) AIMS.crossX =  GEPD_CROSSHAIR_LIMIT;
    if (AIMS.crossX < -GEPD_CROSSHAIR_LIMIT) AIMS.crossX = -GEPD_CROSSHAIR_LIMIT;
    if (AIMS.crossY >  GEPD_CROSSHAIR_LIMIT) AIMS.crossY =  GEPD_CROSSHAIR_LIMIT;
    if (AIMS.crossY < -GEPD_CROSSHAIR_LIMIT) AIMS.crossY = -GEPD_CROSSHAIR_LIMIT;
    return 1;
}

/* Camera edge-scroll: past GEPD_EDGE_THRESHOLD (72%) of the way to the
 * crosshair limit, scroll the view proportionally to the overshoot, scaled by
 * zoom like GEPD's (fov/basefov). This belongs to the aim POSITION, not to
 * whichever model owns the crosshair, so both call it -- PD's model needs it
 * too, or dragging the crosshair to the edge no longer moves the camera. */
static void aimGepdEdgeScroll(void)
{
    struct player *p = slotPlayer();
    f32 fov = slotFovY();

    double rX = AIMS.crossX / GEPD_CROSSHAIR_LIMIT;
    double rY = AIMS.crossY / GEPD_CROSSHAIR_LIMIT;
    double aimx = 0.0, aimy = 0.0;
    const double th = aimEdgeThreshold();   /* D338 */
    if (rX >  th) aimx = (rX - th) * GEPD_SCROLL_SPEED / 60.0;
    else if (rX < -th) aimx = (rX + th) * GEPD_SCROLL_SPEED / 60.0;
    if (rY >  th) aimy = (rY - th) * GEPD_SCROLL_SPEED / 60.0;
    else if (rY < -th) aimy = (rY + th) * GEPD_SCROLL_SPEED / 60.0;

    f32 scale = (fov > 0.0f) ? fov / GEPD_BASE_FOV : 1.0f;
    if (aimx != 0.0) {
        /* GEPD does a bare `camx += ...` -- no [0,360) wrap. The game never
         * wraps vv_theta in on-foot play either (bondviewApplyVertaTheta only
         * sin/cos's it; the tank code is the sole wraper), so keep the
         * accumulator unbounded. Wrapping turned a small negative edge-scroll
         * step into a one-tick +360 spike in the raw value (D194 playtest log,
         * line 534: cam 0.5 -> 359.7). */
        p->vv_theta += (f32) aimx * scale;
    }
    if (aimy != 0.0) {
        p->vv_verta -= (f32) aimy * scale;   /* crosshair low -> look down */
        if (p->vv_verta >  90.0f) p->vv_verta =  90.0f;
        if (p->vv_verta < -90.0f) p->vv_verta = -90.0f;
    }
}

static int aimGepdCompute(double dxPx, double dyLook)
{
    struct player *p = slotPlayer();

    if (!aimGepdAccumulate(dxPx, dyLook))
        return 0;

    f32 fov = slotFovY();
    f32 fovratio = (fov > 0.0f) ? fov / GEPD_BASE_FOV : 1.0f;

    /* Pre-overwrite residue: what last tick's damped update left behind
     * (crosshair_pos = pos*damp + turn, gunfire.c caclulate_gun_crosshair_...
     * runs AFTER our write each tick). The gap between this and our write
     * below is the game-side turn term (autoaimx/y or speedtheta*0.3) --
     * logged for the D194 spazz diagnosis. */
    double resX = (double) p->crosshair_x_pos;
    double resY = (double) p->crosshair_y_pos;

    /* Crosshair + gun/arm pose (GEPD formulas, RATIOFACTOR=1 for our 4:3
     * viewport; failsafe weapon offsets 0.15/0 as in goldeneye.c). */
    p->crosshair_x_pos = (f32) (AIMS.crossX * aimRangeScale());   /* D338 */
    p->crosshair_y_pos = (f32) (AIMS.crossY * aimRangeScale());
    p->gun_azimuth_angle   = (f32) (AIMS.crossX * (1.11f + 0.15f * 1.5f) + fovratio - 1.0f);
    p->gun_azimuth_turning = (f32) (AIMS.crossY * 1.11f + fovratio - 1.0f);

    aimGepdEdgeScroll();

    if (configGetInputLog()) {
        /* ct = g_ClockTimer: game ticks batched into this poll. If the
         * displayed crosshair shrinks by damp^ct with ct varying tick to
         * tick (frame-pacing catch-up), game= will show fluctuating shrink
         * at d=(0,0) -- the multi-tick spazz hypothesis. */
        sysLogPrintf(LOG_NOTE,
            "GE_INPUTLOG gepdaim d=(%.1f,%.1f) cross=(%.2f,%.2f) game=(%.2f,%.2f) aa=(%.2f,%.2f) st=%.3f sv=%.3f ct=%d cam=(%.1f,%.1f)",
            dxPx, dyLook, AIMS.crossX, AIMS.crossY, resX, resY,
            (double)p->autoaimx, (double)p->autoaimy,
            (double)p->speedtheta, (double)p->speedverta,
            g_ClockTimer, (double)p->vv_theta, (double)p->vv_verta);
    }
    return 1;
}

/* WI-1 (GEPD-INPUT-PLAN.md #89): hipfire direct camera write.
 *
 * Mirrors GEPD's hipfire branch (games/goldeneye.c): `camx += XPOS/10 *
 * (SENS/40) * (fov/basefov)` degrees this poll -- linear in px, FOV-scaled,
 * no stick curve in between. We fold GEPD's SENS/40 into our own
 * MouseTurnSpeed*MouseSensitivity product (both already 100% at defaults,
 * same "in line" convention D238 established for aimGepdCompute's GepdSens):
 * at defaults this reduces to exactly GEPD's px/10 baseline.
 *
 * dxPx/dyLook are this poll's dt-scaled px (same convention as
 * aimGepdCompute -- callers pre-multiply by lookDtScale).
 *
 * GEPD's safety gates (`camera==4||0 && menupage==11 && !dead && !watch &&
 * !pause`) matter here in a way they didn't for aim mode: aim mode requires
 * RMB held, so it naturally can't fire during a death/cutscene/pause state a
 * player would be holding RMB through; hipfire looks are always live, so a
 * frozen or scripted-camera state (POSEND/INTRO cutscenes, death cam, pause)
 * must be checked explicitly or this would fight the game's own camera
 * control during those states. `current_menu` already gates menupage==11
 * (checked by the caller's menuMode branch, same as aim mode); the rest are
 * read here directly -- read-only, no logic change.
 *
 * Returns 1 if it handled this poll (caller must not also run the legacy
 * stick path); 0 to fall back (disabled, no player, or a safety gate is
 * closed -- e.g. mid-death or mid-cutscene, matching GEPD's !dead/!watch).
 */
/* D428 (#117): the gun's turn-lag ("sway") is driven by player->speedtheta
 * (gunSetBondWeaponSway, bondview2.c), which the game derives from STICK
 * deflection. Direct mouse look writes vv_theta instead and leaves speedtheta
 * at ~0, so the gun stayed glued to the view. Accumulate the yaw degrees the
 * direct path applied (poll thread) and hand the game thread an equivalent
 * turn speed once per tick: the exact inverse of the game's own yaw
 * integration (see portGunSwayTheta). Hipfire only; display-side. */
/* D428 follow-up (#99): one accumulator per player. Fed on the poll thread
 * for the polled slot (player N owns slot N), drained on the game thread for
 * the current player. Solo = slot/player 0 only, as before. The game-side hook
 * (bondview2.c, D428 Rule-2 block) still drains player 0 only; see findings
 * D428 "split-screen note" for the one-line widening it would need. */
static SDL_atomic_t s_swayThetaMdeg[4];

static void swayFeedTheta(double deg)
{
    SDL_AtomicAdd(&s_swayThetaMdeg[(s_slot > 0 && s_slot < 4) ? s_slot : 0],
                  (int)lround(deg * 1000.0));
}

/* D642 (#147, Rule-2 approved 2026-10-18): hipfire gun swivel from mouse yaw.
 * On the N64 a stick turn swings the hipfire crosshair into the turn
 * (bondviewProcessInput: speedtheta * 0.3 into sub_GAME_7F067F58); direct
 * mouse look leaves speedtheta ~0, so the crosshair stayed centred. Setting
 * Input.GunSwivel (default 1; the Original N64 preset forces 1). Never in
 * CENTRED (PC) aim, where the crosshair is meant to stay put. The swivel site (bondviewProcessInput)
 * and the D428 drain (MoveBond) are different functions, so the swivel computes
 * its speed fresh by PEEKING the player-0 accumulator (no consume); the D428
 * drain later takes the same degrees. PdMouseAim only changes the aiming
 * integrator (not this canSwivelGun hipfire path), so no double feed. Per-slot
 * accumulators exist, but the swivel is player 0 only (solo mouse owner). */
static int gunSwivel = 1;

float portGunSwivelTheta(float dt)
{
    extern s32 get_cur_playernum(void);
    if (!gunSwivel || aimModeGet() == AIMMODE_CENTRED || get_cur_playernum() != 0)
        return 0.0f;
    if (dt <= 0.0f)
        return 0.0f;
    int m = SDL_AtomicGet(&s_swayThetaMdeg[0]);
    f32 fov = viGetFovY();
    double lim = (fov > 0.0f) ? (double)fov / 60.0 : 1.0;
    double v = (m / 1000.0) / (3.5 * (double)dt);
    if (v >  lim) v =  lim;
    if (v < -lim) v = -lim;
    return (float)v;
}

float portGunSwayTheta(float dt)
{
    extern s32 get_cur_playernum(void);
    s32 pn = get_cur_playernum();
    int m = SDL_AtomicSet(&s_swayThetaMdeg[(pn > 0 && pn < 4) ? pn : 0], 0);
    if (dt <= 0.0f)
        return 0.0f;
    /* Exact inverse of the game's own yaw integration (bondview2.c:
     * vv_theta += speedtheta * dt * 3.5) and of its natural-turn speed, which is
     * set straight from the stick with no ramp: speedtheta = (stick/70)^2 * fov/60,
     * i.e. |speedtheta| <= fov/60 (~1.0). So a mouse turn of X degrees/tick gives
     * the same gun lag the stick turning at that speed did on the N64. (An earlier
     * version used the vertical axis' delta/(2*dt) clamped to 0.7: too weak at full
     * speed, too strong at slow speed.) */
    f32 fov = viGetFovY();
    double lim = (fov > 0.0f) ? (double)fov / 60.0 : 1.0;
    double v = (m / 1000.0) / (3.5 * (double)dt);
    if (v >  lim) v =  lim;
    if (v < -lim) v = -lim;
    if (m != 0 && configGetInputLog())
        sysLogPrintf(LOG_NOTE, "GE_INPUTLOG gunsway theta=%.1f deg speed=%.3f", m / 1000.0, v);
    return (float)v;
}

static int hipDirectCompute(double dxPx, double dyLook)
{
    struct player *p = slotPlayer();

    if (!mouseDirectLook || !mouseGrabbed || p == NULL)
        return 0;

    /* GEPD: !dead && !watch && !pause. bonddead/outside_watch_menu/
     * pause_state are the decomp-canonical equivalents (bondview.h). */
    if (p->bonddead || !p->outside_watch_menu || p->pause_state != 0)
        return 0;

    /* M-190: the "frozen or scripted-camera state (POSEND/INTRO cutscenes...)
     * must be checked explicitly" gate this function's own comment above has
     * always documented, but never actually implemented -- found live: the
     * mouse could still freely move the camera during the Dam intro flyover
     * and the abseil-jump cutscene, both CAMERAMODE_INTRO/POSEND, which are
     * supposed to be camera-locked. bondviewFrozenMoveBond (bondview2.c:7947)
     * already calls bondviewProcessInput(0,0,0,0) to correctly ignore stick
     * input during these modes, but that gate lives entirely inside the
     * stick-based dispatch (MoveBond vs bondviewFrozenMoveBond,
     * bondview2.c:8268) -- this function writes p->vv_theta/vv_verta
     * directly, bypassing that dispatch entirely. Reuses the same
     * scripted-camera test D243's clamps use (bondview2.c, gameScriptedCameraActive,
     * formerly d243mCutsceneActive -- renamed since this isn't D243-specific). */
    if (gameScriptedCameraActive())
        return 0;

    f32 fov = slotFovY();
    f32 scale = (fov > 0.0f) ? fov / GEPD_BASE_FOV : 1.0f;
    double sens = (mouseTurnSpeed / 100.0) * (mouseSensitivity / 100.0);

    /* dyLook already carries MouseInvertY + MouseYScale (applied by the
     * caller before dt-scaling, same as every other consumer of dyLook) --
     * do not re-apply either here. */
    s_hipThetaDegOut = dxPx * 0.1 * sens * scale;
    p->vv_theta += (f32) s_hipThetaDegOut;
    p->vv_verta -= (f32) (dyLook * 0.1 * sens * scale);
    if (p->vv_verta >  90.0f) p->vv_verta =  90.0f;
    if (p->vv_verta < -90.0f) p->vv_verta = -90.0f;
    portCamTrace('H', "%.3f %.3f %.3f", s_hipThetaDegOut, (double)p->vv_theta, (double)p->vv_verta);   /* D1216 */

    if (configGetInputLog()) {
        sysLogPrintf(LOG_NOTE,
            "GE_INPUTLOG hipdirect d=(%.1f,%.1f) cam=(%.1f,%.1f)",
            dxPx, dyLook, (double)p->vv_theta, (double)p->vv_verta);
    }
    return 1;
}

/* D404 (resolved by implementation, 2026-09-28): the pad-side twin of
 * hipDirectCompute's CENTRED path -- the right stick drives the camera
 * directly and the crosshair stays pinned at centre, so the Aim-style
 * toggle is no longer inert on a pad (it used to be: the pad always
 * emitted deflection into the game's N64 crosshair integrator, i.e. it
 * was *always in N64 mode*). Same safety gates as hipDirectCompute
 * (dead / watch / pause / scripted camera); the mouseDirectLook/
 * mouseGrabbed gate is dropped -- it is meaningless for a pad. Input
 * units are stick deflection (STICK_MAX = full, the same unit the N64
 * path feeds the game's integrator).
 *
 * Gain = the N64 natural-turn curve VERBATIM (bondview2.c, canNaturalTurn
 * / canNaturalPitch branches): v = clamp(deflection/70, \u00b11); v =
 * sign(v)\u00b7v\u00b2; camera += v \u00b7 (fov/60) \u00b7 3.5 deg/poll. First pass used a
 * linear 2.0 deg/poll \u00b7 (fov/GEPD_BASE_FOV) gain, which the user measured
 * as a dramatic sensitivity loss in Centred mode (linear vs quadratic
 * curve, and the 60-vs-90 FOV base compounded it to ~2.6\u00d7 slower at full
 * stick). With the verbatim curve, full-stick Centred turns at exactly
 * the N64 path's top rate -- switching modes changes the crosshair
 * behaviour, not the feel. */
static int padDirectCompute(int dx, int dy)
{
    struct player *p = slotPlayer();

    if (p == NULL)
        return 0;
    if (p->bonddead || !p->outside_watch_menu || p->pause_state != 0)
        return 0;
    if (gameScriptedCameraActive())
        return 0;

    if (dx == 0 && dy == 0)
        return 1;   /* nothing to turn; caller simply emits no stick */

    f32 fov = slotFovY();
    double k = (fov > 0.0f) ? (double)fov / 60.0 : 1.0;   /* bondview2's base */
    double v;

    v = (double)dx / 70.0;   /* analogTurn = raw stick \u00b1 5, /70 -- bondview2.c:6222 */
    if (v > 1.0) v = 1.0; else if (v < -1.0) v = -1.0;
    if (v >= 0.0) v *= v; else v = -v * v;
    p->vv_theta += (f32) (v * k * 3.5);

    v = (double)dy / 70.0;   /* analogPitch, /70 -- bondview2.c:6161 */
    if (v > 1.0) v = 1.0; else if (v < -1.0) v = -1.0;
    if (v >= 0.0) v *= v; else v = -v * v;
    p->vv_verta -= (f32) (v * k * 3.5);   /* game: speedverta = -v\u00b7(fov/60) */
    if (p->vv_verta >  90.0f) p->vv_verta =  90.0f;
    if (p->vv_verta < -90.0f) p->vv_verta = -90.0f;

    if (configGetInputLog()) {
        sysLogPrintf(LOG_NOTE,
            "GE_INPUTLOG paddirect d=(%d,%d) cam=(%.1f,%.1f)",
            dx, dy, (double)p->vv_theta, (double)p->vv_verta);
    }
    return 1;
}

/* ------------------------------------------------------------------------
 * D1048: gyro aim. A third look source beside the mouse (hipDirectCompute)
 * and the pad stick (padDirectCompute, D404). Port-side only: it adds
 * degrees to the slot player's vv_theta/vv_verta (hip, or CENTRED aim) or
 * moves that seat's crosshair integrator (N64 aim), behind the same gates
 * as the pad twin. Poll thread only, through slotPlayer(); it never
 * re-points g_CurrentPlayer (D419). Input.GyroMode 0 (default) enables no
 * sensor and touches nothing.
 *
 * Axes (SDL, right-hand rule): +X pitches the top edge up, +Y turns left
 * (counter-clockwise from above). "Yaw space" = the pad's own axes, as Ship
 * of Harkinian does: yaw = pad Y, pitch = pad X.
 * ------------------------------------------------------------------------ */
#define GYRO_RAD2DEG        57.29577951308232
#define GYRO_STILL_DPS      1.0     /* |rate - bias| under this counts as "still" (a held pad's tremor is above it) */
#define GYRO_STILL_SEC      1.0     /* still this long before the bias estimate runs (a slow aim must not be absorbed) */
#define GYRO_BIAS_TAU       2.0     /* slow average time constant, s */
#define GYRO_CALIB_SEC      2.0     /* F10 Calibrate: hold still this long */
#define GYRO_DT_MAX         0.05    /* clamp one poll's dt (a stalled poll must not jump the view) */

struct gyroSeat {
    SDL_GameController *pad;   /* pad the sensor was enabled on (hot-plug re-enables) */
    int    on;                 /* sensor enabled on 'pad' */
    Uint64 lastT;              /* perf counter of the previous sample (0 = none) */
    double bias[3];            /* rad/s */
    double stillT;             /* seconds continuously still */
    double calT;               /* >0: calibrating, seconds left */
    double calSum[3];
    int    calN;
    int    togOn;              /* mode 3: 1 = toggled on (the mode starts off) */
    int    togglePrev;
    int    evSeen;             /* this pad has delivered SDL sensor events */
};
static struct gyroSeat s_gy[4];
static int s_gyCalReq;         /* F10 Calibrate pressed: bit per slot, cleared as each slot starts */

/* Every SDL gyro report, integrated as it arrives (the main thread pumps the
 * events, video.c; the poll thread takes the sum). A pad reports at 250 Hz or
 * more, so reading only the latest rate once per poll aliases hand tremor
 * into the step: the maintainer's DualSense test saw a jittery crosshair.
 * Slots are keyed by joystick instance id (id & 7; a clash resets the slot). */
#define GYRO_EV_SLOTS 8
static SDL_SpinLock s_gyEvLock;
static struct gyroEvAcc {
    int    used;
    SDL_JoystickID id;
    unsigned long long lastUs; /* sensor timestamp of the previous report (0 = none / not supplied) */
    double ang[3];             /* rad integrated since the last take */
    double secs;               /* sensor time covered by ang */
    double sum[3];             /* rate sum, rad/s (mean for bias and stillness) */
    int    n;
} s_gyEv[GYRO_EV_SLOTS];

static struct gyroEvAcc *gyroEvSlot(SDL_JoystickID id)   /* s_gyEvLock held */
{
    struct gyroEvAcc *a = &s_gyEv[(unsigned)id & (GYRO_EV_SLOTS - 1)];
    if (!a->used || a->id != id) {
        memset(a, 0, sizeof *a);
        a->used = 1;
        a->id = id;
    }
    return a;
}

void inputGyroEvent(int instanceId, const float *rate, unsigned long long tsUs)
{
    if (gyroMode == 0) return;
    SDL_AtomicLock(&s_gyEvLock);
    struct gyroEvAcc *a = gyroEvSlot((SDL_JoystickID)instanceId);
    if (tsUs && a->lastUs && tsUs > a->lastUs) {
        double dt = (double)(tsUs - a->lastUs) * 1e-6;
        if (dt > GYRO_DT_MAX) dt = GYRO_DT_MAX;
        for (int i = 0; i < 3; i++) a->ang[i] += rate[i] * dt;
        a->secs += dt;
    }
    a->lastUs = tsUs;
    for (int i = 0; i < 3; i++) a->sum[i] += rate[i];
    a->n++;
    SDL_AtomicUnlock(&s_gyEvLock);
}

/* Take the reports since the last call: mean rate, integrated angle and the
 * sensor time it covers (0 when the backend gives no timestamps). Returns the
 * report count. */
static int gyroTakeEvents(SDL_JoystickID id, double w[3], double ang[3], double *secs)
{
    int n = 0;
    SDL_AtomicLock(&s_gyEvLock);
    struct gyroEvAcc *a = gyroEvSlot(id);
    if (a->n > 0) {
        n = a->n;
        for (int i = 0; i < 3; i++) {
            w[i] = a->sum[i] / n;
            ang[i] = a->ang[i];
            a->sum[i] = a->ang[i] = 0.0;
        }
        *secs = a->secs;
        a->secs = 0.0;
        a->n = 0;
    }
    SDL_AtomicUnlock(&s_gyEvLock);
    return n;
}

/* Settings (ini keys registered in inputRegisterConfig). */
static int gyroMode       = 0;     /* 0 Off, 1 Always, 2 While aiming, 3 Toggle */
static int gyroSens       = 100;   /* % */
static int gyroInvertY    = 0;
static int gyroDeadzone   = 2;     /* deg/s */
static int gyroToggleBtn  = 0;     /* index into kGyroToggleSrc */
static const unsigned char kGyroToggleSrc[] = { PS_DUP, PS_DDOWN, PS_DLEFT, PS_DRIGHT, PS_LS, PS_RS };

/* GE_GYROFAKE=<yaw dps>,<pitch dps>[@<from>-<to>]: synthetic rate fed into
 * slot 0 through the same path as a real sensor (yaw + = turn right, pitch +
 * = look up). The window is in controller-0 polls; no window = always. */
static int  s_gyFakeInit, s_gyFakeOn;
static double s_gyFakeYaw, s_gyFakePitch;
static long s_gyFakeFrom, s_gyFakeTo = -1, s_gyFakeN;

static void gyroFakeInit(void)
{
    if (s_gyFakeInit) return;
    s_gyFakeInit = 1;
    const char *e = getenv("GE_GYROFAKE");   /* read once (D49) */
    if (!e || !*e) return;
    long a = 0, b = -1;
    int n = sscanf(e, "%lf,%lf@%ld-%ld", &s_gyFakeYaw, &s_gyFakePitch, &a, &b);
    if (n >= 2) {
        s_gyFakeOn = 1;
        s_gyFakeFrom = (n >= 4) ? a : 0;
        s_gyFakeTo = (n >= 4) ? b : -1;
        sysLogPrintf(LOG_NOTE, "GE_GYROFAKE yaw=%.2f pitch=%.2f dps window=%ld-%ld", s_gyFakeYaw, s_gyFakePitch,
                     s_gyFakeFrom, s_gyFakeTo);
    }
}

static int gyroPadHas(SDL_GameController *pad)
{
#if SDL_VERSION_ATLEAST(2, 0, 14)
    return pad && SDL_GameControllerHasSensor(pad, SDL_SENSOR_GYRO) == SDL_TRUE;
#else
    (void)pad;
    return 0;
#endif
}

/* F10: the gyro rows show only when a seated pad reports a gyro (or the fake is set). */
int inputGyroAvailable(void)
{
    gyroFakeInit();
    if (s_gyFakeOn) return 1;
    for (int s = 0; s < MAX_PADS; s++)
        if (gyroPadHas(pads[s])) return 1;
    return 0;
}

void inputGyroCalibrate(void) { s_gyCalReq = 0xF; }
int  inputGyroCalibrating(void)
{
    for (int i = 0; i < 4; i++) if (s_gy[i].calT > 0.0) return 1;
    return s_gyCalReq != 0;
}

/* One poll's gyro look for slot idx, in degrees (yaw + = right, pitch + =
 * up), after bias, deadzone, sensitivity, invert and the mode gate. Returns
 * 1 when gyro is active this poll (the degrees may be zero), 0 when idle. */
static int gyroSample(int idx, SDL_GameController *pad, double *yawDeg, double *pitchDeg)
{
    struct gyroSeat *g;
    double w[3] = { 0.0, 0.0, 0.0 };     /* mean rate this poll, rad/s */
    double ang[3] = { 0.0, 0.0, 0.0 };   /* rotation this poll, rad */
    double secs = 0.0;                   /* sensor time ang covers (0 = derive from w and dt) */
    int src = 0;

    if (gyroMode == 0 || idx < 0 || idx > 3) return 0;
    g = &s_gy[idx];
    gyroFakeInit();

    if (idx == 0 && s_gyFakeOn) {
        long f = s_gyFakeN++;
        if (f >= s_gyFakeFrom && (s_gyFakeTo < 0 || f <= s_gyFakeTo)) {
            w[1] = -s_gyFakeYaw / GYRO_RAD2DEG;     /* pad +Y rotation = turn left */
            w[0] =  s_gyFakePitch / GYRO_RAD2DEG;
        }
        src = 1;
    }
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (!src && pad && gyroPadHas(pad)) {
        if (g->pad != pad) {
            g->on = SDL_GameControllerSetSensorEnabled(pad, SDL_SENSOR_GYRO, SDL_TRUE) == 0;
            g->pad = pad;
            g->lastT = 0;
            g->stillT = 0.0;
            g->evSeen = 0;
            sysLogPrintf(LOG_NOTE, "input: gyro %s on slot %d '%s'", g->on ? "enabled" : "FAILED to enable",
                         idx, SDL_GameControllerName(pad));
        }
        if (g->on) {
            SDL_JoystickID jid = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad));
            if (gyroTakeEvents(jid, w, ang, &secs) > 0) {
                g->evSeen = 1;
                src = 1;
            } else if (g->evSeen) {
                /* No report since the last poll: no motion, and no "still" sample for the bias. */
                g->lastT = SDL_GetPerformanceCounter();
                return 0;
            } else {
                /* No events from this backend (yet): the latest rate, as before. */
                float fw[3];
                if (SDL_GameControllerGetSensorData(pad, SDL_SENSOR_GYRO, fw, 3) == 0) {
                    w[0] = fw[0]; w[1] = fw[1]; w[2] = fw[2];
                    src = 1;
                }
            }
        }
    }
#endif
    if (!src) { g->lastT = 0; return 0; }

    /* Measured dt (D13/D329: never a nominal 60 Hz). */
    Uint64 now = SDL_GetPerformanceCounter();
    double dt = 0.0;
    if (g->lastT) dt = (double)(now - g->lastT) / (double)SDL_GetPerformanceFrequency();
    g->lastT = now;
    if (dt <= 0.0) return 0;
    if (dt > GYRO_DT_MAX) dt = GYRO_DT_MAX;
    /* Without sensor timestamps (fake, the latest-rate fallback, or a backend
     * that supplies none) the step is the mean rate over the poll. */
    if (secs <= 0.0) {
        for (int i = 0; i < 3; i++) ang[i] = w[i] * dt;
        secs = dt;
    }

    /* Bias: F10 Calibrate (hold still), else a slow average while still. */
    if (s_gyCalReq & (1 << idx)) {
        s_gyCalReq &= ~(1 << idx);
        g->calT = GYRO_CALIB_SEC;
        g->calN = 0;
        g->calSum[0] = g->calSum[1] = g->calSum[2] = 0.0;
    }
    if (g->calT > 0.0) {
        for (int i = 0; i < 3; i++) g->calSum[i] += w[i];
        g->calN++;
        g->calT -= dt;
        if (g->calT <= 0.0 && g->calN > 0) {
            for (int i = 0; i < 3; i++) g->bias[i] = g->calSum[i] / g->calN;
            g->stillT = GYRO_STILL_SEC;
            sysLogPrintf(LOG_NOTE, "input: gyro calibrated slot %d bias=(%.3f,%.3f,%.3f) dps", idx,
                         g->bias[0] * GYRO_RAD2DEG, g->bias[1] * GYRO_RAD2DEG, g->bias[2] * GYRO_RAD2DEG);
        }
        s_aimDevGyro[idx] = 0;   /* D1051 review: gyro idle hands aim back to the stick */
        return 0;   /* no look while calibrating */
    }
    double c[3];
    for (int i = 0; i < 3; i++) c[i] = (w[i] - g->bias[i]) * GYRO_RAD2DEG;
    if (fabs(c[0]) < GYRO_STILL_DPS && fabs(c[1]) < GYRO_STILL_DPS && fabs(c[2]) < GYRO_STILL_DPS) {
        g->stillT += dt;
        if (g->stillT >= GYRO_STILL_SEC) {
            double a = dt / GYRO_BIAS_TAU;
            if (a > 1.0) a = 1.0;
            for (int i = 0; i < 3; i++) g->bias[i] += (w[i] - g->bias[i]) * a;
        }
    } else {
        g->stillT = 0.0;
    }
    for (int i = 0; i < 3; i++) c[i] = (w[i] - g->bias[i]) * GYRO_RAD2DEG;

    /* Mode 3: a button edge in a stage flips gyro (the mode starts off). */
    if (gyroMode == 3) {
        int dn = 0;
        if (pad && current_menu == GE_MENU_RUN_STAGE) {
            int k = gyroToggleBtn;
            if (k < 0 || k >= (int)sizeof kGyroToggleSrc) k = 0;
            dn = SDL_GameControllerGetButton(pad, (SDL_GameControllerButton)kPadSrc[kGyroToggleSrc[k]].btn);
        }
        if (dn && !g->togglePrev) g->togOn ^= 1;
        g->togglePrev = dn;
        if (!g->togOn) { s_aimDevGyro[idx] = 0; return 0; }   /* D1051 review: toggled off */
    }
    if (gyroMode == 2) {
        struct player *p = slotPlayer();
        if (!p || !p->insightaimmode) { s_aimDevGyro[idx] = 0; return 0; }
    }

    /* This poll's rotation in degrees, bias removed. Yaw space: pad Y = yaw
     * (+Y is left), pad X = pitch. */
    double yaw   = -(ang[1] - g->bias[1] * secs) * GYRO_RAD2DEG;
    double pitch =  (ang[0] - g->bias[0] * secs) * GYRO_RAD2DEG;
    /* Soft deadzone ("tightening"): below the threshold rate the step scales
     * down with the rate instead of cutting to zero, so a slow aim that hovers
     * around the threshold does not flip between stop and full speed. */
    double dz = (double)gyroDeadzone;
    double rate = sqrt(c[0] * c[0] + c[1] * c[1]);
    if (dz > 0.0 && rate < dz) {
        yaw *= rate / dz;
        pitch *= rate / dz;
    }
    double k = gyroSens / 100.0;
    *yawDeg = yaw * k;
    *pitchDeg = (gyroInvertY ? -pitch : pitch) * k;
    return 1;
}

/* Apply one poll's gyro degrees to the slot player. stickActive = the stick
 * is already steering the game's own crosshair integrator this poll. Returns
 * 1 if the gates let it act (the caller records that for demo replay). */
static int gyroApply(double yawDeg, double pitchDeg, int stickActive)
{
    struct player *p = slotPlayer();

    if (p == NULL || p->bonddead || !p->outside_watch_menu || p->pause_state != 0)
        return 0;
    if (gameScriptedCameraActive() || lvlGetControlsLockedFlag())
        return 0;
    if (g_PlayerIsInTank == 1)
        return 0;   /* the hull/turret turn from stick deflection only (D407) */

    f32 fov = slotFovY();
    f32 scale = (fov > 0.0f) ? fov / GEPD_BASE_FOV : 1.0f;
    int aiming = p->insightaimmode;

    if (!aiming) { AIMS.gepdHeldPrev = 0; GYRODEV = 0; }

    if (aiming && aimModeGet() == AIMMODE_N64) {
        /* N64 aim: the crosshair travels (D338 range) and the view edge-scrolls.
         * The accumulator holds the position between polls; a deflected stick
         * hands it back to the game's own integrator. */
        if (!AIMS.gepdHeldPrev || stickActive) {
            AIMS.crossX = (double)p->crosshair_x_pos / aimRangeScale();
            AIMS.crossY = (double)p->crosshair_y_pos / aimRangeScale();
        }
        AIMS.gepdHeldPrev = 1;
        if (stickActive) {
            GYRODEV = 0;   /* the stick drives this seat's aim now (D337) */
            return 1;
        }
        double vfov = (fov > 0.0f) ? (double)fov : (double)GEPD_BASE_FOV;
        double hfov = 2.0 * atan(tan(vfov * 0.5 * 3.14159265358979 / 180.0) * (4.0 / 3.0)) * 180.0 / 3.14159265358979;
        AIMS.crossX += yawDeg / (hfov * 0.5) * GEPD_CROSSHAIR_LIMIT;
        AIMS.crossY -= pitchDeg / (vfov * 0.5) * GEPD_CROSSHAIR_LIMIT;   /* look up = crosshair up */
        if (AIMS.crossX >  GEPD_CROSSHAIR_LIMIT) AIMS.crossX =  GEPD_CROSSHAIR_LIMIT;
        if (AIMS.crossX < -GEPD_CROSSHAIR_LIMIT) AIMS.crossX = -GEPD_CROSSHAIR_LIMIT;
        if (AIMS.crossY >  GEPD_CROSSHAIR_LIMIT) AIMS.crossY =  GEPD_CROSSHAIR_LIMIT;
        if (AIMS.crossY < -GEPD_CROSSHAIR_LIMIT) AIMS.crossY = -GEPD_CROSSHAIR_LIMIT;
        if (pdMouseAimEnabled()) {
            /* D1051: route through the same PD integrator the mouse uses
             * (D332) instead of overwriting the crosshair/gun pose once per
             * poll. The once-per-poll overwrite steps by damp^k against the
             * game's once-per-tick auto-centre damp (D332's class) -- this
             * was the gyro flicker the mouse path stopped having when it
             * moved to accumulate-only (D337). The hook
             * (sub_GAME_7F067FBC -> portMouseAimPdGetTurn) picks up this
             * seat's AIMS.crossX/Y as the turn and lets the game's own
             * integrator write crosshair_x/y_pos and the gun pose, exactly
             * as it does for the mouse. */
            GYRODEV = 1;
        } else {
            /* Input.AimLegacyGepd: keep the retired GEPD overwrite model
             * byte-for-byte (pre-D1051 behaviour, flicker and all). */
            p->crosshair_x_pos = (f32)(AIMS.crossX * aimRangeScale());
            p->crosshair_y_pos = (f32)(AIMS.crossY * aimRangeScale());
            p->gun_azimuth_angle   = (f32)(AIMS.crossX * (1.11f + 0.15f * 1.5f) + scale - 1.0f);
            p->gun_azimuth_turning = (f32)(AIMS.crossY * 1.11f + scale - 1.0f);
        }
        aimGepdEdgeScroll();
        if (configGetInputLog())
            sysLogPrintf(LOG_NOTE, "GE_INPUTLOG gyroaim d=(%.3f,%.3f) cross=(%.3f,%.3f) cam=(%.1f,%.1f)",
                         yawDeg, pitchDeg, AIMS.crossX, AIMS.crossY, (double)p->vv_theta, (double)p->vv_verta);
        return 1;
    }

    /* Hip, or CENTRED aim: degrees straight into the camera. */
    p->vv_theta += (f32)(yawDeg * scale);
    p->vv_verta += (f32)(pitchDeg * scale);   /* look up = verta increases (hipDirectCompute: mouse down -> verta -=); padDirectCompute's sign carries GE's flight-style pitch */
    if (p->vv_verta >  90.0f) p->vv_verta =  90.0f;
    if (p->vv_verta < -90.0f) p->vv_verta = -90.0f;
    if (configGetInputLog())
        sysLogPrintf(LOG_NOTE, "GE_INPUTLOG gyrodirect d=(%.3f,%.3f) cam=(%.1f,%.1f)",
                     yawDeg, pitchDeg, (double)p->vv_theta, (double)p->vv_verta);
    return 1;
}

/* --- Input.PdMouseAim: the port side of PD's mouse-aim model ----------------
 * See the flag's comment above for the design. PD's own implementation lives
 * in its GAME files (bondmove.c/bondgun.c) behind `#ifndef PLATFORM_N64`, with
 * the port supplying the input; we mirror that with `#ifdef PORT` hooks in
 * GE's aim path (sub_GAME_7F067FBC, gunfire.c).
 *
 * The port accumulates the mouse delta (aimGepdAccumulate, shared with GEPD's
 * model) and the game's own crosshair integrator does the rest. PD's range is
 * swivelpos in [-1,1] == the screen edge, which is what the game's display
 * formula maps to half a screen width; GEPD's crosshair limit is that same
 * edge in its own units, so dividing by it gives PD's units. */
int portMouseAimPdActive(void)
{
    /* D337: only while the mouse is the device driving aim -- otherwise the
     * pad's stick turn (the N64 path, weapon damp) must reach the game. */
    return pdMouseAimEnabled() && mouseGrabbed && s_aimDevMouse;
}

/* D1051: gyro's half of the same gate, per seat (gyro, unlike the mouse, can
 * drive any polled slot's aim, not just player 0 -- D416 keeps the mouse
 * restricted to seat 0 below, untouched). */
static int portGyroAimPdActive(int seat)
{
    return pdMouseAimEnabled() && gyroMode != 0 &&
           seat >= 0 && seat < 4 && s_aimDevGyro[seat];
}

#ifdef GE_ONLINE
/* ------------------------------------------------------------------------
 * D1056: netplay P1 -- the input layer's half of the 2P session.
 *
 * The session itself lives in port/src/net/netplay.c (GE_ONLINE only).
 * This block is what that layer needs from the input side:
 *   - inputNetSessionState: the session-flag mirror, set from the
 *     netplay layer at session start/teardown;
 *   - inputNetLocalSampleGet: the seat-0 fixed-point capture the client
 *     sends as its per-frame MOVE (architecture note §3: the net feeds
 *     the same fixed point the local input path writes -- one sample
 *     per frame, game thread);
 *   - inputNetRemoteAimSet: the host injects the client's aim turn into
 *     the PD aim hook below for the net seat (in the hook's own unit).
 * The playback-seam registration and ring fill live in netplay.c;
 * the normal-ring seat-1 override in libultra.c; all driven per-frame
 * by netplayFrameHook() (libultra.c). Seat 0 is always local: the net
 * never owns it, so the local path never yields neutral for it.
 * ------------------------------------------------------------------------ */
void inputNetSessionState(int active)
{
    s_netplaySession = active ? 1 : 0;
    inputRequestRescan();   /* D1067: re-derive the controller mask (seat 1 = the net player) */
}

/* D1082 (GE_NETBTNPROBE): the env gate for the NETBTN capture log (see
 * inputNetLocalSampleGet). -1 = not yet probed. */
static int npBtnProbeOn(void)
{
    static int s_on = -1;
    if (s_on < 0)
        s_on = getenv("GE_NETBTNPROBE") != NULL ? 1 : 0;
    return s_on;
}

/* Local seat-0 aim turn in the PD hook's own unit (crosshair position
 * over GEPD_CROSSHAIR_LIMIT, aimRangeScale applied -- the hook's output).
 * (0,0) when the mouse/gyro is not driving the aim: the stick aim rides
 * the pad sample instead, and the host's injection treats (0,0) as
 * "not in PD aim" and falls through to the stick path. */
static void inputNetAimGet(f32 *x, f32 *y)
{
    int seat0Aim = portMouseAimPdActive() || portGyroAimPdActive(0);
    if (g_CurrentPlayer == NULL || !seat0Aim) {
        *x = 0.0f;
        *y = 0.0f;
        return;
    }
    *x = (f32)(s_aimSt[0].crossX / GEPD_CROSSHAIR_LIMIT * aimRangeScale());
    *y = (f32)(s_aimSt[0].crossY / GEPD_CROSSHAIR_LIMIT * aimRangeScale());
}

void inputNetLocalSampleGet(struct netplaySample *out)
{
    OSContPad mirror[MAXCONTROLLERS];
    struct player *p = g_playerPointers[0];

    /* The fixed point: the same bytes the local input path wrote into
     * the controller ring this frame (libultra.c's mirror), plus the
     * F2 outside-path state captured at the fixed point. */
    osContMirrorSampleGet(mirror);
    out->button   = mirror[0].button;
    out->stickX   = mirror[0].stick_x;
    out->stickY   = mirror[0].stick_y;
    inputNetAimGet(&out->aimX, &out->aimY);
    out->camYawDeg   = (p != NULL) ? p->vv_theta : 0.0f;
    out->camPitchDeg = (p != NULL) ? p->vv_verta : 0.0f;
    out->crouch      = (p != NULL && p->crouchpos == CROUCH_SQUAT) ? 1 : 0;

#ifdef GE_ONLINE
    /* D1082 (GE_NETBTNPROBE, env-gated, inert unless set): the client's
     * MOVE-capture truth, logged at the capture itself (the sender's side
     * of the wire) plus the window focus state. The D1082 manual-session
     * signature (a frozen client yaw/position while MOVEs keep arriving
     * as neutral) did NOT reproduce in the scripted harness (the local
     * sim, camera and walk all keep running post-respawn), so the next
     * evidence is what the capture actually sees: if the buttons are 0
     * and the camera is static while kf/mf (keyboard/mouse focus) are
     * lost, the freeze is at the input source (window focus), not the
     * netplay layer. In-stage frame counts per stage load; one line
     * every 30. */
    if (npBtnProbeOn()) {
        extern s32 g_StageNum;
        static u32 s_btnF = 0;
        static s32  s_btnStage = -1;
        s32 st = g_StageNum;
        if (st != s_btnStage) { s_btnStage = st; s_btnF = 0; }
        s_btnF++;
        if (st >= 0 && st != 90 && (s_btnF % 30u) == 0) {
            SDL_Window *kwin = SDL_GetKeyboardFocus();
            SDL_Window *mwin = SDL_GetMouseFocus();
            sysLogPrintf(LOG_WARNING,
                "NETBTN f=%u btn=0x%04x sx=%d sy=%d aim=%.2f,%.2f "
                "yaw=%.1f pitch=%.1f cr=%d dead=%d kf=%d mf=%d",
                (unsigned)s_btnF, (unsigned)out->button,
                (int)out->stickX, (int)out->stickY,
                (double)out->aimX, (double)out->aimY,
                (double)out->camYawDeg, (double)out->camPitchDeg,
                (int)out->crouch,
                (p != NULL) ? (int)(p->bonddead != 0) : -1,
                kwin != NULL, mwin != NULL);
        }
    }
#endif
}

/* The host's injected remote aim per seat (written every frame from
 * netplay.c's host apply; read by portMouseAimPdGetTurn below on the
 * same thread). Unset = (0,0) = the stick path. */
static f32 s_netRemoteAim[4][2];

void inputNetRemoteAimSet(int seat, f32 x, f32 y)
{
    if (seat < 0 || seat >= 4)
        return;
    s_netRemoteAim[seat][0] = x;
    s_netRemoteAim[seat][1] = y;
}
#endif /* GE_ONLINE */

int portMouseAimPdGetTurn(f32 *tx, f32 *ty)
{
    /* Game thread: never AIMS (s_slot belongs to the poll thread). The mouse
     * lives on slot 0 (D422); a split-screen seat beyond 0 can still be
     * gyro-driven, so resolve the seat from player_num the same way the
     * mouse's own D416 restriction already does. */
    int seat = (inputMpSplit()) ? player_num : 0;
    if (seat < 0 || seat >= 4) seat = 0;

    int mouseActive = (seat == 0) && portMouseAimPdActive();   /* D416 */
    int gyroActive  = portGyroAimPdActive(seat);

#ifdef GE_ONLINE
    /* D1056: the net seat's aim rides the wire (host): the client's
     * PD-hook output, already in the hook's own unit. (0,0) means the
     * client is not in PD aim -- fall through to the stick path below.
     * Seat 0 is local and never injected. */
    if (netplayIsHost() && seat == 1 &&
        (s_netRemoteAim[1][0] != 0.0f || s_netRemoteAim[1][1] != 0.0f)) {
        if (tx) *tx = s_netRemoteAim[1][0];
        if (ty) *ty = s_netRemoteAim[1][1];
        return 1;
    }
#endif
    if (g_CurrentPlayer == NULL || (!mouseActive && !gyroActive))
        return 0;
    if (tx) *tx = (f32) (s_aimSt[seat].crossX / GEPD_CROSSHAIR_LIMIT * aimRangeScale());   /* D338 */
    if (ty) *ty = (f32) (s_aimSt[seat].crossY / GEPD_CROSSHAIR_LIMIT * aimRangeScale());
    return 1;
}

/* ------------------------------------------------------------------------
 * D469: UI-facing pad binding API (F10 overlay + front-end PC Options) and
 * the GE_PADMAPTEST self-test.
 * ------------------------------------------------------------------------ */
int inputPadActionCount(void) { return PA_COUNT; }
const char *inputPadActionLabel(int act) { return (act >= 0 && act < PA_COUNT) ? kPadAct[act].label : ""; }
int inputPadSourceCount(void) { return PS_COUNT; }
const char *inputPadSourceName(int src) { return (src >= 0 && src < PS_COUNT) ? kPadSrc[src].name : "none"; }
int inputPadActionForKey(const char *key)
{
    char want[48];
    for (int a = 0; a < PA_COUNT; a++) {
        snprintf(want, sizeof(want), "Input.Pad.%s", kPadAct[a].key);
        if (key && !strcmp(key, want)) return a;
    }
    return -1;
}
int inputPadSeatPresent(int seat) { return seat >= 0 && seat < MAX_PADS && pads[seat] != NULL; }
unsigned inputPadHeldSources(int seat)
{
    return (seat >= 0 && seat < MAX_PADS) ? padReadRaw(pads[seat]) : 0;
}
/* D518: the overlay re-points its "Layout preset" row (and the Custom-only
 * bind rows' visibility) at the selected seat's value. */
int *inputPadPresetPtr(int seat)
{
    return &padPreset[(seat >= 0 && seat < MAX_PADS) ? seat : 0];
}

int inputPadPresetStep(int cur, int dir)
{
    /* D498: display order Jinx, Christmas, Frost, Elektra, Custom (stored 0,1,2,4,3). */
    static const int order[5] = { 0, 1, 2, 4, 3 };
    for (int i = 0; i < 5; i++)
        if (order[i] == cur) return order[(i + (dir > 0 ? 1 : 4)) % 5];
    return 0;   /* unknown stored value -> Jinx */
}

/* "a,x" -> src[0]=A, src[1]=X; empty/none/unknown -> -1 (positional). */
static void padSlotSources(const char *s, int src[INPUT_BIND_SLOTS])
{
    src[0] = src[1] = -1;
    for (int slot = 0; slot < INPUT_BIND_SLOTS && s; slot++) {
        const char *e = strchr(s, ',');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        for (int i = 0; i < PS_COUNT; i++)
            if (strlen(kPadSrc[i].name) == n && !SDL_strncasecmp(s, kPadSrc[i].name, n)) { src[slot] = i; break; }
        s = e ? e + 1 : NULL;
    }
}

/* D394: duplicate-binding warning. Returns the first OTHER action that shares
 * this slot's physical source on the seat (Custom preset only), else -1.
 * Warn only -- never unbinds. */
int inputPadBindingConflict(int seat, int act, int slot)
{
    int me[INPUT_BIND_SLOTS], o[INPUT_BIND_SLOTS];
    if (seat < 0 || seat >= MAX_PADS || act < 0 || act >= PA_COUNT ||
        slot < 0 || slot >= INPUT_BIND_SLOTS || padPreset[seat] != 3) return -1;
    padSlotSources(padStr[seat][act], me);
    if (me[slot] < 0) return -1;
    for (int a = 0; a < PA_COUNT; a++) {
        if (a == act) continue;
        padSlotSources(padStr[seat][a], o);
        for (int k = 0; k < INPUT_BIND_SLOTS; k++)
            if (o[k] == me[slot]) return a;
    }
    return -1;
}

void inputPadBindingText(int seat, int act, int slot, char *out, int n)
{
    int src[INPUT_BIND_SLOTS];
    if (seat < 0 || seat >= MAX_PADS || act < 0 || act >= PA_COUNT || slot < 0 || slot >= INPUT_BIND_SLOTS) {
        snprintf(out, n, "none");
        return;
    }
    padSlotSources(padStr[seat][act], src);
    snprintf(out, n, "%s", src[slot] >= 0 ? kPadSrc[src[slot]].name : "none");
}

/* src < 0 clears the slot. Returns 1 on success. Writes the seat's Input.Pad*
 * string (the poll thread notices the signature change and republishes). */
int inputPadBindingSet(int seat, int act, int slot, int src)
{
    int t[INPUT_BIND_SLOTS];
    if (seat < 0 || seat >= MAX_PADS || act < 0 || act >= PA_COUNT ||
        slot < 0 || slot >= INPUT_BIND_SLOTS || src >= PS_COUNT) return 0;
    padSlotSources(padStr[seat][act], t);
    t[slot] = src < 0 ? -1 : src;
    char buf[sizeof(padStr[0][0])];
    snprintf(buf, sizeof(buf), "%s", t[0] >= 0 ? kPadSrc[t[0]].name : "none");
    if (t[1] >= 0) {
        size_t l = strlen(buf);
        snprintf(buf + l, sizeof(buf) - l, ",%s", kPadSrc[t[1]].name);
    }
    snprintf(padStr[seat][act], sizeof(padStr[seat][act]), "%s", buf);
    return 1;
}

/* Reset one action to the Jinx 1.1 default on every seat. Returns seats changed. */
int inputPadBindingReset(int act)
{
    int n = 0;
    if (act < 0 || act >= PA_COUNT) return 0;
    for (int s = 0; s < MAX_PADS; s++) {
        if (strcmp(padStr[s][act], kPadAct[act].def)) n++;
        snprintf(padStr[s][act], sizeof(padStr[s][act]), "%s", kPadAct[act].def);
    }
    return n;
}

/* GE_PADMAPTEST=1: boot-time proof (logs, then the game continues).
 *  1. preset 0 == the pre-D469 mapping, exhaustively (every raw source
 *     combination x prev A/B/X/Y x facePlayable/slotNative/southpaw x 5
 *     incoming masks);
 *  2. a per-source table for preset 0 (menu and playable);
 *  3. Custom remap moves the action; seats are independent; Start guard;
 *  4. published-table path (padTabGet) honours the preset/strings.
 * Config values are restored afterwards so nothing is persisted. */
static void padMapSelfTest(void)
{
    int fail = 0;
    PadBinds p0;
    int bad = 0;
    padBuildBinds(&p0, 0, 0, &bad);
    static const unsigned kIn[5] = { 0, GE_CONT_G, GE_CONT_R, GE_CONT_G | GE_CONT_R, 0xffffu };
    long compared = 0, mism = 0;
    for (u32 raw = 0; raw < (1u << PS_COUNT); raw++)
        for (u32 pv = 0; pv < 16; pv++) {
            u32 prevRaw = (pv & 1 ? PSM(PS_A) : 0) | (pv & 2 ? PSM(PS_B) : 0) |
                          (pv & 4 ? PSM(PS_X) : 0) | (pv & 8 ? PSM(PS_Y) : 0);
            for (int cx = 0; cx < 8; cx++) {
                PadMapCtx c = { cx & 1, (cx >> 1) & 1, (cx >> 2) & 1 };
                for (int k = 0; k < 5; k++) {
                    PadMapOut a, b;
                    padMapPure(&p0, raw, padActHeld(&p0, prevRaw), kIn[k], &c, &a);
                    padMapLegacy(raw, prevRaw & PSM(PS_A), prevRaw & PSM(PS_B), prevRaw & PSM(PS_X),
                                 prevRaw & PSM(PS_Y), kIn[k], &c, &b);
                    compared++;
                    if (a.button != b.button || a.crouch != b.crouch || a.gadgetEdge != b.gadgetEdge) {
                        if (mism++ < 5)
                            sysLogPrintf(LOG_ERROR, "GE_PADMAPTEST MISMATCH raw=%04x prev=%x ctx=%d in=%04x new=%04x/%d/%d old=%04x/%d/%d",
                                         raw, pv, cx, kIn[k], a.button, a.crouch, a.gadgetEdge,
                                         b.button, b.crouch, b.gadgetEdge);
                    }
                }
            }
        }
    sysLogPrintf(mism ? LOG_ERROR : LOG_INFO, "GE_PADMAPTEST: preset0 == legacy: %ld cases compared, %ld mismatches", compared, mism);
    fail += mism != 0;

    for (int s = 0; s < PS_COUNT; s++)
        for (int play = 0; play < 2; play++) {
            PadMapCtx c = { play, 0, 0 };
            PadMapOut a;
            padMapPure(&p0, PSM(s), 0, 0, &c, &a);
            sysLogPrintf(LOG_INFO, "GE_PADMAPTEST: preset0 %-13s %-8s -> mask=%04x crouch=%d gadget=%d",
                         kPadSrc[s].name, play ? "playable" : "menu", a.button, a.crouch, a.gadgetEdge);
        }

    /* Custom: seat 0 Fire := a, seat 1 untouched, seat 2 Use := y. */
    int savedPreset[MAX_PADS];
    char saved[MAX_PADS][PA_COUNT][32];
    memcpy(savedPreset, padPreset, sizeof(savedPreset));
    memcpy(saved, padStr, sizeof(saved));
    for (int s = 0; s < MAX_PADS; s++) padPreset[s] = 3;
    snprintf(padStr[0][PA_FIRE], sizeof(padStr[0][0]), "a");
    snprintf(padStr[2][PA_USE], sizeof(padStr[0][0]), "y,none");
    snprintf(padStr[2][PA_NEXTWPN], sizeof(padStr[0][0]), "none");
    snprintf(padStr[3][PA_START], sizeof(padStr[0][0]), "none");
    const PadTable *t = padTabGet();
    PadMapCtx play = { 1, 0, 0 };
    PadMapOut o;
    padMapPure(&t->seat[0], PSM(PS_A), 0, 0, &play, &o);
    int c1 = (o.button & GE_CONT_G) != 0;
    padMapPure(&t->seat[0], PSM(PS_RT), 0, 0, &play, &o);
    int c2 = (o.button & GE_CONT_G) == 0;
    padMapPure(&t->seat[1], PSM(PS_RT), 0, 0, &play, &o);
    int c3 = (o.button & GE_CONT_G) != 0;       /* seat 1 still default */
    padMapPure(&t->seat[1], PSM(PS_A), 0, 0, &play, &o);
    int c4 = (o.button & GE_CONT_G) == 0;
    PadMapCtx nat = { 1, 1, 0 };
    padMapPure(&t->seat[2], PSM(PS_Y), 0, 0, &nat, &o);
    int c5 = (o.button & GE_CONT_B) != 0 && !(o.button & GE_CONT_A);   /* Y is Use on seat 2 */
    padMapPure(&t->seat[1], PSM(PS_Y), 0, 0, &nat, &o);
    int c6 = (o.button & GE_CONT_A) != 0;       /* seat 1: Y still next weapon */
    padMapPure(&t->seat[3], PSM(PS_START), 0, 0, &play, &o);
    int c7 = (o.button & GE_CONT_START) != 0;   /* Start guard re-forces start */
    sysLogPrintf(LOG_INFO, "GE_PADMAPTEST: custom: seat0 Fire=a moves(%d) RT-off(%d); seat1 independent RT(%d) A-off(%d); seat2 Use=y(%d); seat1 Y=next(%d); start guard(%d)",
                 c1, c2, c3, c4, c5, c6, c7);
    fail += !(c1 && c2 && c3 && c4 && c5 && c6 && c7);
    /* Preset != Custom ignores the strings. */
    for (int s = 0; s < MAX_PADS; s++) padPreset[s] = 0;
    t = padTabGet();
    padMapPure(&t->seat[0], PSM(PS_RT), 0, 0, &play, &o);
    int c8 = (o.button & GE_CONT_G) != 0;
    padMapPure(&t->seat[0], PSM(PS_A), 0, 0, &play, &o);
    int c9 = (o.button & GE_CONT_G) == 0;
    sysLogPrintf(LOG_INFO, "GE_PADMAPTEST: preset0 ignores Input.Pad.* (RT fire %d, A not fire %d)", c8, c9);
    fail += !(c8 && c9);
    /* binding API round trip */
    inputPadBindingSet(1, PA_FIRE, 1, PS_RB);
    char tx[32], ty[32];
    inputPadBindingText(1, PA_FIRE, 0, tx, sizeof(tx));
    inputPadBindingText(1, PA_FIRE, 1, ty, sizeof(ty));
    int c10 = !strcmp(tx, "righttrigger") && !strcmp(ty, "rightshoulder") && !strcmp(padStr[1][PA_FIRE], "righttrigger,rightshoulder");
    inputPadBindingSet(1, PA_FIRE, 0, -1);
    inputPadBindingText(1, PA_FIRE, 0, tx, sizeof(tx));
    int c11 = !strcmp(tx, "none") && !strcmp(padStr[1][PA_FIRE], "none,rightshoulder");
    sysLogPrintf(LOG_INFO, "GE_PADMAPTEST: binding API round trip (%d) clear keeps slot (%d) [%s]", c10, c11, padStr[1][PA_FIRE]);
    fail += !(c10 && c11);

    /* D643: Original = strict virtual N64 pad. Per-source table (identical in
     * stage / menu / tank), then remap, per-seat independence, guards. */
    {
        static const unsigned exp[PS_COUNT] = {
            [PS_A] = GE_CONT_A, [PS_B] = 0, [PS_X] = GE_CONT_B, [PS_Y] = 0,
            [PS_LB] = GE_CONT_L, [PS_RB] = GE_CONT_R, [PS_LS] = 0, [PS_RS] = 0,
            [PS_START] = GE_CONT_START, [PS_DUP] = GE_CONT_UP, [PS_DDOWN] = GE_CONT_DOWN,
            [PS_DLEFT] = GE_CONT_LEFT, [PS_DRIGHT] = GE_CONT_RIGHT,
            [PS_LT] = GE_CONT_R, [PS_RT] = GE_CONT_G };
        char savedN[MAX_PADS][NB_COUNT][32];
        int savedCs = controlScheme, savedSouth = padSouthpaw, o1 = 1, o2 = 1, o3 = 1;
        memcpy(savedN, n64Str, sizeof(savedN));
        controlScheme = 1;
        padSouthpaw = 1;   /* must be ignored in Original */
        for (int s2 = 0; s2 < MAX_PADS; s2++) {
            padPreset[s2] = 0;
            for (int n = 0; n < NB_COUNT; n++) snprintf(n64Str[s2][n], sizeof(n64Str[0][0]), "%s", kN64Btn[n].def);
        }
        padTabValid = 0;
        const PadTable *ot = padTabGet();
        for (int src = 0; src < PS_COUNT; src++)
            for (int cx = 0; cx < 3; cx++) {   /* playable / menu / tank */
                PadMapCtx c = { cx == 0, 1, 1, cx == 2, 1 };
                padMapPure(&ot->seat[0], PSM(src), 0, 0, &c, &o);
                int ok = o.button == exp[src] && !o.crouch && !o.gadgetEdge &&
                         padActHeld(&ot->seat[0], PSM(src)) == 0;
                o1 &= ok;
                sysLogPrintf(ok ? LOG_INFO : LOG_ERROR, "GE_PADMAPTEST: original %-13s %-8s -> %04x (want %04x)",
                             kPadSrc[src].name, cx == 0 ? "playable" : cx == 1 ? "menu" : "tank", o.button, exp[src]);
            }
        { PadMapCtx c = { 1, 0, 0, 0, 1 }; padMapPure(&ot->seat[0], PSM(PS_RT) | PSM(PS_A), 0, 0, &c, &o); o1 &= o.button == (GE_CONT_G | GE_CONT_A); }
        /* remap: seat 1 B := y,b and CUp := b; seat 0 untouched */
        snprintf(n64Str[1][NB_B], sizeof(n64Str[0][0]), "y,b");
        snprintf(n64Str[1][NB_CU], sizeof(n64Str[0][0]), "rightstick");
        /* guards: seat 2 Start none; seat 3 A and B both none */
        snprintf(n64Str[2][NB_START], sizeof(n64Str[0][0]), "none");
        snprintf(n64Str[3][NB_A], sizeof(n64Str[0][0]), "none");
        snprintf(n64Str[3][NB_B], sizeof(n64Str[0][0]), "none");
        ot = padTabGet();
        PadMapCtx oc = { 1, 0, 0, 0, 1 };
        padMapPure(&ot->seat[1], PSM(PS_Y), 0, 0, &oc, &o);  o2 &= o.button == GE_CONT_B;
        padMapPure(&ot->seat[1], PSM(PS_B), 0, 0, &oc, &o);  o2 &= o.button == GE_CONT_B;
        padMapPure(&ot->seat[1], PSM(PS_X), 0, 0, &oc, &o);  o2 &= o.button == 0;
        padMapPure(&ot->seat[1], PSM(PS_RS), 0, 0, &oc, &o); o2 &= o.button == GE_CONT_E;
        padMapPure(&ot->seat[0], PSM(PS_X), 0, 0, &oc, &o);  o2 &= o.button == GE_CONT_B;
        padMapPure(&ot->seat[0], PSM(PS_Y), 0, 0, &oc, &o);  o2 &= o.button == 0;
        padMapPure(&ot->seat[2], PSM(PS_START), 0, 0, &oc, &o); o3 &= o.button == GE_CONT_START;
        padMapPure(&ot->seat[3], PSM(PS_A), 0, 0, &oc, &o);  o3 &= o.button == GE_CONT_A;
        padMapPure(&ot->seat[3], PSM(PS_X), 0, 0, &oc, &o);  o3 &= o.button == GE_CONT_B;
        int st = scaleAxisN64(2499) == 0 && scaleAxisN64(32767) == STICK_MAX && scaleAxisN64(-32768) == -STICK_MAX &&
                 scaleAxisN64(16384) == 40 && padStickAxis(5000, 7500) == scaleAxisN64(5000);
        sysLogPrintf(LOG_INFO, "GE_PADMAPTEST: original table (%d) remap/seat-independence (%d) unbound-fallback (%d) stick (%d)", o1, o2, o3, st);
        fail += !(o1 && o2 && o3 && st);
        controlScheme = savedCs;
        padSouthpaw = savedSouth;
        memcpy(n64Str, savedN, sizeof(savedN));
    }

    memcpy(padStr, saved, sizeof(saved));
    memcpy(padPreset, savedPreset, sizeof(savedPreset));
    padTabValid = 0;
    sysLogPrintf(fail ? LOG_ERROR : LOG_INFO, "GE_PADMAPTEST: %s", fail ? "FAIL" : "PASS");
}

PD_CONSTRUCTOR static void inputConfigInit(void)
{
    /* D518: per seat. The pre-D518 global key is kept as seat 1's, so an
     * existing ini keeps its value for P1 and P2-P4 start at Jinx. */
    configRegisterInt("Input.PadPreset",  &padPreset[0], 0, 4);   /* D498: 0 Jinx 1.1, 1 Christmas 1.2, 2 Frost 1.3, 3 Custom, 4 Elektra 1.4 */
    configRegisterInt("Input.PadPreset2", &padPreset[1], 0, 4);
    configRegisterInt("Input.PadPreset3", &padPreset[2], 0, 4);
    configRegisterInt("Input.PadPreset4", &padPreset[3], 0, 4);
    for (int seat = 0; seat < MAX_PADS; seat++)
        for (int a = 0; a < PA_COUNT; a++) {
            if (seat == 0) snprintf(padStrKey[seat][a], sizeof(padStrKey[seat][a]), "Input.Pad.%s", kPadAct[a].key);
            else           snprintf(padStrKey[seat][a], sizeof(padStrKey[seat][a]), "Input.Pad%d.%s", seat + 1, kPadAct[a].key);
            snprintf(padStr[seat][a], sizeof(padStr[seat][a]), "%s", kPadAct[a].def);
            configRegisterString(padStrKey[seat][a], padStr[seat][a], sizeof(padStr[seat][a]));
        }
    /* D643 (#145/#149): Original-scheme N64 button map, per seat (seat 1 = Input.N64Pad.<B>, seats 2-4 = Input.N64Pad2/3/4.<B>). */
    for (int seat = 0; seat < MAX_PADS; seat++)
        for (int n = 0; n < NB_COUNT; n++) {
            if (seat == 0) snprintf(n64StrKey[seat][n], sizeof(n64StrKey[seat][n]), "Input.N64Pad.%s", kN64Btn[n].key);
            else           snprintf(n64StrKey[seat][n], sizeof(n64StrKey[seat][n]), "Input.N64Pad%d.%s", seat + 1, kN64Btn[n].key);
            snprintf(n64Str[seat][n], sizeof(n64Str[seat][n]), "%s", kN64Btn[n].def);
            configRegisterString(n64StrKey[seat][n], n64Str[seat][n], sizeof(n64Str[seat][n]));
        }
    configRegisterInt("Input.N64StickFeel", &n64StickFeel, 0, 1);
    configRegisterInt("Input.MPMode", &mpInputMode, 0, 2);   /* D416: 0 Auto, 1 PadsOnly, 2 KbmP1 */
    configRegisterInt("Input.MouseEnabled", &mouseEnabled, 0, 1);
    configRegisterInt("Input.CrosshairCursor", &cfgCrosshairCursor, 0, 1);   /* D555 */
    configRegisterInt("Input.MouseAimSpeed", &mouseAimSpeed, 1, 500);
    configRegisterInt("Input.PdMouseAim",     &pdMouseAim,     0, 1);   /* legacy -> AimStyle 1 */
    configRegisterInt("Input.AimStyle",       &aimStyleLegacy, 0, 2);   /* D333 legacy -> AimMode */
    configRegisterInt("Input.AimMode",        &aimMode,        0, 1);   /* D337 */
    configRegisterInt("Input.AimLegacyGepd",  &aimLegacyGepd,  0, 1);   /* D337 hidden fallback */
    configRegisterInt("Input.AimRange",       &aimRange,       0, 1);   /* D338 PC / N64 */
    configRegisterInt("Input.AimAbsolute", &aimAbsolute, 0, 1);  /* D194 */
    configRegisterInt("Input.MouseDirectLook", &mouseDirectLook, 0, 1);  /* WI-1 */
    /* D194: renamed Input.GepdSens -> Input.AimModeSens (community name for
     * the RMB aim mode; "GEPD" is internal provenance jargon). The old key
     * stays registered against the same variable as a deprecated alias --
     * if both appear in an ini, the later line wins. */
    /* D304: widened from the old (1,80) clamp to match Input.MouseTurnSpeed's
     * (1,500) range exactly -- both are the same underlying "reference SENS
     * passthrough" unit (see aimGepdCompute/hipDirectCompute), consumed by
     * two different, intentional per-mode divisor constants (2920 vs the
     * turn-speed path's /100*0.1), so a shared range lets the two sliders be
     * directly comparable ("1:1" in the menu) instead of arbitrarily capped
     * at different, mismatched ceilings. Old 80 cap was well below even this
     * value's own reference-model native ceiling (100 raw = 500% in the
     * source GEPD injector's own display convention). */
    configRegisterInt("Input.AimModeSens", &gepdSens, 1, 500);
    configRegisterInt("Input.GepdSens",    &gepdSens, 1, 500);   /* deprecated alias */
    configRegisterInt("Input.AimBand", &aimBand, 5, 40);
    configRegisterInt("Input.TankAimScale", &tankAimScale, 10, 300);   /* D407 */
    configRegisterInt("Input.MouseTurnSpeed", &mouseTurnSpeed, 1, 500);
    configRegisterInt("Input.SensLink", &sensLink, 0, 1);
    configRegisterInt("Input.HipfirePitchSpeed", &hipfirePitchSpeed, 10, 500);
    configRegisterInt("Input.MouseInvertY", &mouseInvertY, 0, 1);
    configRegisterInt("Input.MouseYScale", &mouseYScale, 1, 500);
    configRegisterInt("Input.MouseSmoothing", &mouseSmoothing, 0, 90);
    configRegisterInt("Input.MouseRawInput", &mouseRawInput, 0, 1);
    configRegisterInt("Input.MouseDtDecouple", &mouseDtDecouple, 0, 1);  /* D194(b) */
    configRegisterInt("Input.MouseSensitivity", &mouseSensitivity, 1, 500);  /* D238 */
    configRegisterInt("Input.MouseAimCurve", &aimCurveGamma, 50, 400);  /* D194(a), x100 */
    configRegisterInt("Input.NaturalPitch", &naturalPitchMode, 0, 1);  /* D194/D238 */
    configRegisterInt("Input.GunSwivel", &gunSwivel, 0, 1);  /* D642 */
    configRegisterInt("Input.ControlScheme", &controlScheme, 0, 1);    /* D513: 0 Modern, 1 OG controls */
    configRegisterInt("Input.PadDeadzone", &padDeadzone, 0, 30000);  /* legacy; Wave A migrates to L/R */
    configRegisterInt("Input.PadDeadzoneL", &padDeadzoneL, 0, 30000);  /* Wave A: left (movement) stick */
    configRegisterInt("Input.PadDeadzoneR", &padDeadzoneR, 0, 30000);  /* Wave A: right (look) stick */
    configRegisterInt("Input.DefaultsRev", &inputDefaultsRev, 0, 1);   /* D546 */
    configRegisterInt("Input.PadLookSensX", &padLookSensX, 25, 200);   /* Wave A: look horizontal sensitivity (%) */
    configRegisterInt("Input.PadLookSensY", &padLookSensY, 25, 200);   /* Wave A: look vertical (pitch) sensitivity (%) */
    configRegisterInt("Input.PadSouthpaw", &padSouthpaw, 0, 1);        /* Wave A: swap fire/grenade triggers */
    configRegisterInt("Input.PadLookSmooth", &padLookSmooth, 0, 10);   /* Wave A: look low-pass strength, 0-10 (0 = off) */
    configRegisterInt("Input.PadTriggerPct", &padTriggerPct, 1, 99);
    configRegisterInt("Input.PadLookInvertY", &padLookInvertY, 0, 1);
    /* D1048: gyro aim (off by default; the Original N64 preset forces GyroMode to 0). */
    configRegisterInt("Input.GyroMode", &gyroMode, 0, 3);              /* 0 Off, 1 Always, 2 While aiming, 3 Toggle */
    configRegisterInt("Input.GyroSensitivity", &gyroSens, 10, 500);    /* % */
    configRegisterInt("Input.GyroInvertY", &gyroInvertY, 0, 1);
    configRegisterInt("Input.GyroDeadzone", &gyroDeadzone, 0, 20);     /* deg/s */
    configRegisterInt("Input.GyroToggleButton", &gyroToggleBtn, 0, 5); /* D-pad U/D/L/R, L3, R3 */
    /* D401: global rumble scale (0 = silent .. 1 = full), applied to every
     * pad in inputRumble(). One setting for all pads (user call, 2026-09-28):
     * the original per-pad Input.PlayerN.RumbleScale keys were dropped --
     * stale ones in an existing ini log a one-time "unknown key" note and
     * self-clean on the next configSave. */
    configRegisterFloat("Input.RumbleScale", &gRumbleScale, 0.f, 1.f);
    /* D380: single PC layout. Old Input.Layout is ignored and removed on
     * configSave; BindingsVersion marks the one-time stale-default migration. */
    configRegisterInt("Input.BindingsVersion", &bindsVersion, 0, 3);
    configRegisterInt("Input.CrouchMode", &crouchMode, 0, 1);

    /* Seed fresh ini files with the REAL PC binding strings. Older ini
     * values are migrated at inputInit after configLoad, exactly once. */
    for (int a = 0; a < IA_COUNT; a++) {
        const char *def = kGepdPreset[a] ? kGepdPreset[a] : kBindDefs[a].def;
        strncpy(g_bindStr[a], def, sizeof(g_bindStr[a]) - 1);
        configRegisterString(kBindDefs[a].key, g_bindStr[a], sizeof(g_bindStr[a]));
    }
}
