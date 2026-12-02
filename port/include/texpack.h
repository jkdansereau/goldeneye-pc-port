#ifndef PORT_TEXPACK_H
#define PORT_TEXPACK_H

/* D615: HD texture packs (ROADMAP #100, first stage).
 *
 * A texture pack is a directory of PNG files named <texture-number>.png
 * (e.g. 0234.png), selected by the Video.TexturePack ini option, which is a
 * mod name: mods/<name>/textures/ (legacy: data/texpacks/<name>/). When a pack is selected, the
 * renderer substitutes the pack's image for the ROM's decompressed texture
 * wherever that texture number is imported (port/fast3d/gfx_pc.cpp
 * import_texture). The game code stays at 1:1 fidelity: the only game-side
 * touch is a one-line #ifdef PORT registration call in src/game/image.c
 * (texLoad), so the port can map an imported tile back to its texture
 * number -- which the N64 pipeline never makes visible to the RSP.
 *
 * The replacement keeps the N64 import pipeline intact (game decompresses
 * into the texture pool as usual; the RDP "load" that would DMA those
 * texels is what gets substituted), which is the same model the 1964 GEPD
 * Edition bundle and the PD port's texpack use, and leaves fast3d's tile
 * coordinate handling untouched. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Select the pack ("" = packs disabled; "name" = mods/<name>/textures/,
 * or legacy data/texpacks/<name>/). Safe to call once after configLoad (port/src/main.c). Logs the
 * result. */
void texpackInit(const char *packName);

/* Register a texture-pool allocation so the renderer can map an imported
 * tile back to its texture number. Called from src/game/image.c texLoad
 * (#ifdef PORT, D615) with (tex->data, tex->texturenum). Inert unless a
 * pack is selected. */
void texpackRegister(const void *data, int texnum);

/* The texture number registered for a DRAM address (K0/V1 normalised), or
 * -1 if the address holds no registered texture. Render-thread safe. */
int texpackTexNumFor(const void *addr);

/* D630: does the pack serve this texture number right now (current level's
 * override or the flat file, not marked vanilla)? No decode -- the renderer
 * keys its texture cache with this and only asks texpackReplacement for the
 * pixels on a cache miss. *outSrcTag as for texpackReplacement. Render
 * thread only. */
int texpackLookup(int texnum, uint32_t *outSrcTag);

/* The decoded pack image for a texture number: host-order RGBA32, top row
 * first, *outWidth x *outHeight pixels. NULL when packs are off, the pack
 * has no file for the number, or the file failed to decode. The pointer is
 * owned by the decode cache and valid until the next texpack* call. */
const uint8_t *texpackReplacement(int texnum, int *outWidth, int *outHeight,
                                  int *outOpaque, uint32_t *outSrcTag);

/* Fix 1 (D615 addendum): *outOpaque = 1 when every pixel of the image has
 * alpha 255 (computed once at decode). *outSrcTag = 0 for the flat
 * <texnum>.png, stage+1 for a per-level override <SS>/<texnum>.png (Fix 2;
 * the level key is lvlGetCurrentStageToLoad()); the renderer folds it into
 * its texture-cache key so a level change never reuses another level's
 * override. */

/* Fix 1: the original texture has real transparency that an opaque
 * replacement would destroy -- use the vanilla texture for this texnum
 * (until the next level change). Render thread only. */
void texpackMarkVanilla(int texnum);

/* Host images (XBLA HD mesh layer): serve caller-owned RGBA32 (top row
 * first) under a synthetic texnum >= TEXPACK_HOST_BASE; register a stand-in
 * tile's address to it with texpackRegister(). Set native_uv for images
 * sampled using authored XBLA UVs instead of N64 texel coordinates.
 * Works with packs off.
 * Returns -1 when full. texpackHostReset forgets them all (level change). */
#define TEXPACK_HOST_BASE 0x10000
int texpackHostAdd(const uint8_t *rgba, int w, int h, int native_uv);
int texpackHostUsesNativeUv(int texnum);
void texpackHostReset(void);

/* A5 (D625): frame-boundary hook for first-use stall metering -- called
 * once per rendered frame from gfx_start_frame (gfx_pc.cpp). Inert unless
 * a pack is selected. */
void texpackFrameStart(void);

/* D637: fingerprint keying for textures without a texture number (the
 * menu/HUD font). A pack may carry files named the emulator way,
 * GOLDENEYE#<crc>#<fmt>#<siz>[#<pal>]_<sfx>.png, anywhere under <pack>/fp/.
 * texpackRiceCrc computes the key over the loaded texels (N64 byte order,
 * bpl bytes per row, rowstride between rows); texpackFpReplacement returns
 * the decoded image for (crc, G_IM_FMT, G_IM_SIZ) or NULL. Render thread. */
uint32_t texpackRiceCrc(const uint8_t *src, uint32_t bpl, uint32_t height, uint32_t rowstride);
uint32_t texpackRiceCrcGlide(const uint8_t *src, uint32_t bpl, uint32_t height, uint32_t rowstride);   /* D1203 */
const uint8_t *texpackFpReplacementPal(uint32_t crc, int fmt, int siz, uint32_t pal,
                                       int *outWidth, int *outHeight, int *outOpaque);   /* D1203: CI */
int texpackFpCount(void);
const uint8_t *texpackFpReplacement(uint32_t crc, int fmt, int siz,
                                    int *outWidth, int *outHeight, int *outOpaque);
/* Turn replacement off (0) or back on (1, only if a pack was loaded) without
 * freeing anything, so a render-thread import in flight stays valid. Used by
 * the Original N64 preset (video.c). */
void texpackSetActive(int on);

/* "1" while a pack is selected, "0" otherwise (log/diagnostic helper). */
int texpackEnabled(void);

/* Import context for the GE_TEXDUMP PPM naming (gfx_opengl.cpp): called by
 * import_texture with the address it is about to import, read back at the
 * GL upload to name the dump <texnum>.ppm. Same render thread, synchronous.
 * GE_TEXNUMDUMP=1 additionally appends every registered (address, texnum)
 * pair to texdump/texnumd.log -- the pack-authoring dumper half of
 * ROADMAP #100 (map a GE_TEXDUMP run back to texture numbers offline). */
void texpackBeginImport(const void *addr);
int  texpackCurrentTexNum(void);

#ifdef __cplusplus
}
#endif

#endif /* PORT_TEXPACK_H */
