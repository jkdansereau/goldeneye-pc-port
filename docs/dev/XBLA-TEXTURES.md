# XBLA ("Bean") HD textures: extractor and texnum mapping (phase 1)

Personal-use mod: the user drops their own XBLA files in; the repo ships only code and
`tools_pc/xbla/xbla_map.csv` (texnum -> asset id, no image data). Phase 2 (runtime importer, below) is implemented.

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

## Numbers, phase 1 only (superseded by "All-level fusion" below; 2697 N64 textures; 3074 rows)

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

## Spatial voting (Dam spike, `xbla_spatial.py`)

Map by geometry instead of pixels: N64 room triangles (ROM bg room DLs: G_VTX + G_TRI4, texnum from the
`G_NOOP` texture command, vertices = s16 + room position) against XBLA rendergraph triangles (stream records
`0x2e` vertex buffer / `0x2d` material / `0x01` draw, prim 4 list, 5 fan, 13 quad list; index-buffer rows found by
shape in `.data`; stride 24/32 vertices, big-endian float xyz at +0).
Run: `xbla_spatial.py --repo <port checkout with data/*.z64> --dump <Bean/files> --cache <extract cache> --map xbla_map.csv --out <dir>`.
Numpy only (own grid hash, no scipy).

- Triangles: N64 12185 (74 texnums, 12214 before dropping untextured); XBLA original 11903, new 90444.
- Alignment: **identity** (scale 1, no axes swap, no translation). `original\` Dam bounds equal the N64 bounds exactly;
  96.7% of sample points lie within 3 units of an agreeing N64 triangle. `new\` keeps the same frame (scale scan 0.25-4
  and all 48 axis permutations/flips: only identity scores) but only ~26% of its samples coincide: the rest is remodelled or
  extra geometry (90k triangles, extents +-12k vs +-7k). No ICP was needed.
- Nearest-triangle area vote: 17/18 on phase-1 confirmed `a` rows, but every real disagreement is a **coplanar decal**
  (grass, red/white stripes, grate over a wall): the wall wins. Fix = `--method iou` (default): every agreeing triangle within
  3 units votes its texnum, winner = IoU of (XBLA area of the ordinal) vs (N64 area of the texnum).
- Calibration, `original\`, IoU: **18/18 confirmed rows agree** (100%), 15/16 candidate rows agree; the single
  disagreement (ord 54, window frame) has recall 0.04 and is rejected by the filter. 69 of 71 ordinals get a winner; 59
  pass `iou>=0.8 & recall>=0.5` (31 of them have no phase-1 row). Phase 1 held 34 Dam original rows; spatial adds ~31.
- `new\` (68 ordinals): 5/6 confirmed agree, 2/15 candidates agree. 14 disagreements viewed (sheet): at `iou>=0.8` spatial is
  right in the visible cases (ord 1, 19, 23, 26, 27, 28: phase-1 candidates showed a mountain, wood, a lamp, a grate);
  at `iou<0.5` (ords 0, 17, 31, 35, 41, 42, 51, 55) it is unreliable (new geometry, partial overlap) and phase 1 is
  no better. New mappings phase 1 lacked: 23 at `iou>=0.8, recall>=0.5`, ~20 look right by eye (3 doubtful:
  ords 5, 36, 29-ish colour). Proposal list: `dam_proposed.csv` (kept outside the repo).
- Atlases: 3 ordinals in original, 9 in new have a second texnum above 20% IoU-share (decal layers or atlas): per-triangle UV
  would be needed to split them; not attempted.
- Name hashes (`_0xXXXXXXXX`): CRC32, FNV-1/1a, djb2 (+xor), one-at-a-time, sdbm over ~465k candidate strings
  (folder/file names under `files\`, xex strings; case, extensions, path prefixes): only 4 hits, all chance collisions
  on garbage strings (expected ~4 for 3591 targets). Not a plain 32-bit string hash of those names.
- Verdict: scales to all levels where the level geometry is shared. Needs per-level the stage->bg file map, and for `new\`
  levels the geometry may be rebuilt (Dam new only ~26% shared), so use the IoU filter (>=0.8, recall >=0.5) and keep
  pixel matching as the check. Texnums grouped by identical pixels still need the group expansion of phase 1.

## All-level fusion (`xbla_levels.py`, `xbla_fuse.py`; `xbla_levels.csv`, `xbla_map.csv`)

Run order: `xbla_levels.py` (level map + scale) -> `xbla_match.py ... --raw raw.csv` (phase-1 rows before the
per-texnum dedupe) -> `xbla_fuse.py vote` (per level, both sets) -> `xbla_fuse.py fuse` (writes `xbla_map.csv` and the
calibration columns of `xbla_levels.csv`). All paths are arguments.

**Level frames are not identity.** Dam is scale 1, every other level is a uniform scale about the origin (x = s * n64,
no translation, no axis change): the scale is found from triangle edge-length signatures (centroid offset is ~0) and
refined by a 1-D overlap search (0.01% steps). `original\` and `new\` share the frame. The N64 bg file is picked by the
same search (best signature support, then overlap). Overlap = share of 3000 sample points of the XBLA `original\` triangles
within 3 (XBLA) units of an agreeing N64 triangle; verified when > 90%.

Fusion per (asset, identical-pixel texnum group), signals `spatial` (iou>=0.5 & recall>=0.3), `bridge` (phase-1 b row),
`pixel` (best-of-8 colour NCC at N64 res >= 0.85, or a phase-1 a/c row >= 0.85), `weak` (anything below):
- new\ confirmed: spatial winner (iou>=0.8, recall>=0.5) with bridge or pixel agreeing, or spatial alone at iou>=0.9 & recall>=0.7,
  **and** its pixel NCC >= 0.5 (added after the first spot check, see below); or phase-1 bridge+pixel / c-confirmed rows with no
  confident spatial winner for a different group (that case demotes to candidate).
- original\ keeps every phase-1 confirmed row; spatial adds confirmations (winner + pixel >= 0.85 / strong) and upgrades.
- atlas: new\ ordinal with >= 2 groups each covering >= 25% of it and >= 50% of themselves (recall/precision): all its groups
  get status `atlas` (score column = pixel NCC, margin = the group's share of the ordinal). No UV splitting.
- Extra columns: `signals` (`spatial+bridge+pixel` ...), `iou` (spatial IoU of that group, empty if no spatial vote).
  `method` is `s` when the spatial vote drives the row, else the phase-1 letter. Orientation = best-of-8 pixel orientation
  when pixel NCC >= 0.6, else the phase-1 orientation, else 1. Levels not voted keep their phase-1 rows unchanged.

| XBLA dir | N64 bg | scale | overlap | calibration agree/total (original\) | new confirmed rows | status |
|---|---|---|---|---|---|---|
| archives | arch | 1.8397 | 95% | 44/47 | 5 | ok |
| aztec | azt | 1.9193 | 95% | 75/75 | 9 | ok |
| bunker | sev | 4.3197 | 97% | 28/28 | 7 | ok |
| bunker2 | sevb | 4.3197 | 98% | 29/29 | 13 | ok |
| cavern | cave | 7.4401 | 91% | 12/12 | 3 | ok |
| complex | ref | 2.6401 | 94% | 9/9 | 1 | ok |
| control | arec | 1.2392 | 95% | 44/49 | 21 | ok |
| cradle | crad | 2.3206 | 98% | 26/26 | 11 | ok |
| dam | dam | 1.0000 | 99% | 28/30 | 12 | ok |
| depot | depo | 5.6802 | 94% | 74/76 | 74 | ok |
| facility | ark | 1.5601 | 97% | 34/37 | 28 | ok |
| frigate | dest | 2.7196 | 96% | 52/55 | 31 | ok |
| library | ame | 2.6397 | 94% | 6/6 | 3 | ok |
| silo | silo | 3.4398 | 97% | 38/40 | 21 | ok |
| streets | pete | 2.3602 | 95% | 36/37 | 10 | ok |
| surface | sevx | 4.4241 | 98% | 26/29 | 12 | ok |
| temple | cryp | 4.2399 | 93% | 7/7 | 0 | ok |
| train | tra | 5.1202 | 90% | 37/38 | 12 | ok |
| caves, endofgamejungle, jungle, runway, statuepark | - | - | - | - | - | FAIL: scale/offset search found no support (not retried) |
| multitemple | dish? | 0.68? | 82% | - | - | FAIL: best pair below 90% (scale looks wrong) |

18 of 24 levels done. Failed levels keep their phase-1 rows. N64 bg files without an XBLA folder (ash, ear, imp, lee, lip, pam,
rit, sho, wax are empty/unused in the ROM, plus cat/oat/len not paired) were not mapped; "new confirmed rows" counts rows of
that folder's assets (group-expanded). Dam's N64 geometry is 12214 triangles, a few levels have untextured triangles (no
G_NOOP texture) which are kept for the overlap test and dropped for voting. Calibration = original\ ordinals whose spatial
winner passes iou>=0.8 & recall>=0.5 AND which have a phase-1 confirmed row: winner in the row's group. Total 605/630 (96%).

Numbers after fusion (3385 rows; phase 1 had 3074): original confirmed 1517 -> 1747 distinct texnums; **new confirmed 642 -> 707**
distinct texnums (candidates 573 -> 643 rows, 11 atlas rows). The first fusion draft (no pixel floor) gave 834 but the spot check
was too poor, see below. Spatial adds +65 new texnums; most `spatial+bridge` agreements without pixel support were wrong because the two
signals are both positional (the remaster replaced the picture at the same place).

Spot check (new\, non-Dam, rows newly confirmed vs phase 1): draft without the pixel floor, 72 rows in 3 sheets: 5-8 wrong/doubtful
(7-11%), nearly all `spatial+bridge` with pixel NCC 0.2-0.36 -> tightened with `px_min=0.5`. Re-run: all 63 newly confirmed non-Dam
rows viewed (3 sheets): 1 clearly wrong (archives tex1523, wood vs granite), 1 doubtful (frigate tex1013) -> error ~2-3% (< 5%).
Review sheets for the 414 remaining spatial/pixel candidates (18 sheets of 24) are kept outside the repo.

Props / guns / skydome: **skipped.** Voting in model space needs N64 model triangles with texnums (d43 converters) and each XBLA
model's own scale/frame; not cheap within the budget. Phase-1 bridge stays for those assets.

## Phase 2: runtime importer (`port/src/xbla.c`)

The user drops their own **unpacked** XBLA folder (`Bean/`, with `default.xex` and `files/new`, `files/original`) into
`added-content/` beside the exe (fallback `data/added-content/` when not writable). `xblaInit()` (one call in `main.c`, after
`configLoad`, before `texpackInit`) creates the folder with `WHAT GOES HERE.txt` (no source named), looks for the dump up to two
levels deep. A `.7z` of the release (named in `Mod.XblaDump`, or found in `added-content/` holding `files/new/char/`) is unpacked once into `data/xbla-cache/<name>/` (D1015) and read from there; `.zip` / `.rar` are logged and not read.

- **Default off.** Nothing is converted unless `Video.TexturePack = xbla` is set and a dump is found; otherwise one log line.
- **Table.** `tools_pc/xbla/gen_xblamap.py xbla_map.csv port/src/xblamap.h` emits the confirmed `new/` rows (649 texnums over
  110 CAFF files; candidate/atlas rows skipped): texnum, path, texture ordinal, orient, name hash. Generated, never hand-edited.
  The importer checks the texture's `_0xHASH` name against the row, so a different dump build skips instead of mis-mapping.
- **Conversion.** C port of `caff.py` + `x360tex.py` (bounds-checked): DXT1/3/5 and 8888, Xenos tiling, 32/128-texel pitch,
  packed mip tail, 8-in-16 swap; then `orient`; PNG written with zlib `compress2` (RGB if opaque, else RGBA) to
  `mods/xbla/textures/<texnum>.png`. The existing loader serves it unchanged.
- **Cache.** `mods/xbla/textures/.xbla-stamp` holds table hash + FNV of the sizes of the used CAFF files; a match is a cache hit.
  Delete the stamp (or the folder) to force a rebuild. Only `NNNN.png` files in that folder are cleared on rebuild.
- **Alpha.** Decoded alpha is kept (DXT1 1-bit, DXT3/5, 8888; 150 of 649 outputs carry alpha). The vanilla alpha is not decoded
  here: an opaque XBLA replacement for an N64 texture with transparency is already handled by the loader's
  keep-original-if-replacement-is-opaque rule (`texpackMarkVanilla`).
- **Gaps / confidence.** Mapping error ~2-3% (phase 1 spot checks); orientation/colour of 12 converted textures checked
  against the vanilla images (good). No per-level overrides, no atlas splitting, no `original/` rows (HD set only), no
  mip generation. XBLA-style props/guns/skydome textures are only present where phase 1 mapped them.

## HD-first fusion (importer uses only larger-than-N64 textures)

Finding: of 672 converted textures only 130 were larger than the N64 original; 541 were N64-size copies (many DXT re-saves),
because the pixel-NCC floor favoured near-identical low-res copies over repainted HD versions. `xbla_fuse.py fuse` is now
HD-first (`--legacy` restores the old behaviour):

- Each `new\` group is considered only if its decoded area (cache `index.csv` w,h) is strictly larger than the N64 original's.
  Same-size/smaller copies are dropped before ranking, so they can no longer win a texnum.
- Relaxed pixel check `struct_score` at the N64 size (repaint tolerant): gradient-magnitude NCC + 16x16 luma-rank NCC + 4x4x4 colour
  histogram intersection (range about -1..3), best of the 8 orientations (also supplies `orient` when raw NCC < 0.6).
  Calibration: 220 spatially confident (iou>=0.8, recall>=0.5) HD pairs viewed in sheets: s>=1.5 all right, 1.0-1.5 mostly right,
  <0.8 about half wrong (the spatial vote is itself wrong on repainted/rebuilt surfaces). Confirmed = confident spatial winner
  (same surface) with raw pixel NCC>=0.85 or s>=1.25; bridge-confirmed (no conflicting spatial winner) with s>=1.4 (or NCC>=0.85 and
  s>=1.25); any spatial-candidate/bridge row with s>=1.6. `weak`-only rows are never confirmed (they were the wrong ones in the first
  spot check). Rows of levels that were not voted (phase-1 leftovers) need s>=1.25 as well.
- New map columns: `hd` (1 = confirmed, larger; the importer's rows), `name` (real CAFF file name), `xw,xh`, `n64w,n64h`, `sst`.
  `gen_xblamap.py` keeps only `hd=1` and hashes the real name (the label `texture pairs` / `assetN` came from
  `x360tex.read_textures`; nameless pool entries are `asset<name index>`, which `xbla.c` now synthesises instead of failing
  on a NULL name). `xbla.c` also skips (counter "not larger") any decoded texture not larger than the N64 size.
- Result: 175 N64 texnums with a confirmed HD replacement (was 130 larger of 672 converted; the importer now converts exactly these 175).
  Spot check (3 sheets of 24, seed-varied, 10+ levels): about 3-4% doubtful/wrong (gasplants 1277, archives 1478).
  Still-open: 740 HD candidates (weak/spatial-candidate), per-level failed voting levels (jungle, runway, ...), props/guns.
