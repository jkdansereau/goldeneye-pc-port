/*
 * D959: scheduling priority for the threads that pace frames.
 *
 * Under CPU load from another program (playtest 2026-10-15: a local LLM
 * running beside the game at 120 Hz) the render worker was handed frames
 * on time but started them up to 134 ms late, with game work ~1.3 ms and
 * draw ~1 ms: it was waiting for the CPU. The game thread is then blocked by
 * the one-slot mailbox, the wall-clock tick stretches, and the in-between
 * presents lose their rhythm (haze, stutter).
 *
 * Raise these threads one step above other programs, never to a real-time
 * class:
 *   Windows  SetThreadPriority HIGHEST / ABOVE_NORMAL (stays in the normal
 *            priority class; no MMCSS registration)
 *   macOS    QoS USER_INTERACTIVE (also keeps them on performance cores)
 *   Linux    per-thread nice -10 / -5; needs RLIMIT_NICE or CAP_SYS_NICE,
 *            otherwise refused and logged (SteamOS / desktop default)
 *
 * Off by default (D961); GE_THREADPRIO=1 turns it on.
 */

#include "platform.h"

#if defined(PLATFORM_WINDOWS)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
#elif defined(PLATFORM_MACOS)
  #include <pthread.h>
  #include <pthread/qos.h>
#else
  #include <unistd.h>
  #include <errno.h>
  #include <sys/syscall.h>
  #include <sys/resource.h>
#endif

#include "system.h"

extern char *getenv(const char *name);

void sysThreadRaisePriority(const char *role, int level)
{
    /* Opt-in (GE_THREADPRIO=1) since D961: the stalls this was written for
     * were the unowned Windows timer resolution, fixed at the root in
     * sysSleep(); the priority raise had no measured benefit and has not been
     * run on Deck / Mac / Linux. */
    const char *e = getenv("GE_THREADPRIO");
    if (e == NULL || e[0] != '1') {
        return;
    }
#if defined(PLATFORM_WINDOWS)
    const int prio = level >= 2 ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL;
    if (SetThreadPriority(GetCurrentThread(), prio)) {
        sysLogPrintf(LOG_NOTE, "D959: %s thread priority %s", role, level >= 2 ? "highest" : "above normal");
    } else {
        sysLogPrintf(LOG_WARNING, "D959: %s thread priority not raised (error %lu)", role, (unsigned long)GetLastError());
    }
#elif defined(PLATFORM_MACOS)
    (void)level;
    const int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    if (rc == 0) {
        sysLogPrintf(LOG_NOTE, "D959: %s thread QoS user-interactive", role);
    } else {
        sysLogPrintf(LOG_WARNING, "D959: %s thread QoS not raised (%d)", role, rc);
    }
#else
    int nice = level >= 2 ? -10 : -5;
    /* D1239: an unprivileged process may raise its own RLIMIT_NICE soft limit
     * up to the hard one. SteamOS ships `* hard nice -8`
     * (/etc/security/limits.d/15-proton-nice.conf, the limit Proton uses), so
     * the Deck allows nice -8 once the soft limit is lifted; clamp the request
     * to what the limit allows instead of being refused outright. */
    {
        static int s_rlimDone = 0;
        static int s_floor = 0;   /* most negative nice the limit allows */
        if (!s_rlimDone) {
            struct rlimit rl;
            s_rlimDone = 1;
            if (getrlimit(RLIMIT_NICE, &rl) == 0) {
                if (rl.rlim_cur < rl.rlim_max) {
                    struct rlimit nr = rl;
                    nr.rlim_cur = rl.rlim_max;
                    if (setrlimit(RLIMIT_NICE, &nr) == 0) rl = nr;
                }
                s_floor = rl.rlim_cur == RLIM_INFINITY ? -20 : 20 - (int)rl.rlim_cur;
                if (s_floor > 0) s_floor = 0;
                if (s_floor < -20) s_floor = -20;
            }
        }
        if (nice < s_floor) nice = s_floor;
    }
    const pid_t tid = (pid_t)syscall(SYS_gettid);
    if (setpriority(PRIO_PROCESS, (id_t)tid, nice) == 0) {
        sysLogPrintf(LOG_NOTE, "D959: %s thread nice %d", role, nice);
    } else {
        sysLogPrintf(LOG_NOTE, "D959: %s thread nice %d not permitted (errno %d); default priority", role, nice, errno);
    }
#endif
}
