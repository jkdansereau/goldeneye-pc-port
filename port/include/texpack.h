#ifndef PORT_TEXPACK_H
#define PORT_TEXPACK_H

/* D535: HD texture packs (ROADMAP #100, first stage).
 *
 * A texture pack is a directory of PNG files named <texture-number>.png
 * (e.g. 0234.png), selected by the Video.TexturePack ini option, which is a
 * sub-directory name under data/texpacks/. When a pack is selected, the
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

/* Select the pack directory ("" = packs disabled; "name" = data/texpacks/
 * name/). Safe to call once after configLoad (port/src/main.c). Logs the
 * result. */
void texpackInit(const char *packName);

/* Register a texture-pool allocation so the renderer can map an imported
 * tile back to its texture number. Called from src/game/image.c texLoad
 * (#ifdef PORT, D535) with (tex->data, tex->texturenum). Inert unless a
 * pack is selected. */
void texpackRegister(const void *data, int texnum);

/* The texture number registered for a DRAM address (K0/V1 normalised), or
 * -1 if the address holds no registered texture. Render-thread safe. */
int texpackTexNumFor(const void *addr);

/* The decoded pack image for a texture number: host-order RGBA32, top row
 * first, *outWidth x *outHeight pixels. NULL when packs are off, the pack
 * has no file for the number, or the file failed to decode. The pointer is
 * owned by the decode cache and valid until the next texpack* call. */
const uint8_t *texpackReplacement(int texnum, int *outWidth, int *outHeight);

/* A5 (D545): frame-boundary hook for first-use stall metering -- called
 * once per rendered frame from gfx_start_frame (gfx_pc.cpp). Inert unless
 * a pack is selected. */
void texpackFrameStart(void);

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
