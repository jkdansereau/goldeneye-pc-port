/*
 * D1216: per-poll / per-tick / per-present camera trace, inert unless
 * GE_CAMTRACE=<file> is set. One line per event; the first two fields are the
 * kind and the time (us, sysGetMicroseconds).
 *
 *   P  scheduler thread, mouse poll: raw dx, dy, dt scale
 *   H  hipfire direct write: degrees applied, theta, verta after it
 *   R  game thread, each retrace: elapsed counts, gate, pendingGfx
 *   F  game thread, frame built: deltaFrames, counts since the last frame
 *   C  game thread, camera read: theta verta autoaimx autoaimy speedtheta clocktimer
 *   I  render thread, interp tick: S dS delay n alphas...
 *   D  render thread, present: slot late swap simTime yawDrawn pitchDrawn why
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <SDL.h>
#include "system.h"
#include "camtrace.h"

static int s_on = -1;
static FILE *s_f;
static SDL_SpinLock s_lock;
static unsigned s_lines;

int portCamTraceOn(void)
{
    if (s_on < 0) {
        SDL_AtomicLock(&s_lock);
        if (s_on < 0) {
            const char *e = getenv("GE_CAMTRACE");
            if (e && *e) {
                s_f = fopen(e, "w");
                if (s_f) setvbuf(s_f, NULL, _IOFBF, 1 << 20);
            }
            s_on = s_f != NULL;
        }
        SDL_AtomicUnlock(&s_lock);
    }
    return s_on;
}

void portCamTrace(char kind, const char *fmt, ...)
{
    if (!portCamTraceOn()) return;
    const unsigned long long t = (unsigned long long)sysGetMicroseconds();
    va_list ap;
    SDL_AtomicLock(&s_lock);
    fprintf(s_f, "%c %llu ", kind, t);
    va_start(ap, fmt);
    vfprintf(s_f, fmt, ap);
    va_end(ap);
    fputc('\n', s_f);
    if ((++s_lines & 0x3ff) == 0) fflush(s_f);   /* a quit may skip atexit */
    SDL_AtomicUnlock(&s_lock);
}
