/*
 * XBLA HD props, mesh half (see port/include/xblaprops.h). Host-testable:
 * no game structs here. Oracle: tools_pc/xbla/xbpropcheck.py.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "xblacaff.h"
#include "xblamesh.h"
#include "xblaprops.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);
extern int snprintf(char *str, size_t size, const char *format, ...);
extern double log2(double);
extern double floor(double);
extern float fabsf(float);

struct XbPropRow {
    const char *file, *source;
    int perm[3], sign[3];
    float scale, beanc[3], n64c[3];
};

#define XBPROPROW(f, s, p0, p1, p2, s0, s1, s2, sc, b0, b1, b2, n0, n1, n2) \
    { f, s, { p0, p1, p2 }, { s0, s1, s2 }, sc, { b0, b1, b2 }, { n0, n1, n2 } }

static const struct XbPropRow s_rows[] = {
#include "xblaproptable.h"
};

#define NROWS ((int)(sizeof(s_rows) / sizeof(s_rows[0])))

int xblapropsRow(const char *filename)
{
    int i;
    if (!filename)
        return -1;
    for (i = 0; i < NROWS; i++)
        if (!strcmp(s_rows[i].file, filename))
            return i;
    return -1;
}

/* Dab gebean.c beanShaderUvScale() (:3001): every vertex shader scales the
 * fetched s16 UV by a literal 1/2^k; one value in the file, or 0 (none / two).
 * Only the .gpu past the vertex + index buffers (end = XbMesh.bufend, Dab's
 * beanBuffersEnd) is the shaders'; a file whose .gpu ends with its buffers
 * has none (end 0 -> 0, the measure stands). */
static double shaderUvScale(const struct XbCaff *c, uint32_t end)
{
    size_t len = 0, at;
    const uint8_t *g = xbcaffPool(c, ".gpu", &len);
    double found = 0.0;

    if (!g || end == 0)
        return 0.0;
    for (at = (end + 3) & ~3u; at + 4 <= len; at += 4) {
        const uint32_t w = ((uint32_t)g[at] << 24) | ((uint32_t)g[at + 1] << 16) | ((uint32_t)g[at + 2] << 8) | g[at + 3];
        float f;
        double r, p;
        memcpy(&f, &w, sizeof(f));
        if (!(f > 1.0f / 1048576.0f && f < 1.0f / 32.0f))
            continue;
        r = 1.0 / f;
        p = (double)(1u << (int)floor(log2(r) + 0.5));
        if (r / p - 1.0 > 0.001 || r / p - 1.0 < -0.001)
            continue;
        if (found > 0.0 && p != found)
            return 0.0;
        found = p;
    }
    return found;
}

/* Dab gebean.c beanShaderUv20() (:3052): whether the file's stride 20 vertices
 * carry a UV where they usually carry a colour, as its own vertex shaders
 * fetch them (the saloon car, Escort, ZIL and landmine). Each vertex fetch is
 * 12 bytes, opcode 0 with bit 19 set; word 1 bits 16-21 name the format (6 =
 * 8:8:8:8 colour, 25 = 16:16 UV), word 2 the stride and offset in dwords.
 * A UV fetched at dword 4 of 5 and no colour there. */
static int shaderUv20(const struct XbCaff *c, uint32_t end)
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

/* Dab gebean.c beanMeasureUvScale() (:2856): over the pictures drawn, each
 * one's largest |UV| in raw s16 units (a picture of 4 texels or fewer is an
 * untextured span's and is skipped); the answer is the smallest power of two
 * from 1024 to 32768 within a quarter of the median of those. m is raw
 * (built with uvscale 1). */
static double measureUvScale(const struct XbMesh *m, const struct XbCaff *c)
{
    enum { MAXT = 256 };
    float biggest[MAXT];
    uint8_t drawn[MAXT], tiny[MAXT];
    float sorted[MAXT];
    struct XbTex t;
    uint32_t cursor = 0, i;
    int n = 0, ord = 0, a, b;
    unsigned scale;

    memset(biggest, 0, sizeof(biggest));
    memset(drawn, 0, sizeof(drawn));
    memset(tiny, 0, sizeof(tiny));
    while (ord < MAXT && xbtexNext(c, &cursor, &t))
        tiny[ord++] = (uint32_t)t.w * t.h <= 4;
    for (i = 0; i < m->n; i++) {
        const int32_t tx = m->tex[i];
        int v, k;
        if (tx < 0 || tx >= MAXT || tiny[tx])
            continue;
        drawn[tx] = 1;
        for (v = 0; v < 3; v++)
            for (k = 0; k < 2; k++) {
                const float u = fabsf(m->uv[i][v][k]);
                if (u > biggest[tx])
                    biggest[tx] = u;
            }
    }
    for (a = 0; a < MAXT; a++) {
        if (!drawn[a])
            continue;
        for (b = n++; b > 0 && sorted[b - 1] > biggest[a]; b--)
            sorted[b] = sorted[b - 1];
        sorted[b] = biggest[a];
    }
    if (n == 0)
        return 32768.0;
    for (scale = 1024; scale < 32768 && scale * 1.25f < sorted[(n - 1) / 2]; scale *= 2)
        ;
    return (double)scale;
}

const char *xblapropsSource(int row)
{
    return row >= 0 && row < NROWS ? s_rows[row].source : NULL;
}

int xblapropsBuildMesh(const char *files, int row, struct XbPropMesh *out)
{
    const struct XbPropRow *r;
    struct XbCaff c;
    struct XbMesh m;
    char path[800];
    uint32_t i;
    int q, k;

    memset(out, 0, sizeof(*out));
    if (!files || row < 0 || row >= NROWS)
        return -1;
    r = &s_rows[row];
    snprintf(path, sizeof(path), "%s/new/%s/default.bin", files, r->source);
    memset(&c, 0, sizeof(c));
    if (!xbcaffOpen(&c, path))
        return -1;
    /* Dab gebean.c:4018-4025: the measure, then the shaders' literal when
     * they carry one. The mesh is walked once in raw s16 units and divided
     * after. Gas plant swing door: a whole-pool scan read 16384 and 32768
     * (no single value) and the old 1/1024 fallback tiled it 16x. */
    memset(&m, 0, sizeof(m));
    if (!xbmeshBuild(&m, &c, 1.0, XBMESH_MODEL)) {
        xbcaffFree(&c);
        return -1;
    }
    /* stride 20 UVs (Dab's uv20 is read before the vertices; ours needs the
     * walk's buffer end first, so the four files that have it walk twice) */
    if (shaderUv20(&c, m.bufend)) {
        xbmeshFree(&m);
        if (!xbmeshBuild(&m, &c, 1.0, XBMESH_MODEL | XBMESH_UV20)) {
            xbcaffFree(&c);
            return -1;
        }
        out->uv20 = 1;
    }
    {
        const double shader = shaderUvScale(&c, m.bufend);
        out->uvscale = shader > 0.0 ? shader : measureUvScale(&m, &c);
        for (i = 0; i < m.n; i++)
            for (q = 0; q < 3; q++)
                for (k = 0; k < 2; k++)
                    m.uv[i][q][k] = (float)(m.uv[i][q][k] / out->uvscale);
    }
    xbcaffFree(&c);

    out->pos = malloc(sizeof(*out->pos) * (m.n ? m.n : 1));
    out->uv = malloc(sizeof(*out->uv) * (m.n ? m.n : 1));
    out->col = malloc(sizeof(*out->col) * (m.n ? m.n : 1));
    out->tex = malloc(sizeof(*out->tex) * (m.n ? m.n : 1));
    out->blend = malloc(m.n ? m.n : 1);
    if (!out->pos || !out->uv || !out->col || !out->tex || !out->blend) {
        xbmeshFree(&m);
        xblapropsFreeMesh(out);
        return -1;
    }
    for (i = 0; i < m.n; i++) {
        for (q = 0; q < 3; q++) {
            for (k = 0; k < 3; k++)
                out->pos[i][q][k] = ((float)r->sign[k] * m.pos[i][q][r->perm[k]] - r->beanc[k]) * r->scale + r->n64c[k];
            out->uv[i][q][0] = m.uv[i][q][0];
            out->uv[i][q][1] = m.uv[i][q][1];
            memcpy(out->col[i][q], m.col[i][q], 4);
            /* Dab ("Opaque black vertex colour is no colour"): the release
             * leaves props' colour stream opaque black; it means white */
            if (!out->col[i][q][0] && !out->col[i][q][1] && !out->col[i][q][2] && out->col[i][q][3] == 255)
                out->col[i][q][0] = out->col[i][q][1] = out->col[i][q][2] = 255;
        }
        out->tex[i] = m.tex[i];
        out->blend[i] = m.blend[i];
    }
    out->n = m.n;
    xbmeshFree(&m);
    return (int)out->n;
}

void xblapropsFreeMesh(struct XbPropMesh *m)
{
    free(m->pos);
    free(m->uv);
    free(m->col);
    free(m->tex);
    free(m->blend);
    memset(m, 0, sizeof(*m));
}
