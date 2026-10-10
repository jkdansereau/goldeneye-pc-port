# Real RDP LOD (ROADMAP §2: D323 + the LOD-fraction approximation)

Design for v0.7.0 step 4 (ROADMAP "Order of work"). This doc is for one item:
delete it when the item lands and its findings are written.

## What the N64 does

- Textures with `hasExplicitLods` (imagelist header, `tex->maxlod = N`,
  `image.c:343`) are loaded as one LOADBLOCK holding the whole authored chain.
  `texWriteTileLods` (`tex.c:355`) declares N tiles, with tile k at successive
  TMEM addresses and dims/masks halved per level.
- With `G_TL_LOD` (TEXTLOD, other-mode-H bit 16) on in 2-cycle mode, the RDP
  computes a per-pixel LOD from the screen-space texel derivatives. The tile
  index is `base + floor(lod)`, clamped to the chain; `LOD_FRACTION` is the
  fractional part (8-bit). The combiner typically blends TEXEL0 (level n) and
  TEXEL1 (level n+1) by `LOD_FRACTION`, which gives trilinear filtering over
  Rare's hand-authored levels.
- D323 census (`tools_pc/bg_lod_audit.py`): 423 explicit-LOD textures,
  bound under TEXTLOD-on in 15 levels. Aztec (806 binds) and Statue (378) are
  the heaviest, and the formats are mostly RGBA16_CI8 / IA8.

## What the port does today

- `gfx_lod_tile_offset` (`gfx_pc.cpp` ~3416, D107/D172/D236) folds every LOD
  draw to tile 0, and `gfx_opengl_upload_texture` builds driver mips with
  `glGenerateMipmap` from level 0. So distant surfaces show filtered copies
  of the finest image instead of the authored levels.
- `G_CCMUX_LOD_FRACTION` (`gfx_pc.cpp` ~4235) is a per-vertex guess
  ("eyeballed on the carpets in Defection", a PD leftover):
  `0.7 + 0.3 * clamp(w/1024)`.

## Target behaviour (port-only, behind a toggle)

New setting `Video.N64Lod` (bool, default **0**). Off: byte-identical to
today (golden frames must not move). On:

**A. Authored mip chains.** Applies when a texture is imported for a draw
with TEXTLOD on, `maxlod > 1` and the TEXTURETYPE_LOD/MIPMAP binding class.
TEXTURETYPE_DETAIL keeps the D236 carve-out. Decode levels 1..N-1 from the
same TMEM load using tile descriptors 1..N-1 (format, size, line, TMEM
address, masks) and upload them as GL mip levels 1..N-1, with
`GL_TEXTURE_MAX_LEVEL = N-1`, instead of `glGenerateMipmap`. Rules:
- If any level's dims aren't exactly `max(1, base >> k)` per axis, fall back
  to generated mips for that texture and log it once.
- The texture-cache key must carry "authored chain" so the same pool address
  imported without TEXTLOD does not reuse it.
- Texture packs (D615) win: a pack replacement uses generated mips from the
  HD image (the pack has no authored chain).

**B. LOD fraction per pixel.** First, a census: list every GE combiner that
reads `LOD_FRACTION` (walk the DLs with the bg_lod_audit-style tracker, and
cross-check against `rsp/graphics/gmain.s`).
- If GE only uses it as the TEXEL0/TEXEL1 level blend, authored-chain
  trilinear sampling already gives the N64 result. The fraction input should
  then be the true per-pixel value, computed in the fragment shader as
  `fract(clamp(log2(max(|dFdx(uv*texsize)|, |dFdy(uv*texsize)|)), 0, N-1))`.
  Use derivative math, not `textureQueryLod`: GL 3.3 / HD 3000 must keep
  working.
- Any other use: report it before choosing.
- The vertex-guess path stays as the `Video.N64Lod = 0` behaviour.

## Out of scope

N64 LOD sharpen/detail modes (GE emits `G_TD_DETAIL` but has no true detail
textures, per D107); `prim min_level`; 1-cycle LOD.

## Verification

1. `Video.N64Lod = 0`: `tools_pc/verify.sh` single level on Statue, Aztec and
   Facility. All PASS, with worst cell within run noise of the pre-change
   build.
2. `Video.N64Lod = 1`: one `GE_PCDUMP` capture each on Statue and Aztec at the
   golden stems, as a before/after pair. Expect distant floors and walls to
   change and near geometry not to. The maintainer compares against 1964
   (GEPD) at the same spots, by eye.
3. Perf: `GE_PERFSTAT=1` on Aztec, on vs off. Shader cost must stay within
   noise on the PC. The X220 (HD 3000) gets checked later in the step-7
   campaign pass.
4. Once the maintainer is happy with the 1964 comparison: flip the default to
   on, put it in the Original N64 preset bundle, and do the one golden
   re-base (B5 Deck goldens first).

## Rule 2

Port-only (`port/fast3d/`, `port/src/video.c` config). No `src/game` edits;
reading `tex->maxlod` / binding class must come from data the port already
sees (GBI tile state, image table). If the port can't learn the binding class
without a game-side hook, stop and write it up.
