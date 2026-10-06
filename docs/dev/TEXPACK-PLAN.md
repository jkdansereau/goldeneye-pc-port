# TEXPACK-PLAN — HD / custom texture support, end-to-end

Supersedes the "What would move it" section of `docs/dev/TEXPACK-STATUS.md`
and the abandoned route in `TEXPACK-RICE-DRAW-PLAN.md` (that route is a
record; this is the live plan). Findings: D535–D541.

## End states

- **T1 — custom packs are first-class (shippable).** A user can dump
  (`GE_TEXNUMDUMP`), edit, and drop `<texnum>.png` files into
  `data/texpacks/<name>/`; every pack image that matches the vanilla tile
  geometry renders correctly — including I8/IA8 alpha-as-intensity textures
  (light beams, smoke). No rebuild; off by default; `verify.sh` unaffected.
- **T2 — the GoldenEye-007-HD pack imports at measured ceiling.** Coverage
  goes from 256/2046 to whatever the Phase-B ambiguity gate proves
  (pre-measured ceiling ~1200; the gate decides). Output is our native
  `NNNN.png` format — the pack's own key files are *not* consumed by the
  port (D540: its keys hash 1964tech's re-encoded bytes, unrecoverable).
- **Out of this plan:** model packs (`Hacks`), in-exe font/2D art
  (PD-style glyph hook), per-draw rect-keyed packs. Each gets its own
  plan when scheduled.

## Phase A — make the texnum path correct and shippable

Landed (do not redo): registry + `NNNN.png` import substitution (D535),
texnum dumper, always-on registry, pack mipmaps, Lanczos authoring.

| # | Item | Notes |
|---|---|---|
| A1 | Padded-row contract | Our dumps and `rice_pack_import.py` emit **padded** (8-byte-line) rows; `gfx_pc.cpp` uploads the pack PNG as-is (tile = whole upload, UVs normalised by the game's tile state). Rice-*native* PNGs (the pack's own files) are tile-width → **never feed them straight to the port**. If direct rice-PNG ingestion is ever wanted, port the PD `gfx_pad_replacement()` (tile → padded canvas, last column repeated). Default: keep the port simple, standardise on padded output. |
| A2 | Alpha repair for intensity textures | Vanilla I8 light beams / smoke carry alpha = intensity; a pack PNG that is fully opaque where the game's texels are not must get repaired alpha (luminance for I8, bilinear-from-original otherwise) — the PD `gfx_replacement_alpha()` recipe (`CLAUDE-notes/texture-packs.md` in the dabs-mod tree describes the identical failure). Bake it into **authoring tools** (`rice_pack_import.py`, texnum-dump-based authoring) so the port stays format-agnostic; keep an in-port fallback for hand-made packs (small: decode the original with `import_decode_only`, check opacity, synthesise). |
| A3 | Row-order contract | Our pipeline emits right-way-up padded rows and the import flips for upload (D535). Rice/emulator packs are N64 row order. If A1 holds (we never ingest rice PNGs directly) this is a one-line doc note; otherwise port the PD `bottomup.txt` / `ext_tex` marker. |
| A4 | F10 overlay row + keys | `Video.TexturePack` has no overlay row (string options); add one, plus PD-style select/cycle/reload keys (F8 pack on/off, F9 reload-where-you-stand, F10 cycle) — cheap, high user value. |
| A5 | Size ceiling + first-use stall | Upload-buffer/GL-max fallback exists (logged, D535). Decode is synchronous on the render thread (~1–3 ms/file). PD's answer: worker-thread decode + queue + kept-store. Full worker is a chunk of work; minimum: measure the stall on the HD pack (256+ images per level) and document; queue the worker as a follow-up if it's visible. |
| A6 | Pack manifest + docs | `pack.json` (name/author/licence/replaces), region tag (texnums are region-specific), `docs/` authoring walkthrough (dump → edit → drop → toggle). |
| A7 | Branch merge | Everything lives on `feature/texpack`; merge to main per the usual ritual. |

**Gate:** in-engine A/B (vanilla vs pack on ≥2 levels + a menu),
`verify.sh` green with packs OFF, walkthrough run end-to-end by a
second party.

## Phase B — measure the geometric join (no machinery, report only)

Goal: decide whether the 1491 `_all` + 553 `ciByRGBA` HD PNGs can be
joined to vanilla texnums at machine-confidence, and at what coverage.
Every step is a script in `scratch/`/`tools_pc/texpack/` writing CSVs.

1. **B0 — sprite-bank confirmation (cheapest, D540.4).** `GE_TEXNUMDUMP`
   over title/menu + one effects-heavy level. Confirm `Effects/`
   (explosion/smoke/death) and `UI/` (gunbarrel etc.) texnums are
   registered. If not: those PNGs move to the out-of-plan list and the
   ceiling drops; stop and re-plan.

   **DONE 2026-10-07 — PASS (D542).** Human-driven runs (front end +
   `-level_09` combat; evidence `scratch/b0/`, contact sheets there):
   Effects explosion/smoke banks 2081–2196 and the crosshair 2236
   register and draw; front-end art 2194–2628 registered; the
   unregistered residue is exactly the in-exe font + fire-particle
   art. `UI/Gunbarrel` PNGs are gun *model* textures (level-scoped
   join scope, not a sprite bank); `UI/Letters` (208) + `UI/Ammo`
   (19) are in-exe font art → out of plan. `Effects/Death` (40)
   unverified subclass, same mechanism. Next task: B1.
2. **B1 — folder → level table.** The 257 CI-joined pairs (21 folders)
   pin folder→level. Extend to all 481 `Areas` folders by name (mission
   NN ↔ level N) and to `Objects/Weapons`. `Effects`/`UI` → B0's
   "global sprite-bank" set (texnums drawn in front/menu/effects scenes),
   not a level.
3. **B2 — per-level GDL texnum census.** Walk each level's display-list
   segments (template: `tools_pc/bg_gdl_census.py`) → per level:
   `(texnum, ul_s, ul_t, tile_w, tile_h, fmt, siz)` rows. Emit
   `scratch/level_texnum_census.csv`. Note `g_TexSharedPool`: texnums
   are global (shared pool), so a level's set is a view on a global
   numbering — the join is on **texnum identity**; the level only scopes
   the candidate set and breaks ties.
   **DONE 2026-10-07 (D543):** `tools_pc/texpack/level_census.py` →
   1442 rows / 930 unique texnums over 17 bg segments. Extension:
   **model segs carry the same G_NOOP texnum convention** (G_NOOP w1 low
   12 = LOD texnum, high 12 = DETAIL texnum, `tex.c:919`; e.g.
   `GproximitymineZ` 944/945, `PlandmineZ` 2469/2470 — 944/945 are
   inside the pack's `Objects/Weapons/Mines` joined range) →
   `tools_pc/texpack/model_census.py` → `scratch/model_texnum_census.csv`
   (510 models, 3389 rows / 1462 texnums, global scope). B1
   folder→level table (kSoloLevels + bg.c levelinfotable; constant +2
   mission offset from Statue; Bunker→09+27, Surface→36+43) verified:
   241/244 Areas joined-texnums contained in their mapped level's bg
   set + the model pool (the 3 misses are shared-pool/cutscene CI art).
4. **B3 — ambiguity report.** For each pack PNG: candidates =
   (level set ∪ sprite-bank) − CI-joined texnums, scored by
   (a) dims ratio within the observed 4×–128× scale envelope,
   (b) tile-rect coverage (the level's `(ul_s,ul_t,w,h)` draws of a
   candidate tile the PNG's dims are a consistent multiple of),
   (c) remaining count after elimination. Emit the
   candidates-per-PNG distribution + a straggler list.
   **Gate:** median ≤ ~3 and <10 % stragglers → B4. Median ≤ ~10 →
   B4 required. Else → B5 only (human-in-loop), coverage target resets.
   **MEASURED 2026-10-07 (D543) — gate fails, B5 for the geometric
   tier.** `tools_pc/texpack/ambiguity_report.py` (candidate pool per
   PNG: level bg set + sprite bank for Areas; sprite bank + model pool
   for global folders; class match `ciByRGBA`↔rice-CI; the D540
   4×–128× envelope learned from the 251 joined pairs as the exact
   pow2 set {4,8,16,32,64,128}×, 32×/64× dominating; joined = 256
   texnums with a pack PNG, derived from pack keys ∩ rice census CRCs).
   Result, ex-Hacks 1781 in-scope PNGs: **median 104 candidates/PNG**,
   tiers: 515 zero-cand (29 %) / 44 in 1–3 / 60 in 4–20 / 1162 >20
   (65 %). Zero tier ≈ the D542 in-exe prediction (`UI` 454/558 =
   Letters+Ammo fonts, `Effects` 40, `Areas` 21, `Objects` 9). Per the
   gate: B4 (content scorer) for the >20 tier, B5 (human) for 0/low;
   or reset the ceiling to the 104 auto/scorer-friendly PNGs.
   Evidence: `scratch/join_ambiguity.csv`.
5. **B4 — content scorer (only if B3 demands).** Downscale the vanilla
   decoded texture (CI: `rice_dumper`; non-CI: `rice_nonci`) to the
   pack's dims (same scale as the sibling CI pair in that level),
   compare to the pack PNG with a shape/luminance metric (downsampled
   SSIM / phash) — **not** colour-exact: 1964tech regenerated palettes
   (3/541 palcrc matches, D540), so hue differs by design. Argmax with
   a margin threshold; sub-threshold → B5.
   **DECIDED 2026-10-07 (maintainer): the scorer is an AI pipeline,
   not plain SSIM.** Stages: (1) geometric prefilter = the B3 candidate
   lists (`scratch/join_ambiguity.csv`); (2) **CLIP embedding rank** of
   the pack PNG against its candidates (top ~5) — local torch/CLIP,
   agent-vision fallback; (3) **auto-accept** on a margin threshold
   tuned on the 257 ground-truth pairs (measured precision reported);
   (4) **agent-vision judge** (contact sheets, top-5 + pack PNG) for the
   rest; (5) **human queue only for disagreements** (est. well under the
   plain-scorer's 200–400; the zero-cand 515 stay out of scope — in-exe
   fonts, D542/D543). Output `scratch/join_verdicts.csv` is the Phase-C
   join input. The Phase A size-ceiling fix runs as a parallel task.
   Full task brief: `scratch/B4-PROMPT.md` (gitignored).
   **BUILT + TUNED 2026-10-07 (D544) — scorer swapped on measured
   evidence, everything else per spec.** `tools_pc/texpack/content_scorer.py`
   (`rank`/`tune`/`verdicts`/`apply`): stage 2's CLIP rank was
   **measured and kept as A/B only** — on this pack's 255 in-scope GT
   pairs the plain structural beat it (rank-1 33 % vs 56 %; rank-≤5 60
   % vs 67 %): the HD-redrawn-vs-N64-dithered domain gap hurts a
   learned embedding, while a downscale-to-vanilla-dims, dither-blurred,
   per-channel NCC is invariant to the regenerated palettes (the D540
   hue problem). Stage 3: auto-accept margin tuned on the same GT pairs
   — 100 % precise down to t≈0.05; **t = 0.10 adopted** (97/255
   coverage, 100 % precise). Stage 4/5: `verdicts --vision` emits one
   contact sheet per vision-pending PNG + `answers.csv`;
   `apply <answers.csv>` merges picks (on-top-5 = vision verdict;
   "none"/off-list → human queue `scratch/join_review/queue.csv` +
   `queue/` sheets). Result @ t=0.10, 2045 PNGs: **189 auto /
   1341 vision-pending / 515 out-of-scope**; the 1341 sheets are the
   produced human-queue input (the session's stop point — judging them
   and the B5/Phase-C pass are the next tasks). Caches:
   `scratch/{clip_tex,clip_pack}_cache.npz`, `scratch/ncc_van_cache.pkl`.
6. **B5 — review viewer.** Side-by-side PPM/HTML of (vanilla texture,
   level screenshot crop, pack PNG) per straggler with a verdict CSV.
   Humans close the tail. The verdict table *is* the join output.

**Deliverable:** `scratch/join_report.md` — coverage %, per-folder
breakdown, straggler count, confidence tiers. That number is the real
ceiling; the ~1200 estimate stands until measured.

## Phase C — land the join (gate: per-level A/B + verify.sh)

1. `rice_pack_import.py` grows a join-table input (B3/B4/B5 output):
   emit `NNNN.png` for the non-CI texnums, running A2's alpha repair at
   authoring time (baked into the PNG; no port change for this pack).
2. Per-level in-engine A/B with the pack on (capture diffs against the
   vanilla run; the usual `tools_pc/sweep-captures` discipline — no
   bulk capture commits).
3. Packaging: the HD pack's art is community/Nintendo-derived content —
   we ship the tooling and the *generated* `data/texpacks/` authoring
   flow, not the pack itself (tree-hygiene rule 4). Document where to
   obtain it; optionally a PD-style community-pack installer page later.

## Risks, stated up front

- **Scale is variable (4×–128×, D540):** dims are a weak signal on
  their own; the join's real power is level-scoping + elimination +
  tile-rect consistency. If B3's median blows past ~10 candidates,
  content scoring over palette-regenerated art may still not
  discriminate — the honest outcome is a human-reviewed join at partial
  coverage, and the plan's gate says so.
- **Shared pool:** a texnum drawn at two levels has pack art in one
  folder; the join is identity-based so this is a tie-break problem,
  not a correctness one — but B2 must record the union, not per-level
  exclusivity.
- **Palette regeneration:** HD art is *different art*, not just
  hi-res vanilla. Content similarity scores accordingly lower; the
  margin threshold in B4 is tuned on the 257 known pairs (free
  labelled data) before touching unknowns.
- **Effort:** A ≈ 2–4 days (A4/A5 dominant), B ≈ 1–2 days of scripting,
  C ≈ 1–2 days assuming the gate passes.

## PD-port lessons already folded in (D541)

From `perfect-dark-dabs-mod` `CLAUDE-notes/texture-packs.md`: A1 =
their `gfx_pad_replacement()`; A2 = their `gfx_replacement_alpha()`
(identical I8 failure mode); A3 = their `bottomup.txt`/`ext_tex`;
A4 = their F8/F9/F10 keys; A5 = their worker/kept-store (we defer the
full worker). Their *key* layer (recomputing Rice CRCs over ROM bytes,
ingesting `.htc`/`.dat`) is why emulator packs work for PD and not for
our HD pack: PD's keys hash ROM bytes the port holds; this pack's keys
hash 1964tech's re-encoded build bytes (D540) — nothing to recompute
from. Same texnum-keyed architecture, different key domain.
