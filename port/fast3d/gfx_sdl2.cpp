#include <stdio.h>
#include <SDL.h>
#include <time.h>

#include "platform.h"
#include "system.h"

#include "gfx_window_manager_api.h"
#include "gfx_screen_config.h"
#include "input.h"
#include "ge007_icon.h"
#if defined(__APPLE__)
#include <OpenGL/OpenGL.h>   /* D952: CGL swap interval */
#endif
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>   /* D1188: exact refresh (DisplayConfig) */
#include <SDL_syswm.h>
#endif

extern "C" void videoRequestQuit(const char *why);   // port/src/video.c (D344)
extern "C" void inputRequestRescan(void);   // port/src/input.c (D450)
extern "C" void portPresentFocusChanged(int gained);   // port/src/libultra.c (D974)
extern "C" int portOwnsPresentationCadence(void);   // port/src/video.c (D1133)

static SDL_Window* wnd;
static SDL_GLContext ctx;
static SDL_Renderer* renderer;
static int sdl_to_lus_table[512];
static bool vsync_enabled = true;

/* D952: macOS swap interval through CGL, not SDL. SDL3's Cocoa GL VSync makes
 * SDL_GL_SwapWindow wait, with no timeout, for a tick from the CVDisplayLink it
 * starts when the context is created. On some first launches of a never-seen
 * binary that display link never starts (no CVDisplayLink thread in the hung
 * process), so the first swap blocks forever: no frame, a black window. SDL's
 * own interval stays 0 (its swap never waits) and CGL's kCGLCPSwapInterval does
 * the VSync inside flushBuffer, as SDL2 did on macOS. Must be called with the
 * context current (both callers are: init on the host thread, live config on
 * the render thread). */
#if defined(__APPLE__)
static int s_cglSwapInterval = 0;
static bool gfx_sdl_apply_swap_interval(int interval) {
    SDL_GL_SetSwapInterval(0);
    CGLContextObj cgl = CGLGetCurrentContext();
    GLint v = interval ? 1 : 0;
    if (!cgl || CGLSetParameter(cgl, kCGLCPSwapInterval, &v) != kCGLNoError) {
        return false;
    }
    s_cglSwapInterval = v;
    {
        GLint back = -1;
        CGLGetParameter(cgl, kCGLCPSwapInterval, &back);
        sysLogPrintf(LOG_INFO, "SDL: swap interval %d via CGL (read back %d)", (int)v, (int)back);
    }
    return true;
}
#endif
// OTRTODO: These are redundant. Info can be queried from SDL.
static int window_width = DESIRED_SCREEN_WIDTH;
static int window_height = DESIRED_SCREEN_HEIGHT;
static uint32_t fullscreen_flag = SDL_WINDOW_FULLSCREEN_DESKTOP;
static bool fullscreen_state;
static bool maximized_state;
static bool is_running = true;
static void (*on_fullscreen_changed_callback)(bool is_now_fullscreen);

// GE port: exactly one clock may pace a presented frame. Until ## D1132 this
// comment claimed the kernel's vsync tick always owns pacing and fast3d's
// busy-wait sync was therefore "disabled"; that was only true for the
// interpolated path (videoApplyFpsCap sets target_fps = 0 there). On the exact
// (FpsCap <= sim rate) path target_fps was the sim rate and BOTH accumulators
// ran, free-running 1.5 us apart, with sync_framerate_with_timer()'s late
// re-anchor (previous_time = t, no back-fill) feeding the D600 tick lock's own
// nudges back into its sensor (docs/porting-notes.md §D91 Tell 3).
// The selection is now explicit: portOwnsPresentationCadence() (port/src/video.c)
// is true when the kernel tick is the sole pacer -- VSync on (the swap blocks on
// a vblank) and the retrace tick is paced (not GE_NOTICKLOCK / GE_DETERM) and no
// present rate below the sim rate was asked for. Where it is false the swap does
// not block or the tick is deliberately unpaced, so this limiter is the only
// per-frame pacer there is and it stays engaged.
static int target_fps = 0;
static uint64_t previous_time;
static uint64_t qpc_freq;

#define FRAME_INTERVAL_US_NUMERATOR 1000000
#define FRAME_INTERVAL_US_DENOMINATOR (target_fps)

static int32_t gfx_sdl_get_maximized_state(void) {
    return (int32_t)maximized_state;
}

static int32_t gfx_sdl_get_fullscreen_state(void) {
    return (int32_t)fullscreen_state;
}

static int32_t gfx_sdl_get_fullscreen_flag_mode(void) {
    return fullscreen_flag == SDL_WINDOW_FULLSCREEN_DESKTOP ? 0 : 1;
}

static void gfx_sdl_set_fullscreen_flag(int32_t mode) {
    switch (mode) {
        case 0: {
            fullscreen_flag = SDL_WINDOW_FULLSCREEN_DESKTOP;
        } break;
        case 1: {
            fullscreen_flag = SDL_WINDOW_FULLSCREEN;
        } break;
    }
}

/* D639: set once a resolution is picked explicitly (gfx_sdl_set_closest_resolution). */
static bool exclusive_mode_chosen = false;

static void set_fullscreen(bool on, bool call_callback) {
    fullscreen_state = on;
    /* D639: exclusive fullscreen switches the monitor to the window's display
     * mode; with none set, SDL derives it from the current WINDOW size, so a
     * 1440x1080 window asked the monitor for ~1440x1080 instead of its desktop
     * resolution (seen with NVIDIA "OpenGL present method = Prefer native").
     * Unless a resolution was picked explicitly, use the desktop mode of the
     * display the window is on. */
    if (on && fullscreen_flag == SDL_WINDOW_FULLSCREEN && !exclusive_mode_chosen) {
        SDL_DisplayMode dm;
        const int disp = SDL_GetWindowDisplayIndex(wnd);
        if (SDL_GetDesktopDisplayMode(disp >= 0 ? disp : 0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
            SDL_SetWindowDisplayMode(wnd, &dm);
        }
    }
    SDL_SetWindowFullscreen(wnd, on ? fullscreen_flag : 0);
    if (call_callback && on_fullscreen_changed_callback) {
        on_fullscreen_changed_callback(on);
    }
}

static void set_maximize_window(bool on) {
	maximized_state = on;
	if (on) {
		SDL_MaximizeWindow(wnd);
	} else {
		SDL_RestoreWindow (wnd);
	}
}

static void gfx_sdl_get_active_window_refresh_rate(uint32_t* refresh_rate) {
    int display_in_use = SDL_GetWindowDisplayIndex(wnd);

    SDL_DisplayMode mode;
    SDL_GetCurrentDisplayMode(display_in_use, &mode);
    *refresh_rate = mode.refresh_rate;
}

// D581 (#151): SDL lists the OS primary display first (X11 RandR primary,
// Windows MONITORINFOF_PRIMARY, macOS main display), so display 0 IS the
// primary. The original bug was centring with display 0's size as absolute
// coordinates, ignoring its position; callers now use its global bounds.
// Not "the display containing (0,0)": on X11 the primary can sit right of a
// secondary at the origin (the #151 layout; verified on KDE X11, 2026-10-13).
static int primary_display_index() {
    return 0;
}

static void gfx_sdl_init(const struct GfxWindowInitSettings *set) {
    window_width = set->width;
    window_height = set->height;

#ifdef SDL_HINT_VIDEO_HIGHDPI_DISABLED
    if (!set->allow_hidpi) {
        // HiDPI control, if available
        SDL_SetHint(SDL_HINT_VIDEO_HIGHDPI_DISABLED, "1");
    }
#endif
#if defined(_WIN32) && defined(SDL_HINT_WINDOWS_DPI_AWARENESS)   /* PD used PLATFORM_WIN32, never defined here */
    // Always declare per-monitor DPI awareness on Windows so the window and
    // fullscreen surfaces are 1:1 with physical pixels. Without it, a scaled
    // display (e.g. 3840x2160 at 125%) hands the game a 3072x1728 surface and
    // stretches it (soft picture) -- this used to be set only when HiDPI was
    // disabled. Width/Height in the ini are physical pixels either way.
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif

    // D566: the port never takes text input, so never ask for an on-screen
    // keyboard (Steam Deck Game Mode popped one at every launch). Literal
    // hint name: older SDL2 headers lack the macro; unknown hints are ignored.
    SDL_SetHint("SDL_ENABLE_SCREEN_KEYBOARD", "0");

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        sysFatalError("Could not init SDL:\n%s", SDL_GetError());
    }

    // Auto window size: a width/height <= 0 means "pick a sensible default from
    // the desktop" rather than the 640x480 native res. Fit a 4:3 window into
    // ~85% of the primary desktop -- big enough to actually judge mouse/menu
    // behaviour, and 4:3 so the pointer maps onto the render with no letterbox.
    if (window_width <= 0 || window_height <= 0) {
        SDL_DisplayMode dm;
        if (SDL_GetDesktopDisplayMode(primary_display_index(), &dm) == 0 && dm.w > 0 && dm.h > 0) {
            int maxw = (int)(dm.w * 0.85);
            int maxh = (int)(dm.h * 0.85);
            if (maxw * 3 > maxh * 4) { window_height = maxh; window_width = maxh * 4 / 3; }
            else                     { window_width = maxw; window_height = maxw * 3 / 4; }
        }
        if (window_width < 640 || window_height < 480) { window_width = 640; window_height = 480; }
        sysLogPrintf(LOG_INFO, "SDL: auto window size %dx%d", window_width, window_height);
    }

    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    if (sysArgCheck("--debug-gl")) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
    }

    int posX = set->x;
    int posY = set->y;
    int display_in_use = SDL_GetWindowDisplayIndex(wnd);
    if (display_in_use < 0) { // Fallback to default if out of bounds
        posX = SDL_WINDOWPOS_UNDEFINED;
        posY = SDL_WINDOWPOS_UNDEFINED;
    }

    if (set->centered) {
        // centre on the primary display, in global desktop coordinates
        SDL_Rect b = { 0, 0, 0, 0 };
        if (SDL_GetDisplayBounds(primary_display_index(), &b) != 0 || b.w <= 0 || b.h <= 0) {
            SDL_DisplayMode mode = {};
            SDL_GetCurrentDisplayMode(0, &mode);
            b.x = 0; b.y = 0; b.w = mode.w; b.h = mode.h;
        }
        posX = b.x + b.w / 2 - window_width / 2;
        posY = b.y + b.h / 2 - window_height / 2;
    }

    if (set->fullscreen_is_exclusive) {
        fullscreen_flag = SDL_WINDOW_FULLSCREEN;
    }

    // we will unhide the window once the GL context is successfully created
    Uint32 flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL;

    // if fullscreen was requested, start the window in fullscreen right away
    if (set->fullscreen) {
        flags |= fullscreen_flag;
        fullscreen_state = true;
    }

    if (set->maximized) {
        flags |= SDL_WINDOW_MAXIMIZED;
        maximized_state = true;
    }

#ifdef SDL_WINDOW_ALLOW_HIGHDPI
    if (set->allow_hidpi) {
        flags |= SDL_WINDOW_ALLOW_HIGHDPI;
    }
#endif

    // ideally we need 3.0 compat
    // if that doesn't work, try 3.2 core in case we're on mac, 2.1 compat as a last resort
    static u32 glver[][3] = {
        { 0, 0, 0                                    }, // for command line override
        { 3, 0, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY }, // 3.0: default, has all the features required
        { 4, 1, SDL_GL_CONTEXT_PROFILE_CORE          }, // 4.1core: macs only have core profile and this is the latest
        { 3, 2, SDL_GL_CONTEXT_PROFILE_CORE          }, // 3.2core: older macs will only have this at best
        { 3, 0, SDL_GL_CONTEXT_PROFILE_ES            }, // es3: don't really support ES properly, but we can try
        { 2, 1, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY }, // 2.1: absolute last resort, will still require GLSL130 as an extension
    };

    u32 verstart = 1;
    const u32 verend = sizeof(glver) / sizeof(*glver);
    const char *verstr = sysArgGetString("--gl-version");
    if (verstr && *verstr) {
        // user override
        glver[0][2] = strstr(verstr, "core") ? SDL_GL_CONTEXT_PROFILE_CORE :
            (strstr(verstr, "es") ? SDL_GL_CONTEXT_PROFILE_ES :
            SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
        sscanf(verstr, "%d.%d", &glver[0][0], &glver[0][1]);
        if (glver[0][0] >= 1 && glver[0][0] <= 4 && glver[0][1] < 9) {
            verstart = 0;
        }
    }

    ctx = NULL;
    u32 vmin = 0, vmaj = 0, vprof = SDL_GL_CONTEXT_PROFILE_COMPATIBILITY;
    const char *vprofstr = "";
    for (u32 i = verstart; i < verend && !ctx; ++i) {
        vmaj = glver[i][0];
        vmin = glver[i][1];
        vprof = glver[i][2];
        vprofstr = (vprof == SDL_GL_CONTEXT_PROFILE_CORE ? "core" :
            (vprof == SDL_GL_CONTEXT_PROFILE_ES ? "es" : ""));

        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, vmaj);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, vmin);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, vprof);

        wnd = SDL_CreateWindow(set->title, posX, posY, window_width, window_height, flags);
        if (!wnd) {
            sysLogPrintf(LOG_WARNING, "SDL: could not open SDL window for GL%d.%d%s:\n%s", vmaj, vmin, vprofstr, SDL_GetError());
            continue;
        }

        ctx = SDL_GL_CreateContext(wnd);
        if (!ctx) {
            sysLogPrintf(LOG_WARNING, "SDL: could not create GL%d.%d%s context: %s", vmaj, vmin, vprofstr, SDL_GetError());
            SDL_DestroyWindow(wnd);
            wnd = nullptr;
        }
    }

    if (!wnd || !ctx) {
        sysFatalError("Could not open SDL window with an OpenGL context of any supported version:\n%s", SDL_GetError());
    } else {
        sysLogPrintf(LOG_NOTE, "SDL: created GL%d.%d%s context", vmaj, vmin, vprofstr);
    }

    SDL_GL_MakeCurrent(wnd, ctx);
#if defined(__APPLE__)
    gfx_sdl_apply_swap_interval(1);   /* D952 */
#else
    SDL_GL_SetSwapInterval(1);
#endif

    // D550: window / taskbar icon = the project mark (generated by
    // tools_pc/make_icon.py into ge007_icon.h; R,G,B,A byte order per
    // pixel, portable -- packed here against the surface's masks).
    {
        const Uint32 rmask = 0x000000ff, gmask = 0x0000ff00,
                     bmask = 0x00ff0000, amask = 0xff000000;
        SDL_Surface *icon = SDL_CreateRGBSurface(
            0, GE007_ICON_SIZE, GE007_ICON_SIZE, 32, rmask, gmask, bmask, amask);
        if (icon) {
            for (int y = 0; y < GE007_ICON_SIZE; ++y) {
                for (int x = 0; x < GE007_ICON_SIZE; ++x) {
                    const uint8_t *p = ge007_icon_rgba[y][x];
                    // Shift each channel into its mask's byte lane before
                    // the & (an unshifted p[1] & 0x0000ff00 is always 0):
                    const Uint32 v = ((Uint32)p[0] & rmask) | ((Uint32)(p[1] << 8) & gmask) |
                                     ((Uint32)(p[2] << 16) & bmask) | ((Uint32)(p[3] << 24) & amask);
                    *(Uint32 *)((Uint8 *)icon->pixels + y * icon->pitch + x * 4) = v;
                }
            }
            SDL_SetWindowIcon(wnd, icon);
            SDL_FreeSurface(icon);
        } else {
            sysLogPrintf(LOG_NOTE, "SDL: could not create the window icon surface: %s", SDL_GetError());
        }
    }

    /* D1184: a window CREATED exclusive-fullscreen (Fullscreen = 1 and
     * FullscreenMode = 1 at boot) skipped D639's desktop-mode pick in
     * set_fullscreen(), so SDL switched the monitor to the window size
     * (1600x900 on a 3840x2160 panel). The mode is applied when the hidden
     * window is shown, so set it here first. */
    if (fullscreen_state && fullscreen_flag == SDL_WINDOW_FULLSCREEN && !exclusive_mode_chosen) {
        SDL_DisplayMode dm;
        const int disp = SDL_GetWindowDisplayIndex(wnd);
        if (SDL_GetDesktopDisplayMode(disp >= 0 ? disp : 0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
            SDL_SetWindowDisplayMode(wnd, &dm);
        }
    }
    SDL_ShowWindow(wnd);
    // D566: SDL2 starts with text input enabled; with it on, Steam's Game Mode
    // treats the window as wanting its virtual keyboard. Keys still arrive as
    // SDL_KEYDOWN (bindings, menus), which is all the port reads.
    SDL_StopTextInput();

    qpc_freq = SDL_GetPerformanceFrequency();
}

static void gfx_sdl_close(void) {
    is_running = false;
}

static void gfx_sdl_set_fullscreen_changed_callback(void (*on_fullscreen_changed)(bool is_now_fullscreen)) {
    on_fullscreen_changed_callback = on_fullscreen_changed;
}

static void gfx_sdl_set_fullscreen(bool enable) {
    set_fullscreen(enable, true);
}

static void gfx_sdl_set_fullscreen_exclusive(bool enable) {
    const uint32_t newflag = enable ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_FULLSCREEN_DESKTOP;
    if (fullscreen_flag != newflag) {
        fullscreen_flag = newflag;
        // reset fullscreen to take new value into account if it already is in fullscreen
        if (fullscreen_state) {
            fullscreen_state = false;
            set_fullscreen(enable, true);
        }
    }
}

static void gfx_sdl_set_maximize_window(bool enable) {
    set_maximize_window(enable);
}

static void gfx_sdl_set_cursor_visibility(bool visible) {
    if (visible) {
        SDL_ShowCursor(SDL_ENABLE);
    } else {
        SDL_ShowCursor(SDL_DISABLE);
    }
}

static void get_centered_positions_native(int32_t width, int32_t height, int32_t *posX, int32_t *posY) {
    const int disp_idx = SDL_GetWindowDisplayIndex(wnd);
    SDL_DisplayMode mode = {};
    SDL_GetDesktopDisplayMode(disp_idx, &mode);
    SDL_Rect b = { 0, 0, 0, 0 };   /* D581: the display's desktop offset */
    if (disp_idx < 0 || SDL_GetDisplayBounds(disp_idx, &b) != 0) { b.x = 0; b.y = 0; }
    *posX = b.x + mode.w / 2 - width / 2;
    *posY = b.y + mode.h / 2 - height / 2;
}

static void gfx_sdl_get_centered_positions(int32_t width, int32_t height, int32_t *posX, int32_t *posY) {
    const int disp_idx = SDL_GetWindowDisplayIndex(wnd);
    /* D581: centre on the window's display in global coordinates (its bounds
     * carry the desktop offset; the mode size alone lands on the leftmost). */
    SDL_Rect b = { 0, 0, 0, 0 };
    if (disp_idx < 0 || SDL_GetDisplayBounds(disp_idx, &b) != 0 || b.w <= 0 || b.h <= 0) {
        SDL_DisplayMode mode = {};
        SDL_GetCurrentDisplayMode(disp_idx < 0 ? 0 : disp_idx, &mode);
        b.x = 0; b.y = 0; b.w = mode.w; b.h = mode.h;
    }
    *posX = b.x + b.w / 2 - width / 2;
    *posY = b.y + b.h / 2 - height / 2;
}

static void gfx_sdl_set_closest_resolution(int32_t width, int32_t height, bool should_center) {
    const SDL_DisplayMode mode = {.w = width, .h = height};
    const int disp_idx = SDL_GetWindowDisplayIndex(wnd);
    SDL_DisplayMode closest = {};
    if (SDL_GetClosestDisplayMode(disp_idx, &mode, &closest)) {
        exclusive_mode_chosen = true;   /* D639: an explicit pick wins over the desktop mode */
        SDL_SetWindowDisplayMode(wnd, &closest);
        SDL_SetWindowSize(wnd, closest.w, closest.h);
        if (should_center) {
            int32_t posX = 0;
            int32_t posY = 0;
            get_centered_positions_native(closest.w, closest.h, &posX, &posY);
            SDL_SetWindowPosition(wnd, posX, posY);
        }
    }
}

static void gfx_sdl_set_dimensions(uint32_t width, uint32_t height, int32_t posX, int32_t posY) {
    SDL_SetWindowSize(wnd, width, height);
    SDL_SetWindowPosition(wnd, posX, posY);
}

static void gfx_sdl_get_dimensions(uint32_t* width, uint32_t* height, int32_t* posX, int32_t* posY) {
    SDL_GL_GetDrawableSize(wnd, static_cast<int*>((void*)width), static_cast<int*>((void*)height));
    SDL_GetWindowPosition(wnd, static_cast<int*>(posX), static_cast<int*>(posY));
}

static void gfx_sdl_handle_events(void) {
#if defined(__APPLE__)
    /* AppKit requires event polling on the process main thread. The host
     * loop in videoPumpEvents owns the complete SDL queue, so the scheduler
     * render thread must not call SDL_PollEvent on macOS. */
    return;
#else
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
            case SDL_KEYDOWN:
                if (event.key.keysym.sym == SDLK_RETURN && (event.key.keysym.mod & KMOD_ALT)) {
                    // alt-enter received, switch fullscreen state
                    set_fullscreen(!fullscreen_state, true);
                } else if (event.key.keysym.sym == SDLK_F4 && (event.key.keysym.mod & KMOD_ALT)) {
                    // D145: Alt+F4 quits; bare ESC no longer does (it is the
                    // menu "back" key -- see port/src/video.c / input.c).
                    // D344: request, don't exit(): this is the render thread,
                    // mid-frame. It parks at the frame's end; the host exits.
                    videoRequestQuit("Alt+F4 (render pump)");
                } else if (event.key.keysym.sym == SDLK_ESCAPE && !event.key.repeat) {
                    // WI-1: this render-thread pump and port/src/video.c's
                    // host-thread pump both drain the same SDL queue, so either
                    // one can be the loop that dequeues a given ESC keydown.
                    // Handle it here too or click-to-lock's ESC-to-free races
                    // (and usually loses to this loop, which runs every frame).
                    inputReleaseCapture();
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                inputNotifyClick();   // WI-1: (re)lock in click-to-lock mode
                break;
            case SDL_MOUSEWHEEL:
                inputPostWheel(event.wheel.y);   // weapon cycle
                break;
            case SDL_CONTROLLERDEVICEADDED:     // D450: this pump and video.c's drain the same
            case SDL_CONTROLLERDEVICEREMOVED:   // SDL queue; request a rescan, never rescan here
                inputRequestRescan();
                break;
            case SDL_WINDOWEVENT:
                if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    SDL_GL_GetDrawableSize(wnd, &window_width, &window_height);
                    if (!fullscreen_state) {
                        maximized_state = SDL_GetWindowFlags(wnd) & SDL_WINDOW_MAXIMIZED ? true : false;
                    }
                } else if (event.window.event == SDL_WINDOWEVENT_CLOSE &&
                           event.window.windowID == SDL_GetWindowID(wnd)) {
                    // We listen specifically for main window close because closing main window
                    // on macOS does not trigger SDL_Quit.
                    videoRequestQuit("window closed (render pump)");   // D344
                } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    inputSetMouseGrab(0);   // free + show cursor on alt-tab (also handled by video.c's pump; whichever dequeues it)
                    portPresentFocusChanged(0);   // D974
                } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                    inputSetMouseGrab(1);
                    portPresentFocusChanged(1);   // D974
                }
                break;
            case SDL_QUIT:
                videoRequestQuit("quit event (render pump)");   // D344
                break;
        }
    }
#endif
}

/* The window/context are created on the host main thread, but the game's
 * scheduler thread (shedThread) does all rendering. Make the context current
 * there before each frame. extern "C": called from C (port/src/video.c). */
extern "C" void gfx_sdl_make_context_current(void) {
    if (wnd && ctx) {
        /* Note: SDL2's MakeCurrent return value is unreliable on this MinGW
         * toolchain (ABI artifact), so we don't branch on it. A genuine bind
         * failure will surface later as a GL call returning nothing / shader
         * compile failure, which is far louder. */
        SDL_GL_MakeCurrent(wnd, ctx);
    }
}

/* D344: called on the render thread when a quit was requested, at a frame
 * boundary: wait for the GPU to drain everything this process queued, then
 * unbind the context, so process teardown never lands inside the driver. */
extern "C" void gfx_sdl_park_for_exit(void) {
    if (ctx && SDL_GL_GetCurrentContext() == ctx) {
        typedef void (SDLCALL *FinishFn)(void);   // = APIENTRY on Windows
        FinishFn finish = (FinishFn)SDL_GL_GetProcAddress("glFinish");
        if (finish) {
            finish();
        }
        SDL_GL_MakeCurrent(NULL, NULL);
    }
}

/* D632: host thread, at exit, after the render thread has parked (context
 * unbound everywhere, GPU drained by gfx_sdl_park_for_exit). Delete the GL
 * context and the window while the process is still alive, so the driver
 * retires its hardware queues through the normal path. Left alone, they are
 * destroyed by the kernel inside process teardown (DXGPROCESS::Destroy ->
 * DXGCONTEXT::DestroyContext -> VidSchTerminateHwQueue), which is exactly
 * where the 0x119 bugcheck of 2026-10-10 fired (minidump, HAGS on). */
extern "C" void gfx_sdl_teardown_for_exit(void) {
    if (ctx) {
        SDL_GL_MakeCurrent(NULL, NULL);   // host never holds it after init; harmless
        SDL_GL_DeleteContext(ctx);
        ctx = NULL;
    }
    if (wnd) {
        SDL_DestroyWindow(wnd);
        wnd = NULL;
    }
}

/* Release the GL context from the calling (host main) thread. WGL only allows
 * a context to be current on one thread at a time, and while another thread
 * still holds it, wglMakeContextCurrent fails with "The requested resource is
 * in use" (SDL2 reports this via SDL_GetError). The host thread must release
 * after init so the game's scheduler thread can bind it per frame. */
extern "C" void gfx_sdl_release_context(void) {
    if (ctx) {
        SDL_GL_MakeCurrent(NULL, NULL);
    }
}

/* The host thread owns SDL event pumping (see videoPumpEvents); when it sees
 * a window resize it calls this to refresh the cached drawable size that
 * fast3d uses for scaling. */
/* D578: refresh rate of the window's display, polled on the host thread
 * (SDL video calls belong there) and read by the render thread. 0 = unknown. */
static SDL_atomic_t s_refresh_hz;
/* D1188: the same rate in mHz where the OS gives it exactly (Windows reports
 * the mode as a fraction: 120/1 vs 120000/1001, which SDL rounds to a whole
 * number). 0 = not known exactly (other platforms for now). */
static SDL_atomic_t s_refresh_mhz;
static SDL_atomic_t s_refresh_vtotal;   /* D1188: lines per refresh incl. blanking; 0 = unknown */

static int exact_refresh_mhz(int hz) {
#if defined(_WIN32)
    SDL_AtomicSet(&s_refresh_vtotal, 0);   /* D1213: no stale line count if no path matches */
    SDL_SysWMinfo wi;
    SDL_VERSION(&wi.version);
    if (wnd == nullptr || !SDL_GetWindowWMInfo(wnd, &wi)) {
        return 0;
    }
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    const HMONITOR mon = MonitorFromWindow(wi.info.win.window, MONITOR_DEFAULTTONEAREST);
    if (mon == nullptr || !GetMonitorInfoW(mon, (MONITORINFO*)&mi)) {
        return 0;
    }
    UINT32 np = 0, nm = 0;
    static DISPLAYCONFIG_PATH_INFO paths[32];
    static DISPLAYCONFIG_MODE_INFO modes[64];
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || np > 32 || nm > 64 ||
        QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, nullptr) != ERROR_SUCCESS) {
        return 0;
    }
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
        sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sn.header.size = sizeof(sn);
        sn.header.adapterId = paths[i].sourceInfo.adapterId;
        sn.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS || wcscmp(sn.viewGdiDeviceName, mi.szDevice) != 0) {
            continue;
        }
        const DISPLAYCONFIG_RATIONAL r = paths[i].targetInfo.refreshRate;
        if (r.Denominator == 0) {
            break;
        }
        {
            const UINT32 mi2 = paths[i].targetInfo.modeInfoIdx;
            SDL_AtomicSet(&s_refresh_vtotal, (mi2 < nm && modes[mi2].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET)
                                                 ? (int)modes[mi2].targetMode.targetVideoSignalInfo.totalSize.cy
                                                 : 0);
        }
        const int mhz = (int)(((uint64_t)r.Numerator * 1000u + r.Denominator / 2) / r.Denominator);
        /* Trust it only where it agrees with SDL's whole number. */
        if (hz <= 0 || (mhz > hz * 1000 - 2000 && mhz < hz * 1000 + 2000)) {
            return mhz;
        }
        break;
    }
#endif
    (void)hz;
    return 0;   /* not known exactly: the D1188 display-locked tick stays off */
}

#if defined(_WIN32)
/* D1188: the raster position of the window's display (D3DKMTGetScanLine, a
 * gdi32 export usable without privileges), so the render thread can tell a
 * VRR display (a flip starts a new scan at once: the raster is near the top
 * whenever a swap returns) from a fixed refresh (the raster is anywhere).
 * Opened on the host thread with the refresh query; read on the render thread. */
typedef struct { HDC hDc; UINT hAdapter; LUID AdapterLuid; UINT VidPnSourceId; } GeKmtOpenFromHdc;
typedef struct { UINT hAdapter; UINT VidPnSourceId; BOOLEAN InVerticalBlank; UINT ScanLine; } GeKmtGetScanLine;
typedef LONG(APIENTRY* GeKmtOpenFn)(GeKmtOpenFromHdc*);
typedef LONG(APIENTRY* GeKmtScanFn)(GeKmtGetScanLine*);
typedef struct { UINT hAdapter; } GeKmtCloseAdapter;
typedef LONG(APIENTRY* GeKmtCloseFn)(GeKmtCloseAdapter*);
static GeKmtScanFn s_kmtScan;
static GeKmtCloseFn s_kmtClose;   /* D1212: one adapter handle per mode change was never closed */
static SDL_atomic_t s_kmtAdapter, s_kmtSource;

static void scanline_open(void) {
    static GeKmtOpenFn openFn;
    static bool tried;
    if (!tried) {
        tried = true;
        HMODULE g = GetModuleHandleW(L"gdi32.dll");
        if (g != nullptr) {
            openFn = (GeKmtOpenFn)(void*)GetProcAddress(g, "D3DKMTOpenAdapterFromHdc");
            s_kmtScan = (GeKmtScanFn)(void*)GetProcAddress(g, "D3DKMTGetScanLine");
            s_kmtClose = (GeKmtCloseFn)(void*)GetProcAddress(g, "D3DKMTCloseAdapter");
        }
    }
    {
        /* hide it from the reader first; a scan on a closed handle only fails (-> -1) */
        const int old = SDL_AtomicSet(&s_kmtAdapter, 0);
        if (old != 0 && s_kmtClose != nullptr) {
            GeKmtCloseAdapter c = { (UINT)old };
            s_kmtClose(&c);
        }
    }
    SDL_SysWMinfo wi;
    SDL_VERSION(&wi.version);
    if (openFn == nullptr || s_kmtScan == nullptr || wnd == nullptr || !SDL_GetWindowWMInfo(wnd, &wi)) {
        return;
    }
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    const HMONITOR mon = MonitorFromWindow(wi.info.win.window, MONITOR_DEFAULTTONEAREST);
    if (mon == nullptr || !GetMonitorInfoW(mon, (MONITORINFO*)&mi)) {
        return;
    }
    const HDC dc = CreateDCW(mi.szDevice, mi.szDevice, nullptr, nullptr);
    if (dc == nullptr) {
        return;
    }
    GeKmtOpenFromHdc o = {};
    o.hDc = dc;
    if (openFn(&o) == 0) {
        SDL_AtomicSet(&s_kmtSource, (int)o.VidPnSourceId);
        SDL_AtomicSet(&s_kmtAdapter, (int)o.hAdapter);   /* last: the reader checks it */
    }
    DeleteDC(dc);
}
#endif

/* D1188: where the scanout is within the refresh, 0..1 over all lines
 * (active + blanking), or -1 where unknown. */
extern "C" float gfx_sdl_scanline_frac(void) {
#if defined(_WIN32)
    const int ad = SDL_AtomicGet(&s_kmtAdapter);
    const int h = SDL_AtomicGet(&s_refresh_vtotal);
    if (ad == 0 || h <= 0 || s_kmtScan == nullptr) {
        return -1.0f;
    }
    GeKmtGetScanLine q = {};
    q.hAdapter = (UINT)ad;
    q.VidPnSourceId = (UINT)SDL_AtomicGet(&s_kmtSource);
    if (s_kmtScan(&q) != 0) {
        return -1.0f;
    }
    return q.ScanLine < (UINT)h ? (float)q.ScanLine / (float)h : -1.0f;
#else
    return -1.0f;
#endif
}

extern "C" void gfx_sdl_poll_refresh_rate(void) {
    static int s_lastHz = -1;
    SDL_DisplayMode mode;
    const int idx = wnd ? SDL_GetWindowDisplayIndex(wnd) : -1;
    const int hz = (idx >= 0 && SDL_GetCurrentDisplayMode(idx, &mode) == 0) ? mode.refresh_rate : 0;
    SDL_AtomicSet(&s_refresh_hz, hz);
    static int s_lastIdx = -2, s_lastW = -1, s_lastH = -1;
    const int mw = hz > 0 ? mode.w : 0, mh = hz > 0 ? mode.h : 0;
    /* D1188: the OS query only when the mode changes. D1213: a resolution
     * change at the same Hz changes the line count too, so key on it. */
    if (hz != s_lastHz || idx != s_lastIdx || mw != s_lastW || mh != s_lastH) {
        s_lastHz = hz;
        s_lastIdx = idx;
        s_lastW = mw;
        s_lastH = mh;
        SDL_AtomicSet(&s_refresh_mhz, hz > 0 ? exact_refresh_mhz(hz) : 0);
#if defined(_WIN32)
        scanline_open();
#endif
    }
}

extern "C" int gfx_sdl_get_refresh_mhz(void) {
    return SDL_AtomicGet(&s_refresh_mhz);
}

extern "C" int gfx_sdl_get_refresh_rate(void) {
    return SDL_AtomicGet(&s_refresh_hz);
}

extern "C" void gfx_sdl_update_cached_size(void) {
    if (wnd) {
        SDL_GL_GetDrawableSize(wnd, &window_width, &window_height);
    }
}

static bool gfx_sdl_start_frame(void) {
    return true;
}

static uint64_t qpc_to_100ns(uint64_t qpc) {
    return qpc / qpc_freq * 10000000 + qpc % qpc_freq * 10000000 / qpc_freq;
}

static inline void sync_framerate_with_timer(void) {
    uint64_t t;
    t = qpc_to_100ns(SDL_GetPerformanceCounter());

    const int64_t next = previous_time + 10 * FRAME_INTERVAL_US_NUMERATOR / FRAME_INTERVAL_US_DENOMINATOR;
    int64_t left = next - t;
    // We want to exit a bit early, so we can busy-wait the rest to never miss the deadline
    left -= 15000UL;
    if (left > 0) {
        /* D250: `left` is in 100ns units (qpc_to_100ns); sysSleep() takes
         * microseconds. Passing it unconverted slept ~10x too long every
         * time this branch fired (e.g. an intended 2ms sleep became a real
         * ~20ms one), silently eating the rest of the frame budget whenever
         * per-frame work left little slack -- a resolution/GPU-independent
         * frame-pacing bug, not a real render cost. */
        sysSleep((uint32_t)(left / 10));
    }

    do {
        sysCpuRelax();
        t = qpc_to_100ns(SDL_GetPerformanceCounter());
    } while ((int64_t)t < next);

    t = qpc_to_100ns(SDL_GetPerformanceCounter());
    if (left > 0 && t - next < 10000) {
        // In case it takes some time for the application to wake up after sleep,
        // or inaccurate timer,
        // don't let that slow down the framerate.
        t = next;
    }
    previous_time = t;
}

/* Optional hook run with the freshly-composited frame still in the back
 * buffer, immediately before the swap. video.c uses it for GE_PCDUMP /
 * screenshots: reading the back buffer AFTER SDL_GL_SwapWindow is undefined
 * on buffer-exchange drivers (Mesa, WSLg) and yields a black capture. */
extern "C" void (*gfx_pre_swap_hook)(void) = NULL;

static void gfx_sdl_swap_buffers_begin(void) {
    /* D1133: declined while the kernel tick paces (see the target_fps comment
     * above); target_fps is also 0 in that case, so the effective value stays
     * honest for diagnostics (§D91 Tell 3: read the effective value). */
    if (target_fps && !portOwnsPresentationCadence()) {
        sync_framerate_with_timer();
    }
    if (gfx_pre_swap_hook) {
        gfx_pre_swap_hook();
    }
    SDL_GL_SwapWindow(wnd);
}

static void gfx_sdl_swap_buffers_end(void) {

}

static double gfx_sdl_get_time(void) {
    return SDL_GetPerformanceCounter() / (double)qpc_freq;
}

static int32_t gfx_sdl_get_target_fps(void) {
    return target_fps;
}

static void gfx_sdl_set_target_fps(int fps) {
    /* D186: the pacing wait below runs inline on the game's scheduler thread
     * (libultra.c osSpTaskStartGo -> gfx_run -> swap_buffers_begin), so a low
     * cap stalls VI-retrace delivery and throttles the whole sim, not just
     * presentation. Until pacing is moved off that thread, refuse caps low
     * enough to be user-visible as a slowdown: treat 1..29 as uncapped. */
    if (fps > 0 && fps < 30) {
        sysLogPrintf(LOG_WARNING, "gfx_sdl: ignoring FpsCap=%d (< 30 throttles the sim); running uncapped", fps);
        fps = 0;
    }
    target_fps = fps;
}

static bool gfx_sdl_can_disable_vsync(void) {
    return true;
}

static void *gfx_sdl_get_window_handle(void) {
    return (void *)wnd;
}

static void gfx_sdl_set_window_title(const char *title) {
    SDL_SetWindowTitle(wnd, title);
}

static int gfx_sdl_get_swap_interval(void) {
#if defined(__APPLE__)
    return s_cglSwapInterval;   /* D952 */
#else
    return SDL_GL_GetSwapInterval();
#endif
}

static bool gfx_sdl_set_swap_interval(int interval) {
#if defined(__APPLE__)
    const bool success = gfx_sdl_apply_swap_interval(interval);   /* D952 */
#else
    const bool success = SDL_GL_SetSwapInterval(interval) >= 0;
#endif
    vsync_enabled = success && (interval != 0);
    if (!success) {
        sysLogPrintf(LOG_WARNING, "SDL: failed to set vsync %d: %s", interval, SDL_GetError());
    }
    return success;
}

int gfx_sdl_get_display_mode(int modenum, int *out_w, int *out_h) {
    const int display_in_use = SDL_GetWindowDisplayIndex(wnd);
    SDL_DisplayMode sdlmode;
    if (SDL_GetDisplayMode(display_in_use, modenum, &sdlmode) == 0) {
        *out_w = sdlmode.w;
        *out_h = sdlmode.h;
        return 1;
    }
    return 0;
}

int gfx_sdl_get_current_display_mode(int *out_w, int *out_h) {
    const int display_in_use = SDL_GetWindowDisplayIndex(wnd);
    SDL_DisplayMode sdlmode;
    if (SDL_GetCurrentDisplayMode(display_in_use, &sdlmode) == 0) {
        *out_w = sdlmode.w;
        *out_h = sdlmode.h;
        return 1;
    }
    return 0;
}

int gfx_sdl_get_num_display_modes(void) {
    const int display_in_use = SDL_GetWindowDisplayIndex(wnd);
    return SDL_GetNumDisplayModes(display_in_use);
}

struct GfxWindowManagerAPI gfx_sdl = {
    gfx_sdl_init,
    gfx_sdl_close,
    gfx_sdl_get_display_mode,
    gfx_sdl_get_current_display_mode,
    gfx_sdl_get_num_display_modes,
    gfx_sdl_get_fullscreen_state,
    gfx_sdl_set_fullscreen_changed_callback,
    gfx_sdl_set_fullscreen,
    gfx_sdl_set_fullscreen_exclusive,
    gfx_sdl_set_fullscreen_flag,
    gfx_sdl_get_fullscreen_flag_mode,
    gfx_sdl_get_maximized_state,
    gfx_sdl_set_maximize_window,
    gfx_sdl_get_active_window_refresh_rate,
    gfx_sdl_set_cursor_visibility,
    gfx_sdl_set_closest_resolution,
    gfx_sdl_set_dimensions,
    gfx_sdl_get_dimensions,
    gfx_sdl_get_centered_positions,
    gfx_sdl_handle_events,
    gfx_sdl_start_frame,
    gfx_sdl_swap_buffers_begin,
    gfx_sdl_swap_buffers_end,
    gfx_sdl_get_time,
    gfx_sdl_get_target_fps,
    gfx_sdl_set_target_fps,
    gfx_sdl_can_disable_vsync,
    gfx_sdl_get_window_handle,
    gfx_sdl_set_window_title,
    gfx_sdl_get_swap_interval,
    gfx_sdl_set_swap_interval,
};
