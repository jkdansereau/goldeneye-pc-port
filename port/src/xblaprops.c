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
#include "system.h"

/* D1134: the N64 include/stdlib.h shadows the host one here (see pngread.c), so the allocator
 * is declared by hand -- with size_t, not the `unsigned long long` spelling that matched
 * Windows' size_t only (AppleClang errors on the mismatch; -fpermissive is GNU-only). snprintf
 * is left to <stdio.h> above: re-declaring it collides with macOS's fortify macro. */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);
extern double log2(double);
extern double floor(double);
extern float fabsf(float);
extern float floorf(float);

extern float sqrtf(float);   /* D1018: the N64 math.h shadows the host one here */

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

#define NPROPROWS ((int)(sizeof(s_rows) / sizeof(s_rows[0])))

/* D1002: GoldenEye's first-person models (gitem_structs' G<name>Z files) and
 * Bean's copies of them, files/new/gun/<name>: GoldenEye's own models at
 * Bean's scale (4.7) in the same frame and about the same origin, with the
 * same joints (Dab ge-bean.md "GoldenEye's guns in first person"; his
 * fpGrip FP_OWNPLACE rows draw them at 1/4.7 in GoldenEye's frame). So the
 * fit is 1/4.7 and nothing else; the parts are laid on the model's own
 * groups by bone (xblapropsdraw.c xbpFindGunParts). */
#define XBGUN_SCALE (1.0f / 4.7f)
#define XBGUNROW(f, s) XBPROPROW(f, "gun/" s, 0, 1, 2, 1, 1, 1, XBGUN_SCALE, 0, 0, 0, 0, 0, 0)

static const struct XbPropRow s_gunrows[] = {
    /* D1006 A2: the watch arm, drawn through the gun path (ITEM_SUIT_LF_HAND); Bean's copy is a character file, char/suitlfhand, in its own frame (probe row) */
    XBPROPROW("Csuit_lf_handZ", "char/suitlfhand", 0, 1, 2, 1, 1, 1, 1.0f, 0, 0, 0, 0, 0, 0),
    XBGUNROW("GfistZ", "fist"),
    XBGUNROW("GknifeZ", "knife"),
    XBGUNROW("GthrowknifeZ", "throwingknife"),
    XBGUNROW("GwppkZ", "ppk"),
    XBGUNROW("GwppksilZ", "ppksilenced"),
    XBGUNROW("Gtt33Z", "tt33"),
    XBGUNROW("GskorpionZ", "skorpion"),
    XBGUNROW("Gak47Z", "ak47"),
    XBGUNROW("GuziZ", "uzi"),
    XBGUNROW("Gmp5kZ", "mp5k"),
    XBGUNROW("Gmp5ksilZ", "mp5ksilenced"),
    XBGUNROW("GspectreZ", "spectre"),
    XBGUNROW("Gm16Z", "m16"),
    XBGUNROW("Gfnp90Z", "fnp90"),
    XBGUNROW("GshotgunZ", "shotgun"),
    XBGUNROW("GautoshotZ", "automaticshotgun"),
    XBGUNROW("GsniperrifleZ", "sniperrifle"),
    XBGUNROW("GrugerZ", "ruger"),
    XBGUNROW("GgoldengunZ", "goldengun"),
    XBGUNROW("GsilverwppkZ", "silverPPK"),
    XBGUNROW("GgoldwppkZ", "goldppk"),
    XBGUNROW("GlaserZ", "laser"),
    XBGUNROW("GwatchlaserZ", "watchlaser"),
    XBGUNROW("GgrenadelaunchZ", "grenadelauncher"),
    XBGUNROW("GrocketlaunchZ", "rocketlauncher"),
    XBGUNROW("GgrenadeZ", "grenade"),
    XBGUNROW("GtimedmineZ", "timedmine"),
    XBGUNROW("GproximitymineZ", "proximitymine"),
    XBGUNROW("GremotemineZ", "remotemine"),
};

#define NGUNROWS ((int)(sizeof(s_gunrows) / sizeof(s_gunrows[0])))
#define NROWS (NPROPROWS + NGUNROWS)
#define ROW(i) ((i) < NPROPROWS ? &s_rows[i] : &s_gunrows[(i) - NPROPROWS])

int xblapropsRow(const char *filename)
{
    int i;
    if (!filename)
        return -1;
    for (i = 0; i < NROWS; i++)
        if (!strcmp(ROW(i)->file, filename))
            return i;
    return -1;
}

int xblapropsRowIsGun(int row)
{
    return row >= NPROPROWS && row < NROWS;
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
                const float u = m->sphere[i] ? 0.0f : fabsf(m->uv[i][v][k]);   /* D936: a sphere draw has no UV of its own */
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
    return row >= 0 && row < NROWS ? ROW(row)->source : NULL;
}

/* D935, Dab gebean.c:6255-6380: what the release's HD props got wrong, mended
 * where the release's own data is still there (the Community Edition's copy
 * carries the mended one). By file, vertex buffer (.gpu offset) and vertex.
 * Colours: Bunker 2's cell door white where GoldenEye's is dark grey; the
 * wooden table's legs opaque black, meant black, which the "opaque black is
 * no colour" rule below turned white. UVs (raw s16): the stool's seat rim
 * quad 3% short at one end and a 32nd over at the other. Drops (a triangle
 * touching the range is not drawn): Silo's four-screen consoles' spiral quads
 * over GoldenEye's monitor screens; Dam's modem box screen and the gate
 * switch's two lamps, grey cards in front of GoldenEye's monitor programme
 * (the modem's green text, the lamp the gate's AI turns red and green). */
static const struct { const char *source; uint32_t vboff; uint16_t first, last; uint32_t old, fix; } kColourFixes[] = {
    { "prop/doorprison1", 0, 0, 5, 0xffffffffu, 0xff4a4a4au },
    { "prop/doorprison1", 0, 6, 7, 0xffffffffu, 0xff666666u },
    { "prop/doorprison1", 0, 8, 9, 0xffffffffu, 0xff4a4a4au },
    { "prop/doorprison1", 0, 10, 11, 0xffffffffu, 0xff666666u },
    { "prop/woodentable1", 0, 0, 67, 0xff000000u, 0xff292929u },
};
static const struct { const char *source; uint32_t vboff; uint16_t vi; int16_t old[2], fix[2]; } kUvFixes[] = {
    { "prop/stool1", 0, 40, { -8191, 15455 }, { -7936, 16384 } },
    { "prop/stool1", 0, 41, { 0, 15455 }, { 0, 16384 } },
    { "prop/stool1", 0, 42, { 0, 8191 }, { 0, 8192 } },
    { "prop/stool1", 0, 43, { -8192, 8192 }, { -7936, 8192 } },
};
static const struct { const char *source; uint32_t vboff; uint16_t first, last; } kDrops[] = {
    { "prop/console2", 0, 118, 133 },
    { "prop/console3", 0, 118, 133 },
    { "prop/modembox", 1264, 0, 3 },
    { "prop/doorpanel", 1160, 0, 7 },
};
#define XBP_NFIX(a) (int)(sizeof(a) / sizeof((a)[0]))

static int xbpDropped(const char *src, uint32_t vbo, const uint32_t vi[3])
{
    int f, v;
    for (f = 0; f < XBP_NFIX(kDrops); f++)
        if (kDrops[f].vboff == vbo && !strcmp(src, kDrops[f].source))
            for (v = 0; v < 3; v++)
                if (vi[v] >= kDrops[f].first && vi[v] <= kDrops[f].last)
                    return 1;
    return 0;
}

int xblapropsBuildMesh(const char *files, int row, struct XbPropMesh *out)
{
    const struct XbPropRow *r;
    struct XbCaff c;
    struct XbMesh m;
    char path[800];
    uint32_t i, j, ndrop = 0, nfix = 0;
    int q, k;

    memset(out, 0, sizeof(*out));
    if (!files || row < 0 || row >= NROWS)
        return -1;
    r = ROW(row);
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
    if (xbmeshShaderUv20(&c, m.bufend)) {
        xbmeshFree(&m);
        if (!xbmeshBuild(&m, &c, 1.0, XBMESH_MODEL | XBMESH_UV20)) {
            xbcaffFree(&c);
            return -1;
        }
        out->uv20 = 1;
    }
    /* D935: the UV fixes, on the raw s16 UVs (Dab beanFixVertexUv compares
     * uv * uvscale rounded) - before the measure, as his are read with the
     * vertices */
    for (i = 0; i < m.n; i++)
        for (q = 0; q < 3; q++)
            for (k = 0; k < XBP_NFIX(kUvFixes); k++)
                if (kUvFixes[k].vboff == m.vbo[i] && kUvFixes[k].vi == m.vi[i][q]
                    && (int32_t)floorf(m.uv[i][q][0] + 0.5f) == kUvFixes[k].old[0]
                    && (int32_t)floorf(m.uv[i][q][1] + 0.5f) == kUvFixes[k].old[1]
                    && !strcmp(r->source, kUvFixes[k].source)) {
                    m.uv[i][q][0] = kUvFixes[k].fix[0];
                    m.uv[i][q][1] = kUvFixes[k].fix[1];
                    break;
                }
    {
        const double shader = shaderUvScale(&c, m.bufend);
        out->uvscale = shader > 0.0 ? shader : measureUvScale(&m, &c);
        for (i = 0; i < m.n; i++)
            for (q = 0; q < 3; q++)
                for (k = 0; k < 2; k++)
                    if (!m.sphere[i])   /* D936: sphere UVs are in picture units already */
                        m.uv[i][q][k] = (float)(m.uv[i][q][k] / out->uvscale);
    }
    xbcaffFree(&c);

    out->pos = malloc(sizeof(*out->pos) * (m.n ? m.n : 1));
    out->uv = malloc(sizeof(*out->uv) * (m.n ? m.n : 1));
    out->col = malloc(sizeof(*out->col) * (m.n ? m.n : 1));
    out->tex = malloc(sizeof(*out->tex) * (m.n ? m.n : 1));
    out->refl = calloc(m.n ? m.n : 1, 1);   /* D1018 */
    out->nrm = calloc(m.n ? m.n : 1, sizeof(*out->nrm));
    out->blend = malloc(m.n ? m.n : 1);
    out->bone = malloc(sizeof(*out->bone) * (m.n ? m.n : 1));
    out->draw = malloc(sizeof(*out->draw) * (m.n ? m.n : 1));
    out->vbo = malloc(sizeof(*out->vbo) * (m.n ? m.n : 1));
    out->vi = malloc(sizeof(*out->vi) * (m.n ? m.n : 1));
    if (!out->pos || !out->uv || !out->col || !out->tex || !out->refl || !out->nrm || !out->blend || !out->bone
        || !out->draw || !out->vbo || !out->vi) {
        xbmeshFree(&m);
        xblapropsFreeMesh(out);
        return -1;
    }
    for (i = 0, j = 0; i < m.n; i++) {
        if (xbpDropped(r->source, m.vbo[i], m.vi[i])) {   /* D935 */
            ndrop++;
            continue;
        }
        for (q = 0; q < 3; q++) {
            for (k = 0; k < 3; k++)
                out->pos[j][q][k] = ((float)r->sign[k] * m.pos[i][q][r->perm[k]] - r->beanc[k]) * r->scale + r->n64c[k];
            out->uv[j][q][0] = m.uv[i][q][0];
            out->uv[j][q][1] = m.uv[i][q][1];
            memcpy(out->col[j][q], m.col[i][q], 4);
            /* D935: the colour fixes first (Dab beanFixVertexColour), on
             * 0xAARRGGBB */
            {
                const uint8_t *cc = out->col[j][q];
                const uint32_t argb = (uint32_t)cc[3] << 24 | (uint32_t)cc[0] << 16 | (uint32_t)cc[1] << 8 | cc[2];
                for (k = 0; k < XBP_NFIX(kColourFixes); k++)
                    if (kColourFixes[k].vboff == m.vbo[i] && m.vi[i][q] >= kColourFixes[k].first
                        && m.vi[i][q] <= kColourFixes[k].last && argb == kColourFixes[k].old
                        && !strcmp(r->source, kColourFixes[k].source)) {
                        const uint32_t f = kColourFixes[k].fix;
                        out->col[j][q][0] = (uint8_t)(f >> 16);
                        out->col[j][q][1] = (uint8_t)(f >> 8);
                        out->col[j][q][2] = (uint8_t)f;
                        out->col[j][q][3] = (uint8_t)(f >> 24);
                        nfix++;
                        break;
                    }
            }
            /* Dab ("Opaque black vertex colour is no colour"): the release
             * leaves props' colour stream opaque black; it means white */
            if (!out->col[j][q][0] && !out->col[j][q][1] && !out->col[j][q][2] && out->col[j][q][3] == 255)
                out->col[j][q][0] = out->col[j][q][1] = out->col[j][q][2] = 255;
        }
        out->tex[j] = m.tex[i];
        out->refl[j] = m.refl ? m.refl[i] : 0;   /* D1018: the normals through the fit's axes (a rotation: no centre, no scale) */
        if (out->refl[j])
            for (q = 0; q < 3; q++) {
                float len = 0.0f;
                for (k = 0; k < 3; k++) {
                    out->nrm[j][q][k] = (float)r->sign[k] * m.nrm[i][q][r->perm[k]];
                    len += out->nrm[j][q][k] * out->nrm[j][q][k];
                }
                len = sqrtf(len);
                for (k = 0; len > 1e-6f && k < 3; k++)
                    out->nrm[j][q][k] /= len;
            }
        out->blend[j] = m.blend[i];
        memcpy(out->bone[j], m.bone[i], sizeof(out->bone[j]));
        out->draw[j] = m.draw[i];
        out->vbo[j] = m.vbo[i];
        memcpy(out->vi[j], m.vi[i], sizeof(out->vi[j]));
        j++;
    }
    out->n = j;
    /* D937: the bones' bind positions through the row's fit, as the vertices */
    out->nbones = m.nbones;
    out->nbonenames = m.nbonenames < 32 ? m.nbonenames : 32;
    memcpy(out->bonename, m.bonename, sizeof(out->bonename));
    for (q = 0; q < m.nbones && q < 32; q++)
        for (k = 0; k < 3; k++)
            out->bind[q][k] = ((float)r->sign[k] * m.bind[q][r->perm[k]] - r->beanc[k]) * r->scale + r->n64c[k];
    if (ndrop || nfix)
        sysLogPrintf(LOG_NOTE, "xblaprops: %s: %u triangles left out, %u vertex colours mended (D935, Dab's fixes)",
                     r->source, (unsigned)ndrop, (unsigned)nfix);
    out->draws = m.draws;   /* D933: kept for the placeholders */
    out->ndraws = m.ndraws;
    m.draws = NULL;
    out->glass = m.glass;   /* D934 */
    out->nglass = m.nglass;
    m.glass = NULL;
    xbmeshFree(&m);
    return (int)out->n;
}

void xblapropsFreeMesh(struct XbPropMesh *m)
{
    free(m->pos);
    free(m->refl);
    free(m->nrm);
    free(m->uv);
    free(m->col);
    free(m->tex);
    free(m->blend);
    free(m->draws);
    free(m->glass);
    free(m->bone);
    free(m->draw); free(m->vbo); free(m->vi);
    memset(m, 0, sizeof(*m));
}
