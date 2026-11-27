#ifndef PORT_SYSTEM_H
#define PORT_SYSTEM_H

/*
 * Platform primitives: time, logging, paths, exit.
 * Modelled on the PD port's port/include/system.h.
 */

#include <stdint.h>
#include "platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- Time --------------------------------------------------------------- */

/* Monotonic microseconds since an arbitrary origin. */
uint64_t sysGetMicroseconds(void);
void sysLogClockCorrelation(void);   /* D1188: game log <-> ETW trace */

/*
 * Base address the executable was loaded at (for turning runtime addresses
 * into file offsets for addr2line; ASLR moves the image on Windows).
 */
uintptr_t sysImageBase(void);
/* Wall-clock seconds since the epoch (for timestamps). */
int64_t  sysGetTime(void);
/* Sleep for the given number of microseconds. */
void     sysSleep(uint32_t micros);
void     sysTimerReassert(void);   /* D974: re-claim timer resolution / power state (Windows; no-op elsewhere) */

/* --- Logging ------------------------------------------------------------ */

void sysLogPrintf(enum LogLevel level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/*
 * Print a fatal error message and terminate the process. Used by fast3d for
 * unrecoverable conditions (bad Gfx command, OOM in the texture cache, ...).
 */
void sysFatalError(const char *fmt, ...)
    __attribute__((format(printf, 1, 2))) __attribute__((noreturn));

/*
 * D576: open $S/ge007.log (next to the ini) as a duplicate sink for every
 * sysLogPrintf/sysFatalError line -- on a normal (double-click) launch
 * stderr is lost. Rolls a previous run's ge007.log to ge007.prev.log, caps
 * the file at 8 MiB, and closes it via atexit. Idempotent; if the file
 * cannot be opened, logging continues on stderr only.
 */
void sysLogOpenFile(void);
/* D1239: append `text` to `path` on the background log writer (synchronous
 * before it starts or if its queue is full); for small writes from hot threads. */
void sysAppendFileAsync(const char *path, const char *text);

/* --- Paths -------------------------------------------------------------- */

/*
 * Resolve a path relative to the data dir. "$S/" prefixes the data dir,
 * "$E/" prefixes the executable dir. Returns a pointer to a static buffer.
 */
const char *sysResolvePath(const char *path);

/* Return the directory containing the executable. */
const char *sysGetExeDir(void);

/* --- Command line ------------------------------------------------------- */

/* Store the host argv (call once from main). */
void sysSetArgs(int argc, char **argv);
/* Raw command line: argc, and argv[i] (NULL out of range). Used by the region
 * re-exec guard to relaunch the sibling-region exe with the same args. */
int          sysArgCount(void);
const char  *sysArgAt(int i);
/* D443: relaunch this executable (same argv/cwd); atexit-time only. 0 = ok. */
int  sysRelaunchSelf(void);
/* Nonzero if the given argument (e.g. "--debug-gl") was passed. */
int  sysArgCheck(const char *arg);
/* Value following the given argument on the command line, or NULL. */
const char *sysArgGetString(const char *arg);
/* The host argv[1..] joined with spaces, as the game's "cartridge token
 * string" (see token.c / osPiReadIo). Lets N64 debug args like "-level_09"
 * work on PC. Never NULL; empty string if no args. */
const char *sysGetTokenString(void);

/* --- CPU ---------------------------------------------------------------- */

/* Briefly yield/relax the CPU (busy-wait hint). Used by fast3d's frame sync. */
void sysCpuRelax(void);

/* D959: raise the calling thread above other programs (level 2 = present /
 * pacing threads, 1 = game threads); threadprio.c. */
void sysThreadRaisePriority(const char *role, int level);

/* --- Lifecycle ---------------------------------------------------------- */

void sysExit(int code);

/*
 * Start the cooperative thread kernel (green threads + vsync tick). Call
 * once from main() before running any game code; after this, blocking
 * osRecvMesg() calls in the game suspend/resume threads.
 */
void portKernelInit(void);

#ifdef __cplusplus
}
#endif

#endif /* PORT_SYSTEM_H */
