/*
 * Shared XBLA CAFF container reader + Xenos (X360) texture decoder.
 * C port of tools_pc/xbla/caff.py + x360tex.py (+ xbla_spatial._pool); the
 * Python files are the oracle (tools_pc/xbla/xbcaffcheck.py compares them).
 */
#ifndef XBLACAFF_H
#define XBLACAFF_H

#include <stddef.h>
#include <stdint.h>

#define XB_FMT_8888 6
#define XB_FMT_DXT1 0x12
#define XB_FMT_DXT3 0x13
#define XB_FMT_DXT5 0x14

struct XbSect { char name[32]; size_t off, size; };
struct XbFile { uint32_t name, start, size; uint8_t sect; };
struct XbCaff {
    uint8_t *d;
    size_t len;
    uint32_t na, nf, nsect;
    uint32_t namesTab, labels, labelsLen;
    struct XbSect sects[64];
    struct XbFile *files;
};

/* Big-endian u32 at byte offset o; 0 if out of range. */
int xbcaffU32(const struct XbCaff *c, size_t o, uint32_t *out);
/* Open/parse a CAFF bundle (reads the whole file). 0 on failure. */
int xbcaffOpen(struct XbCaff *c, const char *path);
void xbcaffFree(struct XbCaff *c);
/* Section name of file fi (".data"/".gpu"/".stream"/...), "" if none. */
const char *xbcaffSectName(const struct XbCaff *c, uint32_t fi);
/* Bounds-checked blob of file fi (NULL if outside the CAFF). */
const uint8_t *xbcaffBlob(const struct XbCaff *c, uint32_t fi, size_t *len);
/* Asset name string for name index a, or NULL. */
const char *xbcaffName(const struct XbCaff *c, uint32_t a);
/* Pool blob of a section (== xbla_spatial._pool): the FIRST record whose
 * section is `sect`. Returns NULL (len 0) if none. */
const uint8_t *xbcaffPool(const struct XbCaff *c, const char *sect, size_t *len);

/* Texture header enumeration (== x360tex.read_textures). */
struct XbTex {
    uint32_t index;        /* file index of the 112-byte "texture" header */
    char name[128];        /* last path component, '\' -> '/'; "asset<N>" if nameless */
    /* D934: the picture's own asset name as Dab's caffAssetName reads it
     * (gebean.c:2492): asset ids are 1-based, the name is the table's entry
     * asset - 1. `name` above takes entry `asset` - the next asset's name -
     * and stays as it is for the XBLA texture-map guard (xbla.c, the map's
     * name column was written from it); the walker's name rules (glass
     * overlays, sphere maps) use this one. "" when there is none. */
    char aname[128];
    int fmt, swap, w, h, mips;
    const uint8_t *gpu;    /* texel bytes (points into the CAFF), NULL if none */
    size_t gpulen;
};
/* *cursor starts at 0. Returns 1 and fills *t for the next texture, 0 at end. */
int xbtexNext(const struct XbCaff *c, uint32_t *cursor, struct XbTex *t);
/* Decode to malloc'd RGBA8 (w*h*4, top row first as stored) or NULL. Caller free()s. */
uint8_t *xbtexDecode(const uint8_t *gpu, size_t glen, int fmt, int w, int h, int swap, int mips);

#endif
