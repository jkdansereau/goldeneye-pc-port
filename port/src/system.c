/*
 * Platform primitives: time, logging, paths, exit.
 *
 * Modelled on the PD port's port/src/system.c.
 */

#include <pthread.h>   /* D1239: async log writer */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "platform.h"

#if defined(PLATFORM_WINDOWS)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <io.h>
  /* D38: <stdlib.h>/<time.h> are shadowed by the decomp's N64 stubs on this
   * include path; declare the host functions this file uses. */
  extern long long time(long long *t);
  extern void abort(void);
  extern void exit(int status);
#else
  #define _POSIX_C_SOURCE 200112L
  #include <unistd.h>
  #include <time.h>
  #include <sys/stat.h>
  /* D982: same D38 shadowing on POSIX. glibc 2.39 leaks no prototype, and
   * GCC 14 makes the implicit declaration a hard error. */
  extern void abort(void);
  extern void exit(int status);
  #if defined(PLATFORM_MACOS)
    #include <mach-o/dyld.h> /* _dyld_get_image_header, _NSGetExecutablePath */
  #endif
#endif

#include "system.h"

/* --- Time --------------------------------------------------------------- */

#if defined(PLATFORM_WINDOWS)
static LARGE_INTEGER g_qpcFreq;
#endif

uint64_t sysGetMicroseconds(void)
{
#if defined(PLATFORM_WINDOWS)
    static int inited = 0;
    LARGE_INTEGER c;
    if (!inited) {
        QueryPerformanceFrequency(&g_qpcFreq);
        inited = 1;
    }
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1000000.0 / (double)g_qpcFreq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000);
#endif
}

/* D1188: one line pairing sysGetMicroseconds() with the system FILETIME, so
 * a game log can be lined up with an ETW trace (tracerpt prints FILETIME). */
void sysLogClockCorrelation(void)
{
#if defined(PLATFORM_WINDOWS)
    FILETIME a, b;
    GetSystemTimePreciseAsFileTime(&a);
    const uint64_t us = sysGetMicroseconds();
    GetSystemTimePreciseAsFileTime(&b);
    const uint64_t fa = ((uint64_t)a.dwHighDateTime << 32) | a.dwLowDateTime;
    const uint64_t fb = ((uint64_t)b.dwHighDateTime << 32) | b.dwLowDateTime;
    sysLogPrintf(LOG_NOTE, "D1188 clock: us=%llu filetime=%llu (+-%llu)", (unsigned long long)us,
                 (unsigned long long)((fa + fb) / 2), (unsigned long long)((fb - fa) / 2));
#endif
}

uintptr_t sysImageBase(void)
{
#if defined(PLATFORM_WINDOWS)
    return (uintptr_t)GetModuleHandleW(NULL);
#elif defined(PLATFORM_MACOS)
    /* The mach_header of the main image == its load address. Unlike Windows
     * there is no fixed base: arm64 is PIE-only (and `-image_base` is ignored),
     * so this is 0x1_0000_0000 + a per-run ASLR slide. M1's image-relative
     * address rule uses this; get the slide from _dyld_get_image_vmaddr_slide. */
    return (uintptr_t)_dyld_get_image_header(0);
#else
    /* TODO: parse /proc/self/maps for the first executable mapping. */
    return 0;
#endif
}

/* Fill `buf` with the directory containing the executable, or "" on failure.
 * Linux reads /proc/self/exe; macOS uses _NSGetExecutablePath (no /proc, and
 * _POSIX_C_SOURCE=199309L above hides readlink on Darwin). */
static void getExeDir(char *buf, size_t buflen)
{
    buf[0] = 0;
#if defined(PLATFORM_MACOS)
    uint32_t n = (uint32_t)buflen;
    if (_NSGetExecutablePath(buf, &n) == 0) {
        char *slash = strrchr(buf, '/');
        if (slash) *slash = 0; else buf[0] = 0;
    } else {
        buf[0] = 0;
    }
#elif defined(PLATFORM_LINUX)
    ssize_t n = readlink("/proc/self/exe", buf, buflen - 1);
    if (n > 0) {
        buf[n] = 0;
        char *slash = strrchr(buf, '/');
        if (slash) *slash = 0; else buf[0] = 0;
    } else {
        buf[0] = 0;
    }
#else
    (void)buf; (void)buflen;
#endif
}

int64_t sysGetTime(void)
{
    return (int64_t)time(NULL);
}

#if defined(PLATFORM_WINDOWS)
/* D961: own the timer resolution. Sleep(1) is only 1 ms while SOME program
 * holds the system timer at 1 ms (a browser, Discord, a video player); when
 * none does it is 15.6 ms. The tick thread, the render worker and the present
 * spin loop all sleep in 1-4 ms steps, so the game ran smooth or "slowed
 * down" depending on what else was running (playtest 2026-10-16: alt-tab to
 * another program fixed it). Request 1 ms ourselves, opt out of Windows'
 * process power throttling (EcoQoS / timer-resolution ignoring), and sleep on
 * a high-resolution waitable timer where the OS has one (Windows 10 1803+). */
typedef struct { ULONG Version; ULONG ControlMask; ULONG StateMask; } PortPowerThrottle;
static volatile LONG g_timerInit;
static __thread HANDLE t_hrTimer;
static __thread int t_hrTimerTried;

/* D974: the power-throttling opt-out, also re-asserted on window focus gain.
 * D961 claimed it once at the first sysSleep, before the window was
 * foreground; P17 (launch feels bad until an alt-tab) pointed at EcoQoS
 * state from that background moment never being refreshed. */
static void sysPowerThrottleOptOut(void)
{
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    if (k32) {
        typedef int (WINAPI *PfnSetPI)(HANDLE, int, LPVOID, DWORD);
        PfnSetPI setpi = (PfnSetPI)(void *)GetProcAddress(k32, "SetProcessInformation");
        if (setpi) {
            PortPowerThrottle st = { 1, 0x1 | 0x4, 0 };   /* EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION: not throttled */
            setpi(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &st, sizeof(st));
        }
    }
}

static void sysTimerInitOnce(void)
{
    if (InterlockedCompareExchange(&g_timerInit, 1, 0) != 0) return;
    HMODULE winmm = LoadLibraryA("winmm.dll");
    if (winmm) {
        typedef UINT (WINAPI *PfnBegin)(UINT);
        PfnBegin begin = (PfnBegin)(void *)GetProcAddress(winmm, "timeBeginPeriod");
        if (begin) begin(1);
    }
    sysPowerThrottleOptOut();
}

void sysTimerReassert(void)
{
    sysTimerInitOnce();
    sysPowerThrottleOptOut();
}

void sysSleep(uint32_t micros)
{
    sysTimerInitOnce();
    /* Same rounding as before (whole ms, at least 1) so callers keep their meaning. */
    const uint32_t ms = (micros + 999) / 1000;
    if (!t_hrTimerTried) {
        t_hrTimerTried = 1;
        t_hrTimer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                           TIMER_ALL_ACCESS);
    }
    if (t_hrTimer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(ms ? ms : 1) * 10000;   /* relative, 100 ns units */
        if (SetWaitableTimer(t_hrTimer, &due, 0, NULL, NULL, FALSE)) {
            WaitForSingleObject(t_hrTimer, INFINITE);
            return;
        }
    }
    Sleep((DWORD)ms);
}
#else
void sysTimerReassert(void) {}   /* D974: Windows-only state */

void sysSleep(uint32_t micros)
{
    struct timespec req;
    req.tv_sec = micros / 1000000u;
    req.tv_nsec = (long)(micros % 1000000u) * 1000L;
    while (nanosleep(&req, &req) != 0) { /* EINTR: keep sleeping the rest */
    }
}
#endif

/* --- Logging ------------------------------------------------------------ */

/* D576: also send every log line to $S/ge007.log (next to ge007.ini),
 * because a normal (double-click) launch loses stderr. One fputs per line
 * keeps lines whole when several threads log at once (the CRT locks per
 * call); the file is flushed after every line (the game may crash and the
 * log must survive; this is not a per-pixel hot path). Capped at 8 MiB
 * total (debug env vars can make the log very chatty).
 * Plain C stdio + remove()/rename() only, so Windows (mingw) and Linux
 * both build this. */
#define SYS_LOG_FILE_CAP (8u * 1024u * 1024u)

static FILE  *g_logFile      = NULL;
static size_t g_logFileBytes = 0;
static int    g_logFileCapped = 0;
static int    g_logFileTried  = 0;

/* D1239: asynchronous log writer. Every sysLogPrintf used to fputs to stderr
 * and fwrite+fflush the log file on the calling thread. On the Steam Deck a
 * render-worker log line (portInterpPresentNext) blocked for up to ~35 ms in
 * ext4's journal (perf: write -> ext4_dirty_inode -> jbd2 wait_transaction_
 * locked / io_schedule), i.e. a present missed its refresh because of a log
 * write; any OS/filesystem can stall a synchronous write+flush. Lines below
 * LOG_ERROR now go into a ring buffer that one background thread drains (one
 * flush per batch); callers never block on I/O and a full ring drops lines
 * (counted, reported) rather than waiting. LOG_ERROR lines, sysFatalError and
 * exit stay synchronous after draining the ring, so crash/fatal output keeps
 * its order and always reaches the file. GE_LOGSYNC=1 restores the old path. */
#define SYS_LOG_RING_LINES 2048
#define SYS_LOG_LINE_MAX   1024
static char            s_logRing[SYS_LOG_RING_LINES][SYS_LOG_LINE_MAX];
static unsigned        s_logHead = 0, s_logCount = 0, s_logDropped = 0;
static pthread_mutex_t s_logMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_logIoMu = PTHREAD_MUTEX_INITIALIZER;   /* serialises the actual writes */
static pthread_cond_t  s_logCv = PTHREAD_COND_INITIALIZER;
static int             s_logAsync = 0;   /* writer thread running */
/* D1239: small file appends handed to the same writer (e.g. the shader warm
 * list), so no render/game thread pays an open/write/close either. */
#define SYS_APPEND_SLOTS 256
static struct { char path[512]; char text[160]; } s_appendRing[SYS_APPEND_SLOTS];
static unsigned        s_appendHead = 0, s_appendCount = 0;

static void sysLogWriteFile(const char *line);
static void sysLogEmit(const char *line)   /* caller holds s_logIoMu */
{
    fputs(line, stderr);
    sysLogWriteFile(line);
}

/* Write out everything queued, in order. Takes the ring lock only to copy. */
static void sysLogDrain(int flush)
{
    static char batch[64][SYS_LOG_LINE_MAX];
    pthread_mutex_lock(&s_logIoMu);
    for (;;) {
        unsigned n = 0, dropped = 0;
        pthread_mutex_lock(&s_logMu);
        while (s_logCount > 0 && n < 64) {
            memcpy(batch[n++], s_logRing[s_logHead], SYS_LOG_LINE_MAX);
            s_logHead = (s_logHead + 1) % SYS_LOG_RING_LINES;
            s_logCount--;
        }
        dropped = s_logDropped; s_logDropped = 0;
        static char apath[16][512], atext[16][160];
        unsigned na = 0;
        while (s_appendCount > 0 && na < 16) {
            memcpy(apath[na], s_appendRing[s_appendHead].path, sizeof(apath[0]));
            memcpy(atext[na], s_appendRing[s_appendHead].text, sizeof(atext[0]));
            na++;
            s_appendHead = (s_appendHead + 1) % SYS_APPEND_SLOTS;
            s_appendCount--;
        }
        pthread_mutex_unlock(&s_logMu);
        for (unsigned i = 0; i < na; i++) {
            FILE *af = fopen(apath[i], "a");
            if (af) { fputs(atext[i], af); fclose(af); }
        }
        if (dropped) {
            char note[96];
            snprintf(note, sizeof(note), "[WARN ] log: %u line(s) dropped (ring full)\n", dropped);
            sysLogEmit(note);
        }
        for (unsigned i = 0; i < n; i++) sysLogEmit(batch[i]);
        if (n < 64 && na < 16) break;
    }
    if (flush && g_logFile) fflush(g_logFile);
    pthread_mutex_unlock(&s_logIoMu);
}

static void *sysLogThread(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&s_logMu);
        while (s_logCount == 0 && s_logDropped == 0 && s_appendCount == 0) pthread_cond_wait(&s_logCv, &s_logMu);
        pthread_mutex_unlock(&s_logMu);
        sysLogDrain(1);
    }
    return NULL;
}

void sysAppendFileAsync(const char *path, const char *text)
{
    if (!path || !text) return;
    if (s_logAsync) {
        pthread_mutex_lock(&s_logMu);
        if (s_appendCount < SYS_APPEND_SLOTS) {
            const unsigned slot = (s_appendHead + s_appendCount) % SYS_APPEND_SLOTS;
            snprintf(s_appendRing[slot].path, sizeof(s_appendRing[slot].path), "%s", path);
            snprintf(s_appendRing[slot].text, sizeof(s_appendRing[slot].text), "%s", text);
            s_appendCount++;
            pthread_cond_signal(&s_logCv);
            pthread_mutex_unlock(&s_logMu);
            return;
        }
        pthread_mutex_unlock(&s_logMu);   /* full: fall through and write here */
    }
    FILE *f = fopen(path, "a");
    if (f) { fputs(text, f); fclose(f); }
}

static void sysLogStartAsync(void)
{
    const char *e = getenv("GE_LOGSYNC");
    pthread_t th;
    if (e && *e && *e != '0') return;
    if (pthread_create(&th, NULL, sysLogThread, NULL) == 0) {
        pthread_detach(th);
        s_logAsync = 1;
    }
}

static void sysLogCloseFile(void)
{
    /* D957 R20c: flush only. Another thread may still be logging while exit()
     * runs the atexit handlers; closing the FILE and NULLing the global under
     * it is a use-after-free. libc closes the stream itself at process end. */
    sysLogDrain(1);   /* D1239: queued lines first */
    if (g_logFile) {
        fflush(g_logFile);
    }
}

/* Write one already-formatted line (NUL-terminated, ends in '\n') to the
 * log file, honouring the size cap. */
static void sysLogWriteFile(const char *line)
{
    if (!g_logFile || g_logFileCapped)
        return;
    size_t len = strlen(line);
    if (fwrite(line, 1, len, g_logFile) != len) {
        g_logFileCapped = 1; /* unwriteable: stop trying (no cap note) */
        return;
    }
    g_logFileBytes += len;
    if (g_logFileBytes >= SYS_LOG_FILE_CAP) {
        fputs("[NOTE ] log: size cap reached, further lines go to stderr only\n",
              g_logFile);
        g_logFileCapped = 1;
    }
    if (!s_logAsync) fflush(g_logFile);   /* D1239: the async writer flushes per batch */
}

void sysLogOpenFile(void)
{
    char logpath[1024], prevpath[1024];
    if (g_logFile || g_logFileTried)
        return; /* idempotent */
    g_logFileTried = 1;

    /* sysResolvePath returns one static buffer; copy each path out. */
    strncpy(logpath, sysResolvePath("$S/ge007.log"), sizeof(logpath) - 1);
    logpath[sizeof(logpath) - 1] = 0;
    strncpy(prevpath, sysResolvePath("$S/ge007.prev.log"), sizeof(prevpath) - 1);
    prevpath[sizeof(prevpath) - 1] = 0;

    /* Roll the previous run's log to ge007.prev.log (drop any older
     * one first); failures are ignored (std C has no portable stat). */
    remove(prevpath);
    rename(logpath, prevpath);
    g_logFile = fopen(logpath, "w");
    if (!g_logFile) {
        /* Carry on with stderr only; at most one warn (no error spam). */
        sysLogPrintf(LOG_WARNING, "log: cannot open %s, stderr only", logpath);
        return;
    }
    g_logFileBytes = 0;
    g_logFileCapped = 0;
    atexit(sysLogCloseFile);
    sysLogStartAsync();   /* D1239 */
}

void sysLogPrintf(enum LogLevel level, const char *fmt, ...)
{
    static const char *tags[] = { "ERROR", "WARN ", "NOTE ", "INFO ", "DEBUG" };
    char buf[1024];
    int off, n;
    va_list ap;

    if ((int)level >= 5) level = LOG_DEBUG;
    off = snprintf(buf, sizeof(buf), "[%s] ", tags[level]);
    if (off < 0) off = 0;
    va_start(ap, fmt);
    n = vsnprintf(buf + off, sizeof(buf) - (size_t)off - 1, fmt, ap);
    va_end(ap);
    if (n > 0)
        off += n;
    else
        off = (int)strlen(buf); /* message truncated: advance past what fit */
    if (off > (int)sizeof(buf) - 2)   /* vsnprintf returns the untruncated length */
        off = (int)sizeof(buf) - 2;   /* room for '\n' + NUL */
    buf[off++] = '\n';
    buf[off] = 0;

    if (s_logAsync && level != LOG_ERROR) {
        pthread_mutex_lock(&s_logMu);
        if (s_logCount < SYS_LOG_RING_LINES) {
            const unsigned slot = (s_logHead + s_logCount) % SYS_LOG_RING_LINES;
            memcpy(s_logRing[slot], buf, (size_t)off + 1);
            s_logCount++;
        } else {
            s_logDropped++;
        }
        pthread_cond_signal(&s_logCv);
        pthread_mutex_unlock(&s_logMu);
        return;
    }
    /* Synchronous: before the writer exists, GE_LOGSYNC=1, or an error line
     * (crash/fatal reports must reach the file even if the process dies next). */
    sysLogDrain(0);
    pthread_mutex_lock(&s_logIoMu);
    sysLogEmit(buf);
    if (g_logFile) fflush(g_logFile);
    pthread_mutex_unlock(&s_logIoMu);
}

void sysFatalError(const char *fmt, ...)
{
    char buf[1024];
    int off, n;
    va_list ap;

    off = snprintf(buf, sizeof(buf), "[FATAL] ");
    if (off < 0) off = 0;
    va_start(ap, fmt);
    n = vsnprintf(buf + off, sizeof(buf) - (size_t)off - 1, fmt, ap);
    va_end(ap);
    if (n > 0)
        off += n;
    else
        off = (int)strlen(buf);
    if (off > (int)sizeof(buf) - 2)   /* vsnprintf returns the untruncated length */
        off = (int)sizeof(buf) - 2;   /* room for '\n' + NUL */
    buf[off++] = '\n';
    buf[off] = 0;

    sysLogDrain(1);   /* D1239: queued lines before the fatal one */
    fflush(stdout);
    fflush(stderr);
    fputs(buf, stderr);
    if (g_logFile) {   /* the fatal line bypasses the size cap: it is the one that matters */
        fputs(buf, g_logFile);
        fflush(g_logFile);
    }
    fflush(stderr);
    abort();
}

/* --- Command line ------------------------------------------------------- */

static int   g_argc = 0;
static char **g_argv = NULL;

void sysSetArgs(int argc, char **argv)
{
    g_argc = argc;
    g_argv = argv;
}

/* The raw command line, for relaunching another executable with the same
 * arguments (the region re-exec guard in romdata.c). 0 when main never
 * registered args. */
int sysArgCount(void)
{
    return g_argc;
}

const char *sysArgAt(int i)
{
    if (i < 0 || i >= g_argc || !g_argv)
        return NULL;
    return g_argv[i];
}

/* D443: relaunch this executable with the original argv (same cwd -- a child
 * inherits it). Called ONLY from the atexit handler, i.e. after the D344
 * orderly quit has parked the render thread and the config/eeprom are saved.
 * Returns 0 on success. */
int sysRelaunchSelf(void)
{
#ifdef _WIN32
    char exe[MAX_PATH * 2];
    DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
    if (n == 0 || n >= sizeof(exe)) return -1;
    /* GetCommandLineA is the exact original (already-quoted) command line. */
    const char *cl = GetCommandLineA();
    if (!cl) return -1;
    char *cmd = _strdup(cl);
    if (!cmd) return -1;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    BOOL ok = CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    free(cmd);
    if (!ok) return -1;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
#else
    if (!g_argv || g_argc <= 0) return -1;
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    const char *path = g_argv[0];
    if (n > 0) { exe[n] = 0; path = exe; }
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execv(path, g_argv);
        _exit(127);
    }
    return 0;
#endif
}

int sysArgCheck(const char *arg)
{
    for (int i = 1; i < g_argc; ++i) {
        if (g_argv[i] && strcmp(g_argv[i], arg) == 0)
            return 1;
    }
    return 0;
}

const char *sysArgGetString(const char *arg)
{
    for (int i = 1; i < g_argc; ++i) {
        if (g_argv[i] && strcmp(g_argv[i], arg) == 0) {
            if (i + 1 < g_argc)
                return g_argv[i + 1];
        }
    }
    return NULL;
}

const char *sysGetTokenString(void)
{
    /* The N64 build reads a "token string" of debug switches (-level_XX,
     * -hardN, -m..., -d, -s, -j) from a cartridge register via osPiReadIo.
     * On PC there is no such register, so synthesise the same string from
     * the host command line: argv[1..] joined with single spaces. The N64
     * buffer is 60 bytes (G_TOKEN_STRING_LEN words); keep well inside it. */
    static char buf[256];
    static int  built = 0;

    if (!built) {
        size_t n = 0;
        buf[0] = '\0';
        for (int i = 1; i < g_argc && g_argv[i]; ++i) {
            size_t len = strlen(g_argv[i]);
            if (n + len + 2 >= sizeof(buf))
                break;
            if (n)
                buf[n++] = ' ';
            memcpy(buf + n, g_argv[i], len);
            n += len;
            buf[n] = '\0';
        }
        built = 1;
    }
    return buf;
}

/* --- CPU ---------------------------------------------------------------- */

#if defined(PLATFORM_WINDOWS)
  #define PORT_DO_YIELD() YieldProcessor()
#elif defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
  #include <immintrin.h>
  #define PORT_DO_YIELD() _mm_pause()
#else
  #define PORT_DO_YIELD() do { } while (0)
#endif

void sysCpuRelax(void)
{
    PORT_DO_YIELD();
}

/* --- Paths -------------------------------------------------------------- */

static char exeDir[512] = ".";

const char *sysGetExeDir(void)
{
#if defined(PLATFORM_WINDOWS)
    if (exeDir[0] == '.' && exeDir[1] == 0) {
        DWORD n = GetModuleFileNameA(NULL, exeDir, sizeof(exeDir) - 1);
        if (n) {
            char *slash = strrchr(exeDir, '\\');
            if (slash)
                *slash = 0;
        }
    }
#else
    if (exeDir[0] == '.' && exeDir[1] == 0) {
        char d[512];
        getExeDir(d, sizeof(d));
        if (d[0])
            snprintf(exeDir, sizeof(exeDir), "%s", d);
    }
#endif
    return exeDir;
}

/*
 * Expand the "$S/" (data dir) and "$E/" (exe dir) prefixes used throughout
 * the port. Anything else is returned unchanged (relative to the CWD).
 *
 * $E: directory containing the executable.
 * $S: "data/" next to the CWD if it exists there, else "data/" next to the
 *     executable (so running build-pc/ge007.*.exe from anywhere finds
 *     ./data/ when run from the repo root).
 */
const char *sysResolvePath(const char *path)
{
    /* D957 R23: per-thread result buffer (callers on the config, EEPROM,
     * sidecar and converter threads used to share one). Valid until the
     * next call on the same thread. */
    static _Thread_local char out[1024];
#if defined(PLATFORM_WINDOWS)
    static char exedir[1024] = "";
    if (!exedir[0]) {
        DWORD n = GetModuleFileNameA(NULL, exedir, sizeof(exedir) - 1);
        if (n) {
            char *slash = strrchr(exedir, '\\');
            if (slash)
                *slash = 0;
        } else {
            exedir[0] = 0;
        }
    }
#endif

    if (!strncmp(path, "$E/", 3)) {
#if defined(PLATFORM_WINDOWS)
        snprintf(out, sizeof(out), "%s\\%s", exedir, path + 3);
#else
        {
            /* D957 R24: the real exe dir, as documented and as on Windows. It
             * used to be CWD-relative, so a Finder / Steam launch (CWD "/" or
             * ~) never saw files next to the executable via "$E/". Callers
             * list "./" themselves as the CWD fallback. */
            static _Thread_local char pexe[1024];
            getExeDir(pexe, sizeof(pexe));
            if (pexe[0])
                snprintf(out, sizeof(out), "%s/%s", pexe, path + 3);
            else
                snprintf(out, sizeof(out), "./%s", path + 3);
        }
#endif
        return out;
    }
    if (!strncmp(path, "$S/", 3)) {
#if defined(PLATFORM_WINDOWS)
        if (_access("data", 0) == 0)
            snprintf(out, sizeof(out), "data\\%s", path + 3);
        else
            snprintf(out, sizeof(out), "%s\\data\\%s", exedir, path + 3);
#else
        /* D256: mirror the Windows branch. The ROM itself is found via
         * $S/ OR $E/ (exe dir) by romdataInit, so a launch from any CWD
         * (Steam shortcut, terminal in ~) runs fine while saves/config —
         * which only knew the CWD-relative path — silently failed to write.
         * Prefer CWD data/ (dev/repo workflow), else exe-dir data/, and
         * create the directory best-effort so first-run writes don't fail. */
        if (access("data", F_OK) == 0)
            snprintf(out, sizeof(out), "data/%s", path + 3);
        else {
            static char sexedir[1024] = "";
            if (!sexedir[0]) {
                getExeDir(sexedir, sizeof(sexedir));
            }
            if (sexedir[0])
                snprintf(out, sizeof(out), "%s/data/%s", sexedir, path + 3);
            else
                snprintf(out, sizeof(out), "data/%s", path + 3);
        }
        {
            char dirbuf[1024];
            char *slash;
            strncpy(dirbuf, out, sizeof(dirbuf) - 1);
            dirbuf[sizeof(dirbuf) - 1] = 0;
            slash = strrchr(dirbuf, '/');
            if (slash && slash != dirbuf)
                *slash = 0, mkdir(dirbuf, 0755); /* best effort; EEXIST is fine */
        }
#endif
        return out;
    }

    strncpy(out, path, sizeof(out) - 1);
    out[sizeof(out) - 1] = 0;
    return out;
}

/* --- Lifecycle ---------------------------------------------------------- */

void sysExit(int code)
{
    exit(code);
}
