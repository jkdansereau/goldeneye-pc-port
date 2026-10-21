/*
 * D1031: LLM spot-check harness - a view list in one run, and a prop dump.
 * Dev / capture tool; every part is inert unless its env var is set, and it
 * only moves the camera (through GE_CAMVIEW's path in camview.c) and reads
 * the prop table.
 *
 *   GE_SHOTLIST=<file>   one view per line: "name x,y,z,lx,ly,lz[,room[,prop[,snap]]]" ('#' comments).
 *                        The game visits each in turn, saves <GE_SHOTOUT>/<name>.png
 *                        and quits after the last one.
 *   GE_SHOTOUT=<dir>     output dir for the shots (default scratch/spot; must exist)
 *   GE_SHOTSETTLE=<n>    rendered frames a view is held before its shot (default 8)
 *   GE_SHOTSTART=<n>     rendered frames to wait after the level is up (default 30)
 *   GE_PROPDUMP=<file>   at that point, one JSON line per prop (obj / door / chr / weapon):
 *                        type, model name, position, rooms, bounding radius, flags
 *
 * D1044 follow-ups (all inert unless set):
 *   GE_SHOTGAME=1        GE_SHOTSTART counts from the first frame of gameplay (the player's own
 *                        camera, CAMERAMODE_FP) instead of from the level being up, so the
 *                        intro / "Nine years ago" caption length no longer matters; logs
 *                        "gameplay began at tick N". GE_SHOTGAMEMAX (4000) is the give-up tick.
 *   GE_SHOTINFO=<file>   one JSON line per view: the floor under the eye, its room, the camera
 *                        room, whether the view's prop was ON SCREEN (the game's own render
 *                        gate) and the final eye. Appended to.
 *   GE_SHOTSCOUT=1       skip (no shot, an info line with ok=0) any view whose eye has no floor
 *                        tile under it, or floats less than 20 / more than 600 above it.
 *   view line fields 8, 9: prop = prop index whose ON SCREEN flag goes in the info line (-1 =
 *                        none); snap > 0 puts the eye that many units above the floor tile
 *                        found under it (the final eye is in the info line).
 *   GE_SHOTHIDE=<prop>   hide that chr prop (CHRFLAG_HIDDEN) before the first view: a background-only pass,
 *                        whose difference with a normal pass is the target's pixels (--edge).
 *   GE_SHOTHUD=<n>       no views: a plain gameplay shot <GE_SHOTOUT>/hud.png, n frames after
 *                        GE_SHOTSTART, then quit (--hud). Pair with GE_INPUTSCRIPT to fire.
 *
 * Pair the dump run with GE_QUITFRAME (the dump is written at GE_SHOTSTART).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ultra64.h>
#include "bondtypes.h"
#include "bondconstants.h"
#include "game/chrobjdata.h"
#include "game/chrai.h"
#include "game/player.h"
#include "system.h"

extern void videoShotTo(const char *path);
extern void videoRequestQuit(const char *why);
extern s32 lvlGetCurrentStageToLoad(void);
extern StandTile *stanFindTileBelowPos(coord3d *pos, u8 *rooms, f32 *yRtn);
extern enum CAMERAMODE g_CameraMode;   /* the game's mode (the player's own cameramode field is only 0 / 1) */

#define SPOT_MAXVIEWS 512

struct SpotView {
    char name[64];
    float eye[3], at[3];
    int room;
    int prop;       /* prop index whose ON SCREEN flag is reported, or -1 */
    float snap;     /* > 0: eye height above the floor tile under it */
    int hasfloor;   /* the floor probe (once per view) */
    float floory;
    int tileroom;
};

static struct SpotView s_views[SPOT_MAXVIEWS];
static int s_nviews, s_cur, s_cnt, s_waiting, s_inited, s_ticks, s_dumped, s_quit;
static int s_settle = 8, s_start = 30;
static int s_gamewait, s_gamemax = 4000, s_began, s_waitticks, s_scout, s_probed, s_hide = -1, s_hud = -1, s_hudcnt;
static char s_out[200] = "scratch/spot";
static char s_info[260];

static void spotInit(void)
{
    const char *e;
    FILE *f;
    char line[256];
    s_inited = 1;
    if ((e = getenv("GE_SHOTOUT")) && *e)
        snprintf(s_out, sizeof(s_out), "%s", e);
    if ((e = getenv("GE_SHOTSETTLE")) && atoi(e) > 0)
        s_settle = atoi(e);
    if ((e = getenv("GE_SHOTSTART")) && atoi(e) >= 0)
        s_start = atoi(e);
    s_gamewait = (e = getenv("GE_SHOTGAME")) && atoi(e) > 0;
    if ((e = getenv("GE_SHOTGAMEMAX")) && atoi(e) > 0)
        s_gamemax = atoi(e);
    s_scout = (e = getenv("GE_SHOTSCOUT")) && atoi(e) > 0;
    if ((e = getenv("GE_SHOTINFO")) && *e)
        snprintf(s_info, sizeof(s_info), "%s", e);
    if ((e = getenv("GE_SHOTHIDE")) && *e)
        s_hide = atoi(e);
    if ((e = getenv("GE_SHOTHUD")) && *e)
        s_hud = atoi(e);
    if (!(e = getenv("GE_SHOTLIST")) || !*e)
        return;
    if (!(f = fopen(e, "r"))) {
        sysLogPrintf(LOG_WARNING, "spotcheck: cannot open GE_SHOTLIST '%s'", e);
        return;
    }
    while (s_nviews < SPOT_MAXVIEWS && fgets(line, sizeof(line), f)) {
        struct SpotView *v = &s_views[s_nviews];
        char *p = line;
        size_t n = 0;
        int room = -1, prop = -1;
        float snap = 0.0f;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || !*p)
            continue;
        while (p[n] && p[n] != ' ' && p[n] != '\t' && n < sizeof(v->name) - 1)
            n++;
        memcpy(v->name, p, n);
        v->name[n] = 0;
        if (sscanf(p + n, "%f,%f,%f,%f,%f,%f,%d,%d,%f", &v->eye[0], &v->eye[1], &v->eye[2], &v->at[0], &v->at[1], &v->at[2], &room, &prop,
                   &snap) < 6) {
            sysLogPrintf(LOG_WARNING, "spotcheck: bad GE_SHOTLIST line: %s", line);
            continue;
        }
        v->room = room;
        v->prop = prop;
        v->snap = snap;
        s_nviews++;
    }
    fclose(f);
    sysLogPrintf(LOG_NOTE, "spotcheck: %d views from GE_SHOTLIST -> %s (settle %d, start %d) (D1031)", s_nviews, s_out, s_settle, s_start);
}

static const char *propModelName(const PropRecord *p, float *radius)
{
    const Model *m = NULL;
    const char *name = NULL;
    *radius = -1.0f;
    switch (p->type) {
    case PROP_TYPE_OBJ:
    case PROP_TYPE_DOOR:
    case PROP_TYPE_WEAPON: {
        const ObjectRecord *o = p->obj;
        /* D1052: like the m/m->obj check below -- a prop not yet (or no
         * longer) fully instantiated can hold a small raw offset here
         * instead of a real pointer (seen as a crash at a near-null fault
         * address when the stage's props are stale, e.g. the attract-loop
         * cast roll after a demo/level leaves g_CurrentPlayer set but
         * g_Props pointing at torn-down data). */
        if (!o || (unsigned long)(size_t)o < 0x100000UL)
            return NULL;
        m = o->model;
        if (p->type != PROP_TYPE_WEAPON && PitemZ_entries && o->obj >= 0 && o->obj < g_PitemZCount)
            name = PitemZ_entries[o->obj].filename;
        break;
    }
    case PROP_TYPE_CHR: {
        const ChrRecord *c = p->chr;
        if (!c || (unsigned long)(size_t)c < 0x100000UL)
            return NULL;
        m = c->model;
        if (c_item_entries && c->bodynum >= 0)
            name = c_item_entries[c->bodynum].filename;
        break;
    }
    default:
        return NULL;
    }
    /* D1044: by gameplay some models are not instantiated yet - obj holds a small offset, not a pointer */
    if (m && (unsigned long)(size_t)m >= 0x100000UL && m->obj && (unsigned long)(size_t)m->obj >= 0x100000UL)
        *radius = m->obj->BoundingVolumeRadius * m->scale;
    return name ? name : "?";
}

static void spotPropDump(const char *path)
{
    FILE *f = fopen(path, "w");
    int i, n = 0;
    s32 max = g_MaxProps;
    if (!f) {
        sysLogPrintf(LOG_WARNING, "spotcheck: cannot write GE_PROPDUMP '%s'", path);
        return;
    }
    /* D1052: g_Props[] is a fixed-size array (PORT_PROPS_CEIL), never NULL,
     * but g_MaxProps is not otherwise bound-checked against it here; clamp
     * defensively so a corrupted count can't walk off the array. */
    if (max < 0 || max > PORT_PROPS_CEIL)
        max = PORT_PROPS_CEIL;
    for (i = 0; i < max; i++) {
        const PropRecord *p = &g_Props[i];
        static const char *const kType[] = { "nul", "obj", "door", "chr", "weapon" };
        const char *name;
        float r;
        int k;
        if (p->type < PROP_TYPE_OBJ || p->type > PROP_TYPE_WEAPON || !p->voidp)
            continue;
        name = propModelName(p, &r);
        fprintf(f, "{\"i\":%d,\"type\":\"%s\",\"model\":\"%s\",\"pos\":[%.1f,%.1f,%.1f],\"radius\":%.1f,\"flags\":%u,\"rooms\":[", i, kType[p->type],
                name ? name : "", p->pos.x, p->pos.y, p->pos.z, r, (unsigned)p->flags);
        for (k = 0; k < PROPRECORD_STAN_ROOM_LEN && p->rooms[k] != 0xff; k++)
            fprintf(f, "%s%d", k ? "," : "", (int)p->rooms[k]);
        fprintf(f, "]}\n");
        n++;
    }
    fclose(f);
    sysLogPrintf(LOG_NOTE, "spotcheck: GE_PROPDUMP wrote %d props of stage %d to %s (D1031)", n, (int)lvlGetCurrentStageToLoad(), path);
}

/* D1044: one JSON line per view in GE_SHOTINFO (shot = 0: skipped by the scout) */
static void spotInfo(const struct SpotView *v, const char *why, int shot)
{
    FILE *f;
    int onscreen = -1;
    if (!s_info[0] || !(f = fopen(s_info, "a")))
        return;
    if (v->prop >= 0 && v->prop < g_MaxProps)
        onscreen = (g_Props[v->prop].flags & PROPFLAG_ONSCREEN) ? 1 : 0;
    fprintf(f, "{\"name\":\"%s\",\"ok\":%d,\"why\":\"%s\",\"eye\":[%.1f,%.1f,%.1f],\"floor\":%d,\"floory\":%.1f,\"tileroom\":%d,"
               "\"camroom\":%d,\"onscreen\":%d}\n",
            v->name, shot, why, v->eye[0], v->eye[1], v->eye[2], v->hasfloor, v->floory, v->tileroom,
            g_CurrentPlayer && g_CurrentPlayer->cameratile ? (int)g_CurrentPlayer->cameratile->room : -1, onscreen);
    fclose(f);
}

/* D1044: what is under this eye? Called once per view, before it is placed. */
static int spotProbeEye(struct SpotView *v)
{
    coord3d p;
    f32 floory = 0.0f;
    StandTile *t;
    p.x = v->eye[0]; p.y = v->eye[1]; p.z = v->eye[2];
    t = stanFindTileBelowPos(&p, NULL, &floory);
    v->hasfloor = t != NULL;
    v->floory = t ? floory : 0.0f;
    v->tileroom = t ? (int)t->room : -1;
    if (t && v->snap > 0.0f)
        v->eye[1] = floory + v->snap;
    if (s_scout && (!t || v->eye[1] - floory < 20.0f || v->eye[1] - floory > 600.0f)) {
        spotInfo(v, !t ? "nofloor" : "height", 0);
        return 0;
    }
    return 1;
}

/* camview.c's per-frame hook. Returns 1 with the view to place this frame. */
int portSpotTick(float eye[3], float at[3], int *room)
{
    const char *e;
    if (!s_inited)
        spotInit();
    if (!g_CurrentPlayer)
        return 0;
    if (s_gamewait && !s_began) {   /* D1044: wait for the player's own camera, not a frame count */
        if (g_CameraMode == CAMERAMODE_FP || ++s_waitticks > s_gamemax) {
            s_began = 1;
            sysLogPrintf(LOG_NOTE, "spotcheck: gameplay began at tick %d (cameramode %d)%s (D1044)", s_waitticks, (int)g_CameraMode,
                         g_CameraMode == CAMERAMODE_FP ? "" : " - gave up waiting");
        } else
            return 0;
    }
    if (s_ticks++ < s_start)
        return 0;
    if (!s_dumped) {
        s_dumped = 1;
        if ((e = getenv("GE_PROPDUMP")) && *e) {
            spotPropDump(e);
            if (!s_nviews && s_hud < 0 && s_gamewait && !s_quit++)   /* D1044: a dump-only run ends itself */
                videoRequestQuit("GE_PROPDUMP");
        }
        if (s_hide >= 0 && s_hide < g_MaxProps && g_Props[s_hide].type == PROP_TYPE_CHR && g_Props[s_hide].voidp) {
            g_Props[s_hide].chr->chrflags |= CHRFLAG_HIDDEN;   /* the AI 'hide' command's flag: not drawn, not hit */
            sysLogPrintf(LOG_NOTE, "spotcheck: prop %d hidden for the background pass (D1044)", s_hide);
        } else if (s_hide >= 0)
            sysLogPrintf(LOG_WARNING, "spotcheck: GE_SHOTHIDE=%d is not a chr prop; nothing hidden", s_hide);
    }
    if (s_hud >= 0 && !s_nviews) {   /* D1044: a plain gameplay shot, camera untouched */
        if (!s_quit && s_hudcnt++ == s_hud) {
            char path[320];
            snprintf(path, sizeof(path), "%s/hud.png", s_out);
            s_waiting = 1;
            videoShotTo(path);
        }
        return 0;
    }
    if (!s_nviews)
        return 0;
    if (s_cur >= s_nviews) {
        if (!s_quit++) {
            sysLogPrintf(LOG_NOTE, "spotcheck: all %d views taken (D1031)", s_nviews);
            videoRequestQuit("GE_SHOTLIST");
        }
        return 0;
    }
    {
        struct SpotView *v = &s_views[s_cur];
        if (!s_probed) {
            s_probed = 1;
            if (!spotProbeEye(v)) {   /* scout: unusable eye, next view */
                s_probed = 0;
                s_cur++;
                return 0;
            }
        }
        memcpy(eye, v->eye, sizeof(v->eye));
        memcpy(at, v->at, sizeof(v->at));
        *room = v->room;
        if (!s_waiting && ++s_cnt >= s_settle) {
            char path[320];
            snprintf(path, sizeof(path), "%s/%s.png", s_out, v->name);
            s_waiting = 1;
            s_cnt = 0;
            spotInfo(v, "shot", 1);
            videoShotTo(path);
        } else if (s_waiting && ++s_cnt > 240) {
            sysLogPrintf(LOG_WARNING, "spotcheck: view '%s': no shot after 240 frames, skipped", v->name);
            s_waiting = 0;
            s_cnt = 0;
            s_probed = 0;
            s_cur++;
        }
    }
    return 1;
}

void portSpotShotDone(int ok)
{
    if (s_hud >= 0 && !s_nviews) {
        if (!ok)
            sysLogPrintf(LOG_WARNING, "spotcheck: hud screenshot failed");
        s_waiting = 0;
        if (!s_quit++)
            videoRequestQuit("GE_SHOTHUD");
        return;
    }
    if (s_cur < s_nviews && s_waiting) {
        if (!ok)
            sysLogPrintf(LOG_WARNING, "spotcheck: view '%s': screenshot failed", s_views[s_cur].name);
        s_waiting = 0;
        s_cnt = 0;
        s_probed = 0;
        s_cur++;
    }
}
