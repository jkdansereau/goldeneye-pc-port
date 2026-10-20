/*
 * XBLA door gaps (D923), a port of Dab's gebeanstage.c:2333-2990
 * (doorBoxes, doorBoxAt, stripCovered, fillDoorReveals, triUvShift,
 * doorNearTris, doorSideOpen, closeDoorGaps). Comments in quotes are his.
 *
 * "Bean's doorways are Rare's remodel of GoldenEye's, and a few units wider or
 * taller than the door GoldenEye's setup sizes to its pad's box ... A vertex
 * of Bean's mesh at the door's faces, just past a side or the top of a door's
 * box, is pulled onto that edge, so that the opening is the door's size
 * again, as GoldenEye has it; one further past the edge is some other wall's
 * and stays, and so does every vertex past a side the level already closes.
 * The foot of a door stands on the floor and is left, and the side a sliding
 * door goes into."
 *
 * GE deltas: the door list comes in as XbdDoorIn (the caller reads
 * GoldenEye's DoorRecord + BoundPadRecord); the triangles are XbmTri; Dab's
 * collect is (tris, num, cap) here.
 */
#include <stdint.h>
#include <string.h>

#include "xbladoors.h"

/* The N64 include/stdlib.h / math.h shadow the host ones in game builds */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void *realloc(void *p, size_t size);
extern void free(void *ptr);
extern float sqrtf(float);
extern float fabsf(float);

#define DOORGAP_REACH 12.0f  /* the most a vertex is pulled */
#define DOORGAP_SHARE 0.06f  /* and no more than this share of the door's side */
#define DOORGAP_DEPTH 10.0f  /* in front of or behind the door's faces */
#define DOORGAP_ON    0.05f  /* a vertex this near a door's edge is on it */

#define XMIN(a, b) ((a) < (b) ? (a) : (b))
#define XMAX(a, b) ((a) > (b) ? (a) : (b))

struct doorbox {
    float mid[3];
    float axis[3][3]; /* the pad's normal, up and look, as units */
    float half[3];
    float reach[3];
    float radius;     /* past this far from the middle, nothing is the door's */
    int32_t thin;     /* the axis through the door */
    int8_t foot[3];   /* the side of an axis that points down, 0 for neither */
    int8_t slide[3];  /* the side a sliding door goes into the wall at, 0 for neither */
    int32_t first;    /* its run of the triangles near it (doorNearTris) */
    int32_t numnear;
    uint8_t open[3][2]; /* a side with nothing of the level past it (doorSideOpen) */
};

struct collect {
    struct XbmTri *tris;
    int32_t num, cap;
};

static float dot3(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static int normalize3(float *v)
{
    const float len = sqrtf(dot3(v, v));
    if (len < 1e-6f)
        return 0;
    v[0] /= len;
    v[1] /= len;
    v[2] /= len;
    return 1;
}

static float triNormal(const struct XbmTri *t, float *n)
{
    float e1[3], e2[3], len;
    int k;
    for (k = 0; k < 3; k++) {
        e1[k] = t->pos[1][k] - t->pos[0][k];
        e2[k] = t->pos[2][k] - t->pos[0][k];
    }
    n[0] = e1[1] * e2[2] - e1[2] * e2[1];
    n[1] = e1[2] * e2[0] - e1[0] * e2[2];
    n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    len = sqrtf(dot3(n, n));
    if (len > 0) {
        n[0] /= len;
        n[1] /= len;
        n[2] /= len;
    }
    return len;
}

/* Dab doorBoxes (:2371), from the caller's doors instead of the prop lists */
static int32_t doorBoxes(const struct XbdDoorIn *in, int32_t nin, struct doorbox **out)
{
    struct doorbox *boxes = (struct doorbox *)calloc((size_t)(nin > 0 ? nin : 1), sizeof(*boxes));
    int32_t num = 0, i, a, k;

    *out = boxes;
    if (!boxes)
        return 0;
    for (i = 0; i < nin; i++) {
        const struct XbdDoorIn *d = &in[i];
        struct doorbox *b = &boxes[num];

        memset(b, 0, sizeof(*b));
        /* normal = up x look (GoldenEye padGetCentre, prop.c sub_GAME_7F001BD4) */
        b->axis[0][0] = d->up[1] * d->look[2] - d->up[2] * d->look[1];
        b->axis[0][1] = d->up[2] * d->look[0] - d->up[0] * d->look[2];
        b->axis[0][2] = d->up[0] * d->look[1] - d->up[1] * d->look[0];
        for (k = 0; k < 3; k++) {
            b->axis[1][k] = d->up[k];
            b->axis[2][k] = d->look[k];
        }
        if (!normalize3(b->axis[0]) || !normalize3(b->axis[1]) || !normalize3(b->axis[2]))
            continue;
        b->thin = 0;
        for (a = 0; a < 3; a++) {
            b->half[a] = (d->hi[a] - d->lo[a]) * 0.5f;
            b->reach[a] = XMIN(DOORGAP_REACH, (d->hi[a] - d->lo[a]) * DOORGAP_SHARE);
            b->foot[a] = b->axis[a][1] < -0.7f ? 1 : b->axis[a][1] > 0.7f ? -1 : 0;
            if (b->half[a] < b->half[b->thin])
                b->thin = a;
        }
        b->radius = sqrtf(b->half[0] * b->half[0] + b->half[1] * b->half[1] + b->half[2] * b->half[2])
                  + DOORGAP_DEPTH + DOORGAP_REACH;
        /* a sliding door's move for all of frac */
        for (a = 0; a < 3; a++) {
            const float by = dot3(d->slide, b->axis[a]);
            b->slide[a] = by > 0.01f ? 1 : by < -0.01f ? -1 : 0;
        }
        for (k = 0; k < 3; k++) {
            b->mid[k] = d->pos[k];
            for (a = 0; a < 3; a++)
                b->mid[k] += (d->lo[a] + d->hi[a]) * 0.5f * b->axis[a][k];
        }
        num++;
    }
    return num;
}

/* Dab doorBoxAt (:2457) */
static int doorBoxAt(const struct doorbox *b, const float *p, float *at)
{
    const float d[3] = { p[0] - b->mid[0], p[1] - b->mid[1], p[2] - b->mid[2] };
    int a;
    for (a = 0; a < 3; a++)
        at[a] = dot3(d, b->axis[a]);
    return fabsf(at[b->thin]) <= b->half[b->thin] + DOORGAP_DEPTH;
}

static int addTri(struct collect *c, const struct XbmTri *t)
{
    if (c->num >= c->cap) {
        const int32_t cap = c->cap ? c->cap * 2 : 65536;
        struct XbmTri *n = (struct XbmTri *)realloc(c->tris, sizeof(*n) * (size_t)cap);
        if (!n)
            return 0;
        c->tris = n;
        c->cap = cap;
    }
    c->tris[c->num++] = *t;
    return 1;
}

/* Dab stripCovered (:2491) */
static int stripCovered(const struct collect *c, const int32_t *list, int32_t numlist, int32_t first,
                        const float *p, const float *normal)
{
    int32_t i;
    for (i = 0; i < numlist + c->num - first; i++) {
        const struct XbmTri *tri = &c->tris[i < numlist ? list[i] : first + i - numlist];
        float n[3], d[3];
        int inside = 1, j, k;

        for (j = 0; j < 3 && inside; j++)
            inside = p[j] >= XMIN(tri->pos[0][j], XMIN(tri->pos[1][j], tri->pos[2][j])) - 0.5f
                  && p[j] <= XMAX(tri->pos[0][j], XMAX(tri->pos[1][j], tri->pos[2][j])) + 0.5f;
        if (!inside || triNormal(tri, n) <= 0.0f || fabsf(dot3(n, normal)) < 0.9f)
            continue;
        d[0] = p[0] - tri->pos[0][0];
        d[1] = p[1] - tri->pos[0][1];
        d[2] = p[2] - tri->pos[0][2];
        if (fabsf(dot3(d, n)) > 0.5f)
            continue;
        /* on the inner side of each edge, about the triangle's own normal */
        for (k = 0; k < 3 && inside; k++) {
            const float *a = tri->pos[k];
            const float *b = tri->pos[(k + 1) % 3];
            const float e[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
            const float q[3] = { p[0] - a[0], p[1] - a[1], p[2] - a[2] };
            const float x[3] = { e[1] * q[2] - e[2] * q[1], e[2] * q[0] - e[0] * q[2], e[0] * q[1] - e[1] * q[0] };
            inside = dot3(x, n) >= 0.0f;
        }
        if (inside)
            return 1;
    }
    return 0;
}

/* Dab fillDoorReveals (:2549): "Each edge of a wall's triangle that lies along
 * a side or the top of a door, in front of its face, gets a strip from the
 * wall back to the door's middle, in the wall's picture smeared across ... and
 * so does the edge of the floor in front of the door's foot" */
static int32_t fillDoorReveals(struct collect *c, const struct doorbox *boxes, int32_t num, const int32_t *nearby)
{
    const int32_t numtris = c->num;
    int32_t fillers = 0, i, q;

    for (i = 0; i < num; i++) {
        const struct doorbox *b = &boxes[i];
        const int32_t *near = &nearby[b->first];
        const int32_t numnear = b->numnear;

        for (q = 0; q < numnear; q++) {
            struct XbmTri from;
            float n[3];
            int wall, k;

            /* a copy: the strips added below can move the array */
            if (triNormal(&c->tris[near[q]], n) <= 0.0f)
                continue;
            from = c->tris[near[q]];
            wall = fabsf(dot3(n, b->axis[b->thin])) >= 0.9f;

            for (k = 0; k < 3; k++) {
                const int k2 = (k + 1) % 3;
                float at0[3], at1[3];
                int face, a;

                if (!doorBoxAt(b, from.pos[k], at0) || !doorBoxAt(b, from.pos[k2], at1))
                    continue;
                face = at0[b->thin] < 0.0f ? -1 : 1;
                if (at0[b->thin] * face - b->half[b->thin] < 0.25f || at1[b->thin] * face - b->half[b->thin] < 0.25f)
                    continue;

                for (a = 0; a < 3; a++) {
                    const int o = 3 - a - b->thin;
                    const int side = at0[a] < 0.0f ? -1 : 1;
                    struct XbmTri strip[2];
                    float u[2], lo, hi, end[2][3], back[2][3], mid[3], sn[3];
                    int e, j, m;

                    if (a == b->thin || fabsf(at1[o] - at0[o]) < 0.5f)
                        continue;
                    if (wall) {
                        /* along a side or the top */
                        if (side == b->foot[a]
                            || fabsf(at0[a] - side * b->half[a]) > DOORGAP_ON
                            || fabsf(at1[a] - side * b->half[a]) > DOORGAP_ON)
                            continue;
                    } else {
                        /* the floor's edge across the door's foot */
                        if (side != b->foot[a] || fabsf(dot3(n, b->axis[a])) < 0.9f
                            || fabsf(at0[b->thin] - at1[b->thin]) > 0.5f
                            || fabsf(fabsf(at0[a]) - b->half[a]) > b->reach[a]
                            || fabsf(fabsf(at1[a]) - b->half[a]) > b->reach[a])
                            continue;
                    }

                    /* the part of the edge along this door */
                    u[0] = (-b->half[o] - at0[o]) / (at1[o] - at0[o]);
                    u[1] = (b->half[o] - at0[o]) / (at1[o] - at0[o]);
                    if (u[0] > u[1]) {
                        const float swap = u[0];
                        u[0] = u[1];
                        u[1] = swap;
                    }
                    u[0] = XMAX(u[0], 0.0f);
                    u[1] = XMIN(u[1], 1.0f);
                    lo = at0[o] + (at1[o] - at0[o]) * u[0];
                    hi = at0[o] + (at1[o] - at0[o]) * u[1];
                    if (fabsf(hi - lo) < 0.5f || u[0] >= u[1])
                        continue;

                    for (e = 0; e < 2; e++) {
                        const float depth = at0[b->thin] + (at1[b->thin] - at0[b->thin]) * u[e];
                        for (j = 0; j < 3; j++) {
                            end[e][j] = from.pos[k][j] + (from.pos[k2][j] - from.pos[k][j]) * u[e];
                            back[e][j] = end[e][j] - depth * b->axis[b->thin][j];
                        }
                    }
                    for (j = 0; j < 3; j++)
                        mid[j] = (end[0][j] + end[1][j] + back[0][j] + back[1][j]) * 0.25f;

                    /* a wall's strip lies square to the side, the floor's in the floor */
                    if (stripCovered(c, near, numnear, numtris, mid, wall ? b->axis[a] : n))
                        continue;

                    strip[0] = strip[1] = from;
                    strip[0].decal = strip[1].decal = 0;
                    strip[0].backed = strip[1].backed = 0;
                    strip[0].fights = strip[1].fights = 0;

                    /* end 0, end 1, back of 1; end 0, back of 1, back of 0 */
                    memcpy(strip[0].pos[0], end[0], sizeof(float) * 3);
                    memcpy(strip[0].pos[1], end[1], sizeof(float) * 3);
                    memcpy(strip[0].pos[2], back[1], sizeof(float) * 3);
                    memcpy(strip[1].pos[0], end[0], sizeof(float) * 3);
                    memcpy(strip[1].pos[1], back[1], sizeof(float) * 3);
                    memcpy(strip[1].pos[2], back[0], sizeof(float) * 3);

                    for (j = 0; j < 2; j++) {
                        const float uv0 = from.uv[k][j] + (from.uv[k2][j] - from.uv[k][j]) * u[0];
                        const float uv1 = from.uv[k][j] + (from.uv[k2][j] - from.uv[k][j]) * u[1];
                        strip[0].uv[0][j] = strip[1].uv[0][j] = strip[1].uv[2][j] = uv0;
                        strip[0].uv[1][j] = strip[0].uv[2][j] = strip[1].uv[1][j] = uv1;
                    }
                    strip[0].argb[0] = strip[1].argb[0] = strip[1].argb[2] = from.argb[k];
                    strip[0].argb[1] = strip[0].argb[2] = strip[1].argb[1] = from.argb[k2];

                    /* the side that culling keeps: a wall's strip faces into
                     * the doorway, the floor's up as the floor does */
                    triNormal(&strip[0], sn);
                    if (wall ? dot3(sn, b->axis[a]) * side > 0.0f : dot3(sn, n) < 0.0f) {
                        for (m = 0; m < 2; m++) {
                            float tp[3], tuv[2];
                            const uint32_t targb = strip[m].argb[1];
                            memcpy(tp, strip[m].pos[1], sizeof(tp));
                            memcpy(strip[m].pos[1], strip[m].pos[2], sizeof(tp));
                            memcpy(strip[m].pos[2], tp, sizeof(tp));
                            memcpy(tuv, strip[m].uv[1], sizeof(tuv));
                            memcpy(strip[m].uv[1], strip[m].uv[2], sizeof(tuv));
                            memcpy(strip[m].uv[2], tuv, sizeof(tuv));
                            strip[m].argb[1] = strip[m].argb[2];
                            strip[m].argb[2] = targb;
                        }
                    }
                    if (!addTri(c, &strip[0]) || !addTri(c, &strip[1]))
                        return fillers;
                    fillers++;
                }
            }
        }
    }
    return fillers;
}

/* Dab triUvShift (:2716): how far a triangle's UVs move for a move of delta
 * along it; what is off its plane moves nothing */
static void triUvShift(const struct XbmTri *t, const float *delta, float *duv)
{
    const float e1[3] = { t->pos[1][0] - t->pos[0][0], t->pos[1][1] - t->pos[0][1], t->pos[1][2] - t->pos[0][2] };
    const float e2[3] = { t->pos[2][0] - t->pos[0][0], t->pos[2][1] - t->pos[0][1], t->pos[2][2] - t->pos[0][2] };
    const float g11 = dot3(e1, e1), g12 = dot3(e1, e2), g22 = dot3(e2, e2);
    const float det = g11 * g22 - g12 * g12;
    float r1, r2, x, y;
    int j;

    duv[0] = duv[1] = 0.0f;
    if (det <= 1e-6f * g11 * g22)
        return;
    r1 = dot3(delta, e1);
    r2 = dot3(delta, e2);
    x = (r1 * g22 - r2 * g12) / det;
    y = (r2 * g11 - r1 * g12) / det;
    for (j = 0; j < 2; j++)
        duv[j] = x * (t->uv[1][j] - t->uv[0][j]) + y * (t->uv[2][j] - t->uv[0][j]);
}

/* Dab doorNearTris (:2745): each door's run of the triangles whose box comes
 * within its reach, in one list */
static int32_t *doorNearTris(const struct collect *c, struct doorbox *boxes, int32_t num)
{
    float (*tbox)[6] = (float (*)[6])malloc(sizeof(*tbox) * (size_t)XMAX(c->num, 1));
    int32_t *list = NULL, len = 0, cap = 0, i, t;
    int j;

    if (!tbox)
        return NULL;
    for (t = 0; t < c->num; t++) {
        const struct XbmTri *tri = &c->tris[t];
        for (j = 0; j < 3; j++) {
            tbox[t][j] = XMIN(tri->pos[0][j], XMIN(tri->pos[1][j], tri->pos[2][j]));
            tbox[t][3 + j] = XMAX(tri->pos[0][j], XMAX(tri->pos[1][j], tri->pos[2][j]));
        }
    }
    for (i = 0; i < num; i++) {
        struct doorbox *b = &boxes[i];
        b->first = len;
        b->numnear = 0;
        for (t = 0; t < c->num; t++) {
            float dd = 0.0f;
            /* a big floor triangle's corners can all be far off */
            for (j = 0; j < 3; j++) {
                const float off = b->mid[j] < tbox[t][j] ? tbox[t][j] - b->mid[j]
                                : b->mid[j] > tbox[t][3 + j] ? b->mid[j] - tbox[t][3 + j] : 0.0f;
                dd += off * off;
            }
            if (dd > b->radius * b->radius)
                continue;
            if (len >= cap) {
                int32_t *grown = (int32_t *)realloc(list, sizeof(*list) * (size_t)(cap ? cap * 2 : 4096));
                if (!grown) {
                    free(list);
                    free(tbox);
                    return NULL;
                }
                list = grown;
                cap = cap ? cap * 2 : 4096;
            }
            list[len++] = t;
            b->numnear++;
        }
    }
    free(tbox);
    if (!list)
        list = (int32_t *)malloc(sizeof(int32_t));   /* no door near anything: an empty run, not a failure */
    return list;
}

/* Dab doorSideOpen (:2814): whether a line through the door's thickness, from
 * a point just past one of its sides, meets nothing of the level */
static int doorSideOpen(const struct collect *c, const struct doorbox *b, const int32_t *near, int a, int side)
{
    const int o = 3 - a - b->thin;
    const float reach = b->half[b->thin] + DOORGAP_DEPTH;
    const float *d = b->axis[b->thin];
    int f, j;
    int32_t m;

    for (f = -1; f <= 1; f++) {
        float q[3];
        int hit = 0;
        for (j = 0; j < 3; j++)
            q[j] = b->mid[j] + b->axis[a][j] * side * (b->half[a] + 0.5f) + b->axis[o][j] * f * b->half[o] * 0.7f;
        for (m = 0; m < b->numnear && !hit; m++) {
            const struct XbmTri *tri = &c->tris[near[m]];
            float e1[3], e2[3], h[3], w[3], x[3], det, u, v, t;
            for (j = 0; j < 3; j++) {
                e1[j] = tri->pos[1][j] - tri->pos[0][j];
                e2[j] = tri->pos[2][j] - tri->pos[0][j];
                w[j] = q[j] - tri->pos[0][j];
            }
            h[0] = d[1] * e2[2] - d[2] * e2[1];
            h[1] = d[2] * e2[0] - d[0] * e2[2];
            h[2] = d[0] * e2[1] - d[1] * e2[0];
            det = dot3(e1, h);
            if (fabsf(det) < 1e-6f)
                continue;
            u = dot3(w, h) / det;
            x[0] = w[1] * e1[2] - w[2] * e1[1];
            x[1] = w[2] * e1[0] - w[0] * e1[2];
            x[2] = w[0] * e1[1] - w[1] * e1[0];
            v = dot3(d, x) / det;
            t = dot3(e2, x) / det;
            hit = u >= 0.0f && v >= 0.0f && u + v <= 1.0f && fabsf(t) <= reach;
        }
        if (!hit)
            return 1;
    }
    return 0;
}

/* Dab closeDoorGaps (:2866) */
int32_t xbdCloseDoorGaps(struct XbmTri **tris, int32_t *num, int32_t *cap,
                         const struct XbdDoorIn *doors, int32_t ndoors, int32_t *fillersOut)
{
    struct collect c;
    struct doorbox *boxes = NULL;
    int32_t nb, *nearby, moved = 0, fillers = 0, i, q;
    uint8_t *state;
    int a, side, k, j;

    c.tris = *tris;
    c.num = *num;
    c.cap = *cap;
    if (fillersOut)
        *fillersOut = 0;
    nb = doorBoxes(doors, ndoors, &boxes);
    nearby = nb > 0 ? doorNearTris(&c, boxes, nb) : NULL;
    state = nearby ? (uint8_t *)calloc((size_t)c.num * 3 + 1, 1) : NULL;   /* 1 in a doorway, 2 done with */
    if (!state) {
        free(nearby);
        free(boxes);
        return 0;
    }

    /* in a doorway (the other leaf's), whatever it is, it stays */
    for (i = 0; i < nb; i++) {
        const struct doorbox *b = &boxes[i];
        for (q = 0; q < b->numnear; q++) {
            const int32_t t = nearby[b->first + q];
            for (k = 0; k < 3; k++) {
                float at[3];
                int out = 0;
                if (!doorBoxAt(b, c.tris[t].pos[k], at))
                    continue;
                for (a = 0; a < 3; a++)
                    out |= a != b->thin && fabsf(at[a]) > b->half[a];
                if (!out)
                    state[t * 3 + k] = 1;
            }
        }
    }

    for (i = 0; i < nb; i++)
        for (a = 0; a < 3; a++)
            for (side = 0; side < 2; side++)
                boxes[i].open[a][side] = a != boxes[i].thin && boxes[i].slide[a] != (side ? 1 : -1)
                    && doorSideOpen(&c, &boxes[i], &nearby[boxes[i].first], a, side ? 1 : -1);

    /* the first door a vertex is near has it */
    for (i = 0; i < nb; i++) {
        const struct doorbox *b = &boxes[i];
        for (q = 0; q < b->numnear; q++) {
            const int32_t t = nearby[b->first + q];
            for (k = 0; k < 3; k++) {
                float *p = c.tris[t].pos[k];
                float at[3], delta[3] = { 0.0f, 0.0f, 0.0f };
                int near = 1, pulled = 0;

                if (state[t * 3 + k] || !doorBoxAt(b, p, at))
                    continue;
                for (a = 0; a < 3; a++)
                    if (a != b->thin && fabsf(at[a]) - b->half[a] > b->reach[a])
                        near = 0;
                if (!near)
                    continue;
                for (a = 0; a < 3; a++) {
                    const int sd = at[a] < 0.0f ? -1 : 1;
                    const float by = sd * b->half[a] - at[a];
                    if (a == b->thin || fabsf(at[a]) <= b->half[a] || sd == b->foot[a] || !b->open[a][sd > 0])
                        continue;
                    for (j = 0; j < 3; j++)
                        delta[j] += by * b->axis[a][j];
                    pulled = 1;
                }
                if (pulled) {
                    float duv[2];
                    state[t * 3 + k] = 2;
                    /* the picture stays where it was on the wall or floor */
                    triUvShift(&c.tris[t], delta, duv);
                    for (j = 0; j < 3; j++)
                        p[j] += delta[j];
                    c.tris[t].uv[k][0] += duv[0];
                    c.tris[t].uv[k][1] += duv[1];
                    moved++;
                }
            }
        }
    }

    fillers = fillDoorReveals(&c, boxes, nb, nearby);

    free(state);
    free(nearby);
    free(boxes);
    *tris = c.tris;
    *num = c.num;
    *cap = c.cap;
    if (fillersOut)
        *fillersOut = fillers;
    return moved;
}
