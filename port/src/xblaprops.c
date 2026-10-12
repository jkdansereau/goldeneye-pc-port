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

/* Dab gebean.c beanShaderUvScale(): every vertex shader scales the fetched
 * s16 UV by a literal 1/2^k; one value in the file, or 0 (none / two). Dab
 * scans past the vertex + index buffers; over the whole pool gives the same
 * single value on Dam's props (tools_pc/xbla/xbpropcheck.py prints it). */
static double shaderUvScale(const struct XbCaff *c)
{
    size_t len = 0, at;
    const uint8_t *g = xbcaffPool(c, ".gpu", &len);
    double found = 0.0;

    if (!g)
        return 0.0;
    for (at = 0; at + 4 <= len; at += 4) {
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
    out->uvscale = shaderUvScale(&c);
    if (out->uvscale <= 0.0)
        out->uvscale = 1024.0;   /* TODO: Dab's beanMeasureUvScale fallback */
    memset(&m, 0, sizeof(m));
    if (!xbmeshBuild(&m, &c, out->uvscale, XBMESH_MODEL)) {
        xbcaffFree(&c);
        return -1;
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
