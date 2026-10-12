#ifndef XBLATEXFIX_H
#define XBLATEXFIX_H
#include <stdint.h>

/* Texture-side fixes from Dab's gebean.c, shared by every XBLA picture path
 * (props today, runtime rooms later). Both take RGBA8, rows top first.
 * Offline twin + oracle: tools_pc/xbla/xbla_rooms/texfix.py, xbtexfixcheck.py. */

/* beanBleedCutout (gebean.c:4068, run on every decoded picture :4299): an
 * all-or-nothing alpha picture's clear texels take the colour of the nearest
 * solid one, so filtering across a cut-out edge does not darken it. */
void xbtfBleedCutout(uint8_t *rgba, uint32_t w, uint32_t h);

/* beanKeyStencil (gebean.c:4553): lettering or a sign painted on black in a
 * picture with no alpha of its own -- the black made clear, ramped by
 * brightness. Dab applies it (:4754) only to a picture every draw of which is
 * in the blended pass (beanTexBlendedOnly :4510). Returns 1 if it keyed. */
int xbtfKeyStencil(uint8_t *rgba, int32_t w, int32_t h);

#endif
