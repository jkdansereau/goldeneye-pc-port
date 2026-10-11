# TEXPACK-RICE-DRAW-PLAN — non-CI rice join via per-draw tile parameters

**STATUS 2026-10-06: superseded by D618 — do not run this plan.** The
measurements in D618 close the route: the tdb's `;WxH` are per-draw rects
(`440x1` ×301 cannot be N64 tile state — over tmem's 128-byte pitch), ~100
byte-domain variants score 0 hits, content-join does not discriminate, and a
rect key cannot be applied by the whole-texture `NNNN.png` format. Kept as
the design record.

Fresh-session task for ROADMAP #100, rice-pack stage, non-CI half. Companion
finding: D617 (below, in `findings.md`) — read that first; it carries the
solved facts and the dead ends. Work happens in the `feature/texpack`
worktree (`<repo>` below = that worktree root).

## Inputs (all local, none distributed)

| What | Where |
|---|---|
| ROM (US) | `data/ge007.ntsc-final.z64` |
| texnum table | `imagelist.u.csv` — rows `offset,size,path,0,1`; **texnum = row index** |
| Pack | `<pack>/GOLDENEYE/` — 2046 PNGs, `ge007.tdb` (35517 lines), `rt64.json` (5129) |
| GLideN64 source | `<ge>/gliden64/src/GLideNHQ/TxUtil.cpp` (RiceCRC32 + the call-site comment) |
| PD-dabs-mod (same engine family) | `<ge>/perfect-dark-dabs-mod/port/src/texpack.c` (`texpackRiceCrc`, `texpackSwizzle`, the scan call site) |
| Our decoders (already correct) | `tools_pc/texpack/rice_dumper.py` (`rice_hq`, `decode_zlib_ci`), `tools_pc/texpack/rice_nonci.py` (`decode_nonci_image`) |

## Solved — do not re-derive

1. **Hash function**: big-endian 32-bit reads, 4-bit rotate-carry CRC,
   per-row `wordHash` carried into the row-end XOR. That is `rice_hq` in
   `rice_dumper.py`. GLideN64's source reads `*(uint32*)` (LE) — that
   variant scores **0 hits**; PJ64's byte-swapped RDRAM makes the LE read
   equal our BE read, which is why BE is right. Do not "fix" this to LE.
2. **Byte domain**: the pool bytes as the ROM's texture loader leaves them
   (CI: `texAlignIndices` 8-aligned rows, `texSwapAltRowBytes` iff ctrl
   lod > 0). Verified: 256 CI hits.
3. **`ge007.tdb` is the emulator's full key list, not the pack's PNG list.**
   Join against tdb keys, not PNG filenames. Parse: strip the `GOLDENEYE#`
   prefix, cut at `;`, require the `_all` suffix for non-CI, strip it, split
   on `#` → `(crc, fmt, siz)`; hex is **upper-case** (case-sensitive greps
   miss). Non-CI = 3 fields; CI = 4 fields (`#$#fmt#siz#palCrc` lines have
   an empty first field). 2567 non-CI keys.
4. **The pack's 1491 non-CI PNGs are mostly added/HD content**
   (Effects/Explosion ×325, Smoke ×312, Gunbarrel ×299, UI letters,
   character hacks). Joining PNG filenames against vanilla textures scores
   0 — that is the trap, not a bug.
5. **The recipe is already right**: hashing the whole stored texture
   (decode dims, pool stride) against tdb keys yields 9 hits, and for
   those the tdb's `;WxH` equals the decode dims exactly. So stride
   formula, dims convention, fmt/siz mapping (`TEX_GBI_FMT`/`TEX_GBI_SIZ`)
   are confirmed.
6. **Why only 9**: the tdb holds ~2.7 keys per vanilla texture. GLideN64
   hashes **per draw tile**:
   `src = RDRAM + tileAddr + ul_t*bpl + ((ul_s<<siz)+1)>>1`,
   `RiceCRC32(src, tile.width, tile.height, fmt<<8|siz, bpl)` with
   `bpl = tile.width<<siz>>1` and `rowStride = tile.line<<3`. Most GE draws
   use a display-list `G_SETTILE` whose width/height/`ul_s`/`ul_t` differ
   from the stored texture (sub-rects, tiled draws, repeats). Brute-forcing
   `(w,h,offset)` over one texture's pool does **not** find its key — the
   parameters must come from the display lists, not from a search.

## The task

Produce, per texnum, the set of rice keys the emulator would generate for
its draws, then join the pack onto that map and emit `data/texpacks/<name>/NNNN.png`
through the existing D615/D616 importer.

### Step 1 — enumerate draw tile parameters from the ROM

Walk the game's geometry display lists and record, for every
`G_SETTLIMG`-established texture, each `G_SETTILE`/`G_SETTLIMG` state in force
at each `G_TEXRECT`/`G_TEXRECT32` draw:

```
(texnum, ul_s, ul_t, lr_s, lr_t, width, height, siz, fmt, line, tmem)
```

Notes:
- `G_SETTLIMG` carries addr/tmem/offset(s)/offset(t)/stride(s)/stride(t) —
  the tile state can also be set by `G_SETTILE` (which carries ul/lr/width/
  height/line/tmem). Both must be modelled; the emulator's `rdp.tiles[tile]`
  is the *last* tile setup before the draw.
- Display lists live in several places: model/`bg` room GDLs (compressed
  blobs), object/sprite GDLs, and the level `gdl` sections. Existing walkers
  to reuse: `tools_pc/d43_gdldump.py` (model GDL command streams),
  `tools_pc/bg_gdl_census.py` (bg room primary/secondary GDL walk, deflate
  framing documented in its header). `scripts/filelist.u.csv` gives ROM
  offsets for the file sections.
- Start with one level's GDLs and prove the pipeline on it before
  widening (the census tool already isolates per-room streams).

### Step 2 — hash each draw rect

For each record: `src = pool + ul_t*bpl + ((ul_s<<siz)+1)>>1`,
`bpl = width<<siz>>1`, `rowStride = line<<3`, then `rice_hq(src, width,
height, siz, rowStride)` — note `bpl` (the per-row word-walk extent) and
`rowStride` (the row advance) are **different** values for sub-rect draws;
`rice_hq` currently conflates them via its `stride` argument, so pass
`rowStride` as the stride and add the `bpl`-bounded inner loop if it isn't
already separate. Guard the GLideN64 edge case: when `bpl < 4` the inner
do-while still executes once at a negative `x` (reads before the row start)
— reproduce or skip deliberately, and say which.

### Step 3 — validate against the tdb before touching the pack

The tdb is the oracle. Expect the draw-tile key set to **cover the tdb's
2567 non-CI keys** (modulo textures the emulator never draws). Report
coverage as a fraction; a low fraction means the GDL walk is missing
sections, not that the hash is wrong. Cross-check the tdb's `;WxH` against
the `width×height` that produced each matched key — they must agree
exactly (they did for the 9 whole-texture hits).

### Step 4 — emit the pack

Feed the texnum→key map to `tools_pc/texpack/rice_pack_import.py` (D616) so
the pack's PNGs land as `data/texpacks/GoldenEye-007-HD/NNNN.png` for the
D615 runtime path. `data/` is gitignored — pack PNGs are game content and
stay out of the tree.

### Step 5 — verify in the port

Same ritual as D615: `./build-pc.sh ntsc-final`, then a level run with
`Video.TexturePack` set and `GE_QUITFRAME` + `GE_PCDUMP` A/B (vanilla vs
packed) at one frame stem — identical camera/HUD, HD detail on the packed
side. Record as a new `Dxx` in `findings.md` §F/§H and add the label to the
index (`tools_pc/gen_findings_index.py`).

## Traps already paid for (do not re-pay)

- PNG-filename join for non-CI = 0 hits (item 4 above).
- LE RiceCRC32 = 0 hits (item 1).
- fmt 6 (IA4) row alignment is 16-nibble like fmt 8 (I4):
  `((w+15)&0xFFF0)//2`, not `((w+7)&0xFF8)//2`.
- 16-bit format row stride in **pixels** is `(w+3)&0xFFC`.
- Pool strides: fmt 0/2 `((w+3)&0xFFC)*4`; fmt 1/3/4 `((w+3)&0xFFC)*2`;
  fmt 5/7 `(w+7)&0xFF8`; fmt 6/8 `((w+15)&0xFF0)//2`. These equal
  `texGetLineSizeInBytes(tex,0)*8` from `src/game/tex.c` (with the 32-bit
  doubling), i.e. the emulator's `line<<3`.
- No C compiler from the agent bash shell (TMP conversion; see AGENTS.md
  build-environment notes). This task is Python + ROM analysis only; the
  port-side verification needs `build-pc.sh` from a working shell.
- Do not modify `n64decomp/src/game/*` — this is tooling-only work.
