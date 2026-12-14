/*
 * Video: SDL2 window + OpenGL context + frame pacing on top of fast3d.
 *
 * The window itself lives in port/fast3d/gfx_sdl2.cpp (the wapi backend);
 * this file wires the rendering API up, owns frame boundaries and FPS stats,
 * and exposes the small surface the libultra VI shims need.
 *
 * Modelled on the PD port's port/src/video.c (slimmed: no options menu).
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "port_math.h"   /* real system math (the game include/math.h shadows <math.h>) */

/* Prevent GCC's implicit declaration warning */
extern void exit(int status);

#if defined(_WIN32)
#include <direct.h>
#define GE_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define GE_MKDIR(p) mkdir(p, 0777)
#endif

#include <PR/ultratypes.h>
#include <PR/gbi.h>
#include <bondconstants.h>   /* LEVELID_TITLE (D416); MinGW's SDL.h pulled it in by accident, glibc's doesn't */

#include "platform.h"
#include "system.h"
#include "config.h"
#include "texpack.h"   /* D615: HD texture packs */
#include "video.h"
#include "input.h"
#include "optionsoverlay.h"
#include "audio.h"
#include "moddrop.h"   /* D1046: mod drag-and-drop */

#ifdef GE_ONLINE
#include "net/netmenu.h"   /* D1067: SDL_TEXTINPUT -> the Online page editor */
#endif
#include "../fast3d/gfx_api.h"
#include "../fast3d/gfx_sdl.h"
#include "../fast3d/gfx_opengl.h"

/* GE's internal resolution before the game's first osViSetMode (which then
 * sets the real CFB size): NTSC 640x480; PAL is taller, not shorter -- the EU
 * game renders 320x269 at 50 Hz with no borders (TCRF), so 2x = 640x538 (D487). */
#ifdef REFRESH_PAL
#define GE_NATIVE_W 640
#define GE_NATIVE_H 538
#else
#define GE_NATIVE_W 640
#define GE_NATIVE_H 480
#endif

static struct GfxWindowManagerAPI *wmAPI;
static struct GfxRenderingAPI *renderingAPI;
static int initDone = 0;

/*
 * [Video] ge007.ini knobs. Draw/LOD and MSAA defaults favour a clean picture
 * at modern resolutions without requiring 4x anti-aliasing.
 */
static int cfgVSync         = 1;   /* swap interval: 0 = off, 1 = on            */
static int cfgFpsCap        = -1;  /* frame cap in fps; -1 = Auto (match display refresh, up to 4x the VI rate), 0 = uncapped (vsync); menu: Auto/30/60, and 90/120/144/165/240 = D578 interpolation */
static int cfgMSAA          = 2;   /* 1/2/4/8/16 samples; 2x default is lighter on low-end GPUs */
static int cfgTexFilter     = 1;   /* 0 = nearest, 1 = bilinear (default), 2 = N64 3-point + trilinear, 3 = trilinear (Trilinear option, playtest 2026-10-03) */
static char cfgTexPack[64]      = {0}; /* D615: mod name, mods/<name>/textures/ (legacy data/texpacks/), "" = off */
static int cfgFixMipTex     = 1;   /* RC2: clip mip-contaminated texture uploads to base height */
static int cfgDetailBaseTile = 1;  /* D236: TEXTURETYPE_DETAIL -> sample the base image, not the detail tile */
static int cfgN64Lod = 0;           /* RDP-LOD-PLAN Part A: upload GE's authored mip chains instead of generated mips */
static int cfgWrapFix       = 0;   /* D74 sub-tile UV pre-wrap + RC3/D167 non-PoT mask-period wrap (opt-in; GE_WRAPFIX env overrides) */
static float cfgFovScale    = 100.0f; /* D211: percent of the original vertical FOV; 100 = unchanged (byte-identical). D546: float so the 5-degree UI steps are exact */
static int cfgWidescreenAuto = 1;  /* WIDESCREEN-FOV-PLAN Phase 4: auto-scale vertical FOV by window aspect ratio; on by default, no-op at 4:3 */
static int cfgNativeWidescreen = 1; /* D334 (WIDESCREEN-FOV-PLAN Phase 2): project the world at the real window aspect (Hor+); no-op at 4:3 */
static int cfgHudScale = 100;        /* D226: HUD text/ammo scale %, 100 = original (no emission) */
static int cfgDrawDistance      = 200; /* % of authored far clip; D546: 2.0x default (was 2.5x) */
static int cfgFogDistance       = 100; /* D540: % of the authored fog distances; 100 = N64 */
static int cfgDrawDistanceAutoFov = 0; /* legacy ini option, no longer exposed in the menu */
static int cfgLodDistance         = 200; /* % of authored geometry LOD distance; D546: 2.0x default (was 2.5x) */
static int cfgLodDistanceAutoFov  = 0; /* legacy ini option, no longer exposed in the menu */
static int cfgAniso         = 4;   /* D212: anisotropic filtering samples; 4 = the value fast3d already applied (no visual delta at default) */
static int cfgSafeAreaCrop  = 1;   /* crop the N64 TV-overscan safe-area margin (visible as black top/bottom bars on PC) instead of showing it; on by default */
static int cfgAspectMode    = 0;   /* D447: 0 = Window (fill the window), 1 = Original (pillar/letterbox to the console aspect: 4:3, or 16:9 while the game's Ratio option is 16:9). D508: 2 = 16:9, 3 = 21:9 (forced) */
static int cfgFullscreen    = 0;   /* 0 = windowed, 1 = borderless fullscreen   */
static int cfgFullscreenMode = 0;  /* D511: fullscreen flavour, 0 = borderless desktop, 1 = exclusive */
static int cfgDeckPresetApplied = 0; /* D283: 1 once the Steam Deck preset has been considered */
static int cfgLowEndConsidered = 0;  /* D482: 1 once the low-end GPU defaults have been considered */
static int cfgDefaultsRev = 0;       /* D546: 1 once the 2.5x -> 2.0x draw/LOD default migration ran */

/*
 * [Window] persistence. W/H = 0 -> auto (gfx_sdl2 fits a 4:3 window into ~85%
 * of the desktop); X/Y = -1 -> let SDL centre the window.
 * videoSaveWindowState() writes the live geometry back into these on a clean
 * exit (see main.c's atexit handler), so after the first run the file pins
 * whatever size you left it at.
 */
static int cfgWinW   = 0;
static int cfgWinH   = 0;
static int cfgWinX   = -1;
static int cfgWinY   = -1;
static int s_winRectEnv = 0;   /* D1076: GE_WINRECT active -> do not persist geometry */
static int cfgWinMax = 0;

/*
 * [Game] gameplay-cosmetic knobs (route-(b) hooks in src/, findings D181).
 * portScreenShakeScale multiplies every viShake() amplitude (src/fr.c).
 * 1.0f = original behaviour (headless golden dumps unaffected).
 */
f32 portScreenShakeScale = 1.0f;

/* D216: Game.SkipIntro — read once in src/game/lv.c at title-stage load.
 * 0 (default) = the legal screen + logo attract sequence plays as normal. */
s32 portSkipIntro = 0;

/* D232: Game.NoHitFlash — the community "no damage flash" toggle (route-(b)
 * hook in src/game/bondview2.c currentPlayerSetFadeColour). 0 (default) =
 * original damage flash. */
s32 portNoHitFlash = 0;

/* v0.7.0 step 5 (D629): opt-in gameplay toggles, Rule-2 sign-off 2026-10-10
 * (docs/dev/notes/RULE2-BATCH-v070.md). Each is 0 by default, each #ifdef PORT
 * guard in src/game takes the original branch at 0, and each has a
 * kVideoPresets[] row so the Original N64 preset forces it off. Nothing here
 * writes a save byte.
 *
 *   portNoKnockback      chraction.c  -- skip the act_die extraspeed seed
 *   portNoHitstun        chraction.c  -- skip the non-lethal ACT_ARGH flinch
 *   portNoDamageSound    bondview2.c + chraction.c -- Bond's grunt + guard yelps
 *   portEndlessDeathCam  bondview2.c  -- death cam never auto-advances (SP)
 *   portBodiesStay       chraction.c  -- dead chrs never fade or get removed
 *
 * Sim-affecting (knockback, hitstun, bodies) -- force off in MP/netplay once
 * that exists; they shift the RNG stream / chr slot usage when on. */
s32 portNoKnockback = 0;
/* D1207: Game.NoBondKnockback -- no shove when Bond is hit (bondview2.c record_damage_kills). */
s32 portNoBondKnockback = 0;
/* D1208: Game.NoBondHitstun -- a hit no longer locks Bond's trigger (SP; bondview2.c). */
s32 portNoBondHitstun = 0;
s32 portNoHitstun = 0;
s32 portNoDamageSound = 0;
s32 portEndlessDeathCam = 0;
s32 portBodiesStay = 0;

/* D1206: a body a level script asked about past the original removal time is
 * detached from its id (src/game/chrai.c AI_IFChrDoesNotExist) instead of
 * removed; logged so a session log shows it happening. */
void portBodiesStayDetached(s32 oldnum)
{
    static unsigned n = 0;
    n++;
    if (n <= 8 || (n & (n - 1)) == 0) {
        sysLogPrintf(LOG_INFO, "D1206 BodiesStay: kept the body of chr %d (script asked; detached from its id; %u so far)",
                     (int)oldnum, n);
    }
}

/* D629 item 7: Game.ExtendedMpRoster -- offer every mp_chr_setup[] entry in
 * character select instead of the 8 (or 0x21 post-Agent/Cradle) the front-end
 * computes. Port RAM write only, no src/game edit: the same pattern the cheat
 * uses (front.c unlock_all_mp_chars sets num_chars_selectable_mp = 0x40, and
 * front.c's reset block skips recomputing while the value is 0x40). Off
 * restores 8 and lets that block recompute. No save bytes. */
s32 portExtendedMpRoster = 0;

/* D979: opt-in restore of the cut multiplayer maps (Statue Park, Cradle) on
 * the MP stage-select screen -- a second page past the vanilla 12. Off
 * (the default; the Original N64 preset forces it off) the port's stage
 * registry is exactly the vanilla table and no second page exists. Also
 * folds the extended MP roster on (port/src/main.c). */
s32 portCutContent = 0;

/* D1201: Game.QoLExplosionLimit -- opt-in fix for an original-game limit.
 * The game keeps 6 explosion slots (20 smoke) and silently skips any explosion
 * created while they are full; the player's own bullet-impact puffs fill them
 * in a firefight, so turret and grenade blasts go missing (D486, same on
 * 1964). On: 24 / 40 slots and a reused slot starts without stale parts.
 * Read at stage load (src/game/initexplosioncasing.c), so a change applies
 * from the next stage. Off = original pool sizes and allocation. */
s32 portQoLExplosionLimit = 0;

/* D1202: Game.QoLXluSort -- opt-in fix for an original-game artefact. A room's
 * translucent geometry (Cradle's catwalk half-walls, grates, glass) is drawn in
 * level-data order without depth writes, so a farther pane can draw over a
 * nearer one (same on 1964). On: the renderer draws each such batch far to near
 * (port/fast3d/gfx_pc.cpp, port/src/qolxlusort.c). Port renderer only, no
 * src/game change; off = the original order. */
s32 portQoLXluSort = 0;


/* v0.4.0 M2 (D373/D379): in-game crosshair on/off + tint
 * (gunfire.c gunDrawSight, #ifdef PORT). Default keeps the original
 * authored red sprite; hide is opt-in. */
s32 portCrosshairHide = 0;
static int cfgCrosshairPersistent = 0;   /* D436: 1 = draw the sight outside aim mode too */
int portCrosshairPersistent(void) { return cfgCrosshairPersistent; }
static int cfgCrosshairColor = 0;   /* 0 = authored sprite; 8 = custom RGB (D569: old presets 1..7 migrate to 8 at startup) */
static int cfgCrosshairRed = 255, cfgCrosshairGreen = 255, cfgCrosshairBlue = 255;
/* Former named presets (D373/D381), kept for the D569 ini migration. */
static const unsigned char kTints[8][3] = {
    { 0xFF, 0xFF, 0xFF }, /* Original red sprite (identity multiplier) */
    { 0x40, 0xFF, 0x40 }, /* Green */
    { 0xFF, 0x40, 0x40 }, /* Red */
    { 0x40, 0x40, 0xFF }, /* Blue */
    { 0xFF, 0xFF, 0x40 }, /* Yellow */
    { 0x40, 0xFF, 0xFF }, /* Cyan */
    { 0xFF, 0x40, 0xFF }, /* Magenta */
    { 0xFF, 0xFF, 0xFF }, /* Actual white, through alpha silhouette */
};
static int cfgCrosshairSize = 100;  /* 100% retains the original 32x32 drawing */
static int cfgCrosshairStyle = 0;   /* 0 = original; 1 = unused beta asset */
static int cfgCrosshairAlpha = 100; /* D511: % of the original sprite alpha (0x6E); 100 = untouched */
static int cfgCrosshairHealth = 0;  /* D511: 1 = tint follows health (PD ramp); 0 = Crosshair color rules */
extern float portCrosshairHealthRatio(void);   /* input.c: health + armour, 0..2 */

int portCrosshairStyle(void) { return cfgCrosshairStyle; }
float portCrosshairScale(void) { return cfgCrosshairSize / 100.0f; }

/* Index 0 leaves the authored RED sprite untouched (white env multiplier);
 * index 7 is actual white via its alpha silhouette. */
/* The authored RGBA32 reticle is RED (confirmed from the decoded 32x32
 * IMAGE_CROSSHAIR1 texture). G_CC_FADEA multiplies TEXEL0.rgb by env.rgb;
 * no amount of blue/cyan tint can recover channels absent from the texture.
 * For the opt-in colours, substitute a combiner that uses TEXEL0 alpha as
 * the grayscale reticle mask and ENVIRONMENT for the requested RGB. The
 * alpha expression is unchanged: texture alpha * env alpha (0x6e).
 * The call site points at display_image_at_position's env-color command;
 * its immediately following command is the combine mode. Original/0
 * skips this rewrite, keeping the original game's DL byte-identical. */
void portCrosshairTint(s32 *r, s32 *g, s32 *b);   /* defined below */
void portPresentFocusChanged(int gained);   /* port/src/libultra.c (D974) */

void portCrosshairApplyTintCombine(Gfx *envCommand)
{
    if (!envCommand) return;
    if (cfgCrosshairAlpha != 100) {
        /* D511: the env colour command carries the sprite alpha (0x6E in the
         * call site); scale just that byte, keep the tint. Original (100) skips this. */
        s32 r, g, b;
        portCrosshairTint(&r, &g, &b);
        gDPSetEnvColor(envCommand, r, g, b, (0x6E * cfgCrosshairAlpha + 50) / 100);
    }
    if (cfgCrosshairColor == 0 && !cfgCrosshairHealth) return;
    gDPSetCombineLERP(envCommand + 1,
        ENVIRONMENT, 0, TEXEL0_ALPHA, 0, TEXEL0, 0, ENVIRONMENT, 0,
        ENVIRONMENT, 0, TEXEL0_ALPHA, 0, TEXEL0, 0, ENVIRONMENT, 0);
}

/* D511: PD's health ramp (pd_port src/game/sight.c sightGetCrosshairHealthColor,
 * "on green" variant; MIT). ratio = health + armour, 0..2 (GE: both 0..1). */
static void crosshairHealthTint(float ratio, s32 *r, s32 *g, s32 *b)
{
    if (ratio < 0.0f) ratio = 0.0f;
    if (ratio > 2.0f) ratio = 2.0f;
    int red, green, blue;
    if (ratio < 0.2f)      { red = 255; green = 0; blue = 0; }
    else if (ratio < 0.6f) { red = 255; green = (int)(255.0f * ((ratio - 0.2f) / 0.4f)); blue = 0; }
    else if (ratio < 1.0f) { red = (int)(255.0f * ((ratio - 0.6f) / 0.4f)); green = 255; blue = 0; }
    else                   { red = 0; green = 255; blue = (int)(255.0f * (ratio - 1.0f)); }
    *r = red; *g = green; *b = blue;
}

void portCrosshairTint(s32 *r, s32 *g, s32 *b)
{
    /* D511: health colour wins over Crosshair color (PD: SIGHT_COLOUR uses the
     * health ramp instead of the chosen colour). Only reached from gunDrawSight
     * (live player) and the preview (which passes through here too: full health). */
    if (cfgCrosshairHealth) {
        crosshairHealthTint(portCrosshairHealthRatio(), r, g, b);
        return;
    }
    if (cfgCrosshairColor == 8) {
        *r = cfgCrosshairRed;
        *g = cfgCrosshairGreen;
        *b = cfgCrosshairBlue;
        return;
    }
    int index = (cfgCrosshairColor >= 0 && cfgCrosshairColor <= 7)
        ? cfgCrosshairColor : 0;
    *r = (s32)kTints[index][0];
    *g = (s32)kTints[index][1];
    *b = (s32)kTints[index][2];
}

/* The original sprite is red despite its white identity multiplier. Show a
 * representative red swatch for it rather than misleadingly showing white. */
void portCrosshairPreview(s32 *r, s32 *g, s32 *b)
{
    if (cfgCrosshairColor == 0 && !cfgCrosshairHealth) {
        *r = 255; *g = 40; *b = 40;
    } else {
        portCrosshairTint(r, g, b);
    }
}

/* D257: Game.AllUnlocked — everything-unlocked goodie, OFF by default
 * (faithful N64 progression: levels unlock as you complete them). Applied
 * by portAllUnlockedApply (main.c) at startup and on every F10 change: it
 * sets the game's own RAM unlock flags
 * (debug_enable_all_levels_flag / debug_007_unlock_flag in
 * src/game/debugmenu_handler.c, live because the PC build defines
 * LEFTOVERDEBUG) — port-layer memory writes only, no game-code edits.
 * 1 = every solo level selectable at every difficulty plus 007 mode from
 * the first launch. F10 'All unlocked' row toggles it live. Cheats are unlocked at query time via fileGetIsCheatUnlocked
 * (src/game/file2.c, D442) -- the save file is never patched. */
s32 portAllUnlocked = 0;

/* D211: Video.FovScale as a multiplier on the render FOV. Applied game-side
 * at the guPerspectiveF chokepoint (src/fr.c) so it lands BEFORE the CPU
 * pre-multiplies projection x view into the combined world matrix — the
 * fast3d-side matrix hack only caught the handful of pure-perspective loads
 * (pause/watch model, sky) and left the world untouched. 1.0f = original. */
f32 portFovScale = 1.0f;

/* D222: the same widen-FOV math as the fr.c guPerspectiveF chokepoint,
 * factored out so cull-plane / LOD-scale call sites (currentPlayerSetCameraScale,
 * via currentPlayerSetPerspective) can feed the SAME effective FOV that is
 * actually rendered, instead of leaving them on the nominal value. Before this,
 * high FovScale widened what was drawn but left frustum-cull planes and the
 * fog/LOD distance scale (c_scalelod/c_lodscalez) calibrated for the narrower
 * nominal FOV, so on-screen geometry near the edges (and, via c_lodscalez,
 * the fog-based distance-visibility fade) got culled/faded as if the view
 * were still narrow. `isTitleScreen` mirrors fr.c's own
 * `lvlGetCurrentStageToLoad() != LEVELID_TITLE` guard -- the front end's
 * fixed-FOV 3D must not be touched. 1.0f/identity at FovScale=100 (default),
 * bit-for-bit no-op.
 *
 * WIDESCREEN-FOV-PLAN Phase 4: Video.WidescreenAuto (default on) applies an
 * automatic aspect-ratio-aware scale BEFORE the manual Video.FovScale
 * multiplier above, so the two compose rather than fight. Formula:
 * sqrt(aspect / 4:3) -- identity at 4:3 (the game's native aspect), widens
 * smoothly for 16:9/21:9/etc. Uses gfx_current_dimensions.aspect_ratio,
 * already tracked and updated on window resize (port/fast3d/gfx_pc.cpp).
 * The final clamp gained a symmetric floor (20 deg) alongside the existing
 * 160 deg ceiling -- covers narrow/portrait-ish window resizes, which the
 * auto-scale formula can otherwise degenerate toward as aspect -> 0; this
 * resolves WIDESCREEN-FOV-PLAN.md's open "horizontal extreme-aspect sanity
 * clamp" question. */
/* D334 (WIDESCREEN-FOV-PLAN Option B, Phase 2): the world-projection aspect
 * for native widescreen, or 0 when off. The game's own N64 16:9 mode
 * (bondview2.c bondviewMovePlayerUpdateViewport) projects at
 * viewport_ratio * 0.75 * 16/9 -- an anamorphic pre-squash the TV undid. The
 * port already stretches the 4:3 logical canvas to the window (fast3d
 * RATIO_X), exactly like that TV, so the same formula with 16/9 replaced by
 * the real window aspect renders the world undistorted at any aspect: vertical
 * FOV stays the game's, horizontal widens (Hor+, the PD standard). Canvas,
 * portal scissors and culling all stay in the game's 320x240 logical space and
 * see the same aspect, so there is no second "view width" to reconcile
 * (WIDESCREEN-FOV-PLAN s6). Clamped to [0.5, 4.0]. At exactly 4:3 the
 * formula is identity, so 4:3 renders are unchanged. */
/* D226: Game.HudScale percent (75..150); 100 = original size, nothing emitted. */
s32 portHudScalePercent(void)
{
    return cfgHudScale;
}

f32 portNativeAspect(void)
{
    f32 a = gfx_current_dimensions.aspect_ratio;
    if (!cfgNativeWidescreen || a < 0.01f) {
        return 0.0f;
    }
    if (a < 0.5f) { a = 0.5f; }
    if (a > 4.0f) { a = 4.0f; }
    return a;
}

f32 portScaleFovY(f32 fovy, s32 isTitleScreen)
{
    /* D484 (#136): the 20-degree floor below guards the port's own widening,
     * but it also raised the game's narrow zoom FOVs (sniper/camera down to
     * 7 degrees, the watch zoom) to 20, capping scope magnification at about
     * a third of the N64's. Never floor above the game's own value. */
    const f32 floorFovY = fovy < 20.0f ? fovy : 20.0f;
    if (!isTitleScreen) {
        /* D334: native widescreen already widens the horizontal FOV through
         * the projection aspect; the Phase-4 vertical boost below was the
         * stretch-era compensation and would double-count, so it is skipped
         * (vertical FOV stays the game's, as in the PD port). */
        if (cfgWidescreenAuto && !cfgNativeWidescreen &&
            gfx_current_dimensions.aspect_ratio > 0.01f) {
            fovy *= sqrtf(gfx_current_dimensions.aspect_ratio / (4.0f / 3.0f));
        }
        if (portFovScale > 0.4f && portFovScale < 2.01f && portFovScale != 1.0f) {
            fovy *= portFovScale;
        }
    }
    if (fovy > 160.0f)    { fovy = 160.0f; }
    if (fovy < floorFovY) { fovy = floorFovY; }
    return fovy;
}

/* D953: tan(own/2) / tan(rendered/2), own = the game's fovy (viGetFovY, zoom
 * included), rendered = c_perspfovy (what currentPlayerSetCameraScale built
 * c_lodscalez from: portScaleFovY's widening, clamps and title exemption).
 * c_lodscalez is tan(fovy/2)-proportional, so multiplying it by this gives
 * the value the game would compute at its own FOV. Every RENDER consumer of
 * c_lodscalez (model LOD, prop fog fade, prop fog-range visibility) uses it,
 * so Video.FovScale widens the view without pulling detail swaps, fades and
 * pop-in closer (x0.58 at 150) -- they are view-depth tests, so the pulled-in
 * band swept over off-axis objects while turning. Frustum culling (D222)
 * keeps the rendered value. 1.0f whenever the two are equal (all defaults).
 * Cached on the pair (called per model node and per prop). */
f32 portLodScaleOwnFov(void)
{
    extern f32 viGetFovY(void);
    extern f32 getPlayer_c_perspfovy(void);
    static f32 lastOwn = -1.0f, lastEff = -1.0f, lastK = 1.0f;
    const f32 own = viGetFovY();
    const f32 eff = getPlayer_c_perspfovy();
    if (own == lastOwn && eff == lastEff) {
        return lastK;
    }
    lastOwn = own;
    lastEff = eff;
    lastK = 1.0f;
    if (own > 0.0f && eff > 0.0f && own != eff) {
        const f32 h = 3.14159265f / 360.0f;
        lastK = tanf(own * h) / tanf(eff * h);
    }
    return lastK;
}

/* D468: the factor portScaleFovY applies to an in-level fovy (clamps
 * ignored), so gameplay can recover the game's own FOV from the rendered one.
 * 1.0f at the defaults (native widescreen on, FovScale 100). */
f32 portFovYScaleFactor(void)
{
    f32 k = 1.0f;
    if (cfgWidescreenAuto && !cfgNativeWidescreen &&
        gfx_current_dimensions.aspect_ratio > 0.01f) {
        k *= sqrtf(gfx_current_dimensions.aspect_ratio / (4.0f / 3.0f));
    }
    if (portFovScale > 0.4f && portFovScale < 2.01f && portFovScale != 1.0f) {
        k *= portFovScale;
    }
    return k;
}

/* D468: Game.AIWideView -- 0 (default) = AI awareness keeps the cartridge's
 * widest view (16:9 at the game's own FOV) when the window is wider or
 * FovScale > 100; 1 = AI sees the full rendered view (the PD-port model). */
static int cfgAIWideView = 0;
int portAIWideView(void) { return cfgAIWideView; }

/* D443 (D357): horizontal FOV in degrees for a Video.FovScale percent, for the
 * settings display only. Mirrors portScaleFovY + the gameplay projection:
 * vertical FOV = FOV_Y_F (60) * [WidescreenAuto stretch-era boost] * pct/100,
 * clamped 20..160; the projection aspect is the window aspect under native
 * widescreen (portNativeAspect) or 4:3 otherwise (bondview2.c faspect for a
 * full-screen viewport). hfov = 2*atan(tan(vfov/2)*aspect). 100% at 4:3 = 75.0
 * deg, at 16:9 = 91.5 deg. */
f32 portFovHorizDegrees(s32 pct)
{
    const double kRad = 3.14159265358979323846 / 180.0;
    double v = 60.0;
    double asp = (double)portNativeAspect();
    if (asp <= 0.0) {
        asp = 4.0 / 3.0;
        if (cfgWidescreenAuto && gfx_current_dimensions.aspect_ratio > 0.01f) {
            v *= sqrt((double)gfx_current_dimensions.aspect_ratio / (4.0 / 3.0));
        }
    }
    if (pct > 40 && pct < 201) {
        v *= (double)pct / 100.0;
    }
    if (v > 160.0) v = 160.0;
    if (v < 20.0)  v = 20.0;
    return (f32)(2.0 * atan(tan(v * 0.5 * kRad) * asp) / kRad);
}

/* D218: Video.DrawDistance -- multiplier applied to a level's authored
 * Visibility.FarFog (src/game/bgfog.c fogLoadCurrentEnvironment), which is
 * both the far clip plane and the fog-saturation distance (levels are tuned
 * for the stock ~60deg FOV), plus the character/prop fog-visibility-fade
 * cutoff (src/game/propobj.c chrobjFogVisRangeRelated/sub_GAME_7F054C58).
 * Video.DrawDistanceAutoFov (legacy ini option, default off) couples the multiplier to
 * Video.FovScale so a wider FOV doesn't clip its own newly visible far
 * geometry -- or fade NPCs out early -- against distances tuned for the
 * narrower original view (D218's "blue artifacting"; the M-121 live
 * playtest found a straight 1:1 FovScale coupling still faded guards in
 * noticeably close on Dam, so the auto coupling is 2x FovScale, not 1x).
 * An explicit Video.DrawDistance != 100 overrides that coupling outright.
 * Clamp history: an explicit Video.DrawDistance goes up to 800 (8.0x cap,
 * raised 2026-10-04 at the maintainer's request). The auto-FOV coupling is
 * 4x FovScale (M-121 live playtest: 2x FovScale still showed a "blue glow"
 * on far Dam tunnel geometry); max portFovScale is 1.5 at Video.FovScale's
 * registered ceiling of 150, so the coupling still tops out at 6.0x.
 * The multiplier scales Visibility.FarFog (bgfog.c), so it moves the far
 * clip plane as well as the fog ramp, while the near plane stays fixed.
 * Pushing the far plane out risks far-field z-fighting against the level's
 * original depth precision; 8x halves the precision margin compared with
 * 4x. A by-eye check at 600-800 is owed (ROADMAP section 3).
 * Identity (1.0f) at DrawDistance=100 with auto-FOV off. NOTE: end-to-end
 * re-check of fogLoadCurrentEnvironment (bgfog.c) found the fog RAMP
 * itself (not just the far-clip cutoff) already scales correctly with
 * this multiplier -- g_ScaledFarFogIntensity/scaled_far_fog_dist both
 * derive from the same scaled far value. If a visible blue tint at range
 * persists even at a large multiplier, it may be Dam's tunnel sightline
 * simply exceeding whatever distance was tried, or a separate visual
 * element (skybox/backdrop) not gated by Visibility.FarFog at all --
 * worth a fresh screenshot-driven look before assuming another bug here. */
f32 portDrawDistanceMultiplier(void)
{
    f32 mult;
    if (cfgDrawDistance != 100) {
        mult = (f32)cfgDrawDistance / 100.0f;
    } else if (cfgDrawDistanceAutoFov && portFovScale != 1.0f) {
        mult = portFovScale * 4.0f;
    } else {
        return 1.0f;
    }
    if (mult > 8.0f) { mult = 8.0f; }
    if (mult < 1.0f) { mult = 1.0f; }
    return mult;
}

/* D540: Video.FogDistance -- multiplier on the level's authored fog start/end
 * DISTANCES, independent of Video.DrawDistance (which moves the far clip).
 * bgfog.c caps the fog at the far clip, so the fog always hides the edge of
 * the drawn world. 1.0f (100) = the N64's own fog. */
f32 portFogDistanceMultiplier(void)
{
    return (f32)cfgFogDistance / 100.0f;
}

/* D249: Video.LodDistance -- multiplier on the *distance* term
 * modelUpdateDistanceRelations() (src/game/model.c) tests against each LOD
 * node's MinDistance/MaxDistance, composed on top of the game's own
 * g_ModelDistanceScale rather than replacing it. Smaller distance reads as
 * "closer", so this function returns the INVERSE of the requested percent:
 * Video.LodDistance=200 (keep full detail twice as far, more cost) ->
 * 0.5x on the distance term; =50 (drop to lower detail twice as soon, less
 * cost -- the perf lever) -> 2.0x. Video.LodDistanceAutoFov (legacy ini
 * option, default OFF) can couple it to Video.FovScale the same
 * direction as draw distance if ever wanted; off by default so this stays a
 * standalone dial and doesn't quietly add cost as FovScale widens. Clamped
 * to a [0.125, 4.0] distance multiplier (== effective LodDistance 25-800%) --
 * far outside that band either does nothing visible (LOD never triggers) or
 * thrashes every frame. Identity (1.0f) at Video.LodDistance=100
 * with auto-FOV off. */
f32 portLodDistanceMultiplier(void)
{
    f32 pct;
    if (cfgLodDistance != 100) {
        pct = (f32)cfgLodDistance;
    } else if (cfgLodDistanceAutoFov && portFovScale != 1.0f) {
        pct = portFovScale * 100.0f;
    } else {
        return 1.0f;
    }
    if (pct < 25.0f)  { pct = 25.0f; }
    if (pct > 800.0f) { pct = 800.0f; }
    return 100.0f / pct;
}

/* D294: the room-model pool (mema, sized per level by boss.c's
 * memallocstringtable `-maNNN` rows) was budgeted by Rare for the N64's fixed
 * ~60deg FOV / 4:3 / authored far-clip. The PC visibility knobs above widen
 * what is on screen at once (FovScale + WidescreenAuto widen the frustum;
 * DrawDistance pushes the far clip; LodDistance keeps high-detail meshes out
 * further), so more rooms stay resident simultaneously. When demand exceeds
 * the authored pool, memaAlloc() returns NULL and bgLoadRoomModelData() bails
 * silently -- the undrawn room's scissor region shows the framebuffer clear
 * colour: a transient solid-black patch of ground that self-recovers when the
 * player moves (D294, Statue monument plaza at FovScale 130 + max DD/Lod).
 *
 * This returns a pool-size multiplier for boss.c to apply to `-ma` on PC:
 *   - FOV term: manual FovScale composed with the WidescreenAuto aspect
 *     scale (same sqrt(aspect/4:3) factor portScaleFovY uses), since both
 *     widen the frustum horizontally and admit more side rooms;
 *   - DD/Lod terms: square-root of the distance multipliers -- room COUNT
 *     grows far slower than distance-squared, so sqrt keeps the bump modest;
 *     a linear-terms + 3.0-cap variant was tried (Statue's full room set is
 *     487 KB = 2.2x its authored pool and starves even 2x) but regressed
 *     the renderer on the menu-driven path -- see the in-function note;
 * capped at 2.0x (worst case `-ma350` level row -> 700 KB, well inside the
 * PC's ~6 MB STAGE bank; see D95). NOTE: a live instrumented Statue playtest
 * showed 2x still starves under whole-level room churn (the full set is
 * 487 KB = 2.2x the authored `-ma220` pool), and the attempted 3x/linear
 * fix REGRESSED the renderer on the menu-driven path -- reverted, see the
 * in-function note + findings D294. Identity (1.0) when every knob is at its
 * N64-faithful value, so all-100 settings keep the exact authored budget.
 * Called once per stage load from bossMainloop (src/boss.c).
 *
 * GE_ROOMPOOL=<float> overrides the computed scale outright (test hook for
 * before/after captures; also a user opt-out if the larger pool ever causes
 * trouble on a level). */
f32 portRoomPoolScale(void)
{
    const char *ov = getenv("GE_ROOMPOOL");
    f32 scale = 1.0f;
    f32 t;

    if (ov && *ov) {
        /* Test hook: values < 1.0 shrink the pool BELOW the authored size
         * to stress-test the exhaustion path (D294 verification). */
        scale = (f32)atof(ov);
        if (scale > 32.0f) { scale = 32.0f; }  /* XBLA rooms test: up to 32x, STAGE-bank clamped in boss.c (Dam with backdrop + every-room gate needs > 16x) */
        if (scale < 0.25f) { scale = 0.25f; }
        return scale;
    }

    /* XBLA runtime route (D914): every room of the HD level is drawn and its
     * rooms are many times the file's, so the route takes what the STAGE
     * bank can give (boss.c clamps it, keeping the level load's headroom and
     * the display list halves). D929: 64x, not 32x - Frigate's rooms are
     * 7836 KB against 32 x its 225 KB -ma. */
    {
        extern s32 g_StageNum;
        extern int xblaLevelRouteWanted(int stage);

        if (xblaLevelRouteWanted(g_StageNum)) {
            return 64.0f;
        }
    }

    t = portFovScale;
    /* D334: native widescreen widens the horizontal frustum too (via the
     * projection aspect instead of the vertical boost), so it admits the same
     * extra side rooms and keeps the pool bump. */
    if ((cfgWidescreenAuto || cfgNativeWidescreen) && gfx_current_dimensions.aspect_ratio > 0.01f) {
        t *= sqrtf(gfx_current_dimensions.aspect_ratio / (4.0f / 3.0f));
    }
    if (t > scale) { scale = t; }

    /* D294 follow-up (2026-09-22): linear terms + a 3.0 cap were tried to
     * cover Statue's full 487 KB room set, but that build corrupted model
     * anim state on the MENU-driven Statue path (D156 NaN frames; direct
     * -level_22 boots stayed clean headless). Reverted to sqrt + 2.0 cap,
     * the user-verified working state. Do not re-apply without the capture-bat
     * repro data (scratch/d294_capture.bat -> D156 hexdump + GE_D294BANK). */
    t = powf(portDrawDistanceMultiplier(), 0.66f);   /* D294 2026-09-30: was sqrtf; 4^0.66 = 2.5 */
    if (t > scale) { scale = t; }

    t = powf(1.0f / portLodDistanceMultiplier(), 0.66f);
    if (t > scale) { scale = t; }

    /* D294 (2026-09-30): cap 2.0 -> 2.5 so Statue's full 27-room set (487 KB
     * = 2.17x its 225 KB authored pool) fits at max DD/Lod. The old 3x
     * "regression" was D336 (uninitialised head-anim fields), not pool size.
     * Worst case -ma350 row -> 875 KB; boss.c still clamps to STAGE bank - 128 KB. */
    if (scale > 2.5f) { scale = 2.5f; }
    if (scale < 1.0f) { scale = 1.0f; }
    /* boss.c truncates scale to quarter steps ((s64)(scale*4)); round UP to a
     * quarter here so 4^0.66 = 2.497 lands on 2.5 instead of truncating to 2.25. */
    scale = ceilf(scale * 4.0f - 0.01f) / 4.0f;
    return scale;
}

PD_CONSTRUCTOR static void videoConfigInit(void)
{
    configRegisterFloat("Game.ScreenShakeIntensity", &portScreenShakeScale, 0.0f, 10.0f);
    configRegisterInt("Game.SkipIntro", &portSkipIntro, 0, 1);
    configRegisterInt("Game.NoHitFlash", &portNoHitFlash, 0, 1);
    configRegisterInt("Game.NoKnockback", &portNoKnockback, 0, 1);        /* D629 */
    configRegisterInt("Game.NoBondKnockback", &portNoBondKnockback, 0, 1); /* D1207 */
    configRegisterInt("Game.NoBondHitstun", &portNoBondHitstun, 0, 1);     /* D1208 */
    configRegisterInt("Game.NoHitstun", &portNoHitstun, 0, 1);            /* D629 */
    configRegisterInt("Game.NoDamageSound", &portNoDamageSound, 0, 1);    /* D629 */
    configRegisterInt("Game.EndlessDeathCam", &portEndlessDeathCam, 0, 1);/* D629 */
    configRegisterInt("Game.BodiesStay", &portBodiesStay, 0, 1);          /* D629 */
    configRegisterInt("Game.ExtendedMpRoster", &portExtendedMpRoster, 0, 1); /* D629; legacy since D1183 (migrates to Game.CutContent, main.c) */
    configRegisterInt("Game.QoLExplosionLimit", &portQoLExplosionLimit, 0, 1); /* D1201 */
    configRegisterInt("Game.QoLXluSort", &portQoLXluSort, 0, 1);       /* D1202 */
    configRegisterInt("Game.CutContent", &portCutContent, 0, 1);            /* D979 */
    configRegisterInt("Game.AIWideView", &cfgAIWideView, 0, 1);   /* D468 */
    configRegisterInt("Video.CrosshairHide",  &portCrosshairHide, 0, 1);  /* v0.4.0 M2 (D373) */
    configRegisterInt("Video.CrosshairPersistent", &cfgCrosshairPersistent, 0, 1);   /* D436 */
    configRegisterInt("Video.CrosshairColor", &cfgCrosshairColor, 0, 8);  /* 8 = custom; old ini values unchanged */
    configRegisterInt("Video.CrosshairRed",   &cfgCrosshairRed,   0, 255);
    configRegisterInt("Video.CrosshairGreen", &cfgCrosshairGreen, 0, 255);
    configRegisterInt("Video.CrosshairBlue",  &cfgCrosshairBlue,  0, 255);
    configRegisterInt("Video.CrosshairSize",  &cfgCrosshairSize, 50, 200);
    configRegisterInt("Video.CrosshairStyle", &cfgCrosshairStyle, 0, 1);
    configRegisterInt("Video.CrosshairAlpha", &cfgCrosshairAlpha, 0, 100);        /* D511 */
    configRegisterInt("Video.CrosshairHealthColor", &cfgCrosshairHealth, 0, 1);   /* D511 */
    configRegisterInt("Game.AllUnlocked", &portAllUnlocked, 0, 1);
    configRegisterInt("Video.VSync",         &cfgVSync,      0, 1);
    configRegisterInt("Video.FpsCap",        &cfgFpsCap,    -1, 1000);
    configRegisterInt("Video.MSAA",          &cfgMSAA,       1, 16);   /* D443: 16x added */
    configRegisterInt("Video.TextureFilter", &cfgTexFilter,  0, 3);   /* Trilinear option (playtest 2026-10-03) */
    configRegisterString("Video.TexturePack", cfgTexPack, sizeof(cfgTexPack));   /* D615: mods/<name>/textures/ (legacy data/texpacks/), empty = off */
    configRegisterInt("Video.FixMipTextures", &cfgFixMipTex, 0, 1);
    configRegisterInt("Video.DetailBaseTile", &cfgDetailBaseTile, 0, 1);
    configRegisterInt("Video.N64Lod", &cfgN64Lod, 0, 1);
    configRegisterInt("Video.WrapFix", &cfgWrapFix, 0, 1);
    configRegisterFloat("Video.FovScale", &cfgFovScale, 50.f, 150.f);
    configRegisterInt("Video.WidescreenAuto", &cfgWidescreenAuto, 0, 1);
    configRegisterInt("Video.NativeWidescreen", &cfgNativeWidescreen, 0, 1);   /* D334 */
    configRegisterInt("Game.HudScale", &cfgHudScale, 75, 150);   /* D226: capped at 150 (user: little benefit above) */
    configRegisterInt("Video.DrawDistance", &cfgDrawDistance, 100, 800);
    /* D565: floor 100 -- below the authored fog the shortened far clip also
     * shrinks what AI awareness counts as on screen / in sight (D466 keeps
     * gameplay on the authored distance only for extensions). */
    configRegisterInt("Video.FogDistance", &cfgFogDistance, 100, 800);   /* D540 */
    configRegisterInt("Video.DrawDistanceAutoFov", &cfgDrawDistanceAutoFov, 0, 1);
    configRegisterInt("Video.LodDistance", &cfgLodDistance, 25, 800);
    configRegisterInt("Video.LodDistanceAutoFov", &cfgLodDistanceAutoFov, 0, 1);
    configRegisterInt("Video.Anisotropy", &cfgAniso, 1, 16);
    configRegisterInt("Video.SafeAreaCrop", &cfgSafeAreaCrop, 0, 1);
    configRegisterInt("Video.AspectMode", &cfgAspectMode, 0, 3);   /* D447; D508 forced ratios 2..3 */
    configRegisterInt("Video.Fullscreen",    &cfgFullscreen, 0, 1);
    configRegisterInt("Video.FullscreenMode", &cfgFullscreenMode, 0, 1);   /* D511: 0 borderless, 1 exclusive */
    configRegisterInt("Window.Width",        &cfgWinW,       0, 16384);
    configRegisterInt("Window.Height",       &cfgWinH,       0, 16384);
    configRegisterInt("Window.X",            &cfgWinX,      -1, 16384);
    configRegisterInt("Window.Y",            &cfgWinY,      -1, 16384);
    configRegisterInt("Window.Maximized",    &cfgWinMax,     0, 1);
    configRegisterInt("Video.DeckPresetApplied", &cfgDeckPresetApplied, 0, 1);   /* D283 */
    configRegisterInt("Video.LowEndConsidered", &cfgLowEndConsidered, 0, 1);     /* D482 */
    configRegisterInt("Video.DefaultsRev", &cfgDefaultsRev, 0, 1);               /* D546 */
}

/* D283: Steam Deck preset. Called from main() right AFTER configLoad(), so
 * it sees the ini the user already has (the original preset only ran when no
 * ini existed and only on STEAMOS, so a first launch from Desktop Mode --
 * which does not export STEAMOS -- created a plain-Linux ini and the preset
 * never applied, D283).
 *
 * Detection is by hardware: DMI board/sys vendor "Valve" + product
 * "Jupiter" (LCD) or "Galileo" (OLED), read from /sys (Linux only); the
 * STEAMOS env var is kept as an extra signal. GE_FAKE_DECK=1 forces the
 * Deck path on any host (testing), GE_FAKE_DECK=0 forces it off.
 *
 * Applied at most once per ini (Video.DeckPresetApplied records it) and only
 * while the display keys are still at the generic windowed state
 * (Video.Fullscreen=0, Window.Maximized=0). Window.Width/Height are NOT a
 * usable "untouched" signal: videoSaveWindowState() rewrites them from the
 * live window on every clean exit. A user who already picked fullscreen keeps
 * their settings; the flag is still set, so later F10 choices always win.
 * The preset is display-only (borderless fullscreen, 1280x800 = the Deck
 * panel as the windowed size). VSync 1 / MSAA 2 / draw+LOD 250 were part of
 * the old first-run preset but are the generic defaults anyway, so they are
 * no longer written (an existing ini's choices there are never clobbered). */
#if defined(__linux__)
static int videoReadDmi(const char *name, char *out, int n)
{
    char path[128];
    FILE *f;
    snprintf(path, sizeof(path), "/sys/class/dmi/id/%s", name);
    out[0] = 0;
    f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(out, n, f)) out[0] = 0;
    fclose(f);
    for (int i = (int)strlen(out) - 1; i >= 0 && (out[i] == '\n' || out[i] == '\r' || out[i] == ' '); i--)
        out[i] = 0;
    return out[0] != 0;
}
#endif

static int videoDetectSteamDeck(const char **why)
{
    const char *fake = getenv("GE_FAKE_DECK");
    if (fake && *fake) {
        *why = "GE_FAKE_DECK";
        return atoi(fake) != 0;
    }
#if defined(__linux__)
    {
        char vendor[64], sysVendor[64], product[64];
        videoReadDmi("board_vendor", vendor, sizeof(vendor));
        videoReadDmi("sys_vendor", sysVendor, sizeof(sysVendor));
        videoReadDmi("product_name", product, sizeof(product));
        if ((!strncmp(vendor, "Valve", 5) || !strncmp(sysVendor, "Valve", 5)) &&
            (!strcmp(product, "Jupiter") || !strcmp(product, "Galileo"))) {
            *why = "DMI Valve Jupiter/Galileo";
            return 1;
        }
    }
#endif
    if (getenv("STEAMOS")) {
        *why = "STEAMOS";
        return 1;
    }
    *why = "";
    return 0;
}

void videoApplySteamDeckPreset(void)
{
    const char *why = "";
    if (!videoDetectSteamDeck(&why)) return;
    if (cfgDeckPresetApplied) {
        sysLogPrintf(LOG_INFO, "video: Steam Deck (%s); preset already considered for this ini", why);
        return;
    }
    if (!cfgFullscreen && !cfgWinMax) {
        cfgFullscreen = 1;
        cfgWinW       = 1280;
        cfgWinH       = 800;
        sysLogPrintf(LOG_INFO, "video: Steam Deck (%s); applying Deck preset (fullscreen, 1280x800)", why);
    } else {
        sysLogPrintf(LOG_INFO, "video: Steam Deck (%s); display already user-set (fullscreen=%d maximized=%d), preset skipped",
                     why, cfgFullscreen, cfgWinMax);
    }
    cfgDeckPresetApplied = 1;
    configSave();
}

/* D615: pick the HD texture pack (Video.TexturePack = a mod name:
 * mods/<name>/textures/, legacy data/texpacks/<name>/; empty = off). Runs right after configLoad(), like the
 * Steam Deck preset above. */
void videoTexPackInit(void)
{
    texpackInit(cfgTexPack);
}

/* D482: lighter defaults on Atom/Celeron-class GPUs (#92).
 * Measured (Lenovo X220 + the PD port on the same box): fast3d costs no more
 * per batch/triangle than PD's; the gap on very weak hardware is workload.
 * DrawDistance/LodDistance 250 send 2.5-3x the draw batches of the authored
 * distance and MSAA 2x adds ~25-30% GPU time -- PD ships authored distance and
 * no MSAA. On Intel HD 400-class GPUs (Bay Trail/Braswell/Apollo Lake/Gemini
 * Lake) and software renderers, lower those three to 100/100/1, but only where
 * the value is still the port default, and only once per ini
 * (Video.LowEndConsidered). Core-series iGPUs (HD 2000-6000, HD 5xx, UHD 6xx
 * except 600/605) keep the full defaults; an HD 3000 holds 60 with them.
 * The bare "Intel(R) HD Graphics" (no number) counts as low-end on purpose: it
 * is what Bay Trail and Celeron/Pentium parts report; no Core-series part
 * reports it, and a miss costs one reversible lightening. Don't tighten this
 * without measurements.
 * Must run after gfx_init (needs GL_RENDERER), so it cannot sit next to
 * videoApplySteamDeckPreset in main.c, which runs before any GL context. The
 * two touch disjoint keys (Deck: window/fullscreen; this: DD/LOD/MSAA).
 * GE_FAKE_LOWEND=1/0 forces the classification for testing. */
static int videoIsLowEndRenderer(const char *r, const char **why)
{
    static const char *const kTags[] = {
        "(BYT)", "(BSW)", "(CHV)", "(APL)", "(GLK)",
        "Bay Trail", "Braswell", "Cherryview", "Apollo Lake", "Gemini Lake",
        "llvmpipe", "softpipe", "SVGA3D", "Microsoft Basic Render", "GDI Generic",
    };
    static const int kModels[] = { 400, 405, 500, 505, 600, 605 };
    const char *p;

    for (int i = 0; i < (int)(sizeof(kTags) / sizeof(kTags[0])); i++) {
        if (strstr(r, kTags[i])) { *why = kTags[i]; return 1; }
    }
    p = strstr(r, "HD Graphics");
    if (p) {
        int n = 0, digits = 0;
        p += strlen("HD Graphics");
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') { n = n * 10 + (*p - '0'); p++; digits++; }
        if (!digits) { *why = "numberless HD Graphics"; return 1; }
        for (int i = 0; i < (int)(sizeof(kModels) / sizeof(kModels[0])); i++) {
            if (n == kModels[i]) { *why = "HD Graphics 400-605 class"; return 1; }
        }
    }
    *why = "";
    return 0;
}

/* D546: one-time move of untouched old defaults to the standardized ones
 * (draw/LOD distance 2.5x -> 2.0x). A value the player changed is kept; same
 * "considered" flag pattern as D482. */
static void videoMigrateDefaults(void)
{
    int changed = 0;
    if (cfgDefaultsRev >= 1) return;
    if (cfgDrawDistance == 250) { cfgDrawDistance = 200; changed++; }
    if (cfgLodDistance == 250)  { cfgLodDistance = 200; changed++; }
    sysLogPrintf(LOG_INFO, "video: defaults rev 1 (D546): %d value(s) moved to 2.0x", changed);
    cfgDefaultsRev = 1;
    configSave();
}

static void videoApplyLowEndDefaults(void)
{
    const char *r = gfx_opengl_renderer_string();
    const char *why = "";
    const char *fake = getenv("GE_FAKE_LOWEND");
    int low;

    if (cfgLowEndConsidered) return;
    if (fake && *fake) {
        low = atoi(fake) != 0;
        why = "GE_FAKE_LOWEND";
    } else {
        low = videoIsLowEndRenderer(r, &why);
    }
    if (low) {
        int changed = 0;
        if (cfgDrawDistance == 200) { cfgDrawDistance = 100; changed++; }   /* D546: the default is 2.0x */
        if (cfgLodDistance == 200)  { cfgLodDistance = 100; changed++; }
        if (cfgMSAA == 2)           { cfgMSAA = 1; gfx_msaa_level = 1; changed++; }
        sysLogPrintf(LOG_INFO, "video: low-end renderer \"%s\" (%s); lowered %d default(s): DrawDistance=%d LodDistance=%d MSAA=%d",
                     r, why, changed, cfgDrawDistance, cfgLodDistance, cfgMSAA);
    } else {
        sysLogPrintf(LOG_INFO, "video: renderer \"%s\" (%s); not low-end, defaults kept",
                     r, why[0] ? why : "no match");
    }
    cfgLowEndConsidered = 1;
    configSave();
}

/* D440: "Original N64" preset + its inverse ("Port defaults").
 * One row per config key whose port default differs from what the N64
 * showed, plus the fidelity-identity keys a user may have moved away from
 * (so the N64 preset really snaps every presentation value back). Each
 * entry: key, N64 value, port default (the C initializer). The full audit,
 * including the keys deliberately left OUT (MSAA, VSync, FpsCap, window /
 * fullscreen, accuracy fixes, input feel, bindings, volumes, SkipIntro,
 * AllUnlocked, and the crosshair look -- Color/Size/Style and the D511
 * Alpha/HealthColor: user aiming preferences, 2026-10-07), is in findings
 * D440. Hide and Persistent stay: they decide WHEN the sight is drawn.
 * Culling needs no key of its own: frustum-cull planes, the fog/LOD scale
 * (D222) and the room-pool budget (D294, portRoomPoolScale) all derive from
 * FovScale / widescreen / draw / LOD distance and are identity when those
 * are at the N64 values below. */
static const struct { const char *key; double n64, port; } kVideoPresets[] = {
    { "Video.TextureFilter",         2,   1 },   /* N64 3-point vs bilinear */
    { "Video.Anisotropy",            1,   4 },   /* the RDP has no anisotropic filtering */
    { "Video.NativeWidescreen",      0,   1 },   /* 4:3 projection (D334) */
    { "Video.WidescreenAuto",        0,   1 },   /* stock vertical FOV at any window aspect */
    { "Video.SafeAreaCrop",          0,   1 },   /* show the VI frame as output, borders included */
    { "Video.AspectMode",            1,   0 },   /* D447: exact console aspect, bars around it */
    { "Video.DrawDistance",        100, 200 },   /* authored far clip (D218); D546 2.0x */
    { "Video.FogDistance",         100, 100 },   /* D540: N64 fog in both presets */
    { "Video.LodDistance",         100, 200 },   /* authored LOD switch distances (D249); D546 2.0x */
    { "Video.DrawDistanceAutoFov",   0,   0 },   /* legacy coupling: off = identity */
    { "Video.LodDistanceAutoFov",    0,   0 },
    { "Video.FovScale",            100, 100 },   /* stock FOV (D211) */
    { "Game.HudScale",             100, 100 },   /* D226 */
    { "Game.ScreenShakeIntensity",   1,   1 },   /* D181 */
    { "Game.NoHitFlash",             0,   0 },   /* D232 */
    { "Game.NoKnockback",            0,   0 },   /* D629: opt-in, off in both presets */
    { "Game.NoBondKnockback",        0,   0 },   /* D1207 */
    { "Game.NoBondHitstun",          0,   0 },   /* D1208 */
    { "Game.NoHitstun",              0,   0 },   /* D629 */
    { "Game.NoDamageSound",          0,   0 },   /* D629 */
    { "Game.EndlessDeathCam",        0,   0 },   /* D629 */
    { "Game.BodiesStay",             0,   0 },   /* D629 */
    { "Game.ExtendedMpRoster",       0,   0 },   /* D629 */
    { "Game.CutContent",             0,   0 },   /* D979: 0 in BOTH columns (D1126 shape) -- neither preset turns it on */
    { "Game.QoLExplosionLimit",      0,   0 },   /* D1201: QoL opt-in, neither preset turns it on */
    { "Game.QoLXluSort",             0,   0 },   /* D1202 */
    { "Video.CrosshairHide",         0,   0 },   /* D373 */
    { "Video.CrosshairPersistent",   0,   0 },   /* D436: aim mode only, as the N64 */
    { "Input.AimMode",               0,   0 },   /* N64 aim (D337) */
    { "Input.AimRange",              1,   0 },   /* N64 aim limits (D338) */
    { "Input.GyroMode",              0,   0 },   /* D1048: gyro aim is a port addition, forced off by Original N64 */
    { "Mod.XblaHd",                  0,   0 },   /* D914; G1/D1126: 0 in BOTH presets -- no preset turns the experimental HD layer on */
    { "Mod.XblaChars",               0,   0 },   /* XBLA HD characters (D949): preview, off in both */
    /* Preset gaps closed 2026-10-10 (maintainer: Original N64 forces every
     * deviation off). Video.TexturePack is a string: handled in
     * videoApplyPreset / videoPresetIsActive below. MSAA and AllUnlocked stay
     * out as decided in D440 (an AA stand-in; save progress, not a look). */
    { "Game.MissionTimer",           0,   0 },   /* D606 HUD addition */
    { "Game.AIWideView",             0,   0 },   /* D468 AI view area */
    { "Input.GunSwivel",             1,   1 },   /* D642: hipfire swivels into mouse turns, as a stick turn did */
};
#define NUM_VIDEO_PRESETS ((int)(sizeof(kVideoPresets) / sizeof(kVideoPresets[0])))

/* --- D1161: which preset is allowed to write which key ------------------- */
/* The two preset actions are not symmetric, and the difference is a user-facing
 * decision, not an implementation detail.
 *
 * Original N64 is a fidelity switch: it is exhaustive on purpose (D440). Nothing
 * non-console may stay on, ini-only keys included -- which is why it already
 * drops a texture pack below.
 *
 * Modern (the action the option screens label "Modern", and what the armed reset
 * row performs) is what a player presses to undo a mistake. It must not erase a
 * setting the screens never showed them: the keys below are the player's own
 * opt-ins, invisible to anyone who left them off. (D1161 also gave them rows that
 * exist only while they are on, so an opt-in is now visible and reversible without
 * an ini editor -- see optionsoverlay.c.) The option overlay already follows that
 * rule for a section reset -- rowResetSection() walks rows[], so a key with no row
 * is never reset there -- and a preset that walked the key table was the one action
 * that broke it. D1161 makes the two consistent in the player's favour.
 *
 * The list governs BOTH write and read: videoPresetIsActive() must test the same
 * key set a preset can write, otherwise a value Modern cannot clear would leave
 * the Display mode row stuck on "Custom" with no way out. */
static const char *const kPortPresetSkips[] = {
    "Mod.XblaHd",     /* experimental XBLA HD layer; decides the memory layout at boot */
    "Mod.XblaChars",  /* its character preview, same class (D944-D949) */
};

static int presetOwnsKey(int which, const char *key)
{
    if (which != VIDEO_PRESET_PORT)
        return 1;   /* Original N64: exhaustive over every key in the table */
    for (unsigned s = 0; s < sizeof(kPortPresetSkips) / sizeof(kPortPresetSkips[0]); s++)
        if (!strcmp(kPortPresetSkips[s], key))
            return 0;
    return 1;
}

int videoApplyPreset(int which)
{
    int changed = 0;
    for (int i = 0; i < NUM_VIDEO_PRESETS; i++) {
        double want = which == VIDEO_PRESET_N64 ? kVideoPresets[i].n64 : kVideoPresets[i].port;
        double cur = 0.0;
        if (!configGetValue(kVideoPresets[i].key, &cur)) {
            sysLogPrintf(LOG_WARNING, "video: preset key %s not registered", kVideoPresets[i].key);
            continue;
        }
        if (!presetOwnsKey(which, kVideoPresets[i].key))
            continue;   /* D1161: Modern does not own this player's ini key */
        if (cur == want) continue;
        configSetValue(kVideoPresets[i].key, want);
        if (!presetOwnsKey(VIDEO_PRESET_PORT, kVideoPresets[i].key)) {
            /* Reaching this line means `which` is the exhaustive Original N64 preset
             * (the Modern branch already continued above), so name what it cleared:
             * a setting with no row on any screen must not vanish silently. */
            sysLogPrintf(LOG_INFO,
                "video: Original N64 cleared %s (ini-only key: the Modern preset does not own it; "
                "set it again in ge007.ini to opt back in)", kVideoPresets[i].key);
        }
        if (initDone && !strncmp(kVideoPresets[i].key, "Video.", 6))
            videoRequestLiveConfigForKey(kVideoPresets[i].key);
        changed++;
    }
    /* D578: Original N64 also drops an interpolated frame rate back to the
     * console's (a lower cap such as 30 is left alone). Not a bundle key, so
     * picking 120 does not flip Display mode to Custom. */
    if (which == VIDEO_PRESET_N64 && (cfgFpsCap > 60 || cfgFpsCap < 0)) {
        configSetValue("Video.FpsCap", 60);
        if (initDone) videoRequestLiveConfigForKey("Video.FpsCap");
        changed++;
    }
    /* An HD texture pack is not the N64's art. The port preset leaves the
     * choice alone (its default is no pack, and a pack name cannot be
     * restored from a preset). Takes effect live: replacement stops now and
     * the render thread drops the cached pack uploads at its next frame. */
    if (which == VIDEO_PRESET_N64 && cfgTexPack[0]) {
        sysLogPrintf(LOG_INFO, "video: Original N64 preset turns off texture pack '%s'", cfgTexPack);
        cfgTexPack[0] = '\0';
        texpackSetActive(0);
        if (initDone) videoRequestLiveConfigForKey("Video.TexturePack");
        changed++;
    }
    sysLogPrintf(LOG_INFO, "video: applied %s preset (%d value(s) changed)",
                 which == VIDEO_PRESET_N64 ? "Original N64" : "port defaults", changed);
    return changed;
}

int videoPresetIsActive(int which)
{
    for (int i = 0; i < NUM_VIDEO_PRESETS; i++) {
        if (!presetOwnsKey(which, kVideoPresets[i].key))
            continue;   /* D1161: a key this preset cannot write cannot make it inactive */
        double want = which == VIDEO_PRESET_N64 ? kVideoPresets[i].n64 : kVideoPresets[i].port;
        double cur = 0.0;
        if (!configGetValue(kVideoPresets[i].key, &cur) || cur != want) return 0;
    }
    if (which == VIDEO_PRESET_N64 && cfgTexPack[0]) return 0;
    return 1;
}

/* D382: record precisely which live video setting changed. Reticle/FOV/
 * frame cap changes must not reset texture state (a shader/cache clear).
 * Option writes may arrive on the menu or scheduler thread; apply on the
 * render thread with the GL context bound, coalesced per frame. */
enum { VCFG_VSYNC = 1, VCFG_FPS = 2, VCFG_FILTER = 4,
       VCFG_FOV = 8, VCFG_ANISO = 16, VCFG_CROP = 32, VCFG_TEXPACK = 64 };
static SDL_atomic_t liveCfgDirty;
/* D963: a texture-filter change still rebuilds the texture cache and shaders,
 * so it is applied once the option has been left alone for this long (one
 * rebuild while stepping through the choices, not one per step). */
#define VCFG_FILTER_SETTLE_MS 150
static SDL_atomic_t liveCfgFilterTicks;

static void videoMarkLiveCfg(int mask)
{
    int old;
    do {
        old = SDL_AtomicGet(&liveCfgDirty);
    } while (!SDL_AtomicCAS(&liveCfgDirty, old, old | mask));
}

/* D211/D212: push the port-only image knobs where they apply. FovScale is a
 * plain float the game re-reads each frame; anisotropy goes to fast3d. */
static void videoApplyImageOptions(void)
{
    portFovScale = cfgFovScale / 100.0f;
    gfx_set_anisotropy_level(cfgAniso);
    gfx_set_safe_area_crop(cfgSafeAreaCrop);
}

static void videoApplyTexFilter(void)
{
    /* Trilinear option (playtest 2026-10-03): value 3 = bilinear + generated mips. */
    /* D963: one texture-state reset per change (was one per call, two). */
    if (cfgTexFilter == 3) {
        gfx_set_texture_filters(FILTER_TRILINEAR, MIPMAP_LINEAR);
    } else if (cfgTexFilter >= 2) {
        gfx_set_texture_filters(FILTER_THREE_POINT, MIPMAP_LINEAR);
    } else if (cfgTexFilter == 1) {
        gfx_set_texture_filters(FILTER_LINEAR, MIPMAP_LINEAR);
    } else {
        gfx_set_texture_filters(FILTER_NONE, MIPMAP_NEAREST);
    }
}

/* Port-only sprite settings and direct-read world/HUD options are not GL
 * state. Keep the heavyweight texture reset only for the two texture knobs. */
void videoRequestLiveConfigForKey(const char *key)
{
    int mask = 0;
    if (!strcmp(key, "Video.VSync"))               mask = VCFG_VSYNC;
    else if (!strcmp(key, "Video.FpsCap"))          mask = VCFG_FPS;
    else if (!strcmp(key, "Video.TextureFilter"))   mask = VCFG_FILTER;
    else if (!strcmp(key, "Video.FovScale"))        mask = VCFG_FOV;
    else if (!strcmp(key, "Video.Anisotropy"))      mask = VCFG_ANISO;
    else if (!strcmp(key, "Video.SafeAreaCrop"))    mask = VCFG_CROP;
    else if (!strcmp(key, "Video.TexturePack"))     mask = VCFG_TEXPACK;
    /* Video.AspectMode is read every frame in videoStartFrame: no dirty bit. */
    if (mask & VCFG_FILTER) {
        SDL_AtomicSet(&liveCfgFilterTicks, (int)SDL_GetTicks());
    }
    if (mask) {
        videoMarkLiveCfg(mask);
    }
}

/* --- F10 overlay: window / fullscreen changes, deferred to the host thread ---
 * optionsOverlayHandleInput() runs on the scheduler thread; SDL_SetWindowSize /
 * SDL_SetWindowFullscreen pump the Win32 message loop and must run on the
 * window's creating thread. The overlay posts a request here; the host-thread
 * event pump drains it in videoDrainWindowRequests(). */
/* D1213: a small locked queue, not one volatile slot -- the drain cleared
 * the kind before reading A/B, so a second post in between ran the first
 * kind with the second's arguments, and two posts before a drain lost one. */
#define WINREQ_Q 8
static struct { int kind, a, b; } winReqQ[WINREQ_Q];   /* kind: 1 resize, 2 fullscreen, 3 centre (D511), 4 fullscreen mode (D511) */
static int winReqHead = 0, winReqLen = 0;
static SDL_SpinLock winReqLock = 0;

static void winReqPost(int kind, int a, int b)
{
    SDL_AtomicLock(&winReqLock);
    if (winReqLen == WINREQ_Q) {   /* full: drop the oldest */
        winReqHead = (winReqHead + 1) % WINREQ_Q;
        winReqLen--;
    }
    {
        const int i = (winReqHead + winReqLen) % WINREQ_Q;
        winReqQ[i].kind = kind; winReqQ[i].a = a; winReqQ[i].b = b;
        winReqLen++;
    }
    SDL_AtomicUnlock(&winReqLock);
}

static int winReqTake(int *kind, int *a, int *b)
{
    int got = 0;
    SDL_AtomicLock(&winReqLock);
    if (winReqLen) {
        *kind = winReqQ[winReqHead].kind; *a = winReqQ[winReqHead].a; *b = winReqQ[winReqHead].b;
        winReqHead = (winReqHead + 1) % WINREQ_Q;
        winReqLen--;
        got = 1;
    }
    SDL_AtomicUnlock(&winReqLock);
    return got;
}

void videoRequestWindowSize(int w, int h)
{
    winReqPost(1, w, h);
}

void videoRequestFullscreen(int on)
{
    winReqPost(2, on ? 1 : 0, 0);
}

void videoRequestFullscreenMode(int exclusive)
{
    winReqPost(4, exclusive ? 1 : 0, 0);
}

void videoRequestCenterWindow(void)
{
    winReqPost(3, 0, 0);
}

void videoGetOutputRectFrac(double *x0, double *y0, double *x1, double *y1)
{
    int32_t rx = 0, ry = 0, rw = 0, rh = 0;
    double W = (double)gfx_current_window_dimensions.width;
    double H = (double)gfx_current_window_dimensions.height;
    gfx_get_output_rect(&rx, &ry, &rw, &rh);
    if (W < 1.0 || H < 1.0 || rw <= 0 || rh <= 0) {
        *x0 = 0.0; *y0 = 0.0; *x1 = 1.0; *y1 = 1.0;
        return;
    }
    *x0 = rx / W; *y0 = ry / H;
    *x1 = (rx + rw) / W; *y1 = (ry + rh) / H;
}

void videoGetWindowSize(int *w, int *h)
{
    uint32_t ww = 0, hh = 0; int32_t x = 0, y = 0;
    if (initDone && wmAPI && wmAPI->get_dimensions) {
        wmAPI->get_dimensions(&ww, &hh, &x, &y);
    }
    if (w) *w = (int)ww;
    if (h) *h = (int)hh;
}

void videoGetDesktopSize(int *w, int *h)
{
    SDL_DisplayMode m;
    memset(&m, 0, sizeof(m));
    if (SDL_GetDesktopDisplayMode(0, &m) != 0 || m.w <= 0 || m.h <= 0) {
        m.w = 1920; m.h = 1080;
    }
    if (w) *w = m.w;
    if (h) *h = m.h;
}

int videoIsFullscreen(void)
{
    return (initDone && wmAPI && wmAPI->get_fullscreen_state)
         ? (wmAPI->get_fullscreen_state() ? 1 : 0) : 0;
}

static void videoDrainOneWindowRequest(int kind, int reqA, int reqB);

static void videoDrainWindowRequests(void)
{
    int kind, a, b;
    while (winReqTake(&kind, &a, &b)) {
        if (wmAPI)
            videoDrainOneWindowRequest(kind, a, b);
    }
}

static void videoDrainOneWindowRequest(int kind, int reqA, int reqB)
{
    if (kind == 1) {
        int w = reqA, h = reqB;
        int32_t px = 100, py = 100;
        if (wmAPI->get_fullscreen_state && wmAPI->get_fullscreen_state()) {
            if (wmAPI->set_fullscreen) wmAPI->set_fullscreen(false);
            cfgFullscreen = 0;
        }
        if (wmAPI->get_centered_positions) {
            wmAPI->get_centered_positions(w, h, &px, &py);
        }
        if (wmAPI->set_dimensions) {
            wmAPI->set_dimensions((uint32_t)w, (uint32_t)h, px, py);
        }
        gfx_sdl_update_cached_size();
        cfgWinW = w; cfgWinH = h;
        sysLogPrintf(LOG_INFO, "video: window -> %dx%d", w, h);
    } else if (kind == 2) {
        int on = reqA;
        if (wmAPI->set_fullscreen) wmAPI->set_fullscreen(on != 0);
        gfx_sdl_update_cached_size();
        cfgFullscreen = on ? 1 : 0;
        sysLogPrintf(LOG_INFO, "video: fullscreen %s", on ? "on" : "off");
    } else if (kind == 3) {   /* D511: Center window (windowed only) */
        uint32_t ww = 0, hh = 0; int32_t cx = 0, cy = 0, px = 0, py = 0;
        if (wmAPI->get_fullscreen_state && wmAPI->get_fullscreen_state()) return;
        if ((wmAPI->get_maximized_state && wmAPI->get_maximized_state()) || cfgWinMax) {   /* set_dimensions on a maximized window is undefined across platforms */
            sysLogPrintf(LOG_INFO, "video: center window ignored (window is maximized)");
            return;
        }
        if (!wmAPI->get_dimensions || !wmAPI->get_centered_positions || !wmAPI->set_dimensions) return;
        wmAPI->get_dimensions(&ww, &hh, &cx, &cy);
        wmAPI->get_centered_positions((int32_t)ww, (int32_t)hh, &px, &py);
        wmAPI->set_dimensions(ww, hh, px, py);
        cfgWinX = px; cfgWinY = py;
        sysLogPrintf(LOG_INFO, "video: center window %ux%u: (%d,%d) -> (%d,%d)", ww, hh, cx, cy, px, py);
    } else if (kind == 4) {   /* D511: borderless vs exclusive; re-enters fullscreen when already on */
        int ex = reqA;
        if (wmAPI->set_fullscreen_exclusive) wmAPI->set_fullscreen_exclusive(ex != 0);
        gfx_sdl_update_cached_size();
        cfgFullscreenMode = ex ? 1 : 0;
        sysLogPrintf(LOG_INFO, "video: fullscreen mode %s (fullscreen now %d)", ex ? "exclusive" : "borderless",
                     wmAPI->get_fullscreen_state ? (int)wmAPI->get_fullscreen_state() : -1);
    }
}

static u32 frames = 0;
/* Set by the host event pump (F12), consumed on the render thread in
 * videoEndFrame where a GL context is current. */
static volatile int screenshotReq = 0;
/* D1187 (dev, GE_BURSTCAPTURE=<n>, inert unless set): F11 saves the next <n>
 * presents (default 12) exactly as they went to the screen, to
 * ppm/burst_<k>_<i>.ppm, so a maintainer's by-eye motion report (ghosting at
 * 120 Hz) comes with the frames that showed it. */
static SDL_atomic_t s_burstReq;
static char s_shotPath[260];   /* D1031: GE_SHOTLIST names the next screenshot; empty = F12's numbered shot_NNN.png */


/* Pre-swap capture hook (defined below, registered in videoInit). */
static void videoPreSwapCapture(void);
extern void (*gfx_pre_swap_hook)(void);
static double fpsWindowStart = 0.0;
static int fpsNumFrames = 0;
static float vidAvgFPS = 0.f;

/* D578: frame interpolation. A cap above the console VI rate draws extra,
 * matrix-blended frames between game frames (port/fast3d/gfx_pc.cpp; the
 * render worker in port/src/libultra.c paces them). The sim stays at the VI
 * rate. s_interpHz is the present rate the worker uses, 0 = off. Presents
 * cannot outrun the display (VSync or a compositor holds the swap): the rate
 * is held to the reported refresh, and interpolation is off when that is no
 * faster than the VI rate (a 60 Hz panel). s_dumpBias: the worker presents a game frame after
 * videoEndFrame counted it, so captures name it one lower. */
extern u32 osTvType;   /* port/src/libultra.c */
/* D1133: does the kernel's VI retrace tick pace presentation on this config?
 * (VSync on and the tick not deliberately unpaced) -- asked of libultra.c, which
 * owns the tick and the D600 lock's enable state. */
extern int portTickOwnsPresentationCadence(void);   /* port/src/libultra.c */
static SDL_atomic_t s_interpHzAtomic;
static int s_ownCadence = 0;   /* D1133: cached single-pacemaker decision */
static int s_dumpBias = 0;
static int s_dumpSlot = -1;   /* D578: GE_PCDUMP_PRESENTS names each present */

/* Auto (Video.FpsCap = -1): match the display. Refresh unknown, or no faster
 * than the sim (60 Hz panel, 59.94 reported as 59/60) -> the VI rate, i.e. the
 * plain non-interpolated path; otherwise the refresh itself, up to the
 * renderer's ceiling of 4 presents per sim tick (IP_SLOTS / 2 in libultra.c:
 * the ring holds this frame + one still waiting), i.e. 240 NTSC / 200 PAL. */
int videoAutoFpsCap(void)
{
    const int vi = (osTvType == 0) ? 50 : 60;
    const int refresh = gfx_sdl_get_refresh_rate();
    if (refresh <= vi + 5) return vi;
    return refresh > 4 * vi ? 4 * vi : refresh;
}

static void videoApplyFpsCap(void)
{
    static int lastHz = -1, lastTarget = -1;
    const int vi = (osTvType == 0) ? 50 : 60;   /* OS_TV_PAL; MPAL is 60 Hz (D488) */
    const int cap = cfgFpsCap < 0 ? videoAutoFpsCap() : cfgFpsCap;   /* effective cap */
    int hz = 0;
    if (cap > vi) {
        const int refresh = gfx_sdl_get_refresh_rate();
        hz = cap;
        /* Presents cannot reach the screen faster than it refreshes: with VSync
         * the swap waits for it, and without it a composited window (Windows
         * DWM, measured ~8 ms per swap on a 60 Hz panel) still does. */
        static int force = -1;   /* GE_INTERP_FORCE: dev/test, ignore the refresh rate */
        if (force < 0) force = getenv("GE_INTERP_FORCE") != NULL;
        if (!force && refresh > 0 && refresh < hz) {
            hz = refresh;
        }
        if (hz <= vi + 5) {
            hz = 0;   /* nothing to gain: a display no faster than the sim */
        }
        if (hz != lastHz) {
            if (hz > 0) {
                sysLogPrintf(LOG_INFO, "video: frame interpolation on: %d fps presents, %d Hz sim (FpsCap %d, display %d Hz, VSync %d)",
                             hz, vi, cfgFpsCap, refresh, cfgVSync);
            } else {
                sysLogPrintf(LOG_WARNING, "video: FpsCap=%d needs a display faster than %d Hz "
                             "(this one reports %d Hz); holding at %d fps", cfgFpsCap, vi, refresh, vi);
            }
        }
    } else if (lastHz > 0) {
        sysLogPrintf(LOG_INFO, "video: frame interpolation off (FpsCap %d)", cfgFpsCap);
    }
    lastHz = hz;
    SDL_AtomicSet(&s_interpHzAtomic, hz);
    /* Interpolation paces its own presents; otherwise the old cap (a cap
     * above the VI rate without interpolation can only mean the VI rate). */
    const int capTarget = hz > 0 ? 0 : (cap > vi ? vi : cap);

    /* D1133: single-pacemaker rule (## D1132, §D91 Tell 3). Exactly one clock
     * may pace a presented frame:
     *  - interpolation on  -> this layer's present grid paces (target 0);
     *  - exact path, requested present rate == the sim rate, VSync on, and the
     *    kernel's VI retrace tick is paced -> the tick is the sole pacer, so
     *    fast3d's sync_framerate_with_timer() accumulator must stay off (it is
     *    a second free-running 60 Hz clock whose late re-anchor feeds the D600
     *    tick lock's nudges back into its own sensor);
     *  - VSync off, GE_NOTICKLOCK/GE_DETERM, or a requested present rate BELOW
     *    the sim rate (FpsCap 30..59: the limiter is the only thing that makes
     *    such a cap real, D186) -> the limiter stays engaged and target keeps
     *    the requested rate.
     * Ownership is decided from configuration only, never from the lock's
     * runtime state: a guard/cooldown flip must not swap the pacemaker
     * mid-session (the limiter would resume against a stale previous_time). */
    const int owns = (capTarget == 0) ||
                     (capTarget == vi && portTickOwnsPresentationCadence());
    const int target = owns ? 0 : capTarget;
    if (owns != s_ownCadence) {
        s_ownCadence = owns;
        if (owns && capTarget != 0) {
            sysLogPrintf(LOG_NOTE,
                         "video: pacing: kernel VI tick is the sole pacer (fast3d frame limiter off; "
                         "effective cap %d == %d Hz sim, Video.FpsCap %d, VSync %d)", cap, vi, cfgFpsCap, cfgVSync);
        }
    }
    if (target != lastTarget) {
        lastTarget = target;
        gfx_set_target_fps(target);
    }
}

/* D1133: read by the fast3d swap path (port/fast3d/gfx_sdl2.cpp) so the pacer
 * choice is visible where the pacing wait would have run. Recomputed by
 * videoApplyFpsCap every frame (cheap: the env probe is cached in libultra.c),
 * so a live VSync/FpsCap edit re-selects the pacer. */
int portOwnsPresentationCadence(void)
{
    return s_ownCadence;
}

int videoInterpHz(void)
{
    return SDL_AtomicGet(&s_interpHzAtomic);
}

int videoInterpVSync(void)
{
    return cfgVSync != 0;
}

/* Render worker (GL thread): display refresh and the live GL swap interval. */
void videoInterpInfo(int *refreshHz, int *swapInterval)
{
    *refreshHz = gfx_sdl_get_refresh_rate();
    *swapInterval = wmAPI ? wmAPI->get_swap_interval() : -1;
}


int videoInit(void)
{
    /* D578: fresh install (no Video.VSync in the ini) under gamescope / Steam
     * Deck Game Mode: gamescope already syncs to the panel, and our own VSync
     * path tops out ~75 fps there, so default VSync off. An ini that has the
     * key (any user choice, or a prior run) is never touched. */
    {
        const int gamescope = videoIsGamescope();
        if (gamescope && !configIntKeyWasLoaded("Video.VSync")) {
            cfgVSync = 0;
            configSave();   /* configLoad already wrote VSync=1 for this fresh ini */
            sysLogPrintf(LOG_NOTE, "video: gamescope/Steam Deck detected, fresh ini: Video.VSync defaulted to 0");
        } else if (gamescope) {
            sysLogPrintf(LOG_NOTE, "video: gamescope/Steam Deck detected; Video.VSync=%d kept from ini", cfgVSync);
        }
    }
    /* D569: Crosshair color is Original (0) or Custom RGB (8), as in the PD
     * port. Inis from v0.5.0 builds before this may hold a named preset 1..7:
     * carry its colour into the Custom channels once, so nothing changes. */
    if (cfgCrosshairColor >= 1 && cfgCrosshairColor <= 7) {
        cfgCrosshairRed = kTints[cfgCrosshairColor][0];
        cfgCrosshairGreen = kTints[cfgCrosshairColor][1];
        cfgCrosshairBlue = kTints[cfgCrosshairColor][2];
        cfgCrosshairColor = 8;
    }
    /* D440 CLI route: -n64preset / -portpreset apply the preset
     * once at startup (after configLoad, before any value reaches fast3d) and
     * persist like an F10 press (the atexit configSave). */
    if (sysArgCheck("-n64preset") || sysArgCheck("--n64preset")) {
        videoApplyPreset(VIDEO_PRESET_N64);
    } else if (sysArgCheck("-portpreset") || sysArgCheck("--portpreset")) {
        videoApplyPreset(VIDEO_PRESET_PORT);
    }

    wmAPI = &gfx_sdl;
    renderingAPI = &gfx_opengl_api;

    gfx_current_native_viewport.width = GE_NATIVE_W;
    gfx_current_native_viewport.height = GE_NATIVE_H;
    gfx_current_native_aspect = (float)GE_NATIVE_W / (float)GE_NATIVE_H;
    gfx_framebuffers_enabled = true;
    gfx_detail_textures_enabled = false;

    /* MSAA: snap the requested sample count down to a supported power of two. */
    gfx_msaa_level = cfgMSAA >= 16 ? 16 : cfgMSAA >= 8 ? 8 : cfgMSAA >= 4 ? 4 : cfgMSAA >= 2 ? 2 : 1;

    /* D1076: GE_WINRECT="x,y,w,h" places this run's window (windowed, not
     * maximized). Test-harness only: two loopback co-op windows opened
     * centered fully overlap, and the occluded vsync'd one gets its swaps
     * throttled for minutes (misses GE_QUITFRAME). Local overrides only: the
     * registered cfg* vars stay untouched so configSave() never persists them. */
    int winW = cfgWinW > 0 ? cfgWinW : 0;   /* 0 -> gfx_sdl2 auto-fits to the desktop */
    int winH = cfgWinH > 0 ? cfgWinH : 0;
    int winX = cfgWinX, winY = cfgWinY;
    int forceWindowed = 0;
    {
        const char *wr = getenv("GE_WINRECT");
        int rx, ry, rw, rh;
        if (wr && sscanf(wr, "%d,%d,%d,%d", &rx, &ry, &rw, &rh) == 4 && rw > 0 && rh > 0 && rx >= 0 && ry >= 0) {
            winX = rx; winY = ry; winW = rw; winH = rh;
            forceWindowed = 1;
            s_winRectEnv = 1;
        }
    }
    int havePos = (winX >= 0 && winY >= 0);

    struct GfxInitSettings set = {
        .wapi = wmAPI,
        .rapi = renderingAPI,
        .window_settings = {
            .title = "GoldenEye 007",
            .width = winW,
            .height = winH,
            .x = havePos ? winX : 100,
            .y = havePos ? winY : 100,
            .fullscreen = !forceWindowed && cfgFullscreen != 0,
            .fullscreen_is_exclusive = cfgFullscreenMode != 0,
            .maximized = !forceWindowed && cfgWinMax != 0,
            .centered = !havePos,
            .allow_hidpi = false,
        },
    };

    gfx_init(&set);
    videoMigrateDefaults();       /* D546: before D482, which compares against the new defaults */
    videoApplyLowEndDefaults();   /* D482: needs GL_RENDERER; before the first frame */

    /* VSync + optional fps cap; fast3d paces the window itself. */
    wmAPI->set_swap_interval(cfgVSync ? 1 : 0);
    /* D186: a low cap does not just drop frames -- the pacing wait blocks the
     * scheduler thread and throttles the sim with it. Normalise a bad
     * ge007.ini value (e.g. dinged to 10 via the options overlay) to uncapped
     * so it persists sane on the next configSave(). */
    if (cfgFpsCap > 0 && cfgFpsCap < 30) {
        sysLogPrintf(LOG_WARNING, "video: Video.FpsCap=%d too low (throttles the sim); using 0 (uncapped)", cfgFpsCap);
        cfgFpsCap = 0;
    }
    gfx_sdl_poll_refresh_rate();   /* D578: host thread, window exists */
    videoApplyFpsCap();   /* 0 = uncapped; above the VI rate = D578 interpolation */

    /* Texture filtering. 1 = bilinear (default, matches prior behaviour),
     * 0 = crisp nearest, 2 = N64 3-point emulation + trilinear mips (opt-in;
     * more console-authentic but softens textures at normal distance -- did
     * NOT fix the Depot roof, see docs/BRIEF-B2-depot-textures.md). All keep
     * point-sampled tiles (HUD, G_TF_POINT) crisp via the per-tile flag. */
    gfx_set_fix_mip_textures(cfgFixMipTex);
    gfx_set_detail_base_tile(cfgDetailBaseTile);
    gfx_set_n64_lod(cfgN64Lod);
    gfx_set_wrap_fix(cfgWrapFix);

    videoApplyTexFilter();
    videoApplyImageOptions();

    /* The GL context is currently current on this (host main) thread, but all
     * rendering happens on the game's scheduler thread. WGL only allows a
     * context to be current on one thread at a time, so release it here; the
     * scheduler thread re-binds it per frame via gfx_sdl_make_context_current()
     * (see videoStartFrame). Must come after set_swap_interval above, which
     * still needs a current context on this thread. */
    gfx_sdl_release_context();

    gfx_pre_swap_hook = videoPreSwapCapture;

    initDone = 1;
    sysLogPrintf(LOG_INFO, "video: %dx%d window (native %dx%d)",
                 (int)gfx_current_dimensions.width, (int)gfx_current_dimensions.height,
                 GE_NATIVE_W, GE_NATIVE_H);
    return 0;
}

/* ---- D344: orderly quit ------------------------------------------------
 * Rendering runs on the scheduler thread with the GL context bound; quit
 * events arrive on the host thread (videoPumpEvents).
 * exit() used to run straight from whichever pump saw the event, tearing the
 * process down while the render thread could be inside the NVIDIA driver --
 * the likely trigger of the 0x119 VIDEO_SCHEDULER_INTERNAL_ERROR bugchecks
 * (findings D344). Now:
 *   1. anyone calls videoRequestQuit();
 *   2. the render thread, at its next frame boundary, glFinish()es, unbinds
 *      the context and parks for good (videoRenderPark);
 *   3. the host thread waits until the render thread is parked or outside a
 *      frame (max QUIT_WAIT_MS), then exit(0) (atexit saves config).
 * Frame entry sets s_inFrame BEFORE checking s_quitReq, and the host sets
 * s_quitReq BEFORE reading s_inFrame (SDL atomics are sequentially
 * consistent), so a frame can never start once the host has decided to exit. */
#define QUIT_WAIT_MS 2000
static SDL_atomic_t s_quitReq;
static SDL_atomic_t s_inFrame;
static SDL_atomic_t s_parked;
static int s_quitFrame = -1;   /* GE_QUITFRAME: harness self-quit, -1 = unread */

void videoRequestQuit(const char *why)
{
    if (SDL_AtomicCAS(&s_quitReq, 0, 1)) {
        sysLogPrintf(LOG_INFO, "video: quit requested (%s)", why ? why : "?");
    }
}

/* D443: "Restart game" = the same orderly quit, plus a flag main.c's atexit
 * handler reads (after config/window state are saved) to relaunch. */
static int s_restartReq = 0;
void videoRequestRestart(const char *why)
{
    s_restartReq = 1;
    videoRequestQuit(why);
}
int videoRestartRequested(void)
{
    return s_restartReq;
}

int videoVSyncOn(void) { return cfgVSync != 0; }   /* D600: the tick lock only engages with VSync */

int videoQuitRequested(void)
{
    return SDL_AtomicGet(&s_quitReq) != 0;
}

/* Render thread only. Never returns. */
static void videoRenderPark(void)
{
    gfx_sdl_park_for_exit();
    SDL_AtomicSet(&s_inFrame, 0);
    SDL_AtomicSet(&s_parked, 1);
    for (;;) {
        sysSleep(100000);
    }
}

/* D1214: render worker, idle (no frame in flight) with a quit requested. */
void videoRenderParkIdle(void)
{
    videoRenderPark();
}

/* D632: host thread, from the atexit handler (after the window state and
 * config are saved). Tears the GL context + window down only when the render
 * thread is parked: it then holds no context and never touches GL again. On a
 * park timeout the render thread may still be inside the driver, so deleting
 * its context would be worse than leaving it to the kernel. */
void videoTeardownForExit(void)
{
    if (!initDone) {
        return;
    }
    if (!SDL_AtomicGet(&s_parked)) {
        sysLogPrintf(LOG_WARNING, "video: render not parked; GL teardown skipped");
        return;
    }
    gfx_sdl_teardown_for_exit();
    sysLogPrintf(LOG_INFO, "video: GL context and window destroyed");
}

/* Host thread: exit once the render thread is out of the GL driver. */
static void videoHostExitIfRequested(void)
{
    if (!SDL_AtomicGet(&s_quitReq)) {
        return;
    }
    Uint32 start = SDL_GetTicks();
    /* D632: wait for the park itself, not just for "outside a frame". A
     * quit landing between frames (window close, 2026-10-10: "render idle
     * after 0 ms") used to exit at once, before the render thread had
     * unbound its context, so the D632 teardown was skipped and the GL
     * context fell to the kernel's process-exit cleanup -- the bugcheck
     * path. Once s_quitReq is set the next frame start parks instead of
     * drawing (see the ordering note above), so this takes about a frame;
     * QUIT_WAIT_MS stays the bound if the render thread is stuck. */
    while (!SDL_AtomicGet(&s_parked) && SDL_GetTicks() - start < QUIT_WAIT_MS) {
        SDL_Delay(2);
    }
    sysLogPrintf(LOG_INFO, "video: exiting (render %s after %u ms)",
                 SDL_AtomicGet(&s_parked) ? "parked"
                 : (SDL_AtomicGet(&s_inFrame) ? "STILL IN FRAME (timeout)" : "idle"),
                 (unsigned)(SDL_GetTicks() - start));
    {
        extern void mempRedzoneCheck(const char *why);
        mempRedzoneCheck("orderly quit");
    }
    exit(0);
}

void videoDestroy(void)
{
    if (initDone) {
        gfx_destroy();
        initDone = 0;
    }
}

/* D447: target aspect of the output rect for the current frame. Original mode
 * does what the console did: 4:3, or 16:9 while the watch-menu Ratio option is
 * 16:9 (the game pre-squashes for a stretching widescreen TV). get_screen_ratio()
 * is read only, never written. Returns 0 for Window mode (fill the window). */
extern int get_screen_ratio(void);
static float videoOutputAspect(void)
{
    switch (cfgAspectMode) {
    case 1:   /* Original: the console's own shape */
        return get_screen_ratio() == 1 /* SCREEN_RATIO_16_9 */ ? (16.0f / 9.0f) : (4.0f / 3.0f);
    case 2: return 16.0f / 9.0f;   /* D508: forced ratios; with Native widescreen the world
                                      projects at this aspect (it is the output rect's own) */
    case 3: return 21.0f / 9.0f;   /* also stands in for 2.35:1 cinema */
    default: return 0.0f;          /* Window: fill the window */
    }
}

/* Render worker: show one interpolation present slot. Brackets the GL work
 * as a frame for the D344 quit protocol (a quit parks here, never mid-swap). */
void videoInterpPresent(int slot)
{
    SDL_AtomicSet(&s_inFrame, 1);
    if (SDL_AtomicGet(&s_quitReq)) {
        videoRenderPark();
    }
    s_dumpBias = -1;
    s_dumpSlot = slot;
    gfx_interp_present(slot, cfgVSync);
    s_dumpSlot = -1;
    s_dumpBias = 0;
    SDL_AtomicSet(&s_inFrame, 0);
    ++fpsNumFrames;
}

void videoStartFrame(void)
{
    if (!initDone) {
        return;
    }
    /* D344: enter the frame first, then check for a quit (see above). */
    SDL_AtomicSet(&s_inFrame, 1);
    /* D464: GE_MEMPREDZONE periodic stage-bank red-zone check (cached env). */
    if (frames % 60 == 59) {
        extern void mempRedzoneCheck(const char *why);
        mempRedzoneCheck("videoEndFrame/60");
    }
    if (SDL_AtomicGet(&s_quitReq)) {
        videoRenderPark();
    }

    /* Rendering runs on the D481 render worker (or the scheduler thread with
     * GE_RENDERINLINE/GE_DETERM); the GL context was created on the host
     * main thread. */
    gfx_sdl_make_context_current();

    int dirty = SDL_AtomicSet(&liveCfgDirty, 0);
    if ((dirty & VCFG_FILTER) &&
        (Uint32)SDL_GetTicks() - (Uint32)SDL_AtomicGet(&liveCfgFilterTicks) < VCFG_FILTER_SETTLE_MS) {
        videoMarkLiveCfg(VCFG_FILTER);   /* D963: still being stepped; retry next frame */
        dirty &= ~VCFG_FILTER;
    }
    if (dirty) {
        if (dirty & VCFG_VSYNC) wmAPI->set_swap_interval(cfgVSync ? 1 : 0);
        if (dirty & VCFG_FILTER) videoApplyTexFilter();
        if (dirty & VCFG_FOV) portFovScale = cfgFovScale / 100.0f;
        if (dirty & VCFG_ANISO) gfx_set_anisotropy_level(cfgAniso);
        if (dirty & VCFG_CROP) gfx_set_safe_area_crop(cfgSafeAreaCrop);
        if (dirty & VCFG_TEXPACK) gfx_texture_cache_clear();   /* drop pack uploads */
        sysLogPrintf(LOG_INFO, "video: live config applied mask=%02x "
                     "(vsync=%d fpscap=%d texfilter=%d fov=%.1f aniso=%d)",
                     dirty, cfgVSync, cfgFpsCap, cfgTexFilter, cfgFovScale, cfgAniso);
    }

    /* D578: every frame (cheap): FpsCap/VSync edits and a window moved to a
     * display with another refresh rate all land here. */
    videoApplyFpsCap();

    gfx_set_output_aspect(videoOutputAspect());
    gfx_start_frame();
}

/*
 * Host-thread SDL event pump.
 *
 * On Windows, window messages are only dispatched when the thread that
 * CREATED the window pumps them — and every game thread can be blocked on a
 * message queue at any time. So the host main thread (which created the
 * window in videoInit) must keep pumping; otherwise the window goes
 * "Not Responding" and ESC/close never arrive. This is the ONLY loop that
 * drains the SDL queue, on every platform (AppKit requires it on macOS):
 * fast3d's render-thread handler is empty, because a second consumer
 * dequeued about half of the events and dropped the ones it did not handle.
 */
void videoPumpEvents(void)
{
    {   /* D578: keep the display refresh rate current (window moved, mode change) */
        static unsigned pumpN = 0;
        if ((pumpN++ % 120) == 0) gfx_sdl_poll_refresh_rate();
    }
    if (!initDone) {
        return;
    }

    /* Apply any window/fullscreen change the F10 overlay posted from the
     * scheduler thread (must run here, on the window's creating thread). */
    videoDrainWindowRequests();
    inputApplyMouseRequests();   /* D287: mouse mode/cursor, same rule */
    videoHostExitIfRequested();  /* D344: quit posted last pump or by another thread */

    moddropPumpTick(frames);   /* D1046: GE_MODDROP + import progress */

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_DROPFILE:   /* D1046: a mod dropped on the window */
            moddropHandleDrop(ev.drop.file);
            SDL_free(ev.drop.file);
            break;
        case SDL_DROPTEXT:
            moddropHandleDropText(ev.drop.file);
            SDL_free(ev.drop.file);
            break;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        case SDL_CONTROLLERSENSORUPDATE:   /* D1048: every gyro report, integrated per pad */
            if (ev.csensor.sensor == SDL_SENSOR_GYRO)
#if SDL_VERSION_ATLEAST(2, 26, 0)
                inputGyroEvent(ev.csensor.which, ev.csensor.data, ev.csensor.timestamp_us);
#else
                inputGyroEvent(ev.csensor.which, ev.csensor.data, 0);
#endif
            break;
#endif
        case SDL_AUDIODEVICEREMOVED:
            /* D470: an open output device vanished; audio.c falls back to default. */
            if (!ev.adevice.iscapture) audioNotifyDeviceRemoved(ev.adevice.which);
            break;
        case SDL_QUIT:
            videoRequestQuit("quit event");
            break;
        case SDL_KEYDOWN:
            /* D383: host owns SDL key events; the capture modal consumes the
             * next scancode before F10/ESC can close the UI or navigate. */
            if (optionsBindingKeyDown(&ev.key)) break;
            /* D145: bare ESC used to exit(0). On the front-end / debrief
             * screens ESC is the natural "back" key, so a player pressing it
             * to page back instead quit the whole game (looked like a crash --
             * clean exit, no crash log). ESC now feeds the N64 B button
             * (back / cancel) via input.c; quitting is window-close (the X) or
             * Alt+F4 only. */
            if ((ev.key.keysym.sym == SDLK_F4) && (ev.key.keysym.mod & KMOD_ALT)) {
                videoRequestQuit("Alt+F4");
            } else if (ev.key.keysym.sym == SDLK_RETURN && (ev.key.keysym.mod & KMOD_ALT) && !ev.key.repeat) {
                /* Alt+Enter toggles fullscreen (moved here from fast3d's
                 * render-thread pump; this thread owns the window). */
                if (wmAPI && wmAPI->set_fullscreen && wmAPI->get_fullscreen_state) {
                    wmAPI->set_fullscreen(!wmAPI->get_fullscreen_state());
                }
            } else if (ev.key.keysym.sym == SDLK_F12 && !ev.key.repeat) {
                screenshotReq = 1;
            } else if (ev.key.keysym.sym == SDLK_F11 && !ev.key.repeat && getenv("GE_BURSTCAPTURE")) {
                SDL_AtomicSet(&s_burstReq, 1);   /* D1187 */
            } else if (ev.key.keysym.sym == SDLK_F10 && !ev.key.repeat) {
                /* F10: port-layer options overlay (the one PC options UI). */
                optionsOverlayToggle();
            } else if (ev.key.keysym.sym == SDLK_ESCAPE && !ev.key.repeat) {
                /* Overlay open: ESC backs out of a category, then closes (swallowed). Otherwise
                 * WI-1: in click-to-lock mode ESC frees the captured cursor
                 * (and is swallowed); else it falls through to input.c where
                 * it feeds the N64 B button (D145). */
                if (optionsOverlayIsOpen()) {
                    optionsOverlayBack();
                } else {
                    inputReleaseCapture();
                }
            }
            break;
#ifdef GE_ONLINE
        case SDL_TEXTINPUT:   /* D1067: the Online page's text editor (netmenu.c) */
            netmenuEditText(ev.text.text);
            break;
#endif
        case SDL_MOUSEBUTTONDOWN:
            if (optionsBindingMouseDown(&ev.button)) break;
            /* WI-1: a click in the window (re)locks the cursor in
             * click-to-lock mode; a no-op otherwise. */
            if (!optionsOverlayIsOpen() && !optionsBindingCaptureActive()) {
                inputNotifyClick();
            }
            break;
        case SDL_MOUSEWHEEL:
            if (optionsBindingCaptureActive()) break;
            if (optionsOverlayIsOpen()) {
                optionsOverlayScroll(ev.wheel.y);   /* move the selection */
            } else {
                inputPostWheel(ev.wheel.y);   /* weapon cycle */
            }
            break;
        case SDL_CONTROLLERDEVICEADDED:
        case SDL_CONTROLLERDEVICEREMOVED:
            inputRequestRescan();   /* D450: the rescan runs on the pad-reading thread */
            break;
        case SDL_WINDOWEVENT:
            if (ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                videoRequestQuit("window closed");
            } else if (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                gfx_sdl_update_cached_size();
            } else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                inputSetMouseGrab(0);   /* free the cursor when alt-tabbed away */
                portPresentFocusChanged(0);   /* D974: re-measure present pacing */
            } else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                inputSetMouseGrab(1);
                portPresentFocusChanged(1);   /* D974: + re-assert the D961 timer/power state */
            }
            break;
        default:
            break;
        }
    }

    /* D550: static title bar -- the "GoldenEye 007 - NN fps" per-second
     * refresh used to live here (maintainer request 2026-10-17). */

    /* D287: apply anything the events above (click-to-lock, focus) queued. */
    inputApplyMouseRequests();
}

/* D416: split-screen viewports are sub-rects; tell fast3d so its safe-area
 * crop stays off. Called before every gfx_run (scheduler + videoSubmitCommands). */
void videoSyncSplitScreen(void)
{
    {
        extern s32 getPlayerCount(void);
        extern s32 lvlGetCurrentStageToLoad(void);
        static int lastSplit = -1;
        int split = getPlayerCount() >= 2 && lvlGetCurrentStageToLoad() != LEVELID_TITLE;
        if (split != lastSplit) { sysLogPrintf(LOG_NOTE, "D416 split=%d players=%d stage=%d", split, (int)getPlayerCount(), (int)lvlGetCurrentStageToLoad()); lastSplit = split; }
        {   /* D1194: mark every stage change, so a level-start hitch can be found in the log */
            static int lastStage = -2;
            const int st = (int)lvlGetCurrentStageToLoad();
            if (st != lastStage) {
                extern int portFramesRendered(void);
                extern void portInterpLogRearmOnStage(void);
                sysLogPrintf(LOG_NOTE, "STAGE %d at frame %d", st, portFramesRendered());
                portInterpLogRearmOnStage();
                lastStage = st;
            }
        }
        gfx_set_split_screen(split);
    }
}

void videoSubmitCommands(Gfx *cmds)
{
    if (!initDone) {
        return;
    }
    videoSyncSplitScreen();
    gfx_run(cmds);
}

/* Runs from gfx_sdl_swap_buffers_begin with the composited frame still in the
 * back buffer, just before SDL_GL_SwapWindow. Reading the back buffer after
 * the swap is undefined on buffer-exchange drivers (Mesa/WSLg) -> black. */
static void videoPreSwapCapture(void)
{
    {   /* D1187: GE_BURSTCAPTURE (see s_burstReq) */
        static int left = 0, idx = 0, burst = 0, n = -1;
        if (n < 0) { const char *e = getenv("GE_BURSTCAPTURE"); n = e ? (atoi(e) > 0 ? atoi(e) : 12) : 0; }
        if (n > 0 && SDL_AtomicSet(&s_burstReq, 0) && left == 0) {
            left = n; idx = 0; burst++;
            GE_MKDIR("ppm");
            sysLogPrintf(LOG_NOTE, "D1187 burst %d: capturing %d presents", burst, n);
        }
        if (left > 0) {
            char path[128];
            snprintf(path, sizeof(path), "ppm/burst_%02d_%02d.ppm", burst, idx++);
            gfx_opengl_dump_bound_fbo((uint32_t)gfx_current_window_dimensions.width,
                                      (uint32_t)gfx_current_window_dimensions.height, path);
            left--;
        }
    }
    /* GE_PCDUMP="first-last" / "first-last:step" -> ./ppm/frame_NNNNNN.ppm.
     * Also honours [Debug] FrameDump in ge007.ini (env var wins). */
    const char *pcdump = configGetFrameDump();
    if (pcdump) {
        static int lo = -1, hi = 0, step = 1;
        if (lo < 0) {
            const char *v = pcdump;
            lo = 1; hi = 0x7fffffff; step = 1;
            sscanf(v, "%d-%d:%d", &lo, &hi, &step);
            if (sscanf(v, "%d-%d", &lo, &hi) != 2)
                hi = 0x7fffffff;
            GE_MKDIR("ppm");
        }
        const int fr = (int)frames + s_dumpBias;   /* D578 */
        if (fr >= lo && fr <= hi && (fr - lo) % step == 0) {
            char path[128];
            static int perPresent = -1;   /* D578 dev: every present, not the last per frame */
            if (perPresent < 0) perPresent = getenv("GE_PCDUMP_PRESENTS") != NULL;
            if (perPresent && s_dumpSlot >= 0) {
                /* D1188: a running present number + the game moment the slot
                 * shows (sim us), so a steady turn's images can be checked
                 * against the time they stand for. */
                extern double portInterpSlotSim(int k);
                static unsigned presentNo = 0;
                snprintf(path, sizeof(path), "ppm/present_%05u_sim%.0f.ppm", presentNo++, portInterpSlotSim(s_dumpSlot));
            }
            else
                snprintf(path, sizeof(path), "ppm/frame_%06d.ppm", fr);
            gfx_opengl_dump_bound_fbo((uint32_t)gfx_current_window_dimensions.width,
                                      (uint32_t)gfx_current_window_dimensions.height, path);   /* D447: whole window, bars included */
        }
    }

    {   /* D1004: GE_SHOTFRAME=n - an F12 screenshot (and its camera line) at frame n, for scripted runs */
        static int shotFrame = -2;
        if (shotFrame == -2) {
            const char *e = getenv("GE_SHOTFRAME");
            shotFrame = e && *e ? atoi(e) : -1;
        }
        if (shotFrame >= 0 && (int)frames + s_dumpBias == shotFrame)
            screenshotReq = 1;
    }

    if (screenshotReq) {
        screenshotReq = 0;
        static int shotNum = 0;
        char path[260];
        /* D1004: PNG in screenshots/, numbered past the ones already there (a
         * new session used to overwrite shot_000), with the camera that
         * reproduces it (GE_CAMVIEW, port/src/camview.c) in the log */
        GE_MKDIR("screenshots");
        if (s_shotPath[0]) {   /* D1031: the harness's named shot */
            extern void portSpotShotDone(int ok);
            snprintf(path, sizeof(path), "%s", s_shotPath);
            s_shotPath[0] = 0;
            portSpotShotDone(gfx_opengl_dump_bound_fbo((uint32_t)gfx_current_window_dimensions.width,
                                                       (uint32_t)gfx_current_window_dimensions.height, path));
            return;
        }
        for (;;) {
            FILE *probe;
            snprintf(path, sizeof(path), "screenshots/shot_%03d.png", shotNum++);
            if ((probe = fopen(path, "rb")) == NULL || shotNum > 9999) {
                if (probe) fclose(probe);
                break;
            }
            fclose(probe);
        }
        if (gfx_opengl_dump_bound_fbo((uint32_t)gfx_current_window_dimensions.width,
                                      (uint32_t)gfx_current_window_dimensions.height, path)) {
            extern void portCamViewDescribe(char *out, size_t n);
            char cam[192];
            portCamViewDescribe(cam, sizeof(cam));
            sysLogPrintf(LOG_INFO, "video: screenshot -> %s%s%s", path, cam[0] ? "; " : "", cam);
        } else {
            sysLogPrintf(LOG_WARNING, "video: screenshot failed");
        }
    }
}

/* D1031: port/src/spotcheck.c asks for a screenshot at a named path (taken at the end of the next video frame) */
void videoShotTo(const char *path)
{
    snprintf(s_shotPath, sizeof(s_shotPath), "%s", path);
    screenshotReq = 1;
}

void videoEndFrame(void)
{
    if (!initDone) {
        return;
    }
    gfx_end_frame();

    /* D344: the frame (and its swap) is done. Park here on a quit request, so
     * the host never exits under an in-flight frame. GE_QUITFRAME=<n> is the
     * harness's clean self-quit (replaces `timeout` kills). */
    if (s_quitFrame == -1) {
        const char *q = getenv("GE_QUITFRAME");
        s_quitFrame = (q && atoi(q) > 0) ? atoi(q) : 0;
    }
    if (s_quitFrame > 0 && frames + 1 >= (u32)s_quitFrame) {
        videoRequestQuit("GE_QUITFRAME");
    }
    if (SDL_AtomicGet(&s_quitReq)) {
        videoRenderPark();
    }
    SDL_AtomicSet(&s_inFrame, 0);

    ++frames;
    if (!SDL_AtomicGet(&s_interpHzAtomic)) {
        ++fpsNumFrames;   /* D578: with interpolation, presents are counted */
    }

    double now = wmAPI->get_time();
    if (fpsWindowStart == 0.0) {
        fpsWindowStart = now;
    }
    if (now - fpsWindowStart >= 1.0) {
        vidAvgFPS = (float)(fpsNumFrames / (now - fpsWindowStart));
        fpsNumFrames = 0;
        fpsWindowStart = now;
        {
            static int s_perfOn = -1;   /* D578: per-second present rate for stress sweeps */
            if (s_perfOn < 0) s_perfOn = getenv("GE_PERFSTAT") != NULL;
            if (s_perfOn) fprintf(stderr, "PERFSTAT presents=%.1f/s frame=%u\n", vidAvgFPS, (unsigned)frames);
        }
    }
}

float videoGetFPS(void)
{
    return vidAvgFPS;
}

/*
 * Snapshot the current window geometry into the [Window] / [Video] config
 * vars so the next configSave() persists it. Called from main.c's atexit
 * handler (runs on the host thread, which owns the window). A maximized or
 * fullscreen window keeps its last restored size/pos on disk; only the
 * flag is updated.
 */
void videoSaveWindowState(void)
{
    if (!initDone || !wmAPI || s_winRectEnv) {
        return;
    }

    int32_t fs = wmAPI->get_fullscreen_state ? wmAPI->get_fullscreen_state() : 0;
    int32_t mx = wmAPI->get_maximized_state ? wmAPI->get_maximized_state() : 0;
    cfgFullscreen = fs ? 1 : 0;
    cfgWinMax = mx ? 1 : 0;

    if (!fs && !mx && wmAPI->get_dimensions) {
        uint32_t w = 0, h = 0;
        int32_t x = 0, y = 0;
        wmAPI->get_dimensions(&w, &h, &x, &y);
        if (w > 0 && h > 0) {
            cfgWinW = (int)w;
            cfgWinH = (int)h;
            cfgWinX = x < 0 ? 0 : x;
            cfgWinY = y < 0 ? 0 : y;
        }
    }
}

void videoUpdateNativeResolution(s32 w, s32 h)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    gfx_current_native_viewport.width = w;
    gfx_current_native_viewport.height = h;
    gfx_current_native_aspect = (float)w / (float)h;
}

extern u32 osTvType;   /* port/src/libultra.c; 0 = PAL, 1 = NTSC, 2 = MPAL (60 Hz) */
int videoIsPal(void) { return osTvType == 0; }

/* D957 Q18: gamescope / Steam Deck Game Mode detection, shared with gfx_pc.cpp. */
int videoIsGamescope(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *gs = getenv("GAMESCOPE_WAYLAND_DISPLAY");
        const char *sd = getenv("SteamDeck");
        cached = ((gs && *gs) || (sd && !strcmp(sd, "1"))) ? 1 : 0;
    }
    return cached;
}

u32 videoGetFrameCount(void)   { return frames; }
s32 videoGetNativeWidth(void)  { return gfx_current_native_viewport.width; }
s32 videoGetNativeHeight(void) { return gfx_current_native_viewport.height; }

s32 videoCreateFramebuffer(u32 w, u32 h, s32 upscale, s32 autoresize)
{
    return gfx_create_framebuffer(w, h, upscale, autoresize);
}

void videoCopyFramebuffer(s32 dst, s32 src, s32 left, s32 top)
{
    /* assume immediate copies always read the front buffer */
    gfx_copy_framebuffer(dst, src, left, top, false);
}

void videoResetTextureCache(void)
{
    gfx_texture_cache_clear();
}
