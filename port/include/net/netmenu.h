#ifndef PORT_NET_NETMENU_H
#define PORT_NET_NETMENU_H

/*
 * D1067: the in-game co-op UI's model -- the "Online" page of the F10
 * options overlay / front-end PC Options (port/src/optionsoverlay.c draws
 * and routes; this file owns the persisted fields, the text editor and the
 * Host / Join / Leave actions). GE_ONLINE only; the faithful build links
 * none of it.
 *
 * Persisted in ge007.ini like every other option: Net.Name, Net.HostPort,
 * Net.JoinAddress (strings, so a half-typed value never breaks the load).
 */

#include <SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { NETMENU_NAME = 0, NETMENU_PORT, NETMENU_ADDR, NETMENU_FIELDS };

/* The field's display text (the live edit buffer plus a cursor while it is
 * being edited; "-" for an empty field). */
void netmenuFieldText(int field, char *out, int n);

/* Text editing. Begin from the row activation; the host thread then feeds
 * the key and text events (video.c, through optionsBindingKeyDown and the
 * SDL_TEXTINPUT case) until Enter commits (saved to the ini) or Esc
 * cancels. */
void netmenuEditBegin(int field);
int  netmenuEditActive(void);
/* 1 = the event was consumed by the editor. */
int  netmenuEditKeyDown(const SDL_KeyboardEvent *ev);
void netmenuEditText(const char *utf8);

/* The actions (game thread / overlay thread). */
void netmenuHost(void);
void netmenuJoin(void);
void netmenuLeave(void);
/* D1092: the campaign co-op mission picker (Net.CoopMission = stage id,
 * -1 off; Net.CoopDifficulty 0..2). Cycle dir > 0 / < 0; Text is the value
 * column; Start (host, mission chosen, client connected) selects the co-op
 * request and launches the stage; returns 0 launched, -1 not allowed. */
enum { NETMENU_COOP_MISSION = 0, NETMENU_COOP_DIFF, NETMENU_COOP_START };
void netmenuCoopCycle(int what, int dir);
void netmenuCoopText(int what, char *out, int n);
int  netmenuCoopStart(void);

/* One-line status for the Online page; returns netplayStatus()'s code. */
int  netmenuStatus(char *out, int n);

/* The configured values (host port parsed; 0 = default). */
const char *netmenuName(void);
const char *netmenuJoinAddress(void);
int  netmenuHostPort(void);

/* Per-frame harness hook (netplayFrameHook, game thread): GE_NETUI_HOST=1 /
 * GE_NETUI_JOIN=<addr> drive the same Host/Join actions the page does and
 * GE_NETUI_START=<mp stage id> has the host launch that MP stage once the
 * client is in -- proving the UI path converges with the env-var path.
 * Inert unless one of the variables is set. */
void netmenuHarnessTick(void);

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_NETMENU_H */
