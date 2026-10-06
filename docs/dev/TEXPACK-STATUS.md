# TEXPACK-STATUS — ROADMAP #100 (HD / custom texture packs): what landed, what is blocked, why

Status snapshot 2026-10-06 (`feature/texpack` worktree). Findings: D535
(mechanism), D536 (rice join, CI half), D537 (tdb diagnosis), D538 (rice
route stops), D539 (the blocker sweep — this doc's detail). This doc is the
current-status read; the findings are the evidence. Not a backlog file, and
not a site page.

## Landed and verified (the texnum path)

| Piece | Where | Note |
|---|---|---|
| Identity bridge | `src/game/image.c` `texpackRegister(tex->data, tex->texturenum)` (`#ifdef PORT`) | the only game-code touch; GBI carries pool addresses, the game side knows the 12-bit `texturenum`. Rule-2 sign-off recorded (opt-in visual addition, default-inert) |
| Registry | `port/src/texpack.c` | address→texnum, always-on; FIFO PNG cache (128 entries / 512 MB) |
| PNG decode | `port/src/pngread.c` | self-contained PNG→RGBA32 over already-linked zlib; declared in `NOTICE` |
| Upload swap | `port/fast3d/gfx_pc.cpp` `import_texture` | pack RGBA32 takes over `tex_upload_buffer`; cache key tagged `0x5EA7xxxx \| texnum`; mip gen per `rdp.tex_lod` |
| User switch | `port/src/video.c` `Video.TexturePack` | `data/texpacks/<name>/<texnum>.png`, empty = off |
| Authoring | `tools_pc/texpack_from_dumps.py`, `texpack_demo_hd.py`, `texpack_make_test_pack.py` | `GE_TEXDUMP` + `GE_TEXNUMDUMP` → per-texnum job list → upscale / user art → emit |
| Rice join (CI) | `tools_pc/texpack/rice_dumper.py`, `rice_pack_import.py`, `rice_nonci.py` | ROM-side rice IDs → join a rice pack → emit `NNNN.png` |
| A/B ritual | `-level_09` vanilla vs packed frames | used for the 512-file test pack (D535) and the 256-file community pack (D536 addendum) |

**Current coverage, GoldenEye-007-HD pack (2046 PNGs):** 256 entries import
(251 zlib-CI joined by rice CRC + 9 coincidental non-CI). 1790 do not.

## The four blockers (why 1790 can't import)

**B1 — the keys name draw calls, not textures.** `ge007.tdb` non-CI keys
carry `;WxH` per-draw rects: `64x64` ×623, `16x16` ×429, `440x1` ×301,
`64x32` ×187, `95x32` ×148, `65x65` ×84, `54x54` ×81, `32x32` ×79,
`128x47` ×56, `8x8` ×49, `32x64` ×48, `96x80` ×40. None of 440 / 95 /
128x47 / 96x80 exist in `imagelist.u.csv`. A `440x1` I8 row is 440 bytes,
over tmem's 128-byte pitch — those keys cannot be N64 tile state at all.
~1/8 of the non-CI key set has no vanilla-ROM counterpart **by
construction**, so no display-list walk and no search can recover it.

**B2 — the hash domain is the recompile's bytes, not the ROM's.** CI keys
hash the pool bytes (that is why 251 joined). Non-CI keys do not: the
recompile converts those textures (RGBA, its own tiling/palette handling)
before RT64 hashes them. Measured negatives: ~100 whole-texture domain
variants (pool / alt-row swap / decoded RGBA32 / RGBA16 × BE/LE word reads
× aligned/packed/`w*4` strides × RGBA/ABGR/ARGB/BGRA orders × alpha
source/opaque/zero) = 0 hits; brute-force sub-rectangles over all 879
vanilla non-CI textures at the tdb's exact rect dims = **14.6M positions,
0 hits** across three row-stride/offset models (`scratch/rect_join_probe.py`,
`scratch/rect_join_variants.py`).

**B3 — a rect key cannot be applied by a whole-texture format.** A rect key
means "this sub-rectangle, tiled, on this draw". `NNNN.png` means "replace
this whole texture". Dropping a `95x32` tile's HD art at the parent texnum
changes every draw using that texture. Community-pack consumption needs a
rect-keyed entry format (texnum + `ul_s,ul_t,w,h` + per-draw selection)
plus RT64's `shift`/operation semantics — a separate feature, not a step.

**B4 — most of the pack's content is outside the engine's identity space.**
By the pack's own folder taxonomy:

| Class | PNGs | Status |
|---|---|---|
| `Areas/<Mission NN - Name>` | 481 | level-scoped content join is the only remaining route (unmeasured) |
| `Effects/` (Explosion 339, Smoke 326, Death 40, …) | 734 | same route; sprite/effect texnums |
| `UI/` (Gunbarrel 299, Letters 208, Crosshair 27, Ammo 19) | 558 | **blocked now** — HUD/title 2D art is in-exe C-array, never registered (D535 limitation) |
| `Hacks/<Mario Characters v3.17>` | 264 | **blocked now** — character-model swaps = model packs, the other half of #100 |
| `Objects/Weapons` | 9 | level-scoped route |

Ceiling on this pack: ~1200 of 2046, and only if the level-scoped join
proves discriminative.

## Owed on the texnum path (what "shippable" needs)

1. Branch merge — everything above lives only on `feature/texpack`.
2. F10 options-overlay row for `Video.TexturePack` (string options have no
   row today; packs are ini-only = developer-only).
3. In-exe (C-array) image registration — title/HUD/briefing art.
4. Wrap period — pack images repeat at the *authored* N64 period (D167/RC3
   mask period unchanged); visible on tiled floors/walls.
5. Size ceiling — images over the upload buffer / GL max fall back to
   vanilla (logged once); 1024²–4096² art is the common download size.
6. First-use stall — decode is synchronous on the render thread (~1–3 ms/file).
7. Pack manifest (`pack.json`: name/author/licence/replaces) so packs are
   describable and user art can be keyed by name, not a bare decimal texnum.
8. Region-tagged packs — `texturenum` indexes the region's image table; US/EU/JP
   differ. Packs are implicitly region-specific and undocumented as such.
9. User-facing "make a pack" walkthrough (`docs/`).

## Decision

HD / custom texture support ships on the texnum path (items 1–9 above).
Community HTS packs: CI half imports (251); non-CI half stops at B1–B3.
`docs/dev/TEXPACK-RICE-DRAW-PLAN.md` is the record of the abandoned route,
not open work.
