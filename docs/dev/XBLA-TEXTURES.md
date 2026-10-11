# XBLA ("Bean") HD textures: extractor and texnum mapping (phase 1)

Personal-use mod: the user drops their own XBLA files in; the repo ships only code and
`tools_pc/xbla/xbla_map.csv` (texnum -> asset id, no image data). Phase 2 (runtime loader
that reads the textures into the `mods/` texture path) is not done.

Prior art, credited: Dab's Perfect Dark PC mod (MIT), `CLAUDE-notes/ge-bean.md` and `xbla.md`
(CAFF layout, rendergraph `0x2d` material records, Xenos tiling, pitch alignment, packed mip
tail, "correlation finds candidates, eyes confirm"). Format knowledge reused, code is original.

## Tools (`tools_pc/xbla/`, stdlib + numpy + PIL, all paths are arguments)

- `caff.py` CAFF reader + `materials()` (rendergraph command stream, `0x2d` records).
- `x360tex.py` Xenos decode: DXT1/3/5 and 8888, 8-in-16 swap, 32-texel/128-texel pitch
  (block formats align the pitch to 32 blocks), packed mip tail.
- `xbla_extract.py --dump <Bean/files> --out <cache>` bulk decode of `original\` and `new\`.
- `xbla_match.py --cache <cache> --vanilla <N64 pngs + index.csv> --dump <Bean/files> --out xbla_map.csv [--review <dir>]`.

## Format findings (verified by eye)

- Texture header (112 bytes): `0x1a` bit0 = 8-in-16 swap, `0x1b & 0x3f` = format (0x12 DXT1,
  0x13 DXT3, 0x14 DXT5, 0x06 8888), u16 w,h @0x24, u32 start/end @0x28/0x2c, mip count @0x30.
- Texels are the asset's own `.gpu` entry; when it has none they are in the file's LAST `.gpu`
  entry (unnamed pool), bytes `[start,end)`. (The previous spike skipped start==0 and used the
  wrong end, losing 1684+ textures; now 25 original / 8 new have no data.)
- Packed mip tail: side <= 16 texels and mips > 1 -> level 0 sits 16 texels into the tile
  (down if w > h, else across). Fixes the small textures (VODKA/STOP signs, 12x16 etc.).
- Non-power-of-two (33x33, 54x54, 96x48) decode cleanly with the 128-texel block pitch.

## Method

Features: 32x32 box-downscaled RGB, 8 orientations. Shortlist by composite
(0.5 colour NCC + 0.3 edge NCC + 0.2 colour histogram), aspect-gated, then re-scored as colour
NCC at the N64 picture's own resolution. Margin = best minus second-best distinct N64 picture.
N64 textures with identical pixels form a group and share a row (all members get it).
`orient`: transform on the XBLA image giving the N64 image: bit2 transpose first, then bit0 flip
vertical, bit1 flip horizontal. (Mostly 1 = vertical flip.)

- **a** `original\` -> texnum. confirmed = score >= 0.95 and margin >= 0.02.
- **b** `new\` structural bridge: same asset path in both; materials' textures in first-use
  order, paired by index when counts match, else order-preserving DP aligned on picture
  similarity; the new texture inherits the original's texnum when the original is matched
  >= 0.85. Confirmed when the new picture agrees (>= 0.88 at N64 res) and no other N64
  picture fits >0.01 better.
- **c** `new\` by picture: per asset path, one-to-one greedy assignment restricted to the
  texnums that path's original file matched; global fallback. confirmed = >= 0.95 and margin
  >= 0.04 (restricted) or >= 0.95 and margin >= 0.05 (global); everything else candidate.

One row per (texnum, set) keeps the best row. Normal/spec maps are skipped at extract time.

## Numbers (reproduce from `xbla_map.csv`; 2697 N64 textures; 3074 rows)

| set | method | confirmed rows | candidate rows |
|---|---|---|---|
| original | a | 1517 | 342 |
| new | b | 545 | 271 |
| new | c | 97 | 302 |

Distinct texnums: original confirmed 1517 (56% of 2697), new confirmed 642 (24%), new any 1215
(45%); union confirmed 1600. Decode totals: original 4714 ok / 25 no data; new 3120 ok /
12 normal-map skipped / 8 no data.
Structural bridge: 1669 pairs with a matched original, 854 (51%) agree with pixels at the
threshold, 24 more were demoted by the global-better check; counts of textures per path
equal in 201 of 484 paths.
Spot check of 'confirmed' rows (new set; 4 sheets of 24 viewed, two before the threshold
tightening): about 2-3 doubtful of 96 (eye-variant textures; one redraw), error rate ~3%
(< 5% gate). Candidates are NOT checked: 302+271 new rows need eyes (review sheets).

## Known gaps / phase 2 needs

- Unmapped: new textures redrawn/re-atlassed (aspect changes), characters/heads textures with
  no N64 equivalent, N64 textures absent from XBLA. Asset id is `<set>/<path>#<ord>:<hash>`
  where `ord` = index in the file's texture list (the importer re-reads that CAFF).
- Alpha: DXT1 cutouts and IA textures compare on black; check alpha handling in phase 2.
- Phase 2: runtime loader reads the user's `new\` CAFFs from a drop-in dir, decodes with the same
  routines (port x360tex.py to C), applies `orient`, and registers the HD image under the N64
  texnum via the existing texture-pack path. Ship only `xbla_map.csv`.
