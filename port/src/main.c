/*
 * PC entry point for the GoldenEye 007 port.
 *
 * Replaces the N64 boot path (boot.s -> init() -> mainproc() -> bossEntry()).
 * On the PC we:
 *   1. set up system / config / fs / rom
 *   2. load the ROM and map it at the cart base (0x10000000)
 *   3. init video (SDL2 + GL via fast3d), audio, input
 *   4. start the thread kernel and run the game's mainproc() as a real OS
 *      thread (it IS the N64 mainThread) — which runs bossEntry(), the real
 *      game loop. The game's own scheduler (src/sched.c) drives frames; see
 *      docs/internals.md.
 *   5. the host main thread then owns SDL event pumping for the lifetime of
 *      the process (Windows only dispatches window messages to the creating
 *      thread, and every game thread can be blocked on a queue).
 */

#include <stdlib.h>
#include <stdio.h>

#include <PR/ultratypes.h>
#include <PR/os.h>

#include "platform.h"
#include "system.h"
#include "portaddr.h"
#include "config.h"
#include "updatecheck.h"
#include "fs.h"
#include "romdata.h"
#include <SDL.h>   /* D1222: SDL_ShowSimpleMessageBox */
#if defined(PLATFORM_WINDOWS)
#include <windows.h>   /* D1222: GetStdHandle / GetFileType */
#else
#include <sys/stat.h>  /* D1222: fstat */
#endif
#include "xbla.h"
#include "rommod.h" /* mod-loader M1: --mod <name> */
#include "dram.h"
#include "video.h"
#include "audio.h"
#include "input.h"
#include "mpbots.h"
#include "mixer.h"
#include "crash.h"
#include "thread_config.h"
#include "moddrop.h"   /* D1046: a mod dropped on the exe */
#include "modvalidate.h" /* D1050: GE_MODVALIDATE_SELFTEST */
#ifdef GE_ONLINE
#include "net/net.h" /* D1055: GE_NETPROBE netplay probe */
#include "net/netplay.h" /* D1056: the pre-game 2P session */
#endif
#include "game/language.h" /* D295/M-148: JPN glyph-cache types + j_text_trigger */

/* Defined in the game (src/init.c). The port calls into the real game entry. */
extern void mainproc(void *args);
extern OSThread mainThread; /* src/init.c:75 */

/* Boot-only decision consumed by the title stage; keep a CLI override out of the saved settings. */
s32 portSkipIntro;

/* name:number pairs for the 21 solo levels (matches tools_pc/level_sweep.sh
 * and playtest.sh --list). boss.c decodes -level_XX as d0*10 + d1 - 0x210. */
static const struct { const char *name; const char *num; } kSoloLevels[] = {
    {"Dam","33"}, {"Facility","34"}, {"Runway","35"}, {"Surface1","36"},
    {"Bunker1","09"}, {"Silo","20"}, {"Frigate","26"}, {"Surface2","43"},
    {"Bunker2","27"}, {"Statue","22"}, {"Archives","24"}, {"Streets","29"},
    {"Depot","30"}, {"Train","25"}, {"Jungle","37"}, {"Control","23"},
    {"Caverns","39"}, {"Cradle","41"}, {"Aztec","28"}, {"Egypt","32"},
    {"Cuba","54"},
};

static void portPrintVersion(void)
{
    printf("GoldenEye 007 PC port\n"
           "  rom      : %s\n"
           "  platform : %s\n"
           "  build    : %s (%s)\n"
           "  origin   : %s\n",
           GE007_ROMID, GE007_TARGET_PLATFORM, GE007_VERSION_HASH,
           GE007_VERSION_CODENAME, GE007_ORIGIN_URL);
}

static void portPrintHelp(const char *argv0)
{
    portPrintVersion();
    printf("\nusage: %s [options] [-level_XX]\n\n"
           "  --help            this message\n"
           "  --version         build id only\n"
           "  --print-config-defaults  print the default INI without starting the game\n"
           "  --skip-intro      skip the opening and start at agent file selection\n"
           "  -fresh            wipe playtest data + config before starting\n"
           "                    (removes ge007.eep save and ge007.ini; the\n"
           "                    ini is re-written with defaults on exit)\n"
           "  -level_XX         boot straight into a solo level (per-level\n"
           "                    memory pools are auto-injected)\n"
           "  --hd-textures     use the gehd texture pack for this launch\n"
           "  --original-textures  use original textures for this launch\n"
           "  --bots            start a solo multiplayer match against three bots\n"
           "  --mod <name>      play a prepared drop-in mod from\n"
           "                    data/mods/<name>/ (tools_pc/modprepare.py;\n"
           "                    no flag = the F10 Game > Mod choice)\n\n"
           "config: ge007.ini in the data dir (written on first run).\n\n"
           "solo levels (-level_XX):\n", argv0 ? argv0 : "ge007");
    for (size_t i = 0; i < sizeof(kSoloLevels) / sizeof(kSoloLevels[0]); ++i) {
        printf("  %-10s -level_%s\n", kSoloLevels[i].name, kSoloLevels[i].num);
    }
}

/* D1222: a start-up failure a player can fix (no ROM, wrong ROM, bad dump)
 * used to end with the window vanishing; say why in a message box. Skipped
 * when stderr goes to a file or a pipe -- every harness, gate and CI run
 * redirects, and a modal box would hang them -- or with GE_NOMSGBOX set. A
 * double-click / desktop launch has no redirected stderr, so it gets the box. */
static void portStartupErrorBox(const char *msg)
{
    if (!msg || !msg[0] || getenv("GE_NOMSGBOX"))
        return;
#if defined(PLATFORM_WINDOWS)
    {
        HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
        DWORD t = (h && h != INVALID_HANDLE_VALUE) ? GetFileType(h) : FILE_TYPE_UNKNOWN;
        if (t == FILE_TYPE_DISK || t == FILE_TYPE_PIPE)
            return;
    }
#else
    {
        struct stat st;
        if (fstat(2, &st) == 0 && (S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode)))
            return;
    }
#endif
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GoldenEye 007", msg, NULL);
}

static void portAtExit(void)
{
    /* Clean-exit only (exit(0) from videoPumpEvents). Crash/fatal paths call
     * abort(), which does not run atexit handlers. */
    inputRumbleStopAll();   /* D493: no pad left rumbling after exit */
    videoSaveWindowState();
    configSave();
    /* D632: release the GPU context while the process is alive (needs the
     * window state saved first; before any relaunch so the GPU init of the
     * new instance never overlaps this teardown). */
    videoTeardownForExit();
    /* D443: Restart game -- runs only on the orderly D344 exit path, after the
     * ini is written, so the new instance reads the saved settings. */
    if (videoRestartRequested()) {
        if (sysRelaunchSelf() != 0) {
            sysLogPrintf(LOG_ERROR, "restart: relaunch failed");
        }
    }
}

/* D257/D442: Game.AllUnlocked applies live. Called at boot and on every F10
 * row change. On seeds the game's own RAM unlock flags (mission select offers
 * every solo level at every difficulty plus 007 mode); Off clears only the
 * flags this setting seeded, so GE_UNLOCK_ALL / debug-menu unlocks survive.
 * Port-layer memory writes only (AGENTS rule 2); the cheat menu and COMPLETED
 * checks come from D442's query-time hooks in file2.c, which read
 * portAllUnlocked live. The debug flags exist only with LEFTOVERDEBUG (not
 * PAL); the file2.c hooks cover All unlocked everywhere. */
void portAllUnlockedApply(void)
{
#if defined(LEFTOVERDEBUG)
    extern s32 portAllUnlocked;            /* port/src/video.c */
    extern s32 debug_enable_all_levels_flag;  /* src/game/debugmenu_handler.c */
    extern s32 debug_007_unlock_flag;         /* ditto */
    static int s_seededLevels, s_seeded007;
    if (portAllUnlocked) {
        if (!debug_enable_all_levels_flag) { debug_enable_all_levels_flag = 1; s_seededLevels = 1; }
        if (!debug_007_unlock_flag)        { debug_007_unlock_flag = 1;        s_seeded007 = 1; }
    } else {
        if (s_seededLevels) { debug_enable_all_levels_flag = 0; s_seededLevels = 0; }
        if (s_seeded007)    { debug_007_unlock_flag = 0;        s_seeded007 = 0; }
    }
    sysLogPrintf(LOG_INFO, "all-unlocked: Game.AllUnlocked=%d (levels flag %d, 007 flag %d)",
                 (int)portAllUnlocked, (int)debug_enable_all_levels_flag, (int)debug_007_unlock_flag);
#endif
}

/* D629 item 7: Game.ExtendedMpRoster applies live. Called at boot and on every
 * F10 row change. On writes num_chars_selectable_mp = 0x40, exactly what the
 * N64 cheat's unlock_all_mp_chars() writes; front.c's reset block skips its
 * recompute while the value is 0x40, so the full mp_chr_setup[] roster stays
 * selectable. Off writes 8 and lets that block recompute (8 or 0x21 from the
 * save's completion bits). Port-layer memory write only (AGENTS rule 2), no
 * save bytes. Netplay must force this off until both peers agree a roster.
 * D979: Game.CutContent folds under the same write (either setting on = the
 * full roster), and the F10 hook for that row calls this too.
 * D1183: one setting now ("MP cut content" = the cut maps + the full roster);
 * Game.ExtendedMpRoster has no F10 row and is only read as a legacy key: an
 * old ini with it on migrates to Game.CutContent = 1 here (boot), and the
 * next ini write drops the old value back to 0. */
void portExtendedMpRosterApply(void)
{
    extern s32 portExtendedMpRoster;        /* port/src/video.c, legacy key */
    extern s32 portCutContent;              /* port/src/video.c, D979 */
    extern s32 num_chars_selectable_mp;     /* src/game/front.c */
    if (portExtendedMpRoster) {
        portCutContent = 1;
        portExtendedMpRoster = 0;
    }
    num_chars_selectable_mp = portCutContent ? 0x40 : 8;
    sysLogPrintf(LOG_INFO, "mp-roster: Game.ExtendedMpRoster=%d Game.CutContent=%d (num_chars_selectable_mp %d)",
                 (int)portExtendedMpRoster, (int)portCutContent, (int)num_chars_selectable_mp);
}

int main(int argc, char **argv)
{
    sysSetArgs(argc, argv);

    if (sysArgCheck("--version")) { portPrintVersion(); return 0; }
    if (sysArgCheck("--print-config-defaults")) { configPrintDefaults(); return 0; }
    if (sysArgCheck("--help") || sysArgCheck("-h")) {
        portPrintHelp(argv[0]);
        return 0;
    }

    /* D576: also log to $S/ge007.log (next to the ini) -- on a normal
     * double-click launch stderr is lost. $S resolves from the CWD/exe dir
     * and needs no prior setup, so open it here and let the banner below
     * be the file's first line. */
    sysLogOpenFile();

    sysLogPrintf(LOG_INFO, "GoldenEye 007 PC port starting "
                "(%s, %s %s) -- %s",
                GE007_ROMID, GE007_VERSION_HASH, GE007_VERSION_CODENAME,
                GE007_ORIGIN_URL);

    /* Reserve the N64 address-space window before anything else maps or
     * allocates (macOS: 4 GiB PROT_NONE; elsewhere a no-op). Must precede
     * crashInit so the reservation is in place for every later stage, and any
     * failure here is reported before SDL/GL are involved. */
    portAddrInit();

    /* Crash handler first, so any failure below is debuggable. */
    crashInit();

    /* -fresh: clean-slate run -- drop the file-backed EEPROM save and the
     * ini before anything reads them (configLoad below, eeprom's lazy load).
     * sysResolvePath returns one static buffer, so copy each path out. */
    if (sysArgCheck("-fresh") || sysArgCheck("--fresh")) {
        char ini[1024], eep[1024];
        strncpy(ini, sysResolvePath("$S/ge007.ini"), sizeof(ini) - 1);
        ini[sizeof(ini) - 1] = 0;
        strncpy(eep, sysResolvePath("$S/ge007.eep"), sizeof(eep) - 1);
        eep[sizeof(eep) - 1] = 0;
        if (remove(ini) == 0) sysLogPrintf(LOG_INFO, "fresh: removed %s", ini);
        else                  sysLogPrintf(LOG_NOTE, "fresh: no %s to remove", ini);
        if (remove(eep) == 0) sysLogPrintf(LOG_INFO, "fresh: removed %s", eep);
        else                  sysLogPrintf(LOG_NOTE, "fresh: no %s to remove", eep);
    }

    /* 1. Platform + config + filesystem. D283: the Steam Deck preset runs
     * AFTER the load (hardware-detected, once per ini, only while the display
     * keys are untouched), so a first launch from Desktop Mode no longer
     * skips it for good. */
    configLoad();
    double skipIntro = 0;
    configGetValue("Game.SkipIntro", &skipIntro);
    portSkipIntro = skipIntro != 0 || sysArgCheck("--skip-intro") || sysArgCheck("--bots");
    videoApplySteamDeckPreset();
    updateCheckStart();   /* opt-in (Game.CheckUpdates, default off); no-op otherwise */
    xblaInit();           /* XBLA HD textures: added-content/ -> mods/xbla/textures (only if Video.TexturePack=xbla) */
    videoTexPackInit();   /* D615: HD texture packs (mods/<Video.TexturePack>/textures/) */
    atexit(portAtExit);   /* persist config + window geometry on clean exit */

    /* 1a. D257: Game.AllUnlocked (default OFF; F10 'All unlocked' enables)
     *     -- when set, seed the game's own RAM unlock flags so mission
     *     select offers every solo level at every
     *     difficulty plus 007 mode, with no save data required. Both are
     *     plain s32 globals in src/game/debugmenu_handler.c (compiled because
     *     the PC build defines LEFTOVERDEBUG); file2.c's
     *     fileIsStageUnlockedAtDifficulty() and front.c's 007-mode gate OR
     *     them in ahead of the EEPROM completion bits. Port-layer memory
     *     writes only -- no game-logic edits (AGENTS rule 2), same class as
     *     the existing GE_UNLOCK_ALL getenv hook in the getter. No active
     *     cheats (invincibility / all guns) are enabled; weapons remain
     *     per-mission pickups as on the N64. D442: the cheat menu and every
     *     COMPLETED check come from the query-time hooks in file2.c
     *     (fileGetIsCheatUnlocked, fileIsStageUnlockedAtDifficulty); the
     *     save is never patched. */
    portAllUnlockedApply();
    portExtendedMpRosterApply();

    /* 1b. Mod-loader M1: a --mod <name> selects a prepared mod (C3' design).
     *     Must run before romdataInit() so the cart-base reservation sizes
     *     the mod ROM region in; with no flag every rommod* call is a no-op. */
    /* M2 step B: a patch or full mod ROM dropped into a mods root is
     *     imported first, so it can be selected on this same launch.
     * D1046: a bare file/folder path argument (a drop on the exe or a
     *     shortcut) is copied into the mods root first, so this same scan
     *     imports it; it is not selected (the player picks it in F10). */
    moddropBootArgs(argc, argv);
    rommodImportPending();
    moddropBootReport();
    /* M3: a mod stamped for another region is not refused yet. romdataInit()
     * hands a wrong-region exe off to the right one (D978), which then loads
     * the mod; only if this exe keeps running is the mismatch real. */
    int modRegionDeferred = 0;   /* 1 = --mod, 2 = Game.Mod */
    {
        const char *modName = sysArgGetString("--mod");
        if (modName) {
            const int rc = rommodRequest(modName);
            if (rc == ROMMOD_ERR_REGION)
                modRegionDeferred = 1;
            else if (rc != 0)
                return 1;
        }
        /* D977: no --mod: boot the mod chosen in F10 (Game.Mod). A mod that
         * is gone or broken falls back to vanilla instead of refusing to
         * start; the setting is cleared so the next launch is clean too. */
        if (!modName && rommodConfiguredName()[0]) {
            char cfg[64];
            snprintf(cfg, sizeof(cfg), "%s", rommodConfiguredName());
            const int rc = rommodRequest(cfg);
            if (rc == ROMMOD_ERR_REGION) {
                modRegionDeferred = 2;   /* keep Game.Mod for the hand-off target */
            } else if (rc != 0) {
                sysLogPrintf(LOG_WARNING, "rommod: configured mod '%s' could not be loaded; "
                             "starting the unmodded game (Game.Mod cleared)", cfg);
                rommodSetConfiguredName("");
            }
        }
    }

    /* 2. Load the ROM and map segments. */
    if (romdataInit() != 0) {
        sysLogPrintf(LOG_ERROR, "Failed to load the ROM (no .z64 in the data/ dir, "
                    "asset conversion failed, or it could not be mapped): "
                    "see the earlier log lines for the cause");
        portStartupErrorBox(romdataUserError());   /* D1222 */
        return 1;
    }

    /* D1050: GE_MODVALIDATE_SELFTEST=1 validates every vanilla file of each
     * content-validator class (text banks first) against the now-mapped
     * base ROM, logs the pass/fail counts, and quits -- proof that a
     * vanilla-identical bank never trips modvalidateTextBank() before a
     * mod's bank is ever checked against it. Read once; inert otherwise. */
    if (getenv("GE_MODVALIDATE_SELFTEST")) {
        int fails = modvalidateSelftest();
        sysLogPrintf(LOG_INFO, "modvalidate: selftest exiting (rc %d)", fails ? 1 : 0);
        return fails ? 1 : 0;
    }

    /* D1055: GE_NETPROBE=loopback|badpacket runs the co-op net skeleton
     * probe before SDL/GL init (ENet is pure C): an in-process host +
     * client on 127.0.0.1 exercise the presence query and the ROM-
     * identity connect handshake (loopback: accept on a matching identity,
     * refuse with a reason on a corrupted sha256; badpacket: a truncated
     * handshake must be logged + refused and the process must live). rc 0
     * on gate success. GE_ONLINE off => this block is absent and the
     * faithful build references no net symbol (gate d). */
#ifdef GE_ONLINE
    if (getenv("GE_NETPROBE")) {
        int rc = netprobeRun(getenv("GE_NETPROBE"));
        sysLogPrintf(LOG_INFO, "netprobe: probe exiting (rc %d)", rc);
        return rc;
    }
#endif

    /* M3: still here, so no region hand-off happened: the mismatch is real. */
    if (modRegionDeferred == 1) {
        sysLogPrintf(LOG_ERROR, "rommod: --mod refused: the mod is for another region "
                     "(see the line above)");
        return 1;
    }
    if (modRegionDeferred == 2) {
        sysLogPrintf(LOG_WARNING, "rommod: configured mod '%s' is for another region; "
                     "starting the unmodded game (Game.Mod cleared)", rommodConfiguredName());
        rommodSetConfiguredName("");
    }

    /* 2a. Sanity: the image MUST have loaded at its preferred base.
     *     dram_syms.s absolute symbols are referenced through pointer-typed
     *     externs, which on x86-64/PE become .refptr slots with BASE
     *     relocations. The build disables ASLR (--disable-dynamic-base) so the
     *     loader loads at 0x140000000 and those relocations are no-ops; if we
     *     ever got relocated, every such slot would be silently corrupted.
     *     Fail loudly instead. */
#if defined(PLATFORM_WINDOWS)
    if (sysImageBase() != 0x140000000ul) {
        sysLogPrintf(LOG_ERROR,
            "image loaded at %p, expected preferred base 0x140000000; "
            "absolute DRAM symbols would be corrupted (ASLR must be off)",
            (void *)sysImageBase());
        return 1;
    }
#else
    /* Linux/ELF no-PIE: dram_syms.s absolute symbols resolve to their literal
     * values independent of the image base (no .refptr indirection), so the
     * load address is not constrained. sysImageBase() is a stub here anyway. */
#endif

    /* 2b. Reserve the N64-DRAM region: s32-safe view @ 0x70000000 (cfb_16,
     *     mempools) + KSEG0 mirror @ 0x80000000 (see port/src/dram.c). */
    dramReserve();

    /* 3. Video / audio / input. */
    if (videoInit() != 0) {
        sysLogPrintf(LOG_ERROR, "videoInit failed");
        return 1;
    }
    audioInit();
    mixerInit();
    inputInit();
    if (sysArgCheck("--bots")) mpBotsRequest();

#ifdef GE_ONLINE
    /* D1056: the pre-game 2P session (GE_NET_HOST=1 / GE_NET_JOIN=<ip[:port]>).
     * Runs on this thread BEFORE the game thread starts: from the first frame
     * the game thread owns the network (netplayFrameHook -> netPoll, every
     * frame, from the controller snapshot path). A net failure is not a boot
     * failure -- on any miss (no env, no ROM, refused, timeout) a reason is
     * logged and the game continues as a local 1P game. */
    netplayPreGame();
#endif

    /* 4. Run the game. mainproc() runs as the N64 mainThread (a real OS
     *    thread with its own stack); it creates the rmon/idle/scheduler/
     *    audio threads and never returns in practice. */
    sysLogPrintf(LOG_INFO, "ROM mapped at 0x%08X (%u bytes); starting game",
                (unsigned)0x10000000, romdataGetRomSize());
    /* 4a. D295/M-148: non-JP builds never allocate the JPN glyph cache (langInit
     *     gates it on j_text_trigger), but textRender's high-bit path calls
     *     langGetJpnCharPixels unconditionally and indexes the NULL global
     *     (language.c:320). Seed both globals with static port buffers, using the
     *     exact same construction as langInit's JP path (language.c:247-253), so a
     *     stray byte >= 0x80 takes the normal cache-miss path (romCopy from the JP
     *     font segment -> garbage glyph) instead of NULL-deref. Runs before
     *     osStartThread => no race; langInit (non-JP) never touches these, and if a
     *     debug -j flag ever flips j_text_trigger, its real allocation supersedes
     *     this stub harmlessly. */
    {
        extern struct jpncharpixels *g_JpnCharCachePixels; /* src/game/language.c:27 */
        extern struct jpncacheitem  *g_JpnCacheCacheItems; /* src/game/language.c:29 */
        if (!j_text_trigger) {
            static struct jpncharpixels jpnPixels[124 * 8]; /* 0x2E80 bytes, langInit's size */
            static struct jpncacheitem  jpnItems[124];      /* 124 slots; langInit over-allocates 0x100 (128) but only ever uses 0x7C */
            s32 i;
            _Static_assert(sizeof(jpnPixels) == 0x2E80,
                           "JPN pixel stub size must match langInit (language.c:248)");
            for (i = 0; i < 124; i++) {
                jpnItems[i].ttl = 0;
                jpnItems[i].codepoint = -1;
            }
            g_JpnCharCachePixels = jpnPixels;
            g_JpnCacheCacheItems = jpnItems;
        }
    }

    portKernelInit();
    osCreateThread(&mainThread, MAIN_THREAD_ID, &mainproc, NULL, NULL,
                   MAIN_THREAD_PRIORITY);
    osStartThread(&mainThread);

    /* 5. Host thread: pump SDL events until the window is closed / ESC.
     *    videoPumpEvents() exits the process on quit. */
    for (;;) {
        videoPumpEvents();
        sysSleep(8);
    }

    /* Unreachable in practice; clean up if we ever get here. */
    inputDestroy();
    mixerDestroy();
    audioDestroy();
    videoDestroy();
    romdataDestroy();
    configSave();

    return 0;
}
