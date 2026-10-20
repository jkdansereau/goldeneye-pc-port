# XBLA level geometry in the PC port: Dam room spike (offline data route)

## Status: RESUMED 2026-10-18 on `feat/xbla-mainline` (read this first)

The maintainer asked to fast-track XBLA HD on 2026-10-18. `proto/xbla-rooms` was merged with
`main` as `feat/xbla-mainline` (worktree `<repos>/gh-fullhist-wt-xblgame`), and D997 fixed what
the merge and the parked by-eye report turned up:
- the HD layer now finds the dump from `Mod.XblaDump` / `added-content/` (D950's importer gate had
  blocked the search);
- the character lists no longer abort at their own `G_SETBLENDCOLOR` (the 20x D146 0xf9);
- unusable bone influences are dropped as Dab drops them;
- two stock-path leaks are gated.
HD off is golden-identical (dam 0.338125, facility 0.198125). Regression B (Dam's between-gates
walls) is still open: the hidden-room, door-pass and culling leads are ruled out in D997, and the
next step is the by-eye toggles `GE_XBBD=0`, then `GE_XBPROPS=0`. The parked notes below still
describe the remaining parity work.

## Parked 2026-10-13 (history)

The XBLA / Dab parity work (sessions 1–7, D903–D949) is parked so that work can
go to v0.6.0 releases and GitHub issues. It stays experimental until the
remaining work below is finished.

**Where it lives.** It is all on `proto/xbla-rooms`, the only local XBLA branch
(Forgejo has the same tip). The one worktree is `<repos>/gh-fullhist-wt-xblgame`,
with a built exe in `build-pc/`. Every older task branch is on Forgejo under
`backup/xbla-2026-10-13/*`; all are ancestors of the tip. The gitignored notes
(parity map, plans, next-session prompts S5–S8, a HANDOFF snapshot) and the
scratch scripts are on the orphan Forgejo branch `backup/xbla-notes-2026-10-13`,
and the notes are also in the main checkout's `docs/dev/notes/`. The bulky,
ROM-derived files from the removed `wt-xblarooms` worktree are local only, at
`<repos>/ge-port-reference/xbla-parking-2026-10-13/`: the offline-emit pccg
reference that `xbroomdiff.py` diffs against, captures, the `mods/xblarooms`
build and the input recording.

**What is built.** HD level rooms on 23 of 24 XBLA level folders (all but
endofgamejungle) through the runtime route; HD props with materials,
glass and sphere maps, moving parts and monitor programmes; HD skies (Surface);
the eye-relative backdrop; and water motion. Settings: `[Mod] XblaHd`
(default 1 when a dump is found), `XblaDump`, and `XblaChars` (preview, default 0).
The maintainer saw Dam on 2026-10-13: "mostly good".

**Open regressions** (maintainer by-eye 2026-10-13; leads are in
`docs/dev/notes/PROMPT-NEXT-SESSION-XBLA-S8.md`, "MAINTAINER BY-EYE"):
1. HD character bodies explode or glitch (heads are fine). The run logged 20×
   `D146 unknown GBI opcode 0xf9 … ending DL` at one arena address. First
   suspect: D948.
2. Dam: walls and holes are missing between the two central gates, while the
   gates themselves render. First lead: the hidden-room rule (`xblvHidden`).
   Leaf-triangle counts also differed between two loads of the same level.

**Remaining parity work, in order:** section 6, first-person guns; character
polish (neck seams, translucent hair, Natalya's rig, the 1.3% scale gap);
section 4 leftovers (reflection pass, tinted pane); section 7, archive unpack
(LZMA SDK) and Community Edition. The by-eye list from session 7 is still owed
(S8 prompt).

**Before any of this reaches a release branch:**
- `Mod.XblaHd` must default to 0 and the F10 rows must be marked experimental
  or hidden.
- The 8 `src/game` files carry `#ifdef PORT` hooks (`bg.c`, `bgroomtrans.c`,
  `dyn.c`, `model.c`, `propobj.c`, `bgfog.c`, `lv.c`, `boss.c`; about 600
  lines). Each needs its Rule-2 entry checked; the XBLA pre-approval covers
  inert hooks only (D909 every-room gate sign-off still open).
- The golden comparison is owed for D940's stock-path call.
- The OPEN and PART rows for D903–D947 in `findings-index.csv` need closing out.

**How to resume.** Use the S8 prompt. Fix the two regressions first, then the
guns. Smoke runs need the dump; the HANDOFF gotcha applies: a stray
`GE_XBLADUMP=<placeholder>` silently turns the route off.

Tool: `tools_pc/xbla/xbla_rooms.py` (`analyze`, `emit`; numpy + PIL; all paths are arguments).
Nothing from the XBLA dump or the ROM is stored in the repo. No game-code or port-layer edit was needed.

## Method

1. **N64 side.** Parse the PC sidecar `bg/bg_dam_all_p.seg` (LE room table, then per-room vertex blobs, then
   primary/secondary DL blobs; each blob is `0x11 0x72` + raw deflate). Walk each room's DLs (`G_VTX` 0x04,
   `G_TRI4` 0xB1, texnum from the `0xC0` command) with `xbla_spatial.walk` -> world triangles per room.
2. **XBLA side.** Same rendergraph walk as `xbla_spatial`, plus per-vertex data: stride 24/32 vertex =
   f32 xyz @0, packed normal @12, **s16 UV pair @16 (units of 1/1024 repeat)**, colour = last 4 bytes (A,R,G,B).
   Dam is scale 1 with identity alignment, so XBLA `new\` coordinates are N64 world coordinates.
3. **Room assignment.** (a) majority room of the nearest agreeing (|n.n|>=0.7, <=3 units) N64 triangle over 4
   samples; (b) else smallest N64-room AABB containing the centroid; (c) else unassigned.
4. **Emit.** For a chosen room, all assigned XBLA triangles replace the room's primary DL; the secondary DL is
   dropped (choose rooms without one). Vertices are room-local s16 (world minus room position), 16-byte N64 `Vtx`
   (x,y,z,0,s,t,rgba). DL = the room's own original state header (othermode/combine/geometry words, taken from its
   old DL) + per texnum: original `0xC0` word + carrier texnum, then `G_VTX` batches of <=15 unique vertices and
   `G_TRI4`s. All room blobs after the table are repacked in the original order with fresh offsets (the loader derives
   blob sizes from neighbouring offsets), the modified seg is appended to a copy of `pccg.bin` and the manifest repointed.
   The unmodified loader draws it.
5. **Textures.** XBLA pictures have no N64 texnum, so each XBLA ordinal gets a **carrier texnum**: the coplanar-aware IoU
   spatial vote winner (`xbla_spatial.vote_all`) against all of N64 Dam; ordinals without a vote use the room's dominant
   texnum. The decoded XBLA image (raw, no orient flip needed) is written as `mods/<pack>/textures/<texnum>.png` and
   selected with `Video.TexturePack = <pack>`. UVs are rescaled to texels*32 of the **N64 carrier's** dimensions (read from
   the ROM texture header), after subtracting the per-triangle integer repeat so the s16 range holds (+-1023 texels).

## Result (Dam, `-level_33`)

Rooms **1** (the cliff/ledge room at the start, pos 3536,850,-693) and **2** converted.

| room | XBLA tris (N64 had) | verts | textures | dropped (UV/pos overflow) |
|---|---|---|---|---|
| 1 | 809 (25) | 1683 | 2 | 0 |
| 2 | 88 (35) | 185 | 3 | 0 |

Carrier textures written: 949 (1024x958, ord 16), 948 (1024x1024, ord 46), 287 (512x512, ord 17); 2 ordinal conflicts
(share a carrier texnum, loser draws the winner's picture).

Smoke: `GE_QUITFRAME=900 GE_PCDUMP=600-900:150 ./ge007.x86_64.exe -level_33`, vanilla vs modded, same command.
Frames (local, not committed): vanilla `scratch_out/van/ppm/frame_000{600,750}.ppm`, modded `build-pc/ppm/frame_000{600,750}.ppm`
(worktree `gh-fullhist-wt-xblarooms`), side-by-side `scratch_out/cmp_750.png`.
**Rendered**: the right-hand cliff wall (room 1) shows the remastered rock with its colour (snow/blue-grey) texture and
the remodelled surface, correctly UV-mapped and oriented, no gaps or cracks against neighbouring N64 rooms; the left cliffs
change colour too because other N64 rooms use the same carrier texnums (pack replacement is global per texnum). The bridge
railing sits slightly off the new wall (XBLA geometry differs from N64 there; collision is still N64). No crash, texpack decoded
both PNGs.

## Per-room assignment (all XBLA `new\` Dam, 90444 triangles)

Nearest-N64-triangle 17829, AABB containment 45124, **unassigned 27491** (outside all N64 room boxes: extra terrain, the
remodelled far geometry). Largest assigned counts: room 29 7118, 53 4607, 54 4669, 55 4272, 132 3655, 119 4080, 28 3704, 72/75/78 ~3000,
111 2867, 122 2348. Rooms 3,4,6-13,36-50 receive almost nothing (the XBLA triangles near them were claimed by neighbours). Full
table: run `analyze`.

## Blockers / caveats

- **Portals/visibility**: stay N64. A replaced room is drawn when its N64 portal says so; XBLA geometry poking outside the old
  room box can be culled with it or drawn late. 27k unassigned triangles (distant terrain) have no room to live in; a full port
  needs them folded into the nearest visible room.
- **Collision/stan stays N64**: walls and floors that moved no longer match what you see (railing offset above).
- **Lighting**: N64 vertex colours are baked light; XBLA colours (last 4 bytes) look usable but XBLA also uses a lightmap/second UV
  set and normals that the N64 pipeline cannot use; scenes read darker. Needs a per-room tint/brighten or recomputing vertex colours.
- **UV range**: s16 texels*32 limits a triangle to ~1023 texels of one texture; solved by per-triangle repeat offset, zero drops here,
  but large terrain triangles with 1024-px N64 carriers could exceed it (would need tessellation; the D227/D176a lesson).
- **Texture budget / carriers**: no free texnum slots in the table (the loader reads the N64 Textures table); carriers collide
  (ordinals sharing a texnum, and replacement hits every N64 room using it). All-Dam needs ~68 ordinals -> either remap to unused
  texnum slots (needs the N64 texture table extended = a data-side change) or carve per-room `fingerprint`/per-level override packs.
  N64 carrier format (CI/IA) matters: UV scale uses its dimensions; non-square aspect mismatches are handled by UV scale only.
- **Render state**: one render mode per room (taken from its old DL); alpha-tested/transparent XBLA materials (grates, glass, grass
  decals) would draw opaque. Secondary (xlu) DL is dropped.
- **Dynamic/animated textures, room BBs (`bgRoomCalcBB`) and size hints** recompute from the data and worked here.
- Game-code change required: **none** for this spike.

## Effort estimate

- All of Dam: ~2-3 days: fold unassigned terrain into rooms (portal graph/frustum), split xlu/alpha materials into the secondary DL by
  material, per-room colour tuning, unique carrier strategy, tessellate large UV spans, 1964/visual checks on every room.
- All levels: the same method needs per-level frame (scale from `xbla_levels.csv`, already known for 18 levels), room tables from each
  sidecar seg, carrier map from `xbla_map.csv`; ~1-2 days per level after tooling is generalised (~1 week of tooling) -> roughly 4-6 weeks.
  Props/guns/characters are a separate (model sidecar) track.

## Confidence

High (0.85) that the data route works for opaque level geometry (it renders). Medium-low (0.5) on a full-level result without a
texnum-slot solution and portal/visibility handling. Lighting fidelity is unassessed.

## Session 2026-10-11 (Claude session 84d82d49 resume) — state, decisions, how to resume

**Halted by user after a PC crash; everything below is preserved on this branch
(`proto/xbla-rooms`) plus regenerable data in `scratch_out/` (untracked, local).**

### State

- Spike (D901, label reserved — register in `findings.md` when this lands): rooms 1+2 converted via the spike path (shared texnums, 2
  collisions); A/B frames in `scratch_out/van/` (`cmp_600.png`, `cmp_750.png`).
- **`xbla_rooms.py` rewritten** (committed in this wrap-up) implementing the
  brief's fix items a–d:
  - **(a) unique slots + zero cross-room disturbance.** Each XBLA texture
    ordinal draws through its own texnum taken from a census of the vanilla
    table: a slot is eligible only if it is *referenced by no bg DL of any
    level* (scanned from the pccg), *not in the converted level's own bg or
    model texnum sets* (models captured with `GE_TEXNUMDUMP=1` — per-level
    logs in `scratch_out/tn_<Level>.log`; only Dam's, `tn_Dam.log`, 886
    lines, is needed), and its dummy is safe under fix-1's transparency
    rules (`slot_dummy_ok`: zlib-CI only if a transparent palette entry is
    actually sampled; no I/IA/RGBA16-with-alpha dummies). Per-level override
    dir `<pack>/textures/33/<slot>.png` means other levels never see XBLA
    art even for shared slots (no flat file -> they keep vanilla).
  - Ordinals co-occurring in a room are graph-coloured to distinct slots;
    non-co-occurring ones may share (first-fit; census gives 145 free slots,
    68 ordinals — collisions are not expected).
  - **(b) all geometry assigned:** `analyze` gained method 3 (nearest room
    box). Result: 90,444 XBLA tris -> 18,705 nearest-tri / 44,657 AABB /
    27,082 room-box / **0 unassigned**; 110 of 136 rooms receive geometry
    (26 rooms with no XBLA counterpart keep the N64 art).
  - **(c) alpha:** DLs split into opaque + alpha groups; the alpha group
    switches othermode with ALPHACMP set (bit 0x400) and the room's own
    alpha ref (default 0x80). Verified the runtime's dummy-format fallback
    behaviour first (`gfx_pc.cpp` `otherModeTestAlpha` + `resolvePackedTex`):
    cutouts need the alpha-bit format, which `slot_dummy_ok` enforces.
  - **(d) brightness:** per-room per-channel gain `clamp(mean(N64)/mean(XBLA),
    0.4, 1.8)` applied to XBLA vertex colours; XBLA's palette/ambient model
    is fundamentally brighter and more even than N64's, so the match is an
    approximation — judge it visually.
- Pack `mods/xblarooms` is active (`TexturePack = xblarooms` in
  `build-pc/data/ge007.ini`); the 175-texture pack is merged upstream.

### Known defects at halt time (first things next session must do)

1. **`emit` dry-run crashes:** `AttributeError: 'int' object has no attribute
   'files'` in `x360tex.read_textures(c)` (`c` is the 5th value returned by
   `xbla_mesh`, line ~159). Expected type is `Caff`; reproduce with
   `python3 tools_pc/xbla/xbla_rooms.py emit --pccg build-pc/data/pccg-ntsc-final
   --dump <repos>/ge-port-reference/Goldeneye-XBLA-dump/Bean/files
   --assign scratch_out/dam_assign.npz --slots scratch_out/slots_dry.csv
   --rooms 1,2 --stage 33 --out scratch_out/pccg_dry --pack scratch_out/pack_dry`
   and `pdb` the return.
2. The group loop in `emit_room` was fixed (iterated `(ord, indices)` tuples
   as index lists) — that fix is in the committed file.
3. Census output for the run: `scratch_out/slots_dry.csv` = 145 slots
   (excludes Dam bg refs only; the final emit should exclude
   `scratch_out/tn_Dam.log` model texnums too — rerun `census` with
   `--texnumd scratch_out/tn_Dam.log` first).

### Resume (exact order)

```
cd <worktree>; python3 tools_pc/xbla/xbla_rooms.py census \
  --pccg build-pc/data/pccg-ntsc-final --imagelist imagelist.u.csv \
  --rom build-pc/data/ge007.ntsc-final.z64 --texnumd scratch_out/tn_Dam.log \
  --out scratch_out/slots_final.csv
python3 tools_pc/xbla/xbla_rooms.py emit \
  --pccg build-pc/data/pccg-ntsc-final \
  --dump <repos>/ge-port-reference/Goldeneye-XBLA-dump/Bean/files \
  --assign scratch_out/dam_assign.npz --slots scratch_out/slots_final.csv \
  --rooms all --stage 33 --out scratch_out/pccg_out --pack mods/xblarooms
cp scratch_out/pccg_out/* build-pc/data/pccg-ntsc-final/   # pccg-spike-backup/ holds the old state
```
Then A/B frames: run vanilla (`scratch_out/pccg-vanilla`) vs XBLA with
`GE_PCDUMP=600-900:150 -level_33` plus a turn/walk `GE_INPUTSCRIPT`; no
vision is available on the machine's current model — the user eyeballs the
PNGs, this tooling reports only stats/logs.

### Environment gotchas hit this session

- **Never create a `data/` dir at the repo root**: the game (and any
  headless capture) resolves `data/` relative to CWD, so a root `data/`
  (e.g. a ROM copy for `texdecode`) shadows `build-pc/data/` and the sidecar
  reader crashes in `load_bg_file` (ROM-layout read as sidecar layout).
  ROMs for decoding belong under `scratch_out/` or an argument path.
- **Kill the game by image name, not PID**, from MSYS bash:
  `taskkill //F //IM ge007.x86_64.exe` — `$!` is an MSYS pid, not the
  Windows one (`level_sweep.sh` does it this way).
- `python` on this box is native Windows (3.14): pass `C:/...`-style paths
  in tool arguments (POSIX `/c/...` forms are not resolved by it); bash is
  fine either way.

### Machine crash (environment, not game code)

Two `0x00000119` bugchecks (yesterday 20:30 and 13:34 today, the latter
while `ge007.x86_64.exe` was rendering the Dam level): NVIDIA NVRM driver
bugcheck code on the RTX 5090 (driver 32.0.16.1692); minidumps at
`C:\Windows\Minidumps\101026-*.dmp` / `101126-15796-01.dmp`. The box also
carries an AMD iGPU and a Parsec virtual display adapter — the user should
update/roll back the NVIDIA driver and/or disable the virtual displays
before long rendering sessions. No game-code involvement (the exe is a
plain D3D11 client).

## Session 2026-10-11 (second pass) — first playable Dam, defects narrowed

Branch `proto/xbla-rooms`, commits `ee3e75b9`..`84178b74`. Dam loads and
plays with 114/136 rooms on XBLA geometry (the other 22 have no XBLA tris).
Maintainer play-tested each step; no vision on the agent side.

### Fixed (cause -> fix)

| Symptom | Cause | Fix |
|---|---|---|
| `emit` AttributeError | slot-colouring loop reused `c`, shadowing the Caff handle | renamed counter |
| ~half the walls see-through | ordinals sharing a slot were skipped from `texinfo`, so 44,416 tris dropped | one texnum per ordinal when the census has room (106 free >= 68) |
| crash in `die_blood_image_routine` | room 92 grew to 55,800 verts; overran the `-ma275` room pool | `--maxverts` budget + `GE_ROOMPOOL` test hook raised to 16x (see below) |
| view-dependent geometry dropout | ~30% of tris placed by AABB / nearest-box guesses into the wrong room | method 2 = majority room of nearest N64 surface points (KD-tree, needs `scipy`) |
| dam wall + mountains always missing | rooms 29/35 over the 9000-vert cap were kept N64, discarding their XBLA tris | `--maxverts 40000` with `GE_ROOMPOOL=12` |
| faces invisible from one side | N64 rooms set `G_CULL_BACK`; XBLA winding is mixed (~20% opposite) | emit `G_CLEARGEOMETRYMODE` CULL_FRONT|BACK after the head |
| textures "corrupt" at fixed spots | `0xC0` type 2 = MIPMAP: lower mips built from slot placeholder data | force `TEXTURETYPE_TILE` (3) |
| lighting flips to fullbright across rooms | head stripped every `0xBA` (othermode-H): state leaked from the previous room | keep them; `ba001001` TEXTLOD forced to TILE |
| tris dropped for s/t overflow | s10.5 range ~1 repeat of a 1024 texture | centre s/t per tri; split overflowing tris (depth 4) — 229 -> 94 |

Ruled out with data: winding flip (80% same-facing), XBLA draw-call room
purity (25%), texture-address collisions (68/68 unique, `GE_TEXNUMDUMP`),
duplicate layers (76 tris), texture-pool exhaustion (`GE_D85TEX`: 0
pool-full), room alloc failure (`GE_D104`: 0 FAIL in 253 loads; sizes
deterministic across reloads).

### Room memory

XBLA Dam unpacks to ~3.1 MB of room data vs 407 KB on the N64 (largest room
507 KB vs 29 KB). `-ma275` x 12 = 3.38 MB fits; x16 starves `zbufAllocate`
(black screen, main thread spinning in `mempAllocBytesInBankRaw`). The env
cap in `port/src/video.c` `portRoomPoolScale` was raised 2.5 -> 16 for the
override only (computed path unchanged). A shipping version needs a
per-level budget from the mod (rommod `memstrings` already supports `-ma`)
and smaller rooms (verts/tri is ~2; the 15-vertex batcher dedupes poorly).

### Open (next session, in order)

1. **Zero dropped triangles** (maintainer requirement). 94 remain: span
   still too big after 4 splits (`split_fit` skips spans > 16x the limit).
   Inspect those tris' UVs — likely a second UV set / garbage — before
   deciding split vs clamp vs per-tri texture rescale.
2. **Instanced XBLA meshes are not extracted**: `xbla_mesh` only takes
   draws with `inst < 0`. Repeated rock/mountain chunks, tower sections and
   trees are probably instanced — prime suspect for the remaining
   see-through mountain / tower-side spots and the untextured,
   see-through tree trunks.
3. Alpha cutouts: `G_AC_THRESHOLD` alone hid all foliage (room combiner
   alpha is not TEXEL0); reverted to the old junk `-H` write the maintainer
   saw render. Needs a proper cutout combiner + render mode.
4. Props still show N64 textures (maintainer, 2026-10-11): the big gate by
   Bond's spawn and the truck gate with the buttons. Those are props/models,
   not bg rooms, so this converter never touches them. They need the XBLA
   texture importer (`feat/xbla-import`, on `release/v0.7.0`, not merged
   into this branch) or a Dab-style XBLA model path. First step: merge
   `release/v0.7.0` into the prototype and see what the importer covers.
5. Lighting: XBLA vertex colours scaled per room toward the N64 mean;
   looks off by design. After geometry is solid.

### Run it

```
<repos>/gh-fullhist-wt-xblarooms/build-pc$ GE_ROOMPOOL=12 ./ge007.x86_64.exe
```
Emit as in the resume block above plus `--maxverts 40000`, then copy
`scratch_out/pccg_tmp/*` -> `build-pc/data/pccg-ntsc-final/` and
`scratch_out/pack_tmp/textures/33` -> `build-pc/mods/xblarooms/textures/`
(the game reads `build-pc/mods`, not the worktree-root `mods/`). Wipe the
pack's `33/` before copying — stale slot PNGs replace real textures.

## Session 2026-10-11 (third pass) — zero drops, Dab parity, water, 16 MB DRAM

Branch `proto/xbla-rooms`, commits `c509fc44`..`06cb2d9a` (local only). The
reference for every format decision is now Dab's `perfect-dark-dabs-mod`
(`CLAUDE-notes/ge-bean.md`, `port/src/gebeanstage.c`, `gebean.c`, `xblatex.c`):
match his code, don't re-derive. Gap inventory against it (40 rows,
citations spot-checked 5/5): `docs/dev/notes/DAB-XBLA-GAP-INVENTORY.md`
(worktree-local, gitignored).

### Fixed (cause -> fix)

| Symptom | Cause | Fix (commit) |
|---|---|---|
| 94 tris dropped (`drop_st`) | s/t centred on `floor(mean)`: tris straddling a whole repeat landed at ~1.0 repeat (overflow); UVs were ordinary | centre on the rounded span midpoint (`c509fc44`) |
| see-through mountain / tower spots | XBLA's bg has no surface for the N64 backdrop cards (texnums 948/949) or the N64 water (1511); converting a room deleted them | hybrid rooms: keep N64 tris < 50% covered within 30 units by any XBLA tri; N64 vertex blob leads (`9729b5ae`) |
| (not a cause) instanced meshes | Dam's stream has no 0x21/0x25 records | ruled out |
| foliage black backgrounds | the alpha group's "alpha" write was an othermode-H word (did nothing); room combiner alpha is SHADE | TEX_EDGE render mode (CVG_X_ALPHA) + TEXEL0 alpha in the combiner (`2b4d3022`) |
| textures 8x magnified ("low res"), bare pine trunks, wrong mountain repeats | level UV scale is per level, only written as a float literal in the level's `.gpu` shaders: Dam 1/128, not 1/1024 (Dab, ge-bean.md 2026-09-21); s/t were also in XBLA texels while fast3d divides by the slot dummy's tile | `levels` census + per-level scale (`b6f7d8cc`; shader == Dab's table on all 24 levels); s/t in stand-in texels (`7d95e6d2`); Dab's 32x32 stand-ins only + `clampCutouts` (`5de52c17`) |
| room set 3.49 MB > budget at 1/128 | per-tri s/t centring gave shared corners different keys | centre per G_VTX batch (`a4c6a93c`; Dab's batch shift) |
| no XBLA water | stride 36 is water, not instancing (Dab) | decode stride 36, place in the N64 water room, draw on texnum 1511 (tex.c water motion kept), picture as `<stage>/1511.png` (`ead987d6`) |
| room set 3.9 MB with water; `GE_ROOMPOOL=16` starved `zbufAllocate` | stage bank is carved from the fixed 8 MB emulated DRAM | 16 MB DRAM mapped; `GE_BIGDRAM=1` moves the dyn vtx pool + heap end to +0xF00000 (stage bank +8 MB); default layout unchanged; 8 MB physical-address bounds in fast3d `seg_addr`, libultra DMA check, `port_addr` fixed (`03afe14f`; needs a Dxx finding before it leaves the prototype) |
| R/B swapped on every XBLA vertex colour | Bean stores A B G R (Dab `beanColour`) | (`b1c88792`) |
| no offline gate | — | `verify` subcommand (`06cb2d9a`) |

Maintainer by-eye: water "looks pretty good, a bit jittery"; foliage/scale
verdict deferred to Dab parity (now matched). Emit now needs
`--rom <rom> --imagelist imagelist.u.csv` (slot dummy sizes).

### State (Dam)

114/136 rooms XBLA, 455 -> 380 N64 tris kept (water now covers N64 water),
110,468 XBLA tris incl. 20,000 water, **0 dropped**, room set 3.917 MB
unpacked (largest room 35: 1.2 MB), 68 pictures on 32x32 slots, 8 clamped
cut-outs. `verify` PASS.

### Open (next session; see the gap inventory's Top 10)

1. Backdrops: Dab's "sky tear" came from kept N64 backdrop rooms with no Bean
   surface — exactly what hybrid rooms keep (the N64 948/949 cards clash
   with HD). Design call before code.
2. Blended/translucent pass (0x1a/0x15 records, `triFades` blend half),
   decals (`markDecals`, `DECAL_LIFT`), black-ground lettering keying,
   Dab's alpha rule (opaque >= 0xF0, "soft" class), cut-out colour bleed.
3. Props (gate/tunnel/chain doors, truck): Dab replaces whole models; the
   texnum importer cannot follow atlases.
4. Water jitter (likely tex.c water step vs frame interpolation; compare 1964).
5. `GE_BIGDRAM` -> per-level automatic budget (M0 of the stage-route plan).

### Run it

```
cd <repos>/gh-fullhist-wt-xblarooms
python tools_pc/xbla/xbla_rooms.py emit --pccg scratch_out/pccg-vanilla \
  --dump <repos>/ge-port-reference/Goldeneye-XBLA-dump/Bean/files \
  --assign scratch_out/dam_assign.npz --slots scratch_out/slots_final.csv \
  --rom build-pc/data/ge007.ntsc-final.z64 --imagelist imagelist.u.csv \
  --rooms all --stage 33 --out scratch_out/pccg_tmp --pack scratch_out/pack_tmp \
  --maxverts 100000 > scratch_out/emit.log
python tools_pc/xbla/xbla_rooms.py verify --pccg scratch_out/pccg_tmp --log scratch_out/emit.log
# install: wipe build-pc/mods/xblarooms/textures/33, copy scratch_out/pack_tmp/textures/33
# there, copy scratch_out/pccg_tmp/* to build-pc/data/pccg-ntsc-final/
cd build-pc; GE_BIGDRAM=1 GE_ROOMPOOL=24 ./ge007.x86_64.exe     # headless: + GE_QUITFRAME=600 -level_33
```
Wipe `scratch_out/pack_tmp/textures/33` before each emit (stale slot PNGs).

## Session 2026-10-12 — Dab texture fixes, room-pool cap

- Dab `beanBleedCutout` + `beanKeyStencil`/`beanTexBlendedOnly` ported to
  `tools_pc/xbla/xbla_rooms/texfix.py` (called from `emit.py`'s picture loop).
  Dam: bled cut-outs ordinals 52/53/55; keyed lettering ordinal 72 (likely
  CTON). "Blended only" approximated as every placed tri of the ordinal
  fading (vertex alpha < 0xF0): no per-draw material blend state yet.
- Gate fix: with the backdrop + D909 every-room gate the Dam room set no
  longer fits 16x Dam's authored pool. Rooms 7 and 26-30 FAILed to load every
  frame (3606 `D104 ... FAIL` in 600 frames, undrawn). `GE_ROOMPOOL` cap
  raised 16 -> 32 (still STAGE-bank clamped in boss.c); **run with
  `GE_ROOMPOOL=24`**: 0 FAIL, rc 0. Stock `-level_09` smoke clean.
- Findings D901-D908 + D911 (16 MB DRAM, 03afe14f) written.

### 2026-10-12 later — room state inheritance (blue x-ray + white walls)

Both spawn artefacts were one bug class: XBLA groups inherited the N64 room's
head state. Rooms 5/19/22/23/35 carry `0x0c182048` (no Z_CMP/Z_UPD; N64 far
scenery painted first), so their XBLA mountains drew over near terrain; room
134's head is untextured (`FC FFFE7838 1FFCFFFC`, shade only), so its XBLA
cliff, bridge-side wall and trees drew flat vertex-colour white. Fix = Dab's
constants, emitted explicitly after the head: render mode `0x0c182078`
(gebeanstage.c:1400) and combiner `0xfc26a004 0x1ffc93fc` (:1380). Found by
bisection: `GE_DETERM` + `GE_PCDUMP` frame scores over gate-added room ranges
(blue) and `emit --rooms` subsets (white). Also: vertex-colour gain now 1
(Dab), old N64-mean gain behind `--n64gain` (it clamped at 1.8 and saturated
snow). Rule for later rooms/levels: never inherit N64 room state into XBLA
groups; set every state word Dab sets.
- Head-state audit (all Dam rooms' head words tabulated): also canonical now
  the texture word (rooms 119/134 had `c00bfc00` = shift s/t 15, x2 scale)
  and TEXTDETAIL (room 119 `ba001102 00040000`). Cycle-1 combiner is TEXEL0
  only (Dab's word is GE's mip blend; fast3d's LOD_FRACTION made XBLA draw
  tile 1 = the slot dummy's mip). Remaining head variants (BB levels) are
  inert under TEXEL0-only.

### 2026-10-12 wrap — state + where to start next session

Branch `proto/xbla-rooms` @ HEAD (local). Run: `GE_BIGDRAM=1 GE_ROOMPOOL=24`.
Fixed today (verified by frame dumps + maintainer): blue x-ray (room depth
mode), white walls/bridge (room combiner), textures changing size (TEXEL1/mip),
over-bright snow (gain=1). Backdrop off by default (`GE_XBBD=1`).

**Still broken (maintainer 10-12, "looks pretty rough"):**
1. Mountains don't line up: triangle patchwork of differently scaled/offset
   texture on distant mountains. NOT z-fighting (source mesh has only 263 true
   overlaps), NOT far-plane precision (`GE_XBNOFAR=1` no change), NOT
   rooms 119/134 shift alone.
2. Sky-gradient triangle cutting over the level at the first bridges
   (intermittent). NOT far raise, NOT backdrop, NOT water.
3. White spot on the ground by the tower (decal area).
4. Water jitter (low priority).

**Next session: stop visual passes.** Re-read Dab's pipeline end to end
(`gebean.c` level path ~11220-11320, `gebeanstage.c` writeLeaf/batch/UV
~1280-1520, `xblatex.c` bind) and diff it stage by stage against
`tools_pc/xbla/xbla_rooms/{mesh,emit}.py`: UV scale + batch shift + flip
math, stand-in tile size vs our slot dummy tile (32x32? mask/shift of the
dummy's own G_SETTILE in the ROM — fast3d samples by the *dummy's* tile, the
pack only swaps pixels), vertex format/order, clipping. Strong suspects for
#1: our s/t unit vs the dummy tile's real size/mask (`slot_dims`), `--flipv`
using per-tri floor instead of the batch offset, split_fit seams. Then write
a fix plan with checkable offline asserts (decode a room DL back to UVs and
compare with XBLA UVs mod 1) before any game run. Long-term (plan Phase 1/4):
Dab's runtime stage route replaces this offline path.

### 2026-10-12 (next session) — mountain patchwork: code-level root cause + fix plan

No game run; derived from code. **Cause (high confidence on mechanism,
exact row counts UNVERIFIED at runtime):**

1. GE's `texGetDepthAndSize` (`src/game/tex.c:330`) sizes the LOADBLOCK over
   every LOD (`maxlod`). 63 of our 68 slot dummies carry a 6-level auto mip
   chain (43 CI8, 20 CI4; 5 have none).
2. fast3d's tri path normalises v by `tex_height = orig_size_bytes / line`
   (`gfx_pc.cpp:3772`). The RC2 clip that trims that back to the SETTILESIZE
   base height (`gfx_pc.cpp:1341`) only runs when `rdp.tex_lod` is set, and
   emit forces G_TL_TILE, so XBLA slots keep the chain height: ~43 rows (CI8),
   ~47 (CI4), 32 (no-mip) instead of the 32 emit assumes.
3. emit re-centres s/t by whole repeats per G_VTX batch. With repeat (32) !=
   normaliser (43/47) every integer offset is a different phase of the HD
   picture, and the v scale differs by dummy class -> neighbouring batches /
   ordinals show offset + differently scaled texture = the triangle patchwork.
   Consistent with z-fight / far-plane / backdrop all ruled out.

**Fix plan:**
- F1 (port, fast3d, no Rule-2): extend the RC2 base-height clip to loads whose
  texture has a pack replacement (the pack image is the base level; the mip
  bytes are meaningless). Pack-off rendering byte-identical by construction.
- F2 (tool, offline assert): `verify` computes each used slot's GE load rows
  (tex.c size rules) and reports which would mis-normalise without F1; plus
  the planned DL->UV decode vs XBLA UV mod 1 check.
- F3 (check): one headless GE_QUITFRAME run with a GE_XBDBG print of
  tex_width/tex_height for slot texnums (log only, no visual pass).
- Alternative rejected: picking only no-mip 32x32 dummies (Dab's stand-ins
  have no mips) — only 5 exist, 68 needed.

## 2026-10-20 additions (D1013-D1018; findings carry the detail)

- **Dump from a `.7z` (D1015):** `Mod.XblaDump` may name the release's `.7z`; one in `added-content/` that holds `files/new/char/` is found without being named. Unpacked once into `data/xbla-cache/<name>/` (stamped with size + time), then read as a folder.
- **Dev switches added** (all inert unset; each ported Dab feature has its own off switch so a visual pass can A/B it): `GE_XBNOFILL`, `GE_XBNOSMOOTH` (B1 neck, D1016); `GE_XBNOGLASSFADE`, `GE_XBNOTINT` (C2 panes, D1017); `GE_XBNOREFL` (C1 gas tank reflection, D1018). Probes: `GE_XBCHRCENSUS=1` (characters the game flags on screen vs drawn, any mode: first stop for "invisible in HD"), `GE_XBFLASHLOG=1` (gun flash scan), `GE_XBPICSTATS=1` (per-picture area/height), `GE_XBROOMLOG=1` (more lines), `GE_XBCHRRIG=1` (neck probe).
- **`src/game` hooks added** (XBLA pre-approval, inert off an XBLA stage or without the lists): `bg.c` `bgOrderPortal` orients portals by GoldenEye's room-box centres (D1014); `model.c` draws the pane list, far-grey list and reflection list after a prop's HD list (D1017, D1018).
- **Renderer:** `G_ADDITIVE_EXT` and `SHADER_OPT_FOG_FADE` (port/fast3d, D1018).
