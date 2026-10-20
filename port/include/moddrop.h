#ifndef PORT_MODDROP_H
#define PORT_MODDROP_H

/*
 * D1046: mod drag-and-drop. A patch (.xdelta/.vcdiff/.bps/.ips), a mod ROM
 * (.z64) or a prepared mod folder (one with .import/mod.json) dropped on the
 * running window is copied into the first writable mods root and imported
 * on a worker thread with the same code the boot scan runs
 * (rommodImportPending), so the game keeps running. One import at a time;
 * later drops queue. A bare file/folder path on the command line (a drop on
 * the exe or a shortcut) is copied in at boot, before the boot scan, which
 * then imports it. Neither path selects the mod: the player picks it in F10.
 *
 * Nothing here runs without a drop, a path argument or GE_MODDROP.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* Host main thread (videoPumpEvents), SDL_DROPFILE: queue `path` (UTF-8). */
void moddropHandleDrop(const char *path);
/* SDL_DROPTEXT: a path or file:// URI, handled like a file drop. */
void moddropHandleDropText(const char *text);

/* Host main thread, once per videoPumpEvents: GE_MODDROP=<path>[@frame]
 * [|<path>[@frame]...] pushes a synthetic SDL_DROPFILE at that video frame
 * (default 60); also logs import progress seen from the main loop. */
void moddropPumpTick(unsigned int frame);

/* main(), before rommodImportPending(): copy every bare path argument into
 * the mods root. moddropBootReport() after the scan logs/notices outcomes. */
void moddropBootArgs(int argc, char **argv);
void moddropBootReport(void);

/* Any thread: the on-screen notice (uppercase-safe ASCII), or 0 when there
 * is none to show. */
int moddropNoticeText(char *out, int n);

#ifdef __cplusplus
}
#endif

#endif /* PORT_MODDROP_H */
