#ifndef _CAMTRACE_H
#define _CAMTRACE_H
/* D1216: camera trace, GE_CAMTRACE=<file> (port/src/camtrace.c). */
#ifdef __cplusplus
extern "C" {
#endif
int portCamTraceOn(void);
void portCamTrace(char kind, const char *fmt, ...);
#ifdef __cplusplus
}
#endif
#endif
