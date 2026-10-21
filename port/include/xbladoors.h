/*
 * XBLA door gaps (D923): Dab's closeDoorGaps (gebeanstage.c:2333-2990) over
 * the runtime route's triangles. Host-testable: no game structs here; the
 * caller (xblalevelgame.c) reads GoldenEye's doors and pads.
 */
#ifndef XBLADOORS_H
#define XBLADOORS_H

#include <stdint.h>
#include "xblamat.h"

/* One door, in the triangles' units: its pad (position, up, look; the normal
 * is up x look, GoldenEye's padGetCentre) and the pad's box along normal, up
 * and look (bbox x, y, z), and the way a sliding door moves (zero for one
 * that does not slide). */
struct XbdDoorIn {
    float pos[3], up[3], look[3];
    float lo[3], hi[3];
    float slide[3];
};

/* Pulls vertices onto the doors' edges and adds the reveal strips (which can
 * grow the array: *tris is realloc'd, *cap is its capacity). Returns the
 * vertices moved; *fillers gets the strips added (two triangles each). */
int32_t xbdCloseDoorGaps(struct XbmTri **tris, int32_t *num, int32_t *cap,
                         const struct XbdDoorIn *doors, int32_t ndoors, int32_t *fillers);

#endif
