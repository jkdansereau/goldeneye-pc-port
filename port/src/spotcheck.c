/*
 * D1031: LLM spot-check harness - a view list in one run, and a prop dump.
 * Dev / capture tool; every part is inert unless its env var is set, and it
 * only moves the camera (through GE_CAMVIEW's path in camview.c) and reads
 * the prop table.
 *
 *   GE_SHOTLIST=<file>   one view per line: "name x,y,z,lx,ly,lz[,room]" ('#' comments).
 *                        The game visits each in turn, saves <GE_SHOTOUT>/<name>.png
 *                        and quits after the last one.
 *   GE_SHOTOUT=<dir>     output dir for the shots (default scratch/spot; must exist)
 *   GE_SHOTSETTLE=<n>    rendered frames a view is held before its shot (default 8)
 *   GE_SHOTSTART=<n>     rendered frames to wait after the level is up (default 30)
 *   GE_PROPDUMP=<file>   at that point, one JSON line per prop (obj / door / chr / weapon):
 *                        type, model name, position, rooms, bounding radius, flags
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

#define SPOT_MAXVIEWS 512

struct SpotView {
    char name[64];
    float eye[3], at[3];
    int room;
};

static struct SpotView s_views[SPOT_MAXVIEWS];
static int s_nviews, s_cur, s_cnt, s_waiting, s_inited, s_ticks, s_dumped, s_quit;
static int s_settle = 8, s_start = 30;
static char s_out[200] = "scratch/spot";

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
        int room = -1;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || !*p)
            continue;
        while (p[n] && p[n] != ' ' && p[n] != '\t' && n < sizeof(v->name) - 1)
            n++;
        memcpy(v->name, p, n);
        v->name[n] = 0;
        if (sscanf(p + n, "%f,%f,%f,%f,%f,%f,%d", &v->eye[0], &v->eye[1], &v->eye[2], &v->at[0], &v->at[1], &v->at[2], &room) < 6) {
            sysLogPrintf(LOG_WARNING, "spotcheck: bad GE_SHOTLIST line: %s", line);
            continue;
        }
        v->room = room;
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
        if (!o)
            return NULL;
        m = o->model;
        if (p->type != PROP_TYPE_WEAPON && PitemZ_entries && o->obj >= 0 && o->obj < g_PitemZCount)
            name = PitemZ_entries[o->obj].filename;
        break;
    }
    case PROP_TYPE_CHR: {
        const ChrRecord *c = p->chr;
        if (!c)
            return NULL;
        m = c->model;
        if (c_item_entries && c->bodynum >= 0)
            name = c_item_entries[c->bodynum].filename;
        break;
    }
    default:
        return NULL;
    }
    if (m && m->obj)
        *radius = m->obj->BoundingVolumeRadius * m->scale;
    return name ? name : "?";
}

static void spotPropDump(const char *path)
{
    FILE *f = fopen(path, "w");
    int i, n = 0;
    if (!f) {
        sysLogPrintf(LOG_WARNING, "spotcheck: cannot write GE_PROPDUMP '%s'", path);
        return;
    }
    for (i = 0; i < g_MaxProps; i++) {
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

/* camview.c's per-frame hook. Returns 1 with the view to place this frame. */
int portSpotTick(float eye[3], float at[3], int *room)
{
    const char *e;
    if (!s_inited)
        spotInit();
    if (!g_CurrentPlayer || s_ticks++ < s_start)
        return 0;
    if (!s_dumped) {
        s_dumped = 1;
        if ((e = getenv("GE_PROPDUMP")) && *e)
            spotPropDump(e);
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
        const struct SpotView *v = &s_views[s_cur];
        memcpy(eye, v->eye, sizeof(v->eye));
        memcpy(at, v->at, sizeof(v->at));
        *room = v->room;
        if (!s_waiting && ++s_cnt >= s_settle) {
            char path[320];
            snprintf(path, sizeof(path), "%s/%s.png", s_out, v->name);
            s_waiting = 1;
            s_cnt = 0;
            videoShotTo(path);
        } else if (s_waiting && ++s_cnt > 240) {
            sysLogPrintf(LOG_WARNING, "spotcheck: view '%s': no shot after 240 frames, skipped", v->name);
            s_waiting = 0;
            s_cnt = 0;
            s_cur++;
        }
    }
    return 1;
}

void portSpotShotDone(int ok)
{
    if (s_cur < s_nviews && s_waiting) {
        if (!ok)
            sysLogPrintf(LOG_WARNING, "spotcheck: view '%s': screenshot failed", s_views[s_cur].name);
        s_waiting = 0;
        s_cnt = 0;
        s_cur++;
    }
}
