# XBLA level geometry in the PC port: Dam room spike (offline data route)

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
