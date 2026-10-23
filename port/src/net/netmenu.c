/*
 * D1067: the in-game co-op UI's model (see port/include/net/netmenu.h).
 * GE_ONLINE only (the port/src/net directory is globbed into the build only then).
 *
 * Threading: the field buffers are touched by the SDL host thread (key /
 * text events), the overlay's input tick and draw, and the game thread
 * (Host/Join); a spin lock covers the buffers. The Host/Join actions run
 * on the overlay thread and call the netplay start functions, which are
 * non-blocking (the session goes live from netplayFrameHook).
 */

#include <PR/ultratypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "platform.h"
#include "system.h"
#include "config.h"
#include "net/net.h"
#include "net/netplay.h"
#include "net/netmenu.h"
#include "net/coopmode.h"
#include "bondconstants.h"   /* LEVELID_* (D1092) */

/* D38: <string.h> resolves to the decomp stub; declare what is used. */
extern void *memset(void *s, int c, unsigned long long n);
extern unsigned long long strlen(const char *s);
extern int strcmp(const char *a, const char *b);
extern char *strncpy(char *d, const char *s, unsigned long long n);

#define NM_NAME_MAX 23    /* NP_NAME_WIRE_SIZE - 1 */
#define NM_PORT_MAX 5
#define NM_ADDR_MAX 63

static char s_name[NM_NAME_MAX + 1] = "";
static char s_port[NM_PORT_MAX + 1] = "";
static char s_addr[NM_ADDR_MAX + 1] = "";

static SDL_SpinLock s_lock;
static int  s_editField = -1;               /* -1 = not editing */
static char s_edit[NM_ADDR_MAX + 1];
static int  s_editLen = 0;

/* D1092: campaign co-op mission picker. */
static const struct { int stage; const char *label; } kCoopStages[] = {
    /* every campaign mission, in campaign order (D1093) */
    { LEVELID_DAM, "Dam" }, { LEVELID_FACILITY, "Facility" },
    { LEVELID_RUNWAY, "Runway" }, { LEVELID_SURFACE, "Surface 1" },
    { LEVELID_BUNKER1, "Bunker 1" }, { LEVELID_SILO, "Silo" },
    { LEVELID_FRIGATE, "Frigate" }, { LEVELID_SURFACE2, "Surface 2" },
    { LEVELID_BUNKER2, "Bunker 2" }, { LEVELID_STATUE, "Statue" },
    { LEVELID_ARCHIVES, "Archives" }, { LEVELID_STREETS, "Streets" },
    { LEVELID_DEPOT, "Depot" }, { LEVELID_TRAIN, "Train" },
    { LEVELID_JUNGLE, "Jungle" }, { LEVELID_CONTROL, "Control" },
    { LEVELID_CAVERNS, "Caverns" }, { LEVELID_CRADLE, "Cradle" },
    { LEVELID_AZTEC, "Aztec" }, { LEVELID_EGYPT, "Egyptian" },
};
#define NM_COOP_STAGES ((int)(sizeof(kCoopStages) / sizeof(kCoopStages[0])))
static const char *const kCoopDiff[3] = { "Agent", "Secret Agent", "00 Agent" };
static int s_coopMission = -1;   /* stage id, -1 = off */
static int s_coopDiff = 0;

static int coopIndex(void)   /* -1 = off / not in the table */
{
    for (int i = 0; i < NM_COOP_STAGES; i++)
        if (kCoopStages[i].stage == s_coopMission)
            return i;
    return -1;
}

PD_CONSTRUCTOR static void netmenuConfigInit(void)
{
    configRegisterInt("Net.CoopMission", &s_coopMission, -1, 255);
    configRegisterInt("Net.CoopDifficulty", &s_coopDiff, 0, 2);
    configRegisterString("Net.Name", s_name, sizeof(s_name));
    configRegisterString("Net.HostPort", s_port, sizeof(s_port));
    configRegisterString("Net.JoinAddress", s_addr, sizeof(s_addr));
}

static char *fieldBuf(int f, int *cap)
{
    switch (f) {
    case NETMENU_NAME: *cap = (int)sizeof(s_name); return s_name;
    case NETMENU_PORT: *cap = (int)sizeof(s_port); return s_port;
    case NETMENU_ADDR: *cap = (int)sizeof(s_addr); return s_addr;
    default: *cap = 0; return NULL;
    }
}

static int fieldMax(int f)
{
    return f == NETMENU_NAME ? NM_NAME_MAX : f == NETMENU_PORT ? NM_PORT_MAX : NM_ADDR_MAX;
}

/* One typed character is accepted for the field (ASCII only; the port is
 * digits; an address has no spaces). */
static int charOk(int f, unsigned char c)
{
    if (f == NETMENU_PORT)
        return c >= '0' && c <= '9';
    if (f == NETMENU_ADDR)
        return c > 0x20 && c < 0x7f;
    return c >= 0x20 && c < 0x7f;
}

void netmenuFieldText(int field, char *out, int n)
{
    int cap;
    char *b = fieldBuf(field, &cap);
    if (n <= 0)
        return;
    out[0] = 0;
    if (!b)
        return;
    SDL_AtomicLock(&s_lock);
    if (s_editField == field)
        snprintf(out, (size_t)n, "%s_", s_edit);
    else if (b[0])
        snprintf(out, (size_t)n, "%s", b);
    else if (field == NETMENU_PORT)
        snprintf(out, (size_t)n, "%d (default)", NET_DEFAULT_PORT);
    else if (field == NETMENU_NAME)
        snprintf(out, (size_t)n, "(default)");
    else
        snprintf(out, (size_t)n, "(enter address)");
    SDL_AtomicUnlock(&s_lock);
}

void netmenuEditBegin(int field)
{
    int cap;
    char *b = fieldBuf(field, &cap);
    if (!b)
        return;
    SDL_AtomicLock(&s_lock);
    snprintf(s_edit, sizeof(s_edit), "%s", b);
    s_editLen = (int)strlen(s_edit);
    s_editField = field;
    SDL_AtomicUnlock(&s_lock);
    SDL_StartTextInput();
}

int netmenuEditActive(void)
{
    return s_editField >= 0;
}

static void editEnd(int commit)
{
    int cap;
    SDL_AtomicLock(&s_lock);
    if (s_editField >= 0) {
        char *b = fieldBuf(s_editField, &cap);
        if (commit && b)
            snprintf(b, (size_t)cap, "%s", s_edit);
        s_editField = -1;
    }
    SDL_AtomicUnlock(&s_lock);
    if (commit)
        configSave();
}

int netmenuEditKeyDown(const SDL_KeyboardEvent *ev)
{
    if (s_editField < 0)
        return 0;
    if (ev->repeat && ev->keysym.sym != SDLK_BACKSPACE)
        return 1;
    switch (ev->keysym.sym) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        editEnd(1);
        break;
    case SDLK_ESCAPE:
        editEnd(0);
        break;
    case SDLK_BACKSPACE:
        SDL_AtomicLock(&s_lock);
        if (s_editLen > 0)
            s_edit[--s_editLen] = 0;
        SDL_AtomicUnlock(&s_lock);
        break;
    case SDLK_DELETE:
        SDL_AtomicLock(&s_lock);
        s_edit[0] = 0;
        s_editLen = 0;
        SDL_AtomicUnlock(&s_lock);
        break;
    case SDLK_v:
        if (ev->keysym.mod & KMOD_CTRL) {   /* paste */
            char *t = SDL_GetClipboardText();
            if (t) {
                netmenuEditText(t);
                SDL_free(t);
            }
        }
        break;
    default:
        break;
    }
    return 1;
}

void netmenuEditText(const char *utf8)
{
    const unsigned char *p = (const unsigned char *)utf8;
    if (s_editField < 0 || !p)
        return;
    SDL_AtomicLock(&s_lock);
    for (; *p; p++) {
        if (s_editLen >= fieldMax(s_editField))
            break;
        if (charOk(s_editField, *p)) {
            s_edit[s_editLen++] = (char)*p;
            s_edit[s_editLen] = 0;
        }
    }
    SDL_AtomicUnlock(&s_lock);
}

const char *netmenuName(void) { return s_name; }
const char *netmenuJoinAddress(void) { return s_addr; }

int netmenuHostPort(void)
{
    long n = s_port[0] ? strtol(s_port, NULL, 10) : 0;
    return (n >= 1 && n <= 65535) ? (int)n : 0;
}

void netmenuHost(void)
{
    sysLogPrintf(LOG_NOTE, "netmenu: Host game (port %d)", netmenuHostPort());
    (void)netplayStartHost((u16)netmenuHostPort(), s_name);
}

void netmenuJoin(void)
{
    sysLogPrintf(LOG_NOTE, "netmenu: Join game '%s'", s_addr);
    (void)netplayStartJoin(s_addr, (u16)netmenuHostPort(), s_name);
}

void netmenuLeave(void)
{
    netplayStop();
}

int netmenuStatus(char *out, int n)
{
    return netplayStatus(out, n);
}

/* D1092: dir > 0 forward, < 0 backward; Off -> stages -> Off. */
void netmenuCoopCycle(int what, int dir)
{
    if (what == NETMENU_COOP_MISSION) {
        int i = coopIndex();   /* -1 = Off; ring has NM_COOP_STAGES + 1 slots */
        int slot = (i + 1 + (dir >= 0 ? 1 : NM_COOP_STAGES)) % (NM_COOP_STAGES + 1);
        s_coopMission = slot == 0 ? -1 : kCoopStages[slot - 1].stage;
    } else {
        s_coopDiff = (s_coopDiff + (dir >= 0 ? 1 : 2)) % 3;
    }
    configSave();
}

/* 0 = Start is allowed; otherwise the reason text. */
static const char *coopStartBlock(void)
{
    char st[96];
    int code = netplayStatus(st, sizeof(st));
    if (coopIndex() < 0)
        return "choose a mission";
    if (code == 1)
        return "waiting for partner";
    if (code != 3)
        return "host first";
    return NULL;
}

void netmenuCoopText(int what, char *out, int n)
{
    int i;
    const char *why;
    if (n <= 0)
        return;
    if (what == NETMENU_COOP_MISSION) {
        i = coopIndex();
        snprintf(out, (size_t)n, "%s", i < 0 ? "Off (multiplayer)" : kCoopStages[i].label);
    } else if (what == NETMENU_COOP_DIFF) {
        snprintf(out, (size_t)n, "%s", kCoopDiff[s_coopDiff < 0 || s_coopDiff > 2 ? 0 : s_coopDiff]);
    } else {
        why = coopStartBlock();
        snprintf(out, (size_t)n, "%s", why ? why : "ready");
    }
}

int netmenuCoopStart(void)
{
    int i = coopIndex();
    if (coopStartBlock())
        return -1;
    sysLogPrintf(LOG_NOTE, "netmenu: Start mission: stage %d (%s) difficulty %d",
                 kCoopStages[i].stage, kCoopStages[i].label, s_coopDiff);
    netCoopHostSelect(kCoopStages[i].stage, s_coopDiff);
    return netplayLaunchMpStage(kCoopStages[i].stage);
}

/* D1095: the front end's own solo launch (briefing / 007 options) while
 * hosting with a partner connected becomes a co-op launch of that mission, so
 * the normal mission select works as well as the F10 picker. 007 mode
 * (difficulty 3, custom parameters) stays a solo launch. */
int netmenuCoopFromSolo(s32 stage, int difficulty)
{
    extern s32 briefingpage;
    char st[96];
    s32 keep;
    int rc;
    if (!netCoopStageIsCampaign(stage) || difficulty < 0 || difficulty > 2)
        return 0;
    if (netplayStatus(st, sizeof(st)) != 3)
        return 0;
    sysLogPrintf(LOG_NOTE, "netmenu: mission select -> co-op stage %d difficulty %d",
                 (int)stage, difficulty);
    netCoopHostSelect(stage, difficulty);
    keep = briefingpage;
    rc = netplayLaunchMpStage(stage);
    /* the launch sets briefingpage = -1 (no solo save at the stage end), but the
     * briefing's constructor still runs once this frame (menu changes are
     * deferred) and indexes mission_folder_setup_entries[briefingpage]: keep the
     * page until the stage is entered (netplay.c npEndFlowTick resets it) */
    briefingpage = keep;
    return rc == 0;
}

/* ---- the GE_NETUI_* harness (inert unless set) ----------------------- */

void netmenuHarnessTick(void)
{
    static int s_init = 0, s_host = 0, s_stage = -1, s_done = 0, s_launched = 0;
    static const char *s_join = NULL;
    static unsigned s_frames = 0;
    char st[96];
    int code;

    if (!s_init) {
        const char *h = getenv("GE_NETUI_HOST");
        const char *st_ = getenv("GE_NETUI_START");
        s_init = 1;
        s_host = (h && *h && strcmp(h, "0") != 0);
        s_join = getenv("GE_NETUI_JOIN");
        if (s_join && !*s_join)
            s_join = NULL;
        s_stage = (st_ && *st_) ? atoi(st_) : -1;
    }
    if (!s_host && !s_join)
        return;
    s_frames++;
    if (s_frames < 240)    /* let the front end come up first */
        return;
    code = netmenuStatus(st, sizeof(st));
    if (!s_done && code == 0) {
        s_done = 1;
        if (s_host) {
            sysLogPrintf(LOG_NOTE, "netmenu: GE_NETUI_HOST -> Host game");
            netmenuHost();
        } else {
            /* the same start call the Join action makes, with the
             * harness' address (the persisted field is left alone). */
            sysLogPrintf(LOG_NOTE, "netmenu: GE_NETUI_JOIN -> Join game '%s'",
                         s_join);
            (void)netplayStartJoin(s_join, (u16)netmenuHostPort(), s_name);
        }
        return;
    }
    if (s_host && s_stage >= 0 && code == 3 && !s_launched &&
        s_frames > 480) {
        s_launched = 1;
        sysLogPrintf(LOG_NOTE,
            "netmenu: GE_NETUI_START -> the host launches MP stage %d",
            s_stage);
        (void)netplayLaunchMpStage(s_stage);
    }
}
