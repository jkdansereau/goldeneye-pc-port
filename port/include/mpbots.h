#ifndef PORT_MPBOTS_H
#define PORT_MPBOTS_H

#ifdef __cplusplus
extern "C" {
#endif

void mpBotsRequest(void);
void mpBotsGameTick(void);
int mpBotsActive(void);
int mpBotsPadsEnabled(void);
int mpBotsMuteSfx(void);
unsigned mpBotsPad(int seat, signed char *x, signed char *y);
int mpBotsView(int rect[4]);

#ifdef __cplusplus
}
#endif

#endif
