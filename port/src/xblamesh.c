/*
 * XBLA rendergraph walker (see port/include/xblamesh.h). Line-for-line port of
 * tools_pc/xbla/xbla_rooms/mesh.py xbla_mesh() / material_texture().
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xblamesh.h"
#include "envflag.h"
#include "system.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void *realloc(void *ptr, size_t size);
extern void free(void *ptr);
extern float sqrtf(float);
extern float atan2f(float, float);
extern float fabsf(float);

#define XBMESH_MAXINSTS 256   /* Dab gebean.c BEAN_MAXINSTS */
#define XBMESH_MAXTREEVBS 32  /* Dab gebeanLevelTriangles treevbs[32] */
#define XBMESH_PI 3.14159265358979323846

static const char *const kGlass[] = { "_0x059B9F65.tga.bin", "_0x00B5FD45.bin", "_0x00B5FD45.bmp.bin",
                                      "_0x03B30B95.tga.bin", "_0x018952E5.tga.bin", "_0x0F0BCEB5.tga.bin" };
static const char *const kSphere[] = { "_0x0E1C2BF5.tga.bin", "_0x081346B5.tga.bin", "_0x0B9D6195.tga.bin",
                                       "_0x0C2BCE25.tga.bin", "_0x018248E5.tga.bin" };
static const uint32_t kGeSamp[4] = { 0, 0, 1, 2 };

static uint8_t rec0(const uint8_t *b, size_t o) { return b[o]; }

static uint32_t ub(const uint8_t *b, size_t o)
{
    return ((uint32_t)b[o] << 24) | ((uint32_t)b[o + 1] << 16) | ((uint32_t)b[o + 2] << 8) | b[o + 3];
}

static int inSet(const char *const *set, int n, const char *s)
{
    int i;
    for (i = 0; i < n; i++)
        if (!strcmp(set[i], s))
            return 1;
    return 0;
}

struct TexInfo {
    uint32_t ntex;
    uint32_t *area;
    char (*name)[128];
};

/* D936, Dab gebean.c beanDrawIsSphereMapped / beanSphereFrame / beanSphereUv
 * (:6394-6519): a model's draw with no UV (stride 16, or 20 with a colour)
 * under a material of its own is sphere-mapped - the round reflection map
 * looked up by the normal (Silo's satellite panels, the saloon car's
 * windows, the Yale key). The renderer has no texgen for these, so each
 * vertex takes where its normal would land for a viewer square to the draw,
 * the surface spread across the middle of the map; kept within the disc.
 * f32 as his C. Normal: three signed 10-bit fields at +12. */
struct XbSphere { float t[3], b[3], c[3], reach, spread; };

static void sphereNormal(const uint8_t *rec, float n[3])
{
    const uint32_t w = ub(rec, 12);
    int i;
    for (i = 0; i < 3; i++) {
        int v = (int)((w >> (10 * i)) & 1023);
        if (v & 512)
            v -= 1024;
        n[i] = (float)v / 511.0f;
    }
}

static void spherePos(const uint8_t *rec, float p[3])
{
    int a;
    for (a = 0; a < 3; a++) {
        uint32_t bits = ub(rec, 4 * a);
        memcpy(&p[a], &bits, 4);
    }
}

static void sphereFrame(const uint8_t *vbuf, uint32_t nv, uint32_t stride, uint32_t (*tri)[3], uint32_t ntri,
                        struct XbSphere *sp)
{
    float n[3] = { 0, 0, 0 }, lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    float up[3] = { 0, 1, 0 }, ref[3] = { 0, 0, 0 }, len;
    int count = 0, k;
    uint32_t i;

    for (i = 0; i < ntri * 3; i++) {
        const uint32_t vi = tri[i / 3][i % 3];
        float p[3], nr[3], side;
        /* a triangle with any vertex past the buffer is left out whole, as
         * the walk leaves it out (Dab skips the vertex alone) */
        if (tri[i / 3][0] >= nv || tri[i / 3][1] >= nv || tri[i / 3][2] >= nv)
            continue;
        spherePos(vbuf + (size_t)vi * stride, p);
        sphereNormal(vbuf + (size_t)vi * stride, nr);
        if (count == 0) {
            ref[0] = nr[0]; ref[1] = nr[1]; ref[2] = nr[2];
        }
        side = nr[0] * ref[0] + nr[1] * ref[1] + nr[2] * ref[2] < 0.0f ? -1.0f : 1.0f;
        for (k = 0; k < 3; k++) {
            n[k] += nr[k] * side;
            lo[k] = p[k] < lo[k] ? p[k] : lo[k];
            hi[k] = p[k] > hi[k] ? p[k] : hi[k];
        }
        count++;
    }
    len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    sp->spread = 0.2f;
    if (count == 0 || len < 0.5f * (float)count) {
        n[0] = 0.0f; n[1] = 0.0f; n[2] = 1.0f;
        sp->spread = 0.0f;
    } else {
        for (k = 0; k < 3; k++)
            n[k] /= len;
    }
    if (fabsf(n[1]) > 0.9f) {
        up[1] = 0.0f;
        up[2] = 1.0f;
    }
    sp->t[0] = up[1] * n[2] - up[2] * n[1];
    sp->t[1] = up[2] * n[0] - up[0] * n[2];
    sp->t[2] = up[0] * n[1] - up[1] * n[0];
    len = sqrtf(sp->t[0] * sp->t[0] + sp->t[1] * sp->t[1] + sp->t[2] * sp->t[2]);
    for (k = 0; k < 3; k++)
        sp->t[k] /= len;
    sp->b[0] = n[1] * sp->t[2] - n[2] * sp->t[1];
    sp->b[1] = n[2] * sp->t[0] - n[0] * sp->t[2];
    sp->b[2] = n[0] * sp->t[1] - n[1] * sp->t[0];
    sp->reach = 0.0f;
    for (k = 0; k < 3 && count > 0; k++) {
        sp->c[k] = (lo[k] + hi[k]) * 0.5f;
        if ((hi[k] - lo[k]) * 0.5f > sp->reach)
            sp->reach = (hi[k] - lo[k]) * 0.5f;
    }
    if (sp->reach <= 0.0f) {
        sp->spread = 0.0f;
        sp->reach = 1.0f;
    }
}

static void sphereUv(const struct XbSphere *sp, const uint8_t *rec, float uv[2])
{
    float p[3], nr[3], d[3], s, w, r;
    int k;
    spherePos(rec, p);
    sphereNormal(rec, nr);
    for (k = 0; k < 3; k++)
        d[k] = (p[k] - sp->c[k]) / sp->reach;
    s = 0.45f * (nr[0] * sp->t[0] + nr[1] * sp->t[1] + nr[2] * sp->t[2])
        + sp->spread * (d[0] * sp->t[0] + d[1] * sp->t[1] + d[2] * sp->t[2]);
    w = 0.45f * (nr[0] * sp->b[0] + nr[1] * sp->b[1] + nr[2] * sp->b[2])
        + sp->spread * (d[0] * sp->b[0] + d[1] * sp->b[1] + d[2] * sp->b[2]) + sp->spread * 0.5f;
    r = sqrtf(s * s + w * w);
    if (r > 0.45f) {
        s *= 0.45f / r;
        w *= 0.45f / r;
    }
    uv[0] = 0.5f + s;
    uv[1] = 0.5f - w;
}

static uint32_t texArea(const struct TexInfo *ti, int64_t t)
{
    return (t >= 0 && t < (int64_t)ti->ntex) ? ti->area[t] : 0;
}
static const char *texName(const struct TexInfo *ti, int64_t t)
{
    return (t >= 0 && t < (int64_t)ti->ntex) ? ti->name[t] : "";
}

/* D1018, Dab beanTexSphereMap: 1 the spot map, 2 the landscape, 0 neither (kSphere's first three, last two) */
static int sphereKind(const char *name)
{
    int i;
    for (i = 0; i < 5; i++)
        if (!strcmp(name, kSphere[i]))
            return i < 3 ? 1 : 2;
    return 0;
}

static float befloat(const uint8_t *st, size_t o)
{
    const uint32_t u = ub(st, o);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

/* == mesh.material_texture; returns the ordinal (uint32 as int64), may be >= ntex. */
static int64_t materialTexture(int cnt, const uint8_t *st, size_t pc, const struct TexInfo *ti)
{
    int64_t best = 0;
    uint32_t bestarea = 0, v4[4] = { 0, 0, 0, 0 };
    int found = 0, geshape = (cnt == 4), k;
    for (k = 0; k < cnt; k++) {
        uint32_t t = ub(st, pc + 12 + 8 * k);
        uint32_t where = ub(st, pc + 16 + 8 * k);
        uint32_t a = texArea(ti, t);
        if (k < 4) {
            v4[k] = t;
            if ((where >> 16) != (uint32_t)k ||
                (k < 3 ? (where & 0xffff) != kGeSamp[k] : (where & 0xffff) < kGeSamp[k]))
                geshape = 0;
        }
        if (found && inSet(kGlass, 6, texName(ti, t)))
            continue;
        if (found && inSet(kGlass, 6, texName(ti, best))) {
            best = t; bestarea = a; continue;
        }
        if (found && inSet(kSphere, 5, texName(ti, t)))
            continue;
        if (found && inSet(kSphere, 5, texName(ti, best))) {
            best = t; bestarea = a; continue;
        }
        if (!found || a >= bestarea) {
            found = 1; best = t; bestarea = a;
        }
    }
    if (geshape && cnt == 4 && v4[3] < ti->ntex)
        return v4[3];
    return found ? best : 0;
}

struct IbRow { uint32_t obj, off, size, w; };

static int grow(struct XbMesh *m)
{
    uint32_t nc = m->cap ? m->cap * 2 : 4096;
    void *p;
#define GROW(f, T) \
    p = realloc(m->f, (size_t)nc * sizeof(T)); if (!p) return 0; m->f = (void *)p;
    GROW(pos, float[3][3])
    GROW(uv, float[3][2])
    GROW(col, uint8_t[3][4])
    GROW(tex, int32_t)
    GROW(blend, uint8_t)
    GROW(draw, uint32_t)
    GROW(water, uint8_t)
    GROW(atest, uint16_t)
    GROW(mask, int32_t)
    GROW(vbo, uint32_t)
    GROW(sphere, uint8_t)
    GROW(refl, uint8_t)
    GROW(nrm, float[3][3])
    {
        void *q = realloc(m->bone, (size_t)nc * sizeof(*m->bone));
        if (!q) return 0;
        m->bone = (int16_t (*)[3])q;
        q = realloc(m->bone4, (size_t)nc * sizeof(*m->bone4));
        if (!q) return 0;
        m->bone4 = (int16_t (*)[3][4])q;
        q = realloc(m->weight4, (size_t)nc * sizeof(*m->weight4));
        if (!q) return 0;
        m->weight4 = (uint8_t (*)[3][4])q;
    }
    {
        void *q = realloc(m->vi, (size_t)nc * sizeof(*m->vi));
        if (!q) return 0;
        m->vi = (uint32_t (*)[3])q;
    }
    {
        void *q = realloc(m->maskuv, (size_t)nc * sizeof(*m->maskuv));
        if (!q) return 0;
        m->maskuv = (float (*)[3][2])q;
        q = realloc(m->maskalpha, (size_t)nc * sizeof(*m->maskalpha));
        if (!q) return 0;
        m->maskalpha = (uint8_t (*)[3])q;
    }
#undef GROW
    m->cap = nc;
    return 1;
}

void xbmeshFree(struct XbMesh *m)
{
    free(m->pos); free(m->uv); free(m->col); free(m->tex);
    free(m->blend); free(m->draw); free(m->water); free(m->atest);
    free(m->mask); free(m->maskuv); free(m->maskalpha);
    free(m->draws);
    free(m->glass);
    free(m->refl); free(m->nrm);
    free(m->vbo); free(m->vi); free(m->sphere); free(m->bone); free(m->bone4); free(m->weight4);
    memset(m, 0, sizeof(*m));
}

/* Dab gebean.c:10848-10969 (beanTreeMeasure / beanTreeDistance / beanTreeUvs).
 * A tree's buffers carry no UVs: its branch cards (stride 20) and its trunk
 * (stride 28) have them made from the geometry. A card is four vertices of its
 * own, two at the trunk and two at the tip; the branch picture has its base at
 * u 1. The trunk is wrapped once round its axis, the bark's 1:2 picture keeping
 * its shape. Float/double mix as his (mesh.py mirrors it in f32). */
struct XbTree {
    float axis[2]; /* the buffer's middle in plan: the trunk's axis */
    float radius;  /* the trunk's, at its foot */
    float ymin;
};

static float rf(const uint8_t *p)
{
    uint32_t b = ub(p, 0);
    float f;
    memcpy(&f, &b, 4);
    return f;
}

static void treeMeasure(const uint8_t *g, uint32_t nv, uint32_t stride, struct XbTree *t)
{
    double sum[2] = { 0, 0 }, rsum = 0;
    int rn = 0;
    uint32_t i;

    t->ymin = 1e30f;
    for (i = 0; i < nv; i++) {
        const uint8_t *p = g + (size_t)i * stride;
        sum[0] += rf(p);
        sum[1] += rf(p + 8);
        if (rf(p + 4) < t->ymin)
            t->ymin = rf(p + 4);
    }
    t->axis[0] = nv ? (float)(sum[0] / nv) : 0;
    t->axis[1] = nv ? (float)(sum[1] / nv) : 0;
    for (i = 0; i < nv; i++) {
        const uint8_t *p = g + (size_t)i * stride;
        if (rf(p + 4) < t->ymin + 1) {
            const float dx = rf(p) - t->axis[0];
            const float dz = rf(p + 8) - t->axis[1];
            rsum += sqrtf(dx * dx + dz * dz);
            rn++;
        }
    }
    t->radius = rn && rsum > 0 ? (float)(rsum / rn) : 50;
}

static float treeDistance(const uint8_t *g, uint32_t stride, const struct XbTree *t, uint32_t i)
{
    const uint8_t *p = g + (size_t)i * stride;
    const float dx = rf(p) - t->axis[0];
    const float dz = rf(p + 8) - t->axis[1];
    return sqrtf(dx * dx + dz * dz);
}

/* pos: the triangle's positions before any instance matrix */
static void treeUvs(const uint8_t *g, uint32_t nv, uint32_t stride, const struct XbTree *t,
                    const uint32_t idx[3], float pos[3][3], float uv[3][2])
{
    int k;
    if (stride == 20) {
        for (k = 0; k < 3; k++) {
            const uint32_t card = idx[k] & ~3u;
            float near0, near1;
            if (card + 3 >= nv) {
                uv[k][0] = uv[k][1] = 0;
                continue;
            }
            near0 = treeDistance(g, stride, t, card) + treeDistance(g, stride, t, card + 1);
            near1 = treeDistance(g, stride, t, card + 2) + treeDistance(g, stride, t, card + 3);
            /* the pair nearer the trunk is the branch's base */
            uv[k][0] = ((idx[k] & 2) != 0) == (near1 < near0) ? 1.0f : 0.0f;
            uv[k][1] = (idx[k] & 1) ? 0.0f : 1.0f;
        }
    } else {
        const float tile = (float)(2 * 2 * XBMESH_PI * t->radius); /* one picture's height */
        int onaxis[3], n = 0;
        float lo = 1, hi = 0, sum = 0;
        for (k = 0; k < 3; k++) {
            const float dx = pos[k][0] - t->axis[0];
            const float dz = pos[k][2] - t->axis[1];
            onaxis[k] = dx * dx + dz * dz < t->radius * t->radius * 0.0625f;
            uv[k][0] = onaxis[k] ? 0.0f : (float)(atan2f(dz, dx) / (2 * XBMESH_PI) + 0.5f);
            uv[k][1] = (t->ymin - pos[k][1]) / tile;
            if (!onaxis[k]) {
                lo = uv[k][0] < lo ? uv[k][0] : lo;
                hi = uv[k][0] > hi ? uv[k][0] : hi;
            }
        }
        /* across the seam, carry the low side round */
        for (k = 0; k < 3; k++) {
            if (!onaxis[k]) {
                if (hi - lo > 0.5f && uv[k][0] < 0.5f)
                    uv[k][0] += 1;
                sum += uv[k][0];
                n++;
            }
        }
        /* the cone's tip is on the axis: under the middle of its own face */
        for (k = 0; k < 3; k++)
            if (onaxis[k])
                uv[k][0] = n ? sum / n : 0;
    }
}

int xbmeshBuild(struct XbMesh *m, const struct XbCaff *c, double uvscale, int flags)
{
    const int water = (flags & XBMESH_WATER) != 0, model = (flags & XBMESH_MODEL) != 0;
    const int uv20 = (flags & XBMESH_UV20) != 0;
    const uint8_t *data, *gpu, *st;
    size_t dlen, glen, slen, o, end, pc, cap2, hmask, h;
    struct XbTex t;
    struct TexInfo ti;
    struct IbRow *tab = NULL;
    uint32_t cur = 0, vb = 0;
    int64_t tex = -1;
    int64_t masktex = -1;   /* Dab gebean.c:3466-3477: the material's other picture */
    int masktexslot = 0;
    int inst = -1, passblend = 0, secblend = 0, ok = 0;
    int alphatest = 0, alpharef = 0; /* persist across draws (Dab gebean.c:3324-3325) */
    uint32_t vs = 0;        /* D933: the last vertex shader record (Dab gebean.c:3401-3405) */
    int ownmat = 0;         /* D936: a material set since the vertex shader was (Dab :3404, :3434) */
    int reflspot = -1, reflenv = -1, reflform = 0;   /* D1018 (C1): the tank's material shape (Dab reflform) */
    uint8_t reflamount = 0;
    uint8_t pal[64];        /* D937: the draw's bone palette (record 0x13, Dab :3508-3519) */
    int numpal = 0;
    uint16_t remap[64];     /* D937: palette number -> pose bone (record 0x12, Dab :3387-3398) */
    int numremap = 0;
    size_t secend = 0;
    long steps = 0;
    /* Dab gebean.c:3521-3538: a level's instancing records (0x21, row-vector
     * world matrices, translation last) and gebeanLevelTriangles' treevbs:
     * the buffers any instanced draw uses (its first copy is drawn without
     * one), walked first (pass 0) */
    float (*insts)[16] = NULL;
    int numinsts = 0, pass;
    uint32_t treevbs[XBMESH_MAXTREEVBS];
    int numtreevbs = 0;

    memset(m, 0, sizeof(*m));
    memset(&ti, 0, sizeof(ti));
    data = xbcaffPool(c, ".data", &dlen);
    gpu = xbcaffPool(c, ".gpu", &glen);
    st = xbcaffPool(c, ".stream", &slen);
    if (!data || !gpu || !st)
        return 0;

    /* textures: area + name, in xbtexNext order */
    {
        uint32_t n = 0, cur2 = 0;
        while (xbtexNext(c, &cur2, &t))
            n++;
        ti.ntex = n;
        ti.area = (uint32_t *)calloc(n ? n : 1, sizeof(uint32_t));
        ti.name = (char (*)[128])calloc(n ? n : 1, 128);
        if (!ti.area || !ti.name)
            goto out;
        free(m->glass);
        m->glass = (uint8_t *)calloc(ti.ntex ? ti.ntex : 1, 1);
        m->nglass = ti.ntex;
        if (!m->glass)
            goto out;
        n = 0;
        while (xbtexNext(c, &cur, &t)) {
            ti.area[n] = (uint32_t)t.w * (uint32_t)t.h;
            memcpy(ti.name[n], t.aname, 128);   /* D934: Dab's names (glass, sphere maps) */
            ti.name[n][127] = 0;
            n++;
        }
    }

    /* ibs: obj -> (off,size,w), first wins (dict.setdefault) */
    cap2 = 16;
    while (cap2 < (dlen / 4 + 1) * 2)
        cap2 <<= 1;
    hmask = cap2 - 1;
    tab = (struct IbRow *)calloc(cap2, sizeof(*tab)); /* w == 0 marks empty */
    if (!tab)
        goto out;
    if (dlen > 16) {
        for (o = 0; o < dlen - 16; o += 4) {
            uint32_t obj = ub(data, o), off = ub(data, o + 4), size = ub(data, o + 8), kind = ub(data, o + 12);
            uint32_t w = (kind == 6) ? 4 : 2;
            if ((kind != 1 && kind != 6) || size == 0 || size % w || (uint64_t)off + size > glen || obj >= dlen)
                continue;
            h = (obj * 2654435761u) & hmask;
            while (tab[h].w && tab[h].obj != obj)
                h = (h + 1) & hmask;
            if (!tab[h].w) {
                tab[h].obj = obj; tab[h].off = off; tab[h].size = size; tab[h].w = w;
            }
        }
    }

    end = slen >= 8 ? ub(st, 4) : 0;
    if (end > slen)
        end = slen;
    if (!model) {
        insts = (float (*)[16])calloc(XBMESH_MAXINSTS, sizeof(*insts));
        if (!insts)
            goto out;
    }
    for (pass = model ? 1 : 0; pass < 2; pass++) {
    vb = 0; tex = -1; masktex = -1; masktexslot = 0; inst = -1;
    passblend = secblend = 0; secend = 0; alphatest = alpharef = 0; steps = 0; numinsts = 0; vs = 0; ownmat = 0;
    numpal = 0; numremap = 0;
    m->ndraws = 0;
    pc = 0x24;
    while (pc + 4 <= end && steps < 200000) {
        uint32_t tag = ub(st, pc), size = tag >> 16, typ = (tag >> 8) & 0xff;
        int blend;
        steps++;
        if (size < 4 || pc + size > slen)
            break;
        blend = (secend && pc < secend) ? secblend : passblend;
        if (typ == 0x1a && size >= 8) {
            passblend = (ub(st, pc + 4) & 0xff) == 2; secend = 0; blend = passblend;
        } else if (typ == 0x15 && size >= 12) {
            secend = ub(st, pc + 4); secblend = (ub(st, pc + 8) & 0xff) == 2;
        } else if (typ == 0x0c && size >= 12 && ub(st, pc + 4) == 0x64) {
            /* alpha test reference (gebean.c:3420-3423) */
            uint32_t r = ub(st, pc + 8);
            alpharef = r > 0xff ? 0xff : (int)r;
        } else if (typ == 0x0c && size >= 12 && ub(st, pc + 4) == 0x60) {
            alphatest = ub(st, pc + 8) != 0; /* gebean.c:3424-3427 */
        }
        /* D1213: the target word must lie inside the record (a size-4 record
         * at the stream end read past it). */
        if (typ == 0x16 && size >= 12) { pc = ub(st, pc + 8); continue; }
        if (typ == 0x19 && size >= 8) { pc = ub(st, pc + 4); continue; }
        if (typ == 0x1d)
            break;
        if (typ == 0x17 && size >= 12 && ub(st, pc + 4) == 2) { pc = ub(st, pc + 8); continue; }
        if (typ == 0x21 && size >= 80) {
            /* a world matrix for the draws that follow, until a 0x25 puts the
             * identity back: {constant block, 0, 0, then 16 floats} */
            if (numinsts < XBMESH_MAXINSTS) {
                int k;
                if (insts)
                    for (k = 0; k < 16; k++)
                        insts[numinsts][k] = rf(st + pc + 16 + k * 4);
                inst = numinsts++;
            }
        } else if (typ == 0x25) {
            inst = -1;
        }
        if (pass == 0) {
            if (typ == 0x2e && size >= 12) {
                vb = ub(st, pc + 8);
            } else if ((typ == 0x01 || typ == 0x30) && size >= 16 && inst >= 0) {
                int i, known = 0;
                for (i = 0; i < numtreevbs; i++)
                    known |= treevbs[i] == vb;
                if (!known && numtreevbs < XBMESH_MAXTREEVBS)
                    treevbs[numtreevbs++] = vb;
            }
            pc += size;
            continue;
        }
        /* Dab gebean.c beanBuffersEnd (:2960) over the draws his walk records
         * (:3539-3550: instanced too, pieces 0 and 1): his shaders follow. */
        if ((typ == 0x01 || typ == 0x30) && size >= 16 && (typ == 0x01 || size < 20 || (int32_t)ub(st, pc + 16) <= 1)) {
            uint32_t eib = ub(st, pc + 12);
            if ((size_t)vb + 16 <= dlen) {
                uint32_t es = ub(data, vb), eo = ub(data, vb + 8), ez = ub(data, vb + 12);
                if (es >= 16 && (uint64_t)eo + ez <= glen && eo + ez / es * es > m->bufend)
                    m->bufend = eo + ez / es * es;
            }
            h = (eib * 2654435761u) & hmask;
            while (tab[h].w) {
                if (tab[h].obj == eib) {
                    if (tab[h].off + tab[h].size > m->bufend)
                        m->bufend = tab[h].off + tab[h].size;
                    break;
                }
                h = (h + 1) & hmask;
            }
        }
        if (typ == 0x02) {
            vs = size >= 8 ? ub(st, pc + 4) : 0;
            ownmat = 0;
        } else if (typ == 0x2d && size >= 20) {
            ownmat = 1;
        } else if (typ == 0x12 && size >= 12) {
            uint32_t cnt = (uint32_t)((st[pc + 8] << 8) | st[pc + 9]), k2;
            if (cnt > 64)
                cnt = 64;
            numremap = 0;
            for (k2 = 0; k2 < cnt && pc + 12 + 8 * k2 + 2 <= slen; k2++)
                remap[numremap++] = (uint16_t)((st[pc + 12 + 8 * k2] << 8) | st[pc + 12 + 8 * k2 + 1]);
        } else if (typ == 0x13 && size >= 12) {
            uint32_t cnt = (uint32_t)((st[pc + 8] << 8) | st[pc + 9]);
            if (cnt > 64)
                cnt = 64;
            if (pc + 12 + cnt > slen)
                cnt = 0;
            memcpy(pal, st + pc + 12, cnt);
            numpal = (int)cnt;
        }
        /* D933: Dab's draw list (gebean.c:3539-3569): a level keeps every
         * draw (keepparts), a model pieces 0 and 1 */
        if ((typ == 0x01 || typ == 0x30) && size >= 16
            && (!model || typ == 0x01 || size < 20 || (int32_t)ub(st, pc + 16) <= 1)) {
            if (m->ndraws == m->capdraws) {
                const uint32_t nc = m->capdraws ? m->capdraws * 2 : 256;
                struct XbDraw *nd = (struct XbDraw *)realloc(m->draws, (size_t)nc * sizeof(*nd));
                if (!nd)
                    goto out;
                m->draws = nd;
                m->capdraws = nc;
            }
            m->draws[m->ndraws].pc = (uint32_t)pc;
            m->draws[m->ndraws].tex = (tex >= 0 && tex < (int64_t)ti.ntex) ? (int32_t)tex : -1;
            m->draws[m->ndraws].vs = vs;
            m->draws[m->ndraws].blend = (uint8_t)(blend != 0);
            m->draws[m->ndraws].atest = (uint16_t)(alphatest ? 0x100 | alpharef : 0);
            m->draws[m->ndraws].prim = (uint8_t)ub(st, pc + 4);
            m->draws[m->ndraws].reflspot = reflform ? reflspot : -1;   /* D1018 */
            m->draws[m->ndraws].reflenv = reflform ? reflenv : -1;
            m->draws[m->ndraws].reflamount = reflform ? reflamount : 0;
            m->ndraws++;
        }
        if (typ == 0x2e && size >= 12) {
            vb = ub(st, pc + 8);
        } else if (typ == 0x2d && size >= 20) {
            tex = materialTexture((int)((size - 12) / 8), st, pc, &ti);
            masktex = -1;
            masktexslot = 0;
            {
                int k;
                for (k = 0; k < (int)((size - 12) / 8); k++) {
                    const uint32_t t = ub(st, pc + 12 + 8 * k);
                    if ((int64_t)t != tex && masktex < 0) {
                        masktex = t;
                        masktexslot = (int)(ub(st, pc + 16 + 8 * k) >> 16);
                    }
                }
                /* D1018 (C1), Dab gebean.c:3430-3480: the reflecting props' maps (beanTexSphereMap), and whether the material is the
                 * gas tank's shape of them - the spot map and the landscape in sampler slots 0 and 1, the picture in 2 - whose shader
                 * adds c_constant0 of the product of the two over the picture (the amount is read with the constants, below). The other
                 * shapes keep their picture alone: the CCTV camera's and the ICBM's tint the reflection with the picture, which one
                 * pass cannot, and the desk lamp's and the oil drum's constants lerp it all the way to black (Dab). */
                {
                    int spotslot = -1, envslot = -1, picslot = -1, kk;
                    reflspot = reflenv = -1;
                    reflamount = 0;
                    for (kk = 0; kk < (int)((size - 12) / 8); kk++) {
                        const uint32_t tk = ub(st, pc + 12 + 8 * kk);
                        const int slot = (int)(ub(st, pc + 16 + 8 * kk) >> 16);
                        const int kind = sphereKind(texName(&ti, tk));
                        if (kind == 1) {
                            reflspot = (int)tk;
                            spotslot = slot;
                        } else if (kind == 2) {
                            reflenv = (int)tk;
                            envslot = slot;
                        } else if ((int64_t)tk == tex)
                            picslot = slot;
                    }
                    reflform = spotslot == 0 && envslot == 1 && picslot == 2;
                }
                /* D934 (Dab :3479): glass - a pane under one of the shared
                 * maps, in the blended pass */
                if (blend && tex >= 0 && tex < (int64_t)ti.ntex && !inSet(kGlass, 6, texName(&ti, tex)))
                    for (k = 0; k < (int)((size - 12) / 8); k++) {
                        const char *nm = texName(&ti, ub(st, pc + 12 + 8 * k));
                        if (inSet(kGlass, 6, nm))
                            m->glass[tex] |= (uint8_t)(1 | ((!strcmp(nm, "_0x00B5FD45.bin") || !strcmp(nm, "_0x00B5FD45.bmp.bin")) ? 2 : 0));
                    }
            }
        } else if (typ == 0x06 && size >= 28 && ub(st, pc + 4) == 0 && (ub(st, pc + 8) >> 16) == 0x0c) {
            /* D1018, Dab :3490-3510: the material's colour, pixel shader constant 12 (c_constant0). The gas tank's is a grey, 0.56,
             * and it is the reflection's share: c_constant0 and c_constant1 (white) are its only two */
            if (reflform && (ub(st, pc + 8) & 0xffff) == 2) {
                const float r = befloat(st, pc + 12);
                reflamount = r >= 1.0f ? 0xff : r <= 0.0f ? 0 : (uint8_t)(r * 255.0f + 0.5f);
            }
        } else if ((typ == 0x01 || typ == 0x30) && size >= 16) {
            /* a model's instanced draw is drawn as it is (Dab reads insts only
             * in gebeanLevelTriangles) */
            const float *mx = (!model && inst >= 0) ? insts[inst] : NULL;
            int istree = 0;
            struct XbTree tree;
            uint32_t prim = ub(st, pc + 4), count = ub(st, pc + 8), ib = ub(st, pc + 12);
            uint32_t stride = 0, voff = 0, vsize = 0, nv = 0;
            int vok = 0;
            struct IbRow *row = NULL;
            if ((size_t)vb + 16 <= dlen) {
                stride = ub(data, vb); voff = ub(data, vb + 8); vsize = ub(data, vb + 12);
                /* a level's 16/20/28 are read as Dab's beanVertex reads any file's
                 * (gebean.c:11092, D924); 24/32/36 by the level rules below */
                if ((model ? (stride == 16 || stride == 20 || stride == 24 || stride == 28 || stride == 32 || stride == 36)
                           : (stride == 16 || stride == 20 || stride == 24 || stride == 28 || stride == 32 || (stride == 36 && water)))
                    && (uint64_t)voff + vsize <= glen) {
                    nv = vsize / stride; vok = 1;
                }
                if (stride == 36 && GE_ENVFLAG("GE_XBROOMLOG"))   /* D1013: why a level has no water pictures */
                    sysLogPrintf(LOG_NOTE, "xblamesh: stride-36 vertex buffer at %u: %u bytes at %u of %u, %s", (unsigned)vb,
                                 (unsigned)vsize, (unsigned)voff, (unsigned)glen, vok ? "read" : "NOT read");
            }
            h = (ib * 2654435761u) & hmask;
            while (tab[h].w) {
                if (tab[h].obj == ib) { row = &tab[h]; break; }
                h = (h + 1) & hmask;
            }
            if (vok && row && count >= 3 && (uint64_t)count * row->w <= row->size) {
                uint32_t ntri = 0, i, q;
                /* Dab gebean.c beanReadVb (:2688): a stride 28 vertex has one of
                 * a UV and a colour at +24; a colour's alpha byte is 0xff on
                 * every vertex, a UV's high byte is not */
                int col28 = stride == 28;
                for (q = 0; col28 && q < nv; q++)
                    if (gpu[voff + (size_t)q * 28 + 24] != 0xff)
                        col28 = 0;
                uint32_t (*tri)[3];
                if (!model && (stride == 20 || stride == 28)) {
                    for (q = 0; q < (uint32_t)numtreevbs; q++)
                        istree |= treevbs[q] == vb;
                    if (istree)
                        treeMeasure(gpu + voff, nv, stride, &tree);
                }
                const uint8_t *ip = gpu + row->off;
#define IDX(i) (row->w == 4 ? ub(ip, (size_t)(i) * 4) : (uint32_t)((ip[(size_t)(i) * 2] << 8) | ip[(size_t)(i) * 2 + 1]))
                if (prim == 4) ntri = count / 3;
                else if (prim == 13) ntri = count / 4 * 2;
                else if (prim == 5) ntri = count - 2;
                tri = (uint32_t(*)[3])malloc((ntri ? ntri : 1) * sizeof(*tri));
                if (!tri)
                    goto out;
                if (prim == 4) {
                    for (i = 0; i < ntri; i++) { tri[i][0] = IDX(3*i); tri[i][1] = IDX(3*i+1); tri[i][2] = IDX(3*i+2); }
                } else if (prim == 13) {
                    /* Python concatenates all (0,1,2) tris, then all (0,2,3) tris */
                    for (q = 0; q < count / 4; q++) { tri[q][0] = IDX(4*q); tri[q][1] = IDX(4*q+1); tri[q][2] = IDX(4*q+2); }
                    for (q = 0; q < count / 4; q++) {
                        uint32_t k2 = count / 4 + q;
                        tri[k2][0] = IDX(4*q); tri[k2][1] = IDX(4*q+2); tri[k2][2] = IDX(4*q+3);
                    }
                } else if (prim == 5) {
                    uint32_t i0 = IDX(0);
                    for (i = 0; i < ntri; i++) { tri[i][0] = i0; tri[i][1] = IDX(i+1); tri[i][2] = IDX(i+2); }
                }
                /* D936: Dab beanDrawIsSphereMapped, models only (his rigid build) */
                const int sphere = model && ownmat && tex >= 0 && tex < (int64_t)ti.ntex
                                   && (stride == 16 || (stride == 20 && !uv20));
                struct XbSphere sp;
                if (sphere)
                    sphereFrame(gpu + voff, nv, stride, tri, ntri, &sp);
                for (i = 0; i < ntri; i++) {
                    float P[3][3];
                    int v, a, good = 1;
                    const uint8_t *rec;
                    /* level: pos@0 uv@16 (stride 36 water: pos@4 uv@20), colour last 4.
                     * model (Dab gebean.c beanVertex): pos@0; 24: uv@16 colour@20;
                     * 28/32: palette slots, normal@20, uv@24, colour last 4 (28: one of
                     * uv@24 or colour@24, col28); 36: weights, uv@28, colour last 4;
                     * 20: colour@16, no uv (uv20: uv@16, no colour); 16: neither */
                    uint32_t p0 = (!model && stride == 36) ? 4 : 0;
                    const int mrule = model || stride == 16 || stride == 20 || stride == 28;
                    int u0 = mrule ? (stride == 24 ? 16 : stride == 28 ? (col28 ? -1 : 24) : stride == 32 ? 24
                                      : stride == 36 ? 28 : stride == 20 && uv20 ? 16 : -1)
                                   : (stride == 36 ? 20 : 16);
                    int c0 = mrule ? (stride == 24 ? 20 : stride == 32 || stride == 36 ? (int)stride - 4
                                      : stride == 28 ? (col28 ? 24 : -1) : stride == 20 && !uv20 ? 16 : -1)
                                   : (int)stride - 4;
                    if (tri[i][0] >= nv || tri[i][1] >= nv || tri[i][2] >= nv)
                        continue;
                    for (v = 0; v < 3 && good; v++) {
                        rec = gpu + voff + (size_t)tri[i][v] * stride;
                        for (a = 0; a < 3; a++) {
                            uint32_t bits = ub(rec, p0 + 4 * a);
                            float f;
                            memcpy(&f, &bits, 4);
                            P[v][a] = f;
                            if (!(f < 1e8f && f > -1e8f)) /* also rejects NaN/inf; N64 math.h lacks isfinite */ { good = 0; break; }
                        }
                    }
                    if (!good)
                        continue;
                    {   /* D1009 probe GE_XBVTXDBG=<buffer .gpu offset>: stride and raw records of its first triangles */
                        static unsigned dbgOff = 0xffffffffu, dbgLeft = 0;
                        static int dbgInit;
                        if (!dbgInit) {
                            const char *e = getenv("GE_XBVTXDBG");
                            dbgInit = 1;
                            if (e) { dbgOff = (unsigned)atoi(e); dbgLeft = 3; }
                        }
                        if (voff == dbgOff && dbgLeft && !model) {
                            int vv, bb;
                            dbgLeft--;
                            for (vv = 0; vv < 3; vv++) {
                                char hex[200];
                                int n = 0;
                                rec = gpu + voff + (size_t)tri[i][vv] * stride;
                                for (bb = 0; bb < (int)stride && n < 190; bb++)
                                    n += snprintf(hex + n, sizeof(hex) - n, "%02x%s", rec[bb], (bb & 3) == 3 ? " " : "");
                                sysLogPrintf(LOG_NOTE, "VD vb %u stride %u col28 %d uv20 %d u0 %d vi %u: %s", voff, stride, col28, uv20, u0, (unsigned)tri[i][vv], hex);
                            }
                        }
                    }
                    if (m->n == m->cap && !grow(m)) {
                        free(tri);   /* D1213: not leaked on the OOM exit */
                        goto out;
                    }
                    for (v = 0; v < 3; v++) {
                        int16_t s, tt;
                        rec = gpu + voff + (size_t)tri[i][v] * stride;
                        for (a = 0; a < 3; a++)
                            m->pos[m->n][v][a] = P[v][a];
                        s = u0 >= 0 ? (int16_t)((rec[u0] << 8) | rec[u0 + 1]) : 0;
                        tt = u0 >= 0 ? (int16_t)((rec[u0 + 2] << 8) | rec[u0 + 3]) : 0;
                        m->uv[m->n][v][0] = (float)((double)s / uvscale);
                        m->uv[m->n][v][1] = (float)((double)tt / uvscale);
                        if (c0 >= 0) {
                            m->col[m->n][v][0] = rec[c0 + 3];
                            m->col[m->n][v][1] = rec[c0 + 2];
                            m->col[m->n][v][2] = rec[c0 + 1];
                            m->col[m->n][v][3] = rec[c0];
                        } else {
                            memset(m->col[m->n][v], 255, 4);
                        }
                    }
                    if (istree)
                        treeUvs(gpu + voff, nv, stride, &tree, tri[i], m->pos[m->n], m->uv[m->n]);
                    m->sphere[m->n] = (uint8_t)sphere;
                    m->refl[m->n] = 0;   /* D1018 */
                    if (model && reflform && reflspot >= 0 && reflenv >= 0
                        && (stride == 16 || stride == 20 || stride == 24 || stride == 28 || stride == 32 || stride == 36)) {
                        /* Dab beanVertex: the packed normal is at +12 (strides 16, 20, 24), +20 (28, 32) or +24 (36) */
                        const size_t noff = (stride == 28 || stride == 32) ? 20 : stride == 36 ? 24 : 12;
                        m->refl[m->n] = 1;
                        for (v = 0; v < 3; v++) {
                            const uint8_t *rr = gpu + voff + (size_t)tri[i][v] * stride + (noff - 12);
                            sphereNormal(rr, m->nrm[m->n][v]);
                        }
                    }
                    for (v = 0; v < 3; v++) {
                        int b = -1;
                        if (stride == 28 || stride == 32 || stride == 36) {
                            const uint32_t s16 = ((uint32_t)rec0(gpu + voff + (size_t)tri[i][v] * stride, 12) << 8)
                                                 | rec0(gpu + voff + (size_t)tri[i][v] * stride, 13);
                            const int slot = (s16 == 0xf000 || s16 / 3 >= 64) ? -1 : (int)(s16 / 3);
                            if (slot >= 0 && slot < numpal)
                                b = pal[slot];
                        }
                        m->bone[m->n][v] = (int16_t)b;   /* remapped after the walk */
                        {
                            const uint8_t *r4 = gpu + voff + (size_t)tri[i][v] * stride;
                            int j;
                            for (j = 0; j < 4; j++) {
                                int bj = -1, sj;
                                uint32_t s4;
                                if (stride == 28 || stride == 32 || stride == 36) {
                                    s4 = ((uint32_t)r4[12 + 2 * j] << 8) | r4[13 + 2 * j];
                                    sj = (s4 == 0xf000 || s4 / 3 >= 64) ? -1 : (int)(s4 / 3);
                                    if (sj >= 0 && sj < numpal)
                                        bj = pal[sj];
                                }
                                m->bone4[m->n][v][j] = (int16_t)bj;
                                m->weight4[m->n][v][j] = stride == 36 ? r4[23 - j] : (uint8_t)(j == 0 ? 255 : 0);
                            }
                        }
                    }
                    if (sphere)
                        for (v = 0; v < 3; v++)
                            sphereUv(&sp, gpu + voff + (size_t)tri[i][v] * stride, m->uv[m->n][v]);
                    if (mx) {
                        for (v = 0; v < 3; v++) {
                            const float x = m->pos[m->n][v][0], y = m->pos[m->n][v][1], z = m->pos[m->n][v][2];
                            for (a = 0; a < 3; a++)
                                m->pos[m->n][v][a] = x * mx[a] + y * mx[4 + a] + z * mx[8 + a] + mx[12 + a];
                        }
                    }
                    m->tex[m->n] = (tex >= 0 && tex < (int64_t)ti.ntex) ? (int32_t)tex : -1;
                    m->blend[m->n] = (uint8_t)(blend != 0);
                    m->draw[m->n] = (uint32_t)pc;
                    m->vbo[m->n] = voff;
                    m->vi[m->n][0] = tri[i][0];
                    m->vi[m->n][1] = tri[i][1];
                    m->vi[m->n][2] = tri[i][2];
                    m->water[m->n] = (uint8_t)(!model && stride == 36);
                    m->atest[m->n] = (uint16_t)(alphatest ? 0x100 | alpharef : 0);
                    m->mask[m->n] = -1;
                    if (!model && alphatest && stride == 32 && masktexslot == 1 && masktex >= 0
                        && masktex < (int64_t)ti.ntex && m->tex[m->n] >= 0) {
                        m->mask[m->n] = (int32_t)masktex;
                        for (v = 0; v < 3; v++) {
                            rec = gpu + voff + (size_t)tri[i][v] * stride;
                            m->maskuv[m->n][v][0] = (float)((double)(int16_t)((rec[20] << 8) | rec[21]) / uvscale);
                            m->maskuv[m->n][v][1] = (float)((double)(int16_t)((rec[22] << 8) | rec[23]) / uvscale);
                            m->maskalpha[m->n][v] = rec[24];   /* the blend word's alpha byte (A B G R) */
                        }
                    }
                    m->n++;
                }
                free(tri);
#undef IDX
            }
        }
        pc += size;
    }
    }
    /* D937: the file's (last) remap over every vertex's palette bone */
    {
        uint32_t i2;
        int v2;
        for (i2 = 0; numremap && i2 < m->n; i2++)
            for (v2 = 0; v2 < 3; v2++) {
                int j2;
                if (m->bone[i2][v2] >= 0 && m->bone[i2][v2] < numremap)
                    m->bone[i2][v2] = (int16_t)remap[m->bone[i2][v2]];
                for (j2 = 0; j2 < 4; j2++)
                    if (m->bone4[i2][v2][j2] >= 0 && m->bone4[i2][v2][j2] < numremap)
                        m->bone4[i2][v2][j2] = (int16_t)remap[m->bone4[i2][v2][j2]];
            }
    }
    /* D942, Dab beanLoad (:3986-4000): the pose bones' names - asset 2's
     * .data pool (asset ids are 1-based), its SKEL_ / BEAN_ strings in order */
    m->nbonenames = 0;
    {
        uint32_t fi;
        for (fi = 0; fi < c->nf; fi++) {
            size_t pl = 0, at = 0;
            const uint8_t *pool;
            if (c->files[fi].name != 2 || strcmp(xbcaffSectName(c, fi), ".data") != 0)
                continue;
            pool = xbcaffBlob(c, fi, &pl);
            while (pool && at < pl && m->nbonenames < 32) {
                const uint8_t *nul = (const uint8_t *)memchr(pool + at, 0, pl - at);
                const size_t e2 = nul ? (size_t)(nul - pool) : pl;
                if (nul && e2 - at > 5 && (!memcmp(pool + at, "SKEL_", 5) || !memcmp(pool + at, "BEAN_", 5))) {
                    const size_t ln = e2 - at < 31 ? e2 - at : 31;
                    memcpy(m->bonename[m->nbonenames], pool + at, ln);
                    m->bonename[m->nbonenames][ln] = 0;
                    m->nbonenames++;
                }
                at = e2 + 1;
            }
            break;
        }
    }
    /* D937, Dab beanReadPose: the skeleton's bind positions */
    m->nbones = 0;
    for (o = 0; o + 0x38 <= dlen; o += 4)
        if (!memcmp(data + o, "pose\0\0\0\0", 8)) {
            uint32_t cnt = ub(data, o + 0x18), ent = ub(data, o + 0x34), b;
            if (cnt > 32)
                cnt = 32;
            for (b = 0; b < cnt && (uint64_t)ent + 52ull * b + 52 <= dlen; b++) {
                int a2;
                for (a2 = 0; a2 < 3; a2++) {
                    const uint32_t bits = ub(data, ent + 52 * b + 12 + 4 * a2);
                    memcpy(&m->bind[b][a2], &bits, 4);
                }
                m->nbones = (int)b + 1;
            }
            break;
        }
    ok = 1;
out:
    free(insts);
    free(tab);
    free(ti.area);
    free(ti.name);
    if (!ok)
        xbmeshFree(m);
    return ok;
}

/* Dab gebean.c beanShaderUv20() (:3052): whether the file's stride 20 vertices
 * carry a UV where they usually carry a colour, as its own vertex shaders
 * fetch them (the saloon car, Escort, ZIL and landmine). Each vertex fetch is
 * 12 bytes, opcode 0 with bit 19 set; word 1 bits 16-21 name the format (6 =
 * 8:8:8:8 colour, 25 = 16:16 UV), word 2 the stride and offset in dwords.
 * A UV fetched at dword 4 of 5 and no colour there. */
int xbmeshShaderUv20(const struct XbCaff *c, uint32_t end)
{
    size_t len = 0, at;
    const uint8_t *g = xbcaffPool(c, ".gpu", &len);
    int uv = 0;

    if (!g || end == 0)
        return 0;
    for (at = (end + 3) & ~3u; at + 12 <= len; at += 4) {
        const uint32_t w0 = ((uint32_t)g[at] << 24) | ((uint32_t)g[at + 1] << 16) | ((uint32_t)g[at + 2] << 8) | g[at + 3];
        const uint32_t w1 = ((uint32_t)g[at + 4] << 24) | ((uint32_t)g[at + 5] << 16) | ((uint32_t)g[at + 6] << 8) | g[at + 7];
        const uint32_t w2 = ((uint32_t)g[at + 8] << 24) | ((uint32_t)g[at + 9] << 16) | ((uint32_t)g[at + 10] << 8) | g[at + 11];
        const uint32_t fmt = (w1 >> 16) & 63;
        if ((w0 & 31) != 0 || !((w0 >> 19) & 1) || (w2 & 0x7fffffffu) != (4u << 8 | 5u))
            continue;
        if (fmt == 6)
            return 0;
        uv |= fmt == 25;
    }
    return uv;
}
