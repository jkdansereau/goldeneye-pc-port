#ifndef PORT_PNGREAD_H
#define PORT_PNGREAD_H

/* D615 (texture packs): self-contained PNG -> RGBA32 host-pixel decoder,
 * adapted from the Perfect Dark PC port's pngread.c (MIT; see NOTICE).
 * Only the subset the texture-pack loader needs (8/16-bit RGB(A),
 * palette, grayscale + interlaced) — no animation, no text chunks. */

#include <PR/ultratypes.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decode the PNG file at `path`. Returns a malloc'd buffer of RGBA32
 * (R,G,B,A bytes, top row first, no padding) of size (*outW)*(*outH)*4,
 * or NULL (sets *outW = *outH = 0; a short read or corrupt stream is
 * logged, not fatal). The caller must free() the result. */
u8* pngRead(const char* path, s32* outW, s32* outH);

#ifdef __cplusplus
}
#endif

#endif /* PORT_PNGREAD_H */
