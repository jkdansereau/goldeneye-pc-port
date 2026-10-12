/*
 * XBLA level, runtime route (plan step 6a): dealing the HD level's triangles
 * into GoldenEye's rooms.  Faithful port of perfect-dark-dabs-mod's
 * port/src/gebeanstage.c build() (MIT, Dab): takeBackdrop() :2184, the deal +
 * far-triangle move :3115-3190, the lists :3192-3203, the hidden-room test
 * :3197-3225 (fileTriNearBean :549).  Oracle: tools_pc/xbla/xblevelcheck.py.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "xblamat.h"
#include "xblalevel.h"

/* The N64 include/stdlib.h and math.h shadow the host ones here (see xblatexfix.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void *realloc(void *ptr, size_t size);
extern void free(void *ptr);
extern float roundf(float);

/* gebean.h:240 GEBEAN_MAXMATS: Dab's picture-index arrays are this big */
#define XBLV_MAXMATS 256

/* XBLV_DBG (xblevelcheck.c): decision inputs for the backdrop flag */
extern char *getenv(const char *name);
extern int printf(const char *format, ...);

/* == gebeanstage.c:1015 clampS16 (roundf: C's away-from-zero rounding) */
static int32_t xblv_clamp_s16(float f, int16_t *out)
{
    const float r = roundf(f);

    if (r < -32768.0f || r > 32767.0f)
        return 0;

    *out = (int16_t)r;
    return 1;
}

/* == gebeanstage.c:1029 triFitsRoom: every corner within a Vtx's reach
 * (s16 offset) of the room's position */
static int32_t xblv_tri_fits_room(const struct XbmTri *tri, int32_t r, const float roompos[3])
{
    for (int32_t k = 0; k < 3; k++) {
        for (int32_t j = 0; j < 3; j++) {
            int16_t v;

            if (!xblv_clamp_s16(tri->pos[k][j] - roompos[j], &v))
                return 0;
        }
    }

    return 1;
}

/* == gebeanstage.c:823 nearestRoomBox: the room whose box the point is
 * nearest (squared distance); ties keep the earlier room, so room 1 wins
 * an all-tie.  Dab's g_Rooms[r].bbmin/bbmax are the room's box; here f's. */
static int32_t xblv_nearest_room_box(const float *p, const struct XblvFile *f)
{
    int32_t best = 0;
    float bestd = 0;

    for (int32_t r = 1; r < f->nrooms; r++) {
        float d = 0;

        for (int32_t k = 0; k < 3; k++) {
            float e = 0;

            if (p[k] < f->bbmin[r][k])
                e = f->bbmin[r][k] - p[k];
            else if (p[k] > f->bbmax[r][k])
                e = p[k] - f->bbmax[r][k];

            d += e * e;
        }

        if (best == 0 || d < bestd) {
            best = r;
            bestd = d;
        }
    }

    return best;
}

int xblvFileInit(struct XblvFile *f, int32_t nrooms)
{
    memset(f, 0, sizeof(*f));
    f->nrooms = nrooms;
    f->pos = calloc(nrooms, sizeof(*f->pos));
    f->bbmin = calloc(nrooms, sizeof(*f->bbmin));
    f->bbmax = calloc(nrooms, sizeof(*f->bbmax));
    f->ntris = calloc(nrooms, sizeof(*f->ntris));
    if (!f->pos || !f->bbmin || !f->bbmax || !f->ntris) {
        xblvFileFree(f);
        return 0;
    }

    for (int32_t r = 0; r < nrooms; r++)
        for (int32_t k = 0; k < 3; k++) {
            f->bbmin[r][k] = 1e30f;
            f->bbmax[r][k] = -1e30f;
        }

    if (!xbmGridInit(&f->grid, XBLV_ASSIGN_CELL)) {
        xblvFileFree(f);
        return 0;
    }

    return 1;
}

void xblvFileFree(struct XblvFile *f)
{
    free(f->pos);
    free(f->bbmin);
    free(f->bbmax);
    free(f->ntris);
    xbmGridFree(&f->grid);
    memset(f, 0, sizeof(*f));
}

void xblvFileAddTri(struct XblvFile *f, int32_t r, const float v[3][3])
{
    f->ntris[r]++;

    /* The room's box is the room file's own bounding box (Dab's
     * g_Rooms[r].bbmin/bbmax), so it is accumulated over every file
     * triangle: xbmGridAdd skips a triangle that spans more than 4096
     * cells, and the grid would keep those out of the box (gebeanstage.c:
     * takeBackdrop's mn/mx at :2209 drive the backdrop's `past`). */
    for (int32_t k = 0; k < 9; k++) {
        if (v[k / 3][k % 3] < f->bbmin[r][k % 3])
            f->bbmin[r][k % 3] = v[k / 3][k % 3];
        if (v[k / 3][k % 3] > f->bbmax[r][k % 3])
            f->bbmax[r][k % 3] = v[k / 3][k % 3];
    }

    /* Dab's fileRoomTriangles() files each file triangle under its room and
     * the deal reads it back (gebeanstage.c:3130).  Unlike his, no nofog
     * high bit: his tgrid's room slot is s32 and fileRoomTrianglesEach()
     * ors nofog << 16 in; here the grid holds the room only (step 6b). */
    xbmGridAdd(&f->grid, v, r);
}

void xblvFileFinish(struct XblvFile *f)
{
    /* The boxes are accumulated in xblvFileAddTri; a room with nothing
     * keeps min > max (1e30/-1e30) and takeBackdrop's per-room min/max
     * (gebeanstage.c:2199-2204) then leaves it out of the level's bounds. */
}

void xblvBackdropFree(struct XblvBackdrop *b)
{
    free(b->tris);
    memset(b, 0, sizeof(*b));
}

/* == gebeanstage.c:2184 takeBackdrop: a picture is the backdrop when no
 * vertex of any of its triangles lies over the level's rooms in plan, or
 * at least half its triangles are outside and it reaches out past the
 * level by more than a third of the level's size.  Its triangles move to
 * b (tris[] compacted in place, order kept).  Dab's g_Rooms[r].bbmin/bbmax
 * are the room's box; here f->bbmin/bbmax (the room's file-triangle
 * extent, xblvFileFinish).  Returns the new tris[] count. */
int32_t xblvTakeBackdrop(struct XbmTri *tris, int32_t num, const struct XblvFile *f, struct XblvBackdrop *b)
{
    float mn[2] = { 1e30f, 1e30f };
    float mx[2] = { -1e30f, -1e30f };
    int32_t *total = calloc(XBLV_MAXMATS, sizeof(int32_t));
    int32_t *outside = calloc(XBLV_MAXMATS, sizeof(int32_t));
    float (*reach)[4] = calloc(XBLV_MAXMATS, sizeof(*reach));
    uint8_t *isbackdrop = calloc(XBLV_MAXMATS, 1);
    int32_t kept = 0;
    float size;

    if (!total || !outside || !reach || !isbackdrop) {
        free(total);
        free(outside);
        free(reach);
        free(isbackdrop);
        return num;   /* Dab's early return: c unchanged */
    }

    for (int32_t t = 0; t < XBLV_MAXMATS; t++) {
        reach[t][0] = reach[t][1] = 1e30f;
        reach[t][2] = reach[t][3] = -1e30f;
    }

    for (int32_t r = 1; r < f->nrooms; r++) {
        if (f->bbmin[r][0] < mn[0])
            mn[0] = f->bbmin[r][0];
        if (f->bbmin[r][2] < mn[1])
            mn[1] = f->bbmin[r][2];
        if (f->bbmax[r][0] > mx[0])
            mx[0] = f->bbmax[r][0];
        if (f->bbmax[r][2] > mx[1])
            mx[1] = f->bbmax[r][2];
    }

    for (int32_t t = 0; t < num; t++) {
        const struct XbmTri *tri = &tris[t];
        int32_t over = 0;

        if (tri->tex < 0 || tri->tex >= XBLV_MAXMATS)
            continue;

        for (int32_t k = 0; k < 3; k++) {
            over |= tri->pos[k][0] >= mn[0] && tri->pos[k][0] <= mx[0]
                && tri->pos[k][2] >= mn[1] && tri->pos[k][2] <= mx[1];
        }

        total[tri->tex]++;
        outside[tri->tex] += !over;

        for (int32_t k = 0; k < 3; k++) {
            if (tri->pos[k][0] < reach[tri->tex][0])
                reach[tri->tex][0] = tri->pos[k][0];
            if (tri->pos[k][2] < reach[tri->tex][1])
                reach[tri->tex][1] = tri->pos[k][2];
            if (tri->pos[k][0] > reach[tri->tex][2])
                reach[tri->tex][2] = tri->pos[k][0];
            if (tri->pos[k][2] > reach[tri->tex][3])
                reach[tri->tex][3] = tri->pos[k][2];
        }
    }

    size = (mx[0] - mn[0]) > (mx[1] - mn[1]) ? mx[0] - mn[0] : mx[1] - mn[1];

    for (int32_t t = 0; t < XBLV_MAXMATS; t++) {
        const float low = (mn[0] - reach[t][0]) > (mn[1] - reach[t][1]) ? mn[0] - reach[t][0] : mn[1] - reach[t][1];
        const float high = (reach[t][2] - mx[0]) > (reach[t][3] - mx[1]) ? reach[t][2] - mx[0] : reach[t][3] - mx[1];
        const float past = low > high ? low : high;

        isbackdrop[t] = total[t] > 0 && (outside[t] == total[t]
                || (outside[t] * 2 >= total[t] && past > size / 3.0f));

        if (isbackdrop[t] && getenv("XBLV_DBG"))
            printf("xblvTakeBackdrop: material %d is backdrop: total=%d outside=%d past=%.1f size/3=%.1f reach=[%.1f %.1f %.1f %.1f]\n",
                t, total[t], outside[t], past, size / 3.0f, reach[t][0], reach[t][1], reach[t][2], reach[t][3]);
    }

    for (int32_t t = 0; t < num; t++) {
        const struct XbmTri *tri = &tris[t];

        if (tri->tex >= 0 && tri->tex < XBLV_MAXMATS && isbackdrop[tri->tex]) {
            /* Dab's realloc(+1) growth of his global backdrop array; on
             * failure the triangle stays in c (gebeanstage.c:2263-2271) */
            struct XbmTri *n2 = realloc(b->tris, sizeof(*n2) * (b->num + 1));

            if (n2) {
                b->tris = n2;
                b->cap = b->num + 1;
                b->tris[b->num++] = *tri;
                continue;
            }
        }

        tris[kept++] = *tri;
    }

    num = kept;

    b->mid[0] = (mn[0] + mx[0]) * 0.5f;
    b->mid[1] = 0;
    b->mid[2] = (mn[1] + mx[1]) * 0.5f;

    free(total);
    free(outside);
    free(reach);
    free(isbackdrop);

    return num;
}

/* == gebeanstage.c:3115-3190 the deal + the far-triangle move,
 * :3192-3203 the lists.  Dab's c.tris/c.num are tris/num (after his
 * takeBackdrop; the ones his move step could not fit join the same b). */
int xblvDeal(struct XbmTri *tris, int32_t num, const struct XblvFile *f, struct XblvBackdrop *b, struct XblvDeal *d)
{
    int32_t **lists = calloc(f->nrooms, sizeof(*lists));
    int32_t *listlen = calloc(f->nrooms, sizeof(*listlen));
    uint16_t *pre = malloc(num > 0 ? 2 * num : 2);
    int32_t moved = 0, farOff = 0;

    if (!lists || !listlen || !pre) {
        free(lists);
        free(listlen);
        free(pre);
        return 0;
    }

    /* gebeanstage.c:3115-3140.  Deal each triangle to the room whose own
     * triangle its middle lies on.  Rooms share the vertices along their
     * borders, so the nearest vertex named the room next door for a big
     * floor triangle about as often as not, and that room's portal
     * scissored it away. */
    for (int32_t t = 0; t < num; t++) {
        struct XbmTri *tri = &tris[t];
        float mid[3];

        for (int32_t j = 0; j < 3; j++)
            mid[j] = (tri->pos[0][j] + tri->pos[1][j] + tri->pos[2][j]) / 3.0f;

        {
            float dd;
            const int32_t near = xbmGridNearest(&f->grid, mid, XBLV_ASSIGN_RINGS, &dd);
            const int32_t file = near >= 0 ? f->grid.room[near] : xblv_nearest_room_box(mid, f);

            tri->room = (uint16_t)(file & 0xffff);
            /* Dab's file >> 16 is the nofog bit (fileRoomTrianglesEach);
             * the grid holds the room only, so it stays 0 (step 6b). */
            tri->nofog = 0;
        }

        pre[t] = tri->room;

        if (tri->room > 0)
            listlen[tri->room]++;
    }

    /* gebeanstage.c:3142-3190.  A triangle too far from its room's position
     * for a Vtx to hold (Dam's far mountains, dealt to the rooms of
     * GoldenEye's backdrop 35000 nearer) goes to the nearest room of
     * Bean's it fits.  Every room is drawn, so where it is dealt changes
     * nothing on the screen; left out, it was a hole onto the sky in the
     * mountainside, hidden only while the fog there was whole. */
    for (int32_t t = 0; t < num; t++) {
        struct XbmTri *tri = &tris[t];
        int32_t best = -1;
        float bestd = 0.0f;

        if (tri->room <= 0 || xblv_tri_fits_room(tri, tri->room, f->pos[tri->room]))
            continue;

        for (int32_t r = 1; r < f->nrooms; r++) {
            if (r != tri->room && listlen[r] > 0 && xblv_tri_fits_room(tri, r, f->pos[r])) {
                const float dx = tri->pos[0][0] - f->pos[r][0];
                const float dy = tri->pos[0][1] - f->pos[r][1];
                const float dz = tri->pos[0][2] - f->pos[r][2];
                const float dd = dx * dx + dy * dy + dz * dz;

                if (best < 0 || dd < bestd) {
                    best = r;
                    bestd = dd;
                }
            }
        }

        if (best > 0) {
            listlen[tri->room]--;
            listlen[best]++;
            tri->room = (uint16_t)best;
            moved++;
        } else {
            /* Out of every room's reach: drawn with the backdrop, which is
             * drawn where it stands, furthest first behind the rooms.  As
             * takeBackdrop, a realloc failure leaves the triangle dealt. */
            struct XbmTri *n2 = realloc(b->tris, sizeof(*n2) * (b->num + 1));

            if (n2) {
                b->tris = n2;
                b->cap = b->num + 1;
                b->tris[b->num++] = *tri;
                listlen[tri->room]--;
                tri->room = 0;
                farOff++;
            }
        }
    }

    /* gebeanstage.c:3192-3203.  A failed malloc leaves lists[r] NULL and
     * the triangles of r are dropped, as in Dab (the :3200 test). */
    for (int32_t r = 1; r < f->nrooms; r++) {
        lists[r] = listlen[r] ? malloc(sizeof(int32_t) * listlen[r]) : NULL;
        listlen[r] = 0;
    }

    for (int32_t t = 0; t < num; t++) {
        const int32_t r = tris[t].room;

        if (r > 0 && lists[r])
            lists[r][listlen[r]++] = t;
    }

    d->listlen = listlen;
    d->lists = lists;
    d->pre = pre;
    d->moved = moved;
    d->farOff = farOff;
    d->nofogs = 0;

    return 1;
}

void xblvDealFree(struct XblvDeal *d, int32_t nrooms)
{
    for (int32_t r = 1; r < nrooms; r++)
        free(d->lists[r]);

    free(d->lists);
    free(d->listlen);
    free(d->pre);
    memset(d, 0, sizeof(*d));
}

/* == gebeanstage.c:549-566 fileTriNearBean: a room's file triangle counts,
 * and whether its middle lies within one BEAN_CELL of Bean's mesh.  Dab's
 * static hiddenTris/hiddenNear become the ctx the fileTris() callback
 * hands to fn. */
struct xblv_hidden_ctx {
    int32_t tris, near;
    const struct XbmGrid *bean;
};

static void xblv_file_tri_near_bean(void *arg, const float v[3][3])
{
    struct xblv_hidden_ctx *h = arg;
    float mid[3], d;

    h->tris++;

    for (int32_t j = 0; j < 3; j++)
        mid[j] = (v[0][j] + v[1][j] + v[2][j]) / 3.0f;

    if (xbmGridNearest(h->bean, mid, 1, &d) >= 0 && d < XBM_BEAN_CELL * XBM_BEAN_CELL)
        h->near++;
}

/* == gebeanstage.c:3207-3225.  Every room Bean's mesh reaches is Bean's;
 * a kept room (file triangles, nothing dealt) whose file triangles mostly
 * lie away from the HD mesh is GoldenEye's own backdrop, hidden.  Dab
 * gates the walk on filerooms[r] (rooms with file content); here fileTris()
 * just calls nothing for an empty room, and the hiddenTris > 0 test does
 * the same. */
int32_t xblvHidden(const struct XblvFile *f, const struct XblvDeal *d, const struct XbmGrid *bean,
                   void (*fileTris)(void *ctx, int32_t r, void (*fn)(void *arg, const float v[3][3]), void *arg),
                   void *ctx, uint8_t *hidden)
{
    int32_t numHidden = 0;

    for (int32_t r = 1; r < f->nrooms; r++) {
        if (d->listlen[r] != 0)
            continue;

        {
            struct xblv_hidden_ctx h;

            h.tris = h.near = 0;
            h.bean = bean;
            fileTris(ctx, r, xblv_file_tri_near_bean, &h);

            if (h.tris > 0 && h.near * 4 < h.tris) {
                hidden[r] = 1;
                numHidden++;
            }
        }
    }

    return numHidden;
}
