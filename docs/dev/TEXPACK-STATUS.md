# TEXPACK-STATUS — ROADMAP #100 (HD / custom texture packs): what landed, what is blocked, why

> **Label note:** this feature was developed on `feature/texpack` with branch-local
> labels D535-D545; they collided with different mainline findings, so here they are
> D615-D625 (D535->D615, D536->D616, ... D545->D625). Old commit messages keep the old labels.

Status snapshot 2026-10-07 (`feature/texpack` worktree, post-B3). Findings:
D615 (mechanism), D616 (rice join, CI half), D617 (tdb diagnosis), D618
(rice route stops), D619 (the blocker sweep — this doc's detail), D620
(key domain dead), D622 (B0 sprite-bank confirmation PASS), D623
(B1–B3 measured — B3 gate fails). This doc is the current-status
read; the findings are the evidence. Not a backlog file, and not a
site page.

## Pack layout: flat files + per-level overrides (D615 addendum, 2026-10-10)

```
data/texpacks/<pack>/<texnum>.png        applies to every level
data/texpacks/<pack>/<SS>/<texnum>.png   overrides the flat file while stage SS is loaded
```

`SS` is the stage number (1-3 digits; `33` = Dam, the `stage=` value the D416
log prints, from `lvlGetCurrentStageToLoad()`). Overrides are scanned at
pack-select time; a level change never leaks the previous level's overrides
(the cache key carries the source). Opaque PNGs replacing a texture whose
format carries alpha get alpha rebuilt from luminance (I/IA) or fall back to
the vanilla texture (CI/RGBA with transparency); see D615 addendum.

## Phase B1–B3 result (D623, 2026-10-07) — the join is verifiable but not geometric-only

- **B1 folder→level holds.** The 15 pack `Areas/Mission NN` folders map
  via `kSoloLevels`/`bg.c` (Dam 33 … Frigate 26, then a constant +2
  mission offset: Statue 22 … Aztec 28; Bunker→09+27, Surface→36+43).
  Containment of the 257 known joined texnums: 173/257 in the bg-only
  census, **241/244 (98.8 %) once the model pool is added** — the misses
  are model/prop/weapon textures, and model display lists were found to
  carry the same G_NOOP texnum convention (`GproximitymineZ` 944/945
  sits inside the pack's `Mines` joined range).
- **B2 censuses landed:** `tools_pc/texpack/level_census.py` →
  `scratch/level_texnum_census.csv` (1442 rows / 930 unique texnums,
  17 bg segments) and `model_census.py` →
  `scratch/model_texnum_census.csv` (510 models / 1462 texnums,
  global).
- **B3 gate fails.** `tools_pc/texpack/ambiguity_report.py` (pools:
  level bg + sprite bank for Areas; sprite bank + model pool for
  global folders; class match; exact pow2 scale set {4,8,16,32,64,128}
  learned from the 251 joined pairs — 32×/64× dominate): ex-Hacks
  1781 in-scope PNGs → **median 104 candidates/PNG**; tiers 515
  zero-cand (29 %) / 44 in 1–3 / 60 in 4–20 / 1162 >20 (65 %). The
  zero tier is exactly the D622 in-exe prediction (`UI` 454/558 =
  Letters+Ammo fonts). Per the plan's gate: **B4 (content scorer) for
  the >20 tier, B5 (human review) for 0/low** — or the ceiling resets
  to the 104 auto/scorer-friendly PNGs. Decision owed: scorer budget
  (1162 × ~100 candidates) vs human tail vs both. Evidence:
  `scratch/join_ambiguity.csv`.

- **B4 gate met, scorer built + tuned (D624, 2026-10-07).**
  `tools_pc/texpack/content_scorer.py` (rank/tune/verdicts/apply):
  the 5-stage pipeline per the 2026-10-07 decision, with the stage-2
  scorer **swapped on measured evidence** — the structural RGB-NCC
  (downscale-to-vanilla-dims + 1/2× LANCZOS dither-blur, palette-
  invariant) beat CLIP ViT-B/32 on the 255 in-scope GT pairs
  (rank-1 56 % vs 33 %); CLIP kept as `--scorer clip` A/B. Auto-accept
  margin tuned on the same pairs: 100 % GT precise down to t≈0.05;
  **t = 0.10 adopted**. Verdicts @ 0.10 over 2045 PNGs: **189 auto /
  1341 vision-pending / 515 out-of-scope**; the 1341 contact sheets
  (`scratch/join_review/` + `answers.csv` template) are the produced
  human-queue input — judging them (agent or maintainer, batchable) and
  `apply`-ing the picks is the next task, then B5/Phase C. Evidence:
  `scratch/join_ranked.csv`, `scratch/join_verdicts.csv`.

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
| A/B ritual | `-level_09` vanilla vs packed frames | used for the 512-file test pack (D615) and the 256-file community pack (D616 addendum) |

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

**B2 — the pack's non-CI keys hash *pack* content, not any byte domain we
hold** (rewritten by D620, measured 2026-10-07). The pack's 1491 `_all` +
541 palcrc'd `ciByRGBA` keys are GlideHQ/RiceCRC32 hashes of 1964tech's
*re-encoding of regenerated HD art + palettes*: vanilla's 953 non-CI keys
(verified dumper, n64-swapped pool bytes) hit 0 of the tdb's 2567, the
pack's 1491 keys hit 0 of vanilla's 953, and the pack's 541 palcrcs match
a vanilla palCrc in only 3 cases (the HD palettes were regenerated). The
"recompile-side bytes" guess is dead: the xdelta "plus" ROMs are unusable
32 MB artifacts (98 % diff, unparseable at imagelist offsets — D620 voids
the earlier 2283-undecodable probe), and the real recompile build's image
region is byte-perfect against vanilla (its own `IMAGE_BUILD_SYSTEM.md`),
a domain D619 already measured (0 hits). **No hash-domain fix will work;
the join must use external signals** — pack level folders ↔ the level
that draws a texnum, tile geometry, elimination (D620).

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
| `UI/` (Gunbarrel 299, Letters 208, Crosshair 27, Ammo 19) | 558 | **measured in scope (D622)** — sprite-bank art loads via `texLoad`/`texLoadFromTextureNum` (`front.c:4964`, `image_bank.c:327`): B0 confirmation (2026-10-07) saw the crosshair (2236) and front-end art registered + drawn; `Gunbarrel` PNGs are gun *model* textures (GE's 1P weapons are 3D models) → level-scoped join route. `Letters` + `Ammo` (227) = in-exe C-array font/glyph art (never registered) → out of plan |
| `Hacks/<Mario Characters v3.17>` | 264 | **blocked now** — character-model swaps = model packs, the other half of #100 |
| `Objects/Weapons` | 9 | level-scoped route |

Ceiling on this pack: ~1200 of 2046, and only if the external-signal
(folder→level + tile geometry + elimination) join proves discriminative
(D620). Refined by D622 (B0 PASS): the in-exe residue is the font/glyph
art (`UI/Letters` 208, `UI/Ammo` 19) + fire particles + logo; `UI/Gunbarrel`
(299) and `Effects/` (734) are in the join scope.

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

## Plan (D621)

The live plan is `docs/dev/TEXPACK-PLAN.md`: **Phase A** makes the
texnum path correct and shippable (padded-row contract, alpha repair
for I8 intensity textures, F10 row + pack keys, size/stall, manifest,
branch merge); **Phase B** measures the external-signal join in five
scripted steps with an ambiguity gate (B0 sprite-bank
`GE_TEXNUMDUMP` confirmation, B1 folder→level, B2 per-level GDL census,
B3 candidates-per-PNG report, B4 content scorer, B5 review viewer);
**Phase C** lands the join as native `NNNN.png` + per-level A/B. It
folds in the PD dabs-mod format-layer fixes (D621: `gfx_pad_replacement`
/ row-order markers / `gfx_replacement_alpha` / F8–F10 keys / worker
decode) — the PD *key* layer transfers nothing, its keys hash ROM bytes
the port holds, this pack's keys hash 1964tech's re-encoded build (D620).

## Decision

HD / custom texture support ships on the texnum path (items 1–9 above).
Community HTS packs: CI half imports (251); non-CI half stops at B1–B3
and, per D620, its keys are unrecoverable from any held byte domain —
reaching the remaining ~1200 goes through Phase B's measured gate, not
through any key machinery. **2026-10-07 (post-B3, D623): the gate was
measured and FAILED for the geometric tier (median 104 candidates/PNG),
so the maintainer decided B4 = an AI-scorer pipeline — CLIP embedding
rank → auto-accept on a ground-truth-tuned margin → agent-vision judge
→ human queue only for disagreements (est. < 1 h maintainer time) — with
the Phase A size-ceiling fix in parallel.**
**2026-10-07 (D624): B4 built + tuned, stop point reached** —
`tools_pc/texpack/content_scorer.py` (5-stage pipeline; the structural
RGB-NCC scorer beat CLIP on this pack, 56 % vs 33 % rank-1 on the 255
in-scope GT pairs, and is the default — CLIP kept as A/B); auto-accept
at margin ≥ 0.10 (100 % GT precise) → **189 auto / 1341
vision-pending / 515 out-of-scope**; the 1341 contact sheets +
`answers.csv` template under `scratch/join_review/` are the produced
human-queue input (`apply` merges picks → `queue.csv`). Judging the
sheets + B5/Phase C are the next tasks. `docs/dev/TEXPACK-RICE-DRAW-PLAN.md` is the
record of the abandoned route, not open work.

## Full-join pass over the unmatched remainder (2026-10-11, `gehd_fulljoin.py`)

Goal: every pack PNG ends in exactly one bucket. Ledger (outside the repo,
`gehd/ledger.csv` next to the vanilla renders) covers all 2046 PNGs:

| Bucket | PNGs |
|---|---|
| joined (exact-CRC, `gehd_join.csv`) | 450 |
| font fingerprint (`UI/Letters`) | 208 |
| Hacks/ (model-pack domain, classified not joined) | 264 |
| duplicate of a joined image (identical pixels) | 1 |
| **new auto joins** (`gehd_join_extra.csv`, confidence=auto) | 11 (+10 pixel-duplicates, +1 variant) |
| needs-pick, with review cards | 98 unique arts (+663 pixel-duplicate keys) |
| proven-unmappable | 339 |

New signal: `ge007.tdb` carries each pack key's draw rect `WxH`. For all 450
exact-CRC joins the rect equals the vanilla texture's dimensions exactly and
the key's fmt/siz equals the vanilla format, so candidates are gated by
(rect, N64 fmt/siz) before any content scoring (truth was inside the gate
450/450). Scoring = D631 structure features (32x32, 8 orientations,
luma-rank NCC for palette variants) + CLIP ViT-B/32 cosine x2 + 0.2 level-census
prior. Accept = margin over 2nd >= 0.5 (singleton candidate: score >= 2.0).
Measured on the 450 known answers (ungated by level, all candidates in the
rect+fmt gate): rank-1 299/450 (66 %), accepted 29 with 0 wrong at the
shipped threshold (0/81 at margin 0.3; 17/212 wrong at margin 0.1).
Eyeball of the 11 auto rows: 10 plausible, 1 doubtful (Explosion Marks).

Findings that closed buckets:
- Gunbarrel 299 PNGs = the 440x299 I8 folder-select background drawn as 299
  one-row 440x1 rects (`src/game/title2.c`); not an imagelist texture, so
  there is no texnum (they could only be re-assembled into one 440x299 image).
- Death 40 PNGs = the runtime 96x80 I4 blood image
  (`src/game/blood_animation.c`); not in the imagelist.
- Explosion/Smoke: 665 keys but only 14 + 12 distinct arts (pixel hashing);
  vanilla frames are 14x14/16x16 and the HD art is repainted beyond what
  content scoring can separate (margins < 0.1), so they go to review cards.
- Sub-rect and composite searches were not needed: no known join has a rect
  different from its vanilla size, and the residual has exact-size candidates;
  composites were not attempted (stated as unresolved, not disproven).

Apply: `gehd_build.py --extra gehd_join_extra.csv [--picks picks.csv]`.
