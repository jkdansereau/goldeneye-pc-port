/*
 * GE adaptation header for fast3d (see docs/internals.md).
 *
 * fast3d was written against Perfect Dark's extended GBI set
 * (pd_port/src/include/gbiex.h + PD's include/PR/gbi.h). GoldenEye shares the
 * same Rare "Indy" engine family but its extension header is
 * include/gbi_extension.h, which defines G_TRI4 (0xb1) and GE's custom
 * combine/RM modes — but NOT the PD-specific opcodes below.
 *
 * GE never emits the PD-only opcodes (its RSP ucode is rsp/graphics/gmain.s,
 * which has no handling for them), so the corresponding dispatch cases in
 * gfx_pc.cpp are dead code for this port; they only need to COMPILE. The
 * values mirror PD's gbiex.h exactly so that if a ROM ever does emit one,
 * behaviour matches the sibling port rather than hitting the fatal "unknown
 * opcode" path.
 *
 * G_COL (7) is "new in PD": GE fills vertex colours directly in Vtx.cn[]
 * and its ucode has no colour-table DMA, so that case is dead here too.
 */
#ifndef FAST3D_GBIEX_H
#define FAST3D_GBIEX_H

#include <PR/gbi.h>
#include "include/gbi_extension.h" /* G_TRI4 (0xb1), GE's own extensions */

/* PD extension opcodes (pd_port/src/include/gbiex.h). */
#define G_COL                      7   /* vertex colour DMA — PD-only */
#define G_SETFB_EXT                0x21
#define G_SETTIMG_FB_EXT           0x23
#define G_INVALTEXCACHE_EXT        0x34
#define G_TEXRECT_WIDE_EXT         0x37
#define G_FILLRECT_WIDE_EXT        0x38
#define G_SETGRAYSCALE_EXT         0x39
#define G_EXTRAGEOMETRYMODE_EXT    0x3a
#define G_SETINTENSITY_EXT         0x40
#define G_COPYFB_EXT               0x41
#define G_IMAGERECT_EXT            0x42
#define G_RDPFLUSH_EXT             0x43
#define G_CLEAR_DEPTH_EXT          0x44
#define G_SETSUBPIXELOFFSET_EXT    0x45
/* Dab's G_SETDEPTHBIAS_EXT (perfect-dark-dabs-mod gfx_pc.cpp:4422): w1 = s16 push away
 * from the eye in depth-buffer steps; XBLA mesh leaves only. 0x48: free in GE's GBI. */
#define G_SETDEPTHBIAS_EXT         0x48
/* Dab's G_SETFOGLINE_EXT (gbiex.h:404, gfx_pc.cpp:4432): gSPFogFactor()'s line
 * (fog = z/w * mul + offset) as a float, one half per command: w0 bit 0 set =
 * the offset, clear = the multiplier; w1 = the f32. For the XBLA far raise
 * (D918), where the s16 pair cannot hold the corrected line. 0x4b: free in
 * GE's GBI. Dab's linear bit (fog at the eye depth) is not ported. */
#define G_SETFOGLINE_EXT           0x4b
#define G_FOGLINE_OFFSET_EXT       0x1
/* Dab's linear bit (gbiex.h:413), on both halves: the line is evaluated at the
 * eye depth (clip w) instead of z/w, i.e. fog linear in distance, as the XBLA
 * release fogs an HD level (D1006). Cleared by G_MW_FOG. */
#define G_FOGLINE_LINEAR_EXT       0x2

/* Extra geometry/aspect bits used by the PD ucode (dead for GE). */
#define G_ASPECT_LEFT_EXT          0x00000010
#define G_ASPECT_RIGHT_EXT         0x00000020
#define G_ASPECT_WIDE_EXT          0x00000040
#define G_ASPECT_CENTER_EXT        (G_ASPECT_LEFT_EXT | G_ASPECT_RIGHT_EXT)
#define G_ASPECT_MODE_EXT          (G_ASPECT_CENTER_EXT | G_ASPECT_WIDE_EXT)
#define G_NO_CLIPPING_EXT          0x00000100
#define G_MODULATE_EXT             0x00000200
/* D1018 (C1), Dab's G_ADDITIVE_EXT (gbiex.h:223): with a blending render mode, the source times its alpha is added to
 * what is there (glBlendFunc SRC_ALPHA, ONE). The XBLA reflection pass (a gas tank's sky and landscape, over its lit
 * picture) is drawn this way. */
#define G_ADDITIVE_EXT             0x00000400
/* XBLA character atlases: signed normalized UVs in 1/16384 units, without
 * the N64 texture scale or half-texel correction of the 32x32 stand-in. */
#define G_XBLA_ATLAS_UV_EXT        0x00000800
#define G_TF_BLUR_EXT              (1 << G_MDSFT_TEXTFILT)

/* Big-endian read helpers (pd_port/src/include/platform.h). The host is
 * little-endian, so a "BE" value in ROM data must be byte-swapped. */
#if defined(__GNUC__) || defined(__clang__)
#define PD_BSWAP16(x) __builtin_bswap16(x)
#define PD_BSWAP32(x) __builtin_bswap32(x)
#else
#error "Implement PD_BSWAP macros for your compiler."
#endif
#define PD_BE16(x) PD_BSWAP16(x)
#define PD_BE32(x) PD_BSWAP32(x)

#endif /* FAST3D_GBIEX_H */
