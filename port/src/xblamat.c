/*
 * XBLA shared material layer, part 1: the per-triangle passes (decal / backed
 * / fights marking, cut-out clamping, leaf ordering).  Faithful port of
 * perfect-dark-dabs-mod's port/src/gebeanstage.c (MIT, Dab); each function
 * carries its gebeanstage.c line.  Oracle: tools_pc/xbla/xbmatcheck.py.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "xblamat.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void *realloc(void *ptr, size_t size);
extern void free(void *ptr);
extern void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
extern float floorf(float);
extern float fabsf(float);
extern float sqrtf(float);

#define XBM_GRID_BITS    20     /* gebeanstage.c:141 GRID_BITS */
#define XBM_DECAL_DIST   1.0f   /* gebeanstage.c:56 DECAL_DIST */
#define XBM_DECAL_COS    0.999f /* gebeanstage.c:57 DECAL_COS */
#define XBM_SHADE_APART  48.0f  /* gebeanstage.c:62 SHADE_APART */

/* == gebeanstage.c:143 gridKey */
static uint32_t xbm_grid_key(int32_t x, int32_t y, int32_t z)
{
    return ((uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u)
        & ((1u << XBM_GRID_BITS) - 1);
}

/* == gebeanstage.c:163 tgridInit */
int xbmGridInit(struct XbmGrid *g, float cell)
{
    memset(g, 0, sizeof(*g));
    g->cell = cell;
    g->head = malloc(sizeof(int32_t) << XBM_GRID_BITS);

    if (!g->head) {
        return 0;
    }

    memset(g->head, 0xff, sizeof(int32_t) << XBM_GRID_BITS);

    return 1;
}

/* == gebeanstage.c:182 tgridFree */
void xbmGridFree(struct XbmGrid *g)
{
    free(g->head);
    free(g->entnext);
    free(g->enttri);
    free(g->tri);
    free(g->room);
    memset(g, 0, sizeof(*g));
}

/* == gebeanstage.c:190 tgridAdd.  The filed index (the caller's triangle
 * number, gebeanstage.c:3104) is kept in the room[] slot Dab used for the
 * file-room the triangle is dealt to. */
void xbmGridAdd(struct XbmGrid *g, const float v[3][3], int32_t index)
{
    int32_t lo[3], hi[3];
    long cells = 1;  /* Dab keeps s32; the product can overflow it before the >4096 check */

    if (g->numtri >= g->captri) {
        int32_t cap = g->captri ? g->captri * 2 : 16384;
        float *t = realloc(g->tri, sizeof(float) * 9 * cap);
        int32_t *r = realloc(g->room, sizeof(int32_t) * cap);

        if (t) g->tri = t;
        if (r) g->room = r;
        if (!t || !r) return;

        g->captri = cap;
    }

    for (int32_t k = 0; k < 3; k++) {
        float mn = v[0][k], mx = v[0][k];

        for (int32_t j = 1; j < 3; j++) {
            if (v[j][k] < mn) mn = v[j][k];
            if (v[j][k] > mx) mx = v[j][k];
        }

        lo[k] = (int32_t)floorf(mn / g->cell);
        hi[k] = (int32_t)floorf(mx / g->cell);
        cells *= (long)hi[k] - lo[k] + 1;
    }

    // A triangle that big is sky or distant scenery, and no room's vertex
    // work would be saved by filing it everywhere (gebeanstage.c:222)
    if (cells > 4096) {
        return;
    }

    for (int32_t k = 0; k < 3; k++) {
        memcpy(g->tri + g->numtri * 9 + k * 3, v[k], sizeof(float) * 3);
    }

    g->room[g->numtri] = index;

    for (int32_t x = lo[0]; x <= hi[0]; x++) {
        for (int32_t y = lo[1]; y <= hi[1]; y++) {
            for (int32_t z = lo[2]; z <= hi[2]; z++) {
                const uint32_t key = xbm_grid_key(x, y, z);

                if (g->nument >= g->capent) {
                    int32_t cap = g->capent ? g->capent * 2 : 65536;
                    int32_t *n = realloc(g->entnext, sizeof(int32_t) * cap);
                    int32_t *t = realloc(g->enttri, sizeof(int32_t) * cap);

                    if (n) g->entnext = n;
                    if (t) g->enttri = t;
                    if (!n || !t) return;

                    g->capent = cap;
                }

                g->entnext[g->nument] = g->head[key];
                g->enttri[g->nument] = g->numtri;
                g->head[key] = g->nument;
                g->nument++;
            }
        }
    }

    g->numtri++;
}

/* == gebeanstage.c:3098-3105: the BEAN_CELL grid of the collection's
 * triangles, filed by index (the markBacked/markFights/markDecals callers) */
int xbmGridBuild(struct XbmGrid *g, const struct XbmTri *tris, int32_t n)
{
    if (!xbmGridInit(g, XBM_BEAN_CELL)) {
        return 0;
    }

    for (int32_t i = 0; i < n; i++) {
        xbmGridAdd(g, tris[i].pos, i);
    }

    return 1;
}

/* == gebeanstage.c:259 dot3 */
static float xbm_dot3(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* == gebeanstage.c:266 pointTriDist (Ericson, closest point on a triangle) */
static float xbm_point_tri_dist(const float *p, const float *a, const float *b, const float *c)
{
    float ab[3], ac[3], ap[3], bp[3], cp[3], q[3], d[3];
    float d1, d2, d3, d4, d5, d6, va, vb, vc, v, w, denom;

    for (int32_t k = 0; k < 3; k++) {
        ab[k] = b[k] - a[k];
        ac[k] = c[k] - a[k];
        ap[k] = p[k] - a[k];
    }

    d1 = xbm_dot3(ab, ap);
    d2 = xbm_dot3(ac, ap);

    if (d1 <= 0 && d2 <= 0) {
        memcpy(q, a, sizeof(q));
        goto done;
    }

    for (int32_t k = 0; k < 3; k++) bp[k] = p[k] - b[k];

    d3 = xbm_dot3(ab, bp);
    d4 = xbm_dot3(ac, bp);

    if (d3 >= 0 && d4 <= d3) {
        memcpy(q, b, sizeof(q));
        goto done;
    }

    vc = d1 * d4 - d3 * d2;

    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        v = d1 / (d1 - d3);
        for (int32_t k = 0; k < 3; k++) q[k] = a[k] + ab[k] * v;
        goto done;
    }

    for (int32_t k = 0; k < 3; k++) cp[k] = p[k] - c[k];

    d5 = xbm_dot3(ab, cp);
    d6 = xbm_dot3(ac, cp);

    if (d6 >= 0 && d5 <= d6) {
        memcpy(q, c, sizeof(q));
        goto done;
    }

    vb = d5 * d2 - d1 * d6;

    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        w = d2 / (d2 - d6);
        for (int32_t k = 0; k < 3; k++) q[k] = a[k] + ac[k] * w;
        goto done;
    }

    va = d3 * d6 - d5 * d4;

    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        for (int32_t k = 0; k < 3; k++) q[k] = b[k] + (c[k] - b[k]) * w;
        goto done;
    }

    denom = 1.0f / (va + vb + vc);
    v = vb * denom;
    w = vc * denom;

    for (int32_t k = 0; k < 3; k++) q[k] = a[k] + ab[k] * v + ac[k] * w;

done:
    for (int32_t k = 0; k < 3; k++) d[k] = p[k] - q[k];

    return xbm_dot3(d, d);
}

/* == gebeanstage.c:341 tgridNearest */
int32_t xbmGridNearest(const struct XbmGrid *g, const float *p, int32_t rings, float *outd)
{
    const int32_t cx = (int32_t)floorf(p[0] / g->cell);
    const int32_t cy = (int32_t)floorf(p[1] / g->cell);
    const int32_t cz = (int32_t)floorf(p[2] / g->cell);
    int32_t best = -1;
    float bestd = 0;

    for (int32_t r = 0; r <= rings; r++) {
        for (int32_t x = cx - r; x <= cx + r; x++) {
            for (int32_t y = cy - r; y <= cy + r; y++) {
                for (int32_t z = cz - r; z <= cz + r; z++) {
                    if (x != cx - r && x != cx + r && y != cy - r && y != cy + r && z != cz - r && z != cz + r) {
                        continue;
                    }

                    for (int32_t e = g->head[xbm_grid_key(x, y, z)]; e >= 0; e = g->entnext[e]) {
                        const int32_t t = g->enttri[e];
                        const float d = xbm_point_tri_dist(p, g->tri + t * 9, g->tri + t * 9 + 3, g->tri + t * 9 + 6);

                        if (best < 0 || d < bestd) {
                            best = t;
                            bestd = d;
                        }
                    }
                }
            }
        }

        if (best >= 0 && bestd <= (r * g->cell) * (r * g->cell)) {
            break;
        }
    }

    *outd = bestd;

    return best;
}

/* == gebeanstage.c:1200 texIsXlu / texHasAlpha, over the caller's picture
 * arrays (gebeanstage.c:112-117 texSoft / texAlpha) */
int xbmTexIsXlu(const struct XbmPics *p, int32_t tex)
{
    return tex >= 0 && tex < p->n && p->soft[tex];
}

int xbmTexHasAlpha(const struct XbmPics *p, int32_t tex)
{
    return tex >= 0 && tex < p->n && p->alpha[tex];
}

/* == gebeanstage.c:1212 triCulled */
int xbmTriCulled(const struct XbmTri *t)
{
    return t->backed || t->fights;
}

/* == gebeanstage.c:1240 triFades (its FADE_ALPHA, gebeanstage.c:1226, is
 * XBM_FADE_ALPHA here) */
int xbmTriFades(const struct XbmPics *p, const struct XbmTri *t)
{
    return (xbmTexHasAlpha(p, t->tex) || t->blend)
        && ((t->argb[0] >> 24) < XBM_FADE_ALPHA || (t->argb[1] >> 24) < XBM_FADE_ALPHA || (t->argb[2] >> 24) < XBM_FADE_ALPHA);
}

/* == gebeanstage.c:1247-1279 compareTex / the writeLeaf() qsort
 * (gebeanstage.c:1312-1314), cutoutsLast = !xlu.  Dab keeps the table in
 * statics; the total order's index tie-break makes it stable. */
static const struct XbmTri *xbm_sort_tris;
static const struct XbmPics *xbm_sort_pics;
static int xbm_sort_cutouts_last;

static int xbm_compare_tex(const void *a, const void *b)
{
    const struct XbmTri *ta = &xbm_sort_tris[*(const int32_t *)a];
    const struct XbmTri *tb = &xbm_sort_tris[*(const int32_t *)b];

    // An opaque leaf's cut-outs after its solid pictures, which are drawn
    // culled or not by the room (writeLeaf()); a decal's base is never a
    // cut-out under a solid picture (markDecals())
    if (xbm_sort_cutouts_last && xbmTexHasAlpha(xbm_sort_pics, ta->tex) != xbmTexHasAlpha(xbm_sort_pics, tb->tex)) {
        return xbmTexHasAlpha(xbm_sort_pics, ta->tex) - xbmTexHasAlpha(xbm_sort_pics, tb->tex);
    }

    // The faces of two-faced sheets after the rest of their kind, which
    // is where writeLeaf() turns culling on for them
    if (xbmTriCulled(ta) != xbmTriCulled(tb)) {
        // solid pictures: the sheets last; cut-outs: the sheets first,
        // before the cut-outs that turn culling off
        return xbmTexHasAlpha(xbm_sort_pics, ta->tex) ? xbmTriCulled(tb) - xbmTriCulled(ta) : xbmTriCulled(ta) - xbmTriCulled(tb);
    }

    // Decals after what they lie on
    if (ta->decal != tb->decal) {
        return ta->decal - tb->decal;
    }

    if (ta->tex != tb->tex) {
        return ta->tex - tb->tex;
    }

    return ta->nofog != tb->nofog ? ta->nofog - tb->nofog : *(const int32_t *)a - *(const int32_t *)b;
}

void xbmSort(const struct XbmTri *tris, const struct XbmPics *p, int32_t *list, int n, int cutoutsLast)
{
    xbm_sort_tris = tris;
    xbm_sort_pics = p;
    xbm_sort_cutouts_last = cutoutsLast;
    qsort(list, (size_t)(n > 0 ? n : 0), sizeof(*list), xbm_compare_tex);
}

/* == gebeanstage.c:1757 triNormal: the unit normal, and the area back */
static float xbm_tri_normal(const struct XbmTri *t, float *n)
{
    float e1[3], e2[3], len;

    for (int32_t k = 0; k < 3; k++) {
        e1[k] = t->pos[1][k] - t->pos[0][k];
        e2[k] = t->pos[2][k] - t->pos[0][k];
    }

    n[0] = e1[1] * e2[2] - e1[2] * e2[1];
    n[1] = e1[2] * e2[0] - e1[0] * e2[2];
    n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    len = sqrtf(xbm_dot3(n, n));

    if (len > 0) {
        n[0] /= len;
        n[1] /= len;
        n[2] /= len;
    }

    return len * 0.5f;
}

/* == gebeanstage.c:1794 markBacked */
int32_t xbmMarkBacked(struct XbmTri *tris, int32_t num, const struct XbmGrid *g, const struct XbmPics *p)
{
    int32_t count = 0;

    for (int32_t i = 0; i < num; i++) {
        struct XbmTri *t = &tris[i];
        float ni[3], mid[3], pts[4][3];
        int32_t covered = 1;

        if (xbmTexIsXlu(p, t->tex) || xbm_tri_normal(t, ni) <= 0) {
            continue;
        }

        for (int32_t j = 0; j < 3; j++) {
            mid[j] = (t->pos[0][j] + t->pos[1][j] + t->pos[2][j]) / 3.0f;
        }

        for (int32_t k = 0; k < 3; k++) {
            for (int32_t j = 0; j < 3; j++) {
                pts[k][j] = t->pos[k][j] + (mid[j] - t->pos[k][j]) * 0.1f;
            }
        }

        memcpy(pts[3], mid, sizeof(mid));

        for (int32_t k = 0; k < 4 && covered; k++) {
            const float *q = pts[k];

            covered = 0;

            for (int32_t e = g->head[xbm_grid_key((int32_t)floorf(q[0] / g->cell), (int32_t)floorf(q[1] / g->cell), (int32_t)floorf(q[2] / g->cell))];
                    e >= 0 && !covered; e = g->entnext[e]) {
                const int32_t o = g->room[g->enttri[e]];
                const struct XbmTri *u = &tris[o];
                float nu[3];

                if (o == i || xbmTexIsXlu(p, u->tex) || xbmTexHasAlpha(p, u->tex) != xbmTexHasAlpha(p, t->tex)
                        || xbm_tri_normal(u, nu) <= 0 || xbm_dot3(ni, nu) > -XBM_DECAL_COS) {
                    continue;
                }

                covered = xbm_point_tri_dist(q, u->pos[0], u->pos[1], u->pos[2]) <= XBM_DECAL_DIST * XBM_DECAL_DIST;
            }
        }

        if (covered) {
            t->backed = 1;
            count++;
        }
    }

    return count;
}

/* == gebeanstage.c:1861 markFights */
int32_t xbmMarkFights(struct XbmTri *tris, int32_t num, const struct XbmGrid *g, const struct XbmPics *p)
{
    int32_t count = 0;

    for (int32_t i = 0; i < num; i++) {
        struct XbmTri *t = &tris[i];
        float ni[3], mid[3], pts[4][3];
        int32_t fights = 0;

        if (t->backed || xbmTexIsXlu(p, t->tex) || xbm_tri_normal(t, ni) <= 0) {
            continue;
        }

        for (int32_t j = 0; j < 3; j++) {
            mid[j] = (t->pos[0][j] + t->pos[1][j] + t->pos[2][j]) / 3.0f;
        }

        for (int32_t k = 0; k < 3; k++) {
            for (int32_t j = 0; j < 3; j++) {
                pts[k][j] = t->pos[k][j] + (mid[j] - t->pos[k][j]) * 0.1f;
            }
        }

        memcpy(pts[3], mid, sizeof(mid));

        for (int32_t k = 0; k < 4 && !fights; k++) {
            const float *q = pts[k];

            for (int32_t e = g->head[xbm_grid_key((int32_t)floorf(q[0] / g->cell), (int32_t)floorf(q[1] / g->cell), (int32_t)floorf(q[2] / g->cell))];
                    e >= 0 && !fights; e = g->entnext[e]) {
                const int32_t o = g->room[g->enttri[e]];
                const struct XbmTri *u = &tris[o];
                float nu[3];
                int32_t flat = 1;

                if (o == i || xbmTexIsXlu(p, u->tex) || xbm_tri_normal(u, nu) <= 0 || xbm_dot3(ni, nu) > -XBM_DECAL_COS) {
                    continue;
                }

                for (int32_t c = 0; c < 3 && flat; c++) {
                    float rel[3] = { t->pos[c][0] - u->pos[0][0], t->pos[c][1] - u->pos[0][1], t->pos[c][2] - u->pos[0][2] };

                    flat = fabsf(xbm_dot3(rel, nu)) <= XBM_DECAL_DIST;
                }

                fights = flat && xbm_point_tri_dist(q, u->pos[0], u->pos[1], u->pos[2]) <= XBM_DECAL_DIST * XBM_DECAL_DIST;
            }
        }

        if (fights) {
            t->fights = 1;
            count++;
        }
    }

    return count;
}

/* == gebeanstage.c:1925 triShade */
static float xbm_tri_shade(const struct XbmTri *t)
{
    float sum = 0.0f;

    for (int32_t k = 0; k < 3; k++) {
        sum += ((t->argb[k] >> 16) & 0xff) + ((t->argb[k] >> 8) & 0xff) + (t->argb[k] & 0xff);
    }

    return sum / 9.0f;
}

/* == gebeanstage.c:1937 triOther */
static int xbm_tri_other(const struct XbmTri *t, const struct XbmTri *u)
{
    return u->tex != t->tex || fabsf(xbm_tri_shade(t) - xbm_tri_shade(u)) > XBM_SHADE_APART;
}

/* == gebeanstage.c:1966 decalOnOther */
static int32_t xbm_decal_on_other(const struct XbmTri *tris, const struct XbmGrid *g, int32_t i, const float *ni, const float *q)
{
    const struct XbmTri *t = &tris[i];

    for (int32_t e = g->head[xbm_grid_key((int32_t)floorf(q[0] / g->cell), (int32_t)floorf(q[1] / g->cell), (int32_t)floorf(q[2] / g->cell))];
            e >= 0; e = g->entnext[e]) {
        const int32_t o = g->room[g->enttri[e]];
        const struct XbmTri *u = &tris[o];
        float nu[3], cosang;
        int32_t flat = 1;

        if (o == i || !xbm_tri_other(t, u) || xbm_tri_normal(u, nu) <= 0) {
            continue;
        }

        cosang = xbm_dot3(ni, nu);

        if ((cosang < XBM_DECAL_COS && cosang > -XBM_DECAL_COS) || (cosang < 0 && xbmTriCulled(t) && xbmTriCulled(u))) {
            continue;
        }

        for (int32_t k = 0; k < 3 && flat; k++) {
            float rel[3] = { t->pos[k][0] - u->pos[0][0], t->pos[k][1] - u->pos[0][1], t->pos[k][2] - u->pos[0][2] };

            flat = fabsf(xbm_dot3(rel, nu)) <= XBM_DECAL_DIST;
        }

        if (flat && xbm_point_tri_dist(q, u->pos[0], u->pos[1], u->pos[2]) <= XBM_DECAL_DIST * XBM_DECAL_DIST) {
            return 1;
        }
    }

    return 0;
}

/* == gebeanstage.c:2006 decalCovered */
static int32_t xbm_decal_covered(const struct XbmTri *tris, const struct XbmGrid *g, int32_t i)
{
    const struct XbmTri *t = &tris[i];
    float ni[3], mid[3], q[3];

    if (xbm_tri_normal(t, ni) <= 0) {
        return 0;
    }

    for (int32_t j = 0; j < 3; j++) {
        mid[j] = (t->pos[0][j] + t->pos[1][j] + t->pos[2][j]) / 3.0f;
    }

    if (!xbm_decal_on_other(tris, g, i, ni, mid)) {
        return 0;
    }

    for (int32_t k = 0; k < 3; k++) {
        for (int32_t j = 0; j < 3; j++) {
            q[j] = t->pos[k][j] + (mid[j] - t->pos[k][j]) * 0.1f;
        }

        if (!xbm_decal_on_other(tris, g, i, ni, q)) {
            return 0;
        }

        for (int32_t j = 0; j < 3; j++) {
            const float edge = (t->pos[k][j] + t->pos[(k + 1) % 3][j]) * 0.5f;

            q[j] = edge + (mid[j] - edge) * 0.1f;
        }

        if (!xbm_decal_on_other(tris, g, i, ni, q)) {
            return 0;
        }
    }

    return 1;
}

/* == gebeanstage.c:2046 markDecals */
int32_t xbmMarkDecals(struct XbmTri *tris, int32_t num, const struct XbmGrid *g, const struct XbmPics *p)
{
    int32_t count = 0;
    uint8_t *full = calloc(num > 0 ? num : 1, 1);

    for (int32_t i = 0; full && i < num; i++) {
        full[i] = xbm_decal_covered(tris, g, i);
    }

    for (int32_t i = 0; i < num; i++) {
        struct XbmTri *t = &tris[i];
        float ni[3], mid[3];
        float ai;

        ai = xbm_tri_normal(t, ni);

        if (ai <= 0) {
            continue;
        }

        for (int32_t j = 0; j < 3; j++) {
            mid[j] = (t->pos[0][j] + t->pos[1][j] + t->pos[2][j]) / 3.0f;
        }

        for (int32_t e = g->head[xbm_grid_key((int32_t)floorf(mid[0] / g->cell), (int32_t)floorf(mid[1] / g->cell), (int32_t)floorf(mid[2] / g->cell))];
                e >= 0 && !t->decal; e = g->entnext[e]) {
            const int32_t o = g->room[g->enttri[e]];
            const struct XbmTri *u = &tris[o];
            const int32_t alphai = xbmTexHasAlpha(p, t->tex), alphau = xbmTexHasAlpha(p, u->tex);
            float nu[3], au, cosang, d;
            int32_t flat = 1;

            if (o == i || !xbm_tri_other(t, u)) {
                continue;
            }

            au = xbm_tri_normal(u, nu);
            cosang = xbm_dot3(ni, nu);

            if (au <= 0 || (cosang < XBM_DECAL_COS && cosang > -XBM_DECAL_COS)) {
                continue;
            }

            // Back to back and drawn culled (markBacked(), markFights()):
            // each side shows its own face, and a decal would show from
            // behind as well (gebeanstage.c:2102)
            if (cosang < 0 && xbmTriCulled(t) && xbmTriCulled(u)) {
                continue;
            }

            for (int32_t k = 0; k < 3 && flat; k++) {
                float rel[3] = { t->pos[k][0] - u->pos[0][0], t->pos[k][1] - u->pos[0][1], t->pos[k][2] - u->pos[0][2] };

                flat = fabsf(xbm_dot3(rel, nu)) <= XBM_DECAL_DIST;
            }

            if (!flat) {
                continue;
            }

            d = xbm_point_tri_dist(mid, u->pos[0], u->pos[1], u->pos[2]);

            if (d > XBM_DECAL_DIST * XBM_DECAL_DIST) {
                continue;
            }

            if (full && full[i] != full[o] ? full[i]
                    : alphai != alphau ? alphai > alphau
                    : full && full[i] ? i > o
                    : ai < au * 0.999f ? 1
                    : ai <= au * 1.001f && i > o) {
                t->decal = 1;
                count++;
            }
        }
    }

    free(full);

    return count;
}

/* == gebeanstage.c:2292 clampCutouts.  Dab's xblaTexImageEdgeAlpha()
 * (xblatex.c:592) becomes the caller's edgeOk/edgeFirst/edgeLast picture
 * inputs; like build() (gebeanstage.c:3021) the caller zeroes clampV /
 * clampShift first -- this sets them, it clears nothing. */
void xbmClampCutouts(const struct XbmTri *tris, int32_t num, struct XbmPics *p)
{
    // Dab's GEBEAN_MAXMATS (gebean.h:240) is the caller's p->n
    float *vmin = calloc(p->n > 0 ? p->n : 1, sizeof(float));
    float *vmax = calloc(p->n > 0 ? p->n : 1, sizeof(float));
    uint8_t *fades = calloc(p->n > 0 ? p->n : 1, 1);

    if (!vmin || !vmax || !fades) {
        free(vmin);
        free(vmax);
        free(fades);
        return;
    }

    for (int32_t t = 0; t < p->n; t++) {
        vmin[t] = 1e30f;
        vmax[t] = -1e30f;
        fades[t] = 0;
    }

    for (int32_t t = 0; t < num; t++) {
        const struct XbmTri *tri = &tris[t];

        if (tri->tex < 0 || tri->tex >= p->n) {
            continue;
        }

        for (int32_t k = 0; k < 3; k++) {
            if (tri->uv[k][1] < vmin[tri->tex]) vmin[tri->tex] = tri->uv[k][1];
            if (tri->uv[k][1] > vmax[tri->tex]) vmax[tri->tex] = tri->uv[k][1];
        }

        fades[tri->tex] |= xbmTriFades(p, tri);
    }

    for (int32_t t = 0; t < p->n; t++) {
        // the UVs are whole 1/256ths, or 1/1024ths, of a repeat
        const float k = floorf(vmin[t] + 1.0f / 2048.0f);

        if (p->alpha[t] && vmin[t] <= vmax[t] && (vmax[t] <= k + 1.0f + 1.0f / 2048.0f
                    || (fades[t] && vmin[t] <= k + 1.0f / 2048.0f && vmax[t] < k + 1.5f
                        && p->edgeOk[t] && (p->edgeFirst[t] - p->edgeLast[t] >= 0x80 || p->edgeLast[t] - p->edgeFirst[t] >= 0x80)))) {
            p->clampV[t] = 1;
            p->clampShift[t] = (int16_t)(k + 1.0f);
        }
    }

    free(vmin);
    free(vmax);
    free(fades);
}
