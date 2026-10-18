/* D349: PC UI reads GE watch settings; PC-UI edits persist per Bond file.
 * The original watch remains session-only. Never call GE setters/save routines
 * from the F10 input/render thread. This file is port-only. */
#include <string.h>
#include <SDL.h>
#include <ultra64.h>
#include <bondconstants.h>
#include "file.h"
#include "file2.h"
#include "front.h"
#include "language.h"   /* j_text_trigger */
#include "options.h"
#include "player.h"
#include "system.h"
#include "watchsettings.h"
#include "optionsoverlay.h"   /* D356 GE_WSPROBE_RESET probe hooks */

extern s32 g_StageNum; /* boss.c: direct -level_XX starts with MENU_INVALID */
extern save_data *fileGetSaveForFoldernum(u32 folder);
extern void fileSaveSettingsForFolder(save_data *save);
extern void fileWriteSave(save_data *save);
extern s32 fileGamePakProbe(void);
extern void fileGenerateCRC(u8 *start, u8 *end, save_data *result);
extern void sub_GAME_7F0A91A0(u16 volume);
extern void musicTrack1ApplySeqpVol(u16 volume);
extern u16 musicTrack1GetVolume(void);
extern u16 get_mTrack2Vol(void);
extern void fileBuildWriteNewSave(u32 folder);
extern s32 fileGetSaveFlagDoReset_any_folder(void);
extern void set_cur_player_look_vertical_inverted(u32 value);
extern int inputControlScheme(void);   /* D513: 0 Modern, 1 Original */
extern int inputPadLookInvert(void);   /* D645 */
extern void inputSetPadLookInvert(int v);
extern void cur_player_set_aim_control(u32 value);
extern void cur_player_set_lookahead(u32 value);
extern void cur_player_set_sight_onscreen_control(u32 value);
extern void cur_player_set_ammo_onscreen_setting(u32 value);

static int frontFolder(void);   /* defined below; the lazy file default */
static int stageActive(void);   /* defined below; the choose-file guard uses it */

/* D354: env-gated headless probe for the F10 queue->apply->persist path
 * (same pattern as optionsoverlay's GE_D314). GE_WSPROBE=<tick> makes the
 * <tick>-th active stage tick queue an F10-style commit of Music+FX to a
 * known value, with before/after live+saved logs so a stage run with no
 * keyboard/mouse can prove the bridge applies and persists. */
static int wsProbeTick = -1;
static int wsProbeTickN = 0;
static int wsProbePhase = 0;   /* 0=armed, 1=queued (log pre), 2=done (log post) */

/* D355: per-activation flag for the level-start BGM resync (reset whenever the
 * stage is not active, so the next activation resyncs again -- lv.c:364
 * re-pins the BGM player to VOLUME_MAX on every level start). */
static int wsStageWasActive = 0;


static const char *const keys[WATCH_SETTING_COUNT] = {
    "Bond.Music", "Bond.FX", "Bond.Look", "Bond.AutoAim",
    "Bond.AimControl", "Bond.Sight", "Bond.LookAhead", "Bond.Ammo", "Bond.Control"
};
static const u16 bits[WATCH_SETTING_COUNT] = {
    0, 0, OPTION_INVERTLOOK, OPTION_AUTOAIM, OPTION_AIMCONTROL,
    OPTION_SIGHTONSCREEN, OPTION_LOOKAHEAD, OPTION_DISPLAYAMMO, OPTION_CONTROLTYPE
};

/* D516: WATCH_SETTING_CONTROL is a 3-bit value (options bits 8-10), not a
 * flag. The seat it addresses is chosen by the F10 Controller page. It is
 * stage-only: the style lives on the live player (the front end has none). */
static SDL_atomic_t controlSeat;
void watchSettingsSetControlSeat(int seat)
{
    SDL_AtomicSet(&controlSeat, seat < 0 ? 0 : (seat > 3 ? 3 : seat));
}
/* The seat's live player, or NULL. Solo: g_CurrentPlayer (seat 0 only).
 * Split-screen: player N owns seat N (D416). Reads only; never swaps
 * g_CurrentPlayer (the poll thread is not the game thread). */
static struct player *controlPlayer(int seat)
{
    if (getPlayerCount() > 1) return (seat >= 0 && seat < 4 && seat < getPlayerCount()) ? g_playerPointers[seat] : NULL;
    return seat == 0 ? g_CurrentPlayer : NULL;
}

/* Explicit chooser is separate from selected_folder_num (the folder file select is viewing). -1 means none
 * (unresolved; frontFolder() lazily defaults it). D352: guarded by uiLock;
 * D354: also read/written by F10 front-end contexts (input thread), which
 * is why the lock exists. */
static int chosen = -1;
static int staged[WATCH_SETTING_COUNT];
static int stagedField = -1, stagedFolder = -1;
static SDL_SpinLock uiLock;

/* Bounded producer (F10 controller poll) -> consumer (game thread) queues.
 * Snapshot is also guarded; F10 input/render never call GE save routines. */
struct Command { int folder, field, value, commit, seat; };   /* seat: D516, WATCH_SETTING_CONTROL only */
#define CMD_CAP 128
static struct Command cmds[CMD_CAP];
static int head, count;
/* Front-end F10 also runs on the controller poll thread. fileWriteSave()
 * calls joyDisablePoll() and waits for that SAME thread to acknowledge it:
 * writing here deadlocks. Keep front commits separate from stage commands;
 * the game-thread tick drains them without touching the controller thread. */
static struct Command frontCmds[CMD_CAP];
static int frontCount;
static int snapshot[WATCH_SETTING_COUNT];
static int snapFolder = -1;
static SDL_SpinLock lock;

int watchSettingsFieldForKey(const char *key)
{
    for (int i = 0; i < WATCH_SETTING_COUNT; i++)
        if (strcmp(keys[i], key) == 0) return i;
    return -1;
}

/* GE_STARTMENU skips fileValidateSaves: zeroed saves[] looks like a valid
 * folder-0 save to fileGetSaveForFoldernum. Never let a PC UI write that
 * phantom slot (D299). Check the actual CRC before treating it as a file. */
static save_data *validSave(int folder)
{
    if (folder < FOLDER1 || folder >= MAX_FOLDER_COUNT) return NULL;
    save_data *save = fileGetSaveForFoldernum((u32)folder);
    if (!save) return NULL;
    save_data crc = {0};
    fileGenerateCRC((u8 *)&save->completion_bitflags, (u8 *)(save + 1), &crc);
    return crc.chksum1 == save->chksum1 && crc.chksum2 == save->chksum2
        ? save : NULL;
}

int watchSettingsFolder(void)
{
    SDL_AtomicLock(&uiLock);
    int f = chosen;
    SDL_AtomicUnlock(&uiLock);
    return f;
}

/* D352: game-thread only. The chooser is a front-end control (options
 * screen); in-stage F10 targets the active file, so a stage-context call
 * signals a broken UI invariant -- refuse it loudly rather than race the
 * front screen's readers.
 * D356: "none" retired from the cycle (plan §5.5) -- the front target is
 * always a folder: frontFolder() resolves a -1 chosen lazily to a valid
 * folder (D354) and the auto-init fallback builds file 1 if none exists,
 * so the UI shows an unavailable state ("(no file)" annotation, via
 * watchSettingsActiveFolder) instead of a number the write path cannot
 * use. */
void watchSettingsChooseFile(int dir)
{
    if (stageActive()) {
        sysLogPrintf(LOG_WARNING, "watchsettings: choose-file in a stage context; ignored");
        return;
    }
    /* Skip empty slots. Do not load the file here: GE's loader would change
     * front-end audio. */
    SDL_AtomicLock(&uiLock);
    int next = (chosen < FOLDER1) ? FOLDER1 : chosen;
    for (int n = 0; n < MAX_FOLDER_COUNT; n++) {
        next += dir;
        if (next < FOLDER1) next = MAX_FOLDER_COUNT - 1;
        if (next >= MAX_FOLDER_COUNT) next = FOLDER1;
        if (validSave(next)) break;
    }
    chosen = next;
    stagedField = -1;
    int sel = chosen;
    SDL_AtomicUnlock(&uiLock);
    sysLogPrintf(LOG_INFO, "watchsettings: selected save file %d", sel + 1);
}

/* D356: context-aware, read-only (never mutates the stored front target):
 * in stage -> the stage's active file; front contexts -> the resolved front
 * target (frontFolder()'s lazy default). -1 when nothing usable (the
 * auto-init file not yet applied) -- the UIs render that as an unavailable
 * state ("(no file)"), never a file number the write path cannot use.
 * NOTE: frontFolder() acquires uiLock itself -- never call it (or this)
 * while uiLock is held: it is a plain spinlock, not re-entrant. */
int watchSettingsActiveFolder(void)
{
    int f;
    if (stageActive()) {
        SDL_AtomicLock(&uiLock);
        f = selected_folder_num;
        SDL_AtomicUnlock(&uiLock);
    } else {
        f = frontFolder();   /* self-locks; may default + store 'chosen' */
    }
    return validSave(f) ? f : -1;
}

/* D356: stage commands awaiting the game thread (front F10 uses a separate
 * queue). Drives the in-stage reset probe's
 * dispatch check (plan §5.8). */
int watchSettingsQueueCount(void)
{
    SDL_AtomicLock(&lock);
    int n = count;
    SDL_AtomicUnlock(&lock);
    return n;
}

/* D356: the per-file "default" for the reset rows -- BLANKSAVEDATA's watch
 * fields (file2.c's blank save is a macro, not a global; only the music,
 * sfx and options fields matter here: full 0xFF volumes, DEFAULT_OPTIONS).
 * completion_bitflags is left 0 (BLANKSAVEDATA sets BOND_BROSNAN; the reset
 * rows never touch it). */
static const save_data kBlankSave = {
    0, 0,
    0, 0,             /* completion_bitflags, flag_007 */
    0xFF, 0xFF,       /* music_vol, sfx_vol (expanded -> VOLUME_MAX) */
    DEFAULT_OPTIONS,  /* options */
    0, 0, 0,
};

int watchSettingsBlankValue(enum WatchSettingField field)
{
    if ((unsigned)field >= WATCH_SETTING_COUNT) return 0;
    if (field == WATCH_SETTING_MUSIC) return ((int)kBlankSave.music_vol << 7) | (kBlankSave.music_vol >> 1);
    if (field == WATCH_SETTING_FX)    return ((int)kBlankSave.sfx_vol << 7) | (kBlankSave.sfx_vol >> 1);
    if (field == WATCH_SETTING_CONTROL) return (kBlankSave.options & OPTION_CONTROLTYPE) >> 8;
    return (kBlankSave.options & bits[field]) ? 1 : 0;
}

static int stageActive(void)
{
    /* Direct -level_XX boots never visit the front-end RUN_STAGE state. */
    return current_menu == MENU_RUN_STAGE ||
           (current_menu == MENU_INVALID && g_StageNum != LEVELID_TITLE);
}

/* D354: lazy default target for front-end (non-stage) contexts. The chooser
 * used to start at -1 ("none"), which disabled every Bond row -- and in F10
 * the chooser row is hidden, so on the front end (file select) the rows could
 * never be enabled at all: the volume sliders read "Select file" and did
 * nothing. Resolution order: an explicit "Edit file" choice > the folder the
 * player is viewing (selected_folder_num, set by file select) > the first
 * valid folder. The first two are pure reads of stable menu state, safe from
 * the F10 input thread (D350 gate: no GE writes from it; only chosen is
 * written, under uiLock). D442 removed the boot-time BLANKSAVEDATA slot patch:
 * a fresh PC eeprom now has no valid slot until the player creates a profile,
 * so the default resolves only once one exists; the game-thread fallback in
 * watchSettingsGameTick builds a blank file 1 when none does. */
static int frontFolder(void)
{
    SDL_AtomicLock(&uiLock);
    int f = chosen;
    if (f < FOLDER1) {
        if (validSave(selected_folder_num))
            f = chosen = selected_folder_num;
        else
            for (int i = FOLDER1; i < MAX_FOLDER_COUNT; i++)
                if (validSave(i)) { f = chosen = i; break; }
    }
    SDL_AtomicUnlock(&uiLock);
    return f;
}

int watchSettingsAvailable(void)
{
    if (!stageActive()) {
        /* Front end: F10 over file select / title.
         * D354: F10 front contexts were mis-routed through the stage path
         * (and returned "unavailable"), disabling every Bond row. */
        return validSave(frontFolder()) != NULL;
    }
    int valid;
    SDL_AtomicLock(&lock);
    valid = snapFolder >= FOLDER1 && snapFolder < MAX_FOLDER_COUNT;
    SDL_AtomicUnlock(&lock);
    return valid;
}

static int savedValue(const save_data *save, enum WatchSettingField field)
{
    if (field == WATCH_SETTING_MUSIC) return ((int)save->music_vol << 7) | (save->music_vol >> 1);
    if (field == WATCH_SETTING_FX) return ((int)save->sfx_vol << 7) | (save->sfx_vol >> 1);
    if (field == WATCH_SETTING_CONTROL) return (save->options & OPTION_CONTROLTYPE) >> 8;
    return (save->options & bits[field]) ? 1 : 0;
}

int watchSettingsRead(enum WatchSettingField field)
{
    if ((unsigned)field >= WATCH_SETTING_COUNT) return 0;
    if (field == WATCH_SETTING_CONTROL) {   /* D516: snapshot only; -1 = no live player */
        int v = -1;
        SDL_AtomicLock(&lock);
        if (stageActive() && snapFolder >= FOLDER1 && snapFolder < MAX_FOLDER_COUNT)
            v = snapshot[field];
        SDL_AtomicUnlock(&lock);
        return v;
    }
    if (!stageActive()) {
        int f = frontFolder(), stagedVal = -1;
        SDL_AtomicLock(&uiLock);
        if (stagedField == (int)field && stagedFolder == f)
            stagedVal = staged[field];
        SDL_AtomicUnlock(&uiLock);
        if (stagedVal >= 0) return stagedVal;
        save_data *save = validSave(f);
        return save ? savedValue(save, field) : 0;
    }
    int value = 0;
    SDL_AtomicLock(&lock);
    if (snapFolder >= FOLDER1 && snapFolder < MAX_FOLDER_COUNT)
        value = snapshot[field];
    SDL_AtomicUnlock(&lock);
    return value;
}

/* D352: game-thread only (watchSettingsGameTick, after the setter was
 * applied). temp serialization must NOT overwrite unrelated, watch-only
 * edits or the port-forced controller type in the Bond file. */
static int watchSettingsPersistField(int folder, enum WatchSettingField field)
{
    if (folder < FOLDER1 || folder >= MAX_FOLDER_COUNT ||
        (unsigned)field >= WATCH_SETTING_COUNT) return 0;
    if (!g_CurrentPlayer) {
        sysLogPrintf(LOG_WARNING, "watchsettings: persist field %d skipped: no current player", field);
        return 0;
    }
    /* D516: the style is saved to the Bond file in solo only (file2.c
     * fileLoadSettingsForFolder forces 1.1 for 2+ players, as on the N64). */
    if (field == WATCH_SETTING_CONTROL && getPlayerCount() != 1) return 1;
    save_data *save = validSave(folder);
    if (!save) {
        sysLogPrintf(LOG_WARNING, "watchsettings: persist field %d in Bond file %d: no valid save (CRC?)", field, folder + 1);
        return 0;
    }
    if (!fileGamePakProbe()) {
        sysLogPrintf(LOG_WARNING, "watchsettings: persist field %d in Bond file %d: EEPROM absent, edit not saved", field, folder + 1);
        return 0;
    }
    save_data serialized = *save;
    fileSaveSettingsForFolder(&serialized);
    if (field == WATCH_SETTING_MUSIC) {
        if (save->music_vol == serialized.music_vol) return 1;
        save->music_vol = serialized.music_vol;
    } else if (field == WATCH_SETTING_FX) {
        if (save->sfx_vol == serialized.sfx_vol) return 1;
        save->sfx_vol = serialized.sfx_vol;
    } else {
        u16 mask = bits[field];
        u16 merged = (save->options & (u16)~mask) | (serialized.options & mask);
        if (save->options == merged) return 1;
        save->options = merged;
    }
    fileWriteSave(save); /* real saves[] slot; writes CRC + EEPROM */
    sysLogPrintf(LOG_INFO, "watchsettings: persisted field %d in Bond file %d", field, folder + 1);
    return 1;
}

/* Front end has no active GE watch/player settings. Edit the explicitly
 * chosen save field directly instead of calling fileLoadSettingsForFolder
 * (which also applies the chosen file's audio volume to the front end). */
static void saveFrontField(int folder, enum WatchSettingField field, int value)
{
    if (field == WATCH_SETTING_CONTROL) return;   /* D516: stage only */
    save_data *save = validSave(folder);
    if (!save) {
        sysLogPrintf(LOG_WARNING, "watchsettings: save field %d in Bond file %d: no valid save (CRC?)", field, folder + 1);
        return;
    }
    if (!fileGamePakProbe()) {
        sysLogPrintf(LOG_WARNING, "watchsettings: save field %d in Bond file %d: EEPROM absent, edit not saved", field, folder + 1);
        return;
    }
    if (value < 0) value = 0;
    if (field == WATCH_SETTING_MUSIC || field == WATCH_SETTING_FX) {
        if (value > 32767) value = 32767;
        u8 raw = (u8)(value >> 7);
        u8 *dest = field == WATCH_SETTING_MUSIC ? &save->music_vol : &save->sfx_vol;
        if (*dest == raw) return;
        *dest = raw;
    } else {
        u16 mask = bits[field];
        u16 merged = (save->options & (u16)~mask) | (value ? mask : 0);
        if (save->options == merged) return;
        save->options = merged;
    }
    fileWriteSave(save);
    sysLogPrintf(LOG_INFO, "watchsettings: persisted field %d in Bond file %d", field, folder + 1);
}

void watchSettingsSet(enum WatchSettingField field, int value, int commit)
{
    if ((unsigned)field >= WATCH_SETTING_COUNT || !watchSettingsAvailable()) return;
    if (field == WATCH_SETTING_CONTROL && !stageActive()) return;   /* D516: no live player */
    if (!stageActive()) {
        int f = frontFolder();
        SDL_AtomicLock(&uiLock);
        if (!optionsOverlayIsOpen()) {
            /* The front options screen and dev probes run on the game thread. */
            if (commit) stagedField = -1;
            else { stagedField = field; stagedFolder = f; staged[field] = value; }
            SDL_AtomicUnlock(&uiLock);
            if (commit) saveFrontField(f, field, value);
            return;
        }
        /* F10 is polled from joyPoll() via osContStartReadData. Even a
         * fileGamePakProbe here deadlocks: joyDisablePoll waits for joyPoll's
         * acknowledgement. Stage the value for UI feedback and enqueue ONLY
         * under a short lock; the game thread does the EEPROM I/O. */
        stagedField = field; stagedFolder = f; staged[field] = value;
        SDL_AtomicUnlock(&uiLock);
        SDL_AtomicLock(&lock);
        int i;
        for (i = 0; i < frontCount; i++) {
            if (frontCmds[i].folder == f && frontCmds[i].field == (int)field) break;
        }
        if (i == frontCount && frontCount >= CMD_CAP) {
            SDL_AtomicUnlock(&lock);
            sysLogPrintf(LOG_WARNING, "watchsettings: front command queue full; edit not applied");
            return;
        }
        if (i == frontCount) {
            frontCount++;
            frontCmds[i].commit = 0;
        }
        frontCmds[i].folder = f;
        frontCmds[i].field = field;
        frontCmds[i].value = value;
        frontCmds[i].commit = commit || frontCmds[i].commit;
        SDL_AtomicUnlock(&lock);
        return;
    }
    SDL_AtomicLock(&lock);
    /* D352: coalesce to one pending command per field. A fast slider drag
     * enqueues many detents per frame; the game thread then applies only
     * the latest value (commit = OR of the pending commits), so the audio
     * setters fire once per frame instead of once per detent. */
    for (int i = 0; i < count; i++) {
        struct Command *c = &cmds[(head + i) % CMD_CAP];
        if (c->field == (int)field && (field != WATCH_SETTING_CONTROL || c->seat == SDL_AtomicGet(&controlSeat))) {
            c->value = value;
            c->commit |= commit;
            snapshot[field] = value;
            SDL_AtomicUnlock(&lock);
            return;
        }
    }
    struct Command cmd = { snapFolder, field, value, commit, SDL_AtomicGet(&controlSeat) };
    if (count < CMD_CAP) {
        cmds[(head + count++) % CMD_CAP] = cmd;
        snapshot[field] = value; /* immediate UI feedback for held adjustments */
    } else {
        sysLogPrintf(LOG_WARNING, "watchsettings: command queue full; edit not applied");
    }
    SDL_AtomicUnlock(&lock);
}

void watchSettingsCommit(enum WatchSettingField field)
{
    if ((unsigned)field >= WATCH_SETTING_COUNT) return;
    if (!stageActive()) {
        /* D352: a commit is meaningful only if a drag staged an edit; a
         * plain click with no file selected stays a silent no-op. */
        int f = frontFolder(), pending;
        SDL_AtomicLock(&uiLock);
        pending = stagedField == (int)field && stagedFolder == f && f >= FOLDER1;
        SDL_AtomicUnlock(&uiLock);
        if (!pending) return;
    } else if (!watchSettingsAvailable()) {
        /* D352: the UI showed the new value (snapshot) but the stage is not
         * active, so the persist cannot run -- make the drop visible. */
        sysLogPrintf(LOG_WARNING, "watchsettings: commit dropped, no active Bond target (field %d)", field);
        return;
    }
    watchSettingsSet(field, watchSettingsRead(field), 1);
}

static int liveValue(enum WatchSettingField field)
{
    switch (field) {
    case WATCH_SETTING_MUSIC: return get_mTrack2Vol();
    case WATCH_SETTING_FX: return call_sndGetSfxSlotFirstNaturalVolume();
    case WATCH_SETTING_LOOK: return get_cur_player_look_vertical_inverted();
    case WATCH_SETTING_AUTOAIM: return cur_player_get_autoaim();
    case WATCH_SETTING_AIMCONTROL: return cur_player_get_aim_control();
    case WATCH_SETTING_SIGHT: return cur_player_get_sight_onscreen_control();
    case WATCH_SETTING_LOOKAHEAD: return cur_player_get_lookahead();
    case WATCH_SETTING_AMMO: return cur_player_get_ammo_onscreen_setting();
    case WATCH_SETTING_CONTROL: {   /* D516: -1 when the seat has no live player */
        struct player *p = controlPlayer(SDL_AtomicGet(&controlSeat));
        return p ? (int)p->cur_player_control_type_0 : -1;
    }
    default: return 0;
    }
}

static void applyControl(int seat, int value)
{
    /* D516: same fields cur_player_set_control_type (options.c) writes. Solo
     * uses the setter itself (the watch's own path); split-screen writes the
     * seat's player struct directly (no g_CurrentPlayer swap, D416). */
    if (value < 0) value = 0;
    if (value > 7) value = 7;
    if (getPlayerCount() == 1) {
        if (seat == 0) cur_player_set_control_type(value);
        return;
    }
    struct player *p = controlPlayer(seat);
    if (!p) return;
    p->cur_player_control_type_0 = value;
    p->cur_player_control_type_1 = value;
    p->cur_player_control_type_2 = (float)value;
    p->neg_vspacing_for_control_type_entry = -((j_text_trigger ? 14 : 10) * value);
    p->has_set_control_type_data = TRUE;
    sysLogPrintf(LOG_INFO, "watchsettings: seat %d control style %d", seat, value);
}

static void applyValue(enum WatchSettingField field, int value)
{
    if (value < 0) value = 0;
    if (field <= WATCH_SETTING_FX && value > 32767) value = 32767;
    else if (field > WATCH_SETTING_FX) value = !!value;
    switch (field) {
    case WATCH_SETTING_MUSIC:
        /* D355: the slider's value drives the X-track (track 2) via the game's
         * own setter, but in-stage BGM is track 1, which the game pins to
         * VOLUME_MAX at level start (lv.c:364) and never rescales from
         * mTrack2Vol in solo -- so the N64 watch (and the F10 before this)
         * could not change the music a player was actually hearing. The MP
         * path already does exactly this resync (mpmenu.c:354 feeds
         * get_mTrack2Vol() to musicTrack1ApplySeqpVol); mirror it here so a
         * F10/options Music change is audible on the BGM player in real time
         * (FX already was). Port-side only; the N64 watch path is untouched. */
        set_mTrack2Vol((u16)value);
        musicTrack1ApplySeqpVol((u16)value);
        break;
    case WATCH_SETTING_FX: sub_GAME_7F0A91A0((u16)value); break;
    case WATCH_SETTING_LOOK: set_cur_player_look_vertical_inverted(value); break;
    case WATCH_SETTING_AUTOAIM: cur_player_set_autoaim(value); break;
    case WATCH_SETTING_AIMCONTROL: cur_player_set_aim_control(value); break;
    case WATCH_SETTING_SIGHT: cur_player_set_sight_onscreen_control(value); break;
    case WATCH_SETTING_LOOKAHEAD: cur_player_set_lookahead(value); break;
    case WATCH_SETTING_AMMO: cur_player_set_ammo_onscreen_setting(value); break;
    default: break;
    }
}

/* D559 (maintainer-approved, port layer only): D557 turned Look ahead off in
 * DEFAULT_OPTIONS, but folders created before it hold the OLD factory options.
 * When a folder is started to play (the stage becomes active; the stage load's
 * fileLoadSettingsForFolder then reads the saved options), clear OPTION_LOOKAHEAD
 * iff the folder is untouched: no stage time at any difficulty (times[] all
 * zero), no 007 flag, no unlocked cheats, and options EXACTLY the old factory
 * default with control-type bits 0. Any progress or any other option bit
 * (including a deliberately-set Look ahead on a played folder) is never touched.
 * Persists through fileWriteSave, as saveFrontField does. Game thread only.
 * Returns 1 when it changed the save. */
#define OLD_FACTORY_OPTIONS (OPTION_AUTOAIM | OPTION_SIGHTONSCREEN | OPTION_LOOKAHEAD | OPTION_DISPLAYAMMO)
static int migrateUntouchedLookAhead(int folder)
{
    save_data *save = validSave(folder);
    if (!save || save->options != OLD_FACTORY_OPTIONS) return 0;
    if (save->flag_007 || save->unlocked_cheats_1 || save->unlocked_cheats_2 || save->unlocked_cheats_3) return 0;
    for (size_t i = 0; i < sizeof(save->times); i++)
        if (save->times[i]) return 0;
    if (!fileGamePakProbe()) return 0;
    save->options = (u16)(save->options & ~OPTION_LOOKAHEAD);
    fileWriteSave(save);
    sysLogPrintf(LOG_INFO, "watchsettings: Bond file %d is untouched and has the old factory options; Look ahead set off (D559)", folder + 1);
    return 1;
}
static int wsLookAheadChecked = 0;   /* once per stage activation */

void watchSettingsGameTick(void)
{
    /* Drain F10 front-end commits on the game thread. This MUST run before
     * the early return for non-stage contexts below. Never hold the queue
     * lock through fileWriteSave/joyDisablePoll: joyPoll must stay runnable. */
    struct Command frontBatch[CMD_CAP];
    int nf;
    SDL_AtomicLock(&lock);
    nf = frontCount;
    memcpy(frontBatch, frontCmds, (size_t)nf * sizeof(frontBatch[0]));
    frontCount = 0;
    SDL_AtomicUnlock(&lock);
    for (int i = 0; i < nf; i++) {
        struct Command *c = &frontBatch[i];
        if (c->commit) saveFrontField(c->folder, (enum WatchSettingField)c->field, c->value);
        SDL_AtomicLock(&uiLock);
        if (stagedFolder == c->folder && stagedField == c->field &&
            staged[c->field] == c->value && c->commit)
            stagedField = -1;
        SDL_AtomicUnlock(&uiLock);
    }

    /* D356: the GE_WSPROBE_RESET env gate drives the real reset UI dispatch
     * (arm -> confirm -> handler, no bypass) through optionsoverlay.c's
     * probe hooks. Each phase waits for its context to be stable (~120
     * ticks, a couple of seconds, after the front title has been rendering /
     * after stage start) so the probe's save-file I/O never stalls the boot
     * black frame. Phase 0 = the pre-stage front probe (dispatch + verify
     * directly); once a stage is active, phase 1 = dispatch (arms+confirms
     * all sections, queueing the file rows) and phase 2 = verify (after the
     * game thread has drained + persisted them). */
    {
        static int wsResetProbePhase = 0;
        static int wsProbeFrontTicks = 0, wsProbeStageTicks = 0;
        static int wsResetProbeOn = -1;   /* cached: this runs every tick (D250/D302 class) */
        if (wsResetProbeOn < 0) wsResetProbeOn = getenv("GE_WSPROBE_RESET") != NULL;
        if (wsResetProbeOn) {
            if (!stageActive()) {
                if (wsResetProbePhase == 0 && ++wsProbeFrontTicks == 120) {
                    optionsResetProbePrepare();
                    wsResetProbePhase = 1;
                }
            } else {
                /* A direct -level_XX boot enters the stage long before the
                 * front counter would reach 120, so a stage run starts its
                 * own timer from phase 0 (the front prepare is front-only;
                 * the stage dispatch builds its section list lazily). */
                if (wsResetProbePhase == 0) wsResetProbePhase = 1;
                if (wsResetProbePhase == 1 && ++wsProbeStageTicks == 120) {
                    optionsResetProbeDispatchStage();
                    wsResetProbePhase = 2;
                } else if (wsResetProbePhase == 2 && ++wsProbeStageTicks == 121) {
                    optionsResetProbeVerifyStage();
                    wsResetProbePhase = 3;
                }
            }
        }
    }
    /* This hook runs on the game thread after a gfxFrameMsgQ receive, even
     * during load. D352: HOLD pending commands (do not drain) until a stage
     * is active -- a slider-release commit must not be silently discarded
     * during a level/menu transition. Each command's folder is re-checked
     * against selected_folder_num at apply time, so a stale cross-file edit
     * is still dropped, never misapplied. */
    /* D564: the game's own "Look up/down" option is not exposed in the
     * Modern scheme (the port's Mouse / Controller "Invert look" rows are
     * the inversion controls there -- the port writes the view directly on
     * those paths). Pin it to its factory value (0, as a blank profile has
     * it) so a value saved by an older build or set via the in-game watch
     * menu cannot silently flip the pad stick on the game's pitch path.
     * #145 (v0.6.0): in the Original scheme the pin is LIFTED -- the game
     * honours the setting in bondview2's stick-pitch path
     * (moveData.invertPitch), so the in-game watch "Look up/down" row is
     * the player's live control again, exactly as on the N64. RAM only;
     * one int compare per tick. */
    if (stageActive() && g_CurrentPlayer && inputControlScheme() == 0 &&
        get_cur_player_look_vertical_inverted() != 0)
        set_cur_player_look_vertical_inverted(0);
    /* D645 (#145): in Original the F10 "Invert look" row and the watch
     * "Look up/down" row are one setting. Whichever changed since the last
     * tick wins; the game then applies it natively (C-buttons and the
     * aim-mode stick), as on the N64. */
    static int lastRow = -1, lastGame = -1;
    if (!stageActive()) lastRow = -1;   /* re-sync on each stage entry */
    if (stageActive() && g_CurrentPlayer && inputControlScheme() == 1) {
        int row = inputPadLookInvert(), game = get_cur_player_look_vertical_inverted() ? 1 : 0;
        if (lastRow < 0) {   /* stage entry: the F10 row (edited in the front end) wins */
            if (row != game) set_cur_player_look_vertical_inverted(row);
        } else if (row != lastRow && row != game) set_cur_player_look_vertical_inverted(row);
        else if (game != lastGame && game != row) inputSetPadLookInvert(game);
        lastRow = inputPadLookInvert();
        lastGame = get_cur_player_look_vertical_inverted() ? 1 : 0;
    }

    if (!stageActive() || !g_CurrentPlayer) {
        wsStageWasActive = 0;
        if (!stageActive()) wsLookAheadChecked = 0;
        else if (!wsLookAheadChecked) {   /* D559: stage starting, before the stage load reads the save */
            wsLookAheadChecked = 1;
            if (migrateUntouchedLookAhead(selected_folder_num) && getPlayerCount() == 1)
                cur_player_set_lookahead(0);   /* harmless if the stage load re-reads the save after this */
        }
        /* D354: one-shot fallback -- if not a single folder holds a valid
         * save (wiped/corrupt/fresh eeprom), build the game's own blank save for
         * file 1 (game thread, so the EEPROM write is on the owning thread)
         * and default to it. (D442 removed the old boot-time BLANKSAVEDATA
         * patch, so a fresh eeprom does reach this.)
         * frontFolder() re-checks, so an explicit chooser pick is respected. */
        /* D965 (P6): saves[] is only read from the EEPROM by the legal
         * screen's fileValidateSaves(); before that it is all zero (no folder
         * valid, none flagged for reset) and the build below can do nothing
         * ("unavailable"). After the read every invalid folder carries the
         * reset flag, which is also what fileBuildWriteNewSave() needs, so
         * wait for it instead of spending the one-shot early. */
        if (!stageActive() && frontFolder() < FOLDER1 && fileGetSaveFlagDoReset_any_folder() >= 0) {
            static int wsAutoInitTried = 0;
            if (!wsAutoInitTried) {
                wsAutoInitTried = 1;
                sysLogPrintf(LOG_INFO, "watchsettings: no valid Bond save in any folder; building a blank file 1 (fileBuildWriteNewSave)");
                fileBuildWriteNewSave(FOLDER1);
                SDL_AtomicLock(&uiLock);
                if (validSave(FOLDER1))
                    chosen = FOLDER1;
                SDL_AtomicUnlock(&uiLock);
                sysLogPrintf(validSave(FOLDER1) ? LOG_INFO : LOG_WARNING,
                             "watchsettings: blank file 1 %s", validSave(FOLDER1) ? "created" : "unavailable (no free slot?)");
            }
        }
        /* D354 probe: GE_WSPROBE_FRONT=<tick> exercises the front-end
         * (chooser-default) write path the same way F10-on-file-select
         * would, headlessly. */
        {
            static int wsFrontProbe = -1, wsFrontTickN = 0, wsFrontPhase = 0;
            if (wsFrontProbe < 0) {
                const char *e = getenv("GE_WSPROBE_FRONT");
                wsFrontProbe = (e && atoi(e) > 0) ? atoi(e) : 2147483647;
            }
            if (wsFrontPhase == 0 && wsFrontTickN++ == (size_t)wsFrontProbe) {
                wsFrontPhase = 1;
                int f = frontFolder();
                save_data *save = validSave(f);
                sysLogPrintf(LOG_INFO, "wsfront: folder=%d save.music=%d; committing front-end Music=4096",
                             f, save ? (int)save->music_vol : -1);
                watchSettingsSet(WATCH_SETTING_MUSIC, 4096, 1);
            } else if (wsFrontPhase == 1 && wsFrontTickN++ == (size_t)wsFrontProbe + 1) {
                wsFrontPhase = 2;
                int f = frontFolder();
                save_data *s2 = validSave(f);
                sysLogPrintf(LOG_INFO, "wsfront: post save.music=%d (folder %d)",
                             s2 ? (int)s2->music_vol : -1, f);
            }
        }
        SDL_AtomicLock(&lock);
        snapFolder = -1;
        SDL_AtomicUnlock(&lock);
        return;
    }
    /* D355: level start pins the BGM player to VOLUME_MAX (lv.c:364) before
     * init_watch re-applies the saved music value to the X track; resync the
     * BGM (track 1) to the same live value once per activation so the player's
     * music setting survives level starts, not just live F10 edits. */
    if (!wsLookAheadChecked) {   /* D559: no tick saw the stage before its load: fix the live setting too */
        wsLookAheadChecked = 1;
        if (migrateUntouchedLookAhead(selected_folder_num) && getPlayerCount() == 1)
            cur_player_set_lookahead(0);
    }
    if (!wsStageWasActive && musicTrack1GetVolume() != get_mTrack2Vol())
        musicTrack1ApplySeqpVol(get_mTrack2Vol());
    wsStageWasActive = 1;
    struct Command batch[CMD_CAP];
    int n;
    SDL_AtomicLock(&lock);
    n = count;
    for (int i = 0; i < n; i++) batch[i] = cmds[(head + i) % CMD_CAP];
    head = (head + n) % CMD_CAP;
    count = 0;
    SDL_AtomicUnlock(&lock);
    for (int i = 0; i < n; i++) {
        struct Command *c = &batch[i];
        if (c->folder != selected_folder_num ||
            (unsigned)c->field >= WATCH_SETTING_COUNT ||
            !validSave(c->folder)) continue;
        if (c->field == WATCH_SETTING_CONTROL) {
            applyControl(c->seat, c->value);
            if (c->commit && c->seat == 0) watchSettingsPersistField(c->folder, WATCH_SETTING_CONTROL);
            continue;
        }
        applyValue((enum WatchSettingField)c->field, c->value);
        if (c->commit) watchSettingsPersistField(c->folder, (enum WatchSettingField)c->field);
    }
    /* D354 probe: log before/after the queued commit, one tick apart. */
    if (wsProbeTick < 0) {
        const char *e = getenv("GE_WSPROBE");
        wsProbeTick = (e && atoi(e) > 0) ? atoi(e) : 2147483647;
    }
    if (wsProbePhase == 0 && wsProbeTickN++ == (size_t)wsProbeTick) {
        wsProbePhase = 1;
        save_data *save = validSave(selected_folder_num);
        sysLogPrintf(LOG_INFO, "wsprobe: pre  music=%d fx=%d t1=%d save.music=%d save.fx=%d (folder %d, %d queued)",
                     get_mTrack2Vol(), call_sndGetSfxSlotFirstNaturalVolume(), musicTrack1GetVolume(),
                     save ? (int)save->music_vol : -1, save ? (int)save->sfx_vol : -1,
                     (int)selected_folder_num, n);
        watchSettingsSet(WATCH_SETTING_MUSIC, 4096, 1);
        watchSettingsSet(WATCH_SETTING_FX, 4096, 1);
    } else if (wsProbePhase == 1 && wsProbeTickN++ == (size_t)wsProbeTick + 1) {
        wsProbePhase = 2;
        save_data *save = validSave(selected_folder_num);
        sysLogPrintf(LOG_INFO, "wsprobe: post music=%d fx=%d t1=%d save.music=%d save.fx=%d",
                     get_mTrack2Vol(), call_sndGetSfxSlotFirstNaturalVolume(), musicTrack1GetVolume(),
                     save ? (int)save->music_vol : -1, save ? (int)save->sfx_vol : -1);
    }
    int values[WATCH_SETTING_COUNT];
    for (int f = 0; f < WATCH_SETTING_COUNT; f++)
        values[f] = liveValue((enum WatchSettingField)f);
    SDL_AtomicLock(&lock);
    for (int f = 0; f < WATCH_SETTING_COUNT; f++) snapshot[f] = values[f];
    snapFolder = selected_folder_num;
    SDL_AtomicUnlock(&lock);
}
