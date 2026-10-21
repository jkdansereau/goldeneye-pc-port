#ifndef PORT_INPUT_H
#define PORT_INPUT_H

/*
 * Input: SDL2 keyboard/mouse/gamepad -> N64 controller structs.
 * Modelled on the PD port's port/include/input.h.
 *
 * The game reads controllers via osContInit / osContStartReadData (src/joy.c).
 * This layer populates the N64 controller state (buttons, stick) from SDL
 * events. Default bindings follow the 1964GEPD / Xbox schemes; see the PD
 * port README for the reference table.
 */

#include <PR/ultratypes.h>
#include <SDL.h>   /* API types (SDL_GameControllerButton/Axis); cf. video.h */

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize SDL input. Returns 0 on success. */
int  inputInit(void);
void inputDestroy(void);
/* D493: stop all pad rumble and block new rumble (clean exit). */
void inputRumbleStopAll(void);

/* Poll once per frame; updates the connected-controller state that
 * osContStartReadData / osContRead will return. */
void inputUpdate(void);

/* D909-2P test harness (GE_FORCE2P): force a 2-player stage load -- writes
 * the game's selected_num_players/gamemode globals (see port/src/input.c).
 * Env-gated, no-op unless GE_FORCE2P is set. Called from bossMainloop's one
 * #ifdef PORT line, right before the per-load player-count read. */
void inputForceNumPlayers(void);

/* Number of controllers currently "connected" (1..4). */
int  inputGetNumControllers(void);

/* Bitmask of connected controllers (bit N = controller N). Bit 0 is always
 * set (keyboard/mouse). Consumed by libultra.c's osContInit. */
int  inputConnectedMask(void);

/* Compute the N64 button mask + analog stick for controller `idx`.
 * Returns the 16-bit CONT_* button mask; writes the stick (-80..80) through
 * the out params. Reads current SDL keyboard/mouse/gamepad state plus the
 * mouse-aim accumulator maintained by inputUpdate(). */
unsigned inputComputePad(int idx, signed char *stick_x, signed char *stick_y);

/* Grab/release the mouse (relative-mouse mode). The host event pump calls
 * this on window focus loss/gain so alt-tabbing frees the cursor. A release
 * also suspends mouse-aim reads until re-grabbed. No-op if the mouse is
 * disabled in config. */
void inputSetMouseGrab(int on);
/* D287: apply queued mouse-mode/cursor changes; host (window) thread only. */
void inputApplyMouseRequests(void);

/* WI-1 click-to-lock cursor capture. The host event pump calls
 * inputNotifyClick() when a mouse button goes down inside the game window
 * (arms + locks the cursor), and inputReleaseCapture() when ESC is pressed
 * (frees it; returns 1 if it consumed the key). */
void inputNotifyClick(void);
int  inputReleaseCapture(void);

/* F10 options overlay: force the OS cursor free + visible while the overlay
 * owns the mouse. Safe to call every poll. */
void inputSuspendForOverlay(void);
int  inputFrontEndCursorUiFrac(double *fx, double *fy, double *xscale);   /* D555 */
int  inputCrosshairCursorOn(void);   /* D555: Input.CrosshairCursor (overlay draws the game crosshair as the pointer) */

/* Raw gamepad state for controller idx (the F10 options overlay's gamepad
 * navigation). Unaffected by the overlay's pad-swallow, which happens at our
 * logic layer, not SDL's. No pad open -> 0. */
int   inputPadButton(int idx, SDL_GameControllerButton b);
int   inputOverlayOwnerPad(void);   /* D472: pad driving the F10 overlay */
short inputPadAxis(int idx, SDL_GameControllerAxis a);

/* Queue a mouse-wheel weapon-cycle input (one short A-button press). Sign is
 * ignored -- GE only cycles forward on a bare A edge. */
void inputPostWheel(int notches);

/* v0.4.0 M3: re-derive the keyboard binds after an F10 change to
 * Input.CrouchMode or a future binding capture (optionsoverlay hook).
 * Also drops the latched-crouch state. Scheduler thread only. */
void inputBindingsApply(void);
/* D384/D385: Primary/Secondary each accept a key or Mouse 1..5.
 * Legacy extra ini tokens remain on disk but are ignored until action edit. */
#define INPUT_BIND_SLOTS 2
#define INPUT_BIND_MOUSE(button) (SDL_NUM_SCANCODES + (button))
const char *inputBindingSlot(const char *key, int slot);
int inputBindingSetSlot(const char *key, int slot, int code);
int inputBindingResetKey(const char *key);

/* D469: gamepad action table, presets and per-seat rebinding.
 * D518: the preset is per seat -- Input.PadPreset (seat 1; pre-D518 global
 * key) plus Input.PadPreset2/3/4. 0 = Jinx 1.1 (default), 3 = Custom
 * (Input.Pad[N].<Action>).
 * Seat = pads[] index. Sources are indices into the SDL-name table
 * (inputPadSourceName); -1 = none. */
int  inputPadActionCount(void);
const char *inputPadActionLabel(int act);
int  inputPadActionForKey(const char *key);        /* "Input.Pad.Fire" -> action, else -1 */
int  inputPadSourceCount(void);
const char *inputPadSourceName(int src);
int  inputPadSeatPresent(int seat);
unsigned inputPadHeldSources(int seat);            /* bit i = source i held */
int  inputPadPresetStep(int cur, int dir);
int *inputPadPresetPtr(int seat);                 /* D518: per-seat preset value */
void inputPadBindingText(int seat, int act, int slot, char *out, int n);
int  inputPadBindingSet(int seat, int act, int slot, int src);   /* src < 0 clears */
int  inputPadBindingConflict(int seat, int act, int slot);   /* D394: other action sharing the source, or -1 */
int  inputPadBindingReset(int act);                /* all seats; returns seats changed */

/* D345(b): 1 while the 1:1 menu pointer owns cursor_h/v_pos (in a menu,
 * abs pointer available, mouse used within the re-assert window). Port
 * screens that teleport the crosshair should skip their snap when set. */
int  inputMenuPointerLive(void);

/* Re-enumerate gamepads after a hotplug (SDL_CONTROLLERDEVICEADDED/REMOVED). */
void inputRescanPads(void);
int  inputPadFamily(int seat);                               /* D471: 0 Xbox, 1 PS, 2 Nintendo */
void inputPadHelpFmt(char *out, size_t n, const char *tmpl); /* D471: {A}{B}{X}{Y}{BACK}{START} */
void inputPadHelpFmtFam(char *out, size_t n, const char *tmpl, int fam);
const char *inputPadSourceFamilyName(int seat, const char *src);   /* D471: NULL = keep Xbox text */
void inputRequestRescan(void);   /* D450: from either SDL event pump; consumed by inputUpdate() */

/* D1048: gyro aim. inputGyroAvailable = a seated pad reports a gyro (or
 * GE_GYROFAKE is set); the F10 gyro rows are shown only then. Calibrate asks
 * every slot to average ~2 s of still readings into its bias. */
int  inputGyroAvailable(void);
/* One SDL gyro report (main-thread event pump): rate in rad/s, the sensor's
 * own timestamp in us (0 if not supplied). */
void inputGyroEvent(int instanceId, const float *rate, unsigned long long tsUs);
void inputGyroCalibrate(void);
int  inputGyroCalibrating(void);

/* D401: Rumble Pak -> real gamepad haptics. The osMotor* shims in
 * libultra.c (game's src/joy.c rumble state machine) route here.
 * idx is the N64 controller channel (0..3; out-of-range is a no-op).
 * strength is 0..1, time seconds; 0/0 stops an active rumble. The scale
 * is the single global Input.RumbleScale config value (0 = silent),
 * applied to every pad. */
int  inputRumbleSupported(int idx);
void inputRumble(int idx, f32 strength, f32 time);
f32  inputRumbleGetScale(void);
void inputRumbleSetScale(f32 v);

#ifdef __cplusplus
}
#endif

#endif /* PORT_INPUT_H */
