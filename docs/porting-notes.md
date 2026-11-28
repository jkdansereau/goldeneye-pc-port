---
title: Porting Notes
description: A field guide to the recurring N64-to-PC bug classes hit while running unmodified big-endian game code on a 64-bit host, each with its symptom and fix.
---

## Porting notes: recurring N64→PC bug classes

A field guide to the bug classes that keep recurring when running big-endian
32-bit N64 game code, unmodified, on a little-endian 64-bit host. Terse by
design; each entry compresses a full investigation to a symptom, a fix, and a
grep heuristic for finding siblings. Each entry cites a `Dxx` label; the full
evidence and fix for that instance live in
[`dev/findings.md`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/findings.md)
under the same label. Skim the section headers; read the classes relevant to
the task at hand.

If you are debugging a crash in this port, read this first; the odds are
good that you are looking at one of these.

## Contents

- [A. Pointer-width struct growth (32→64); the dominant class](#a-pointer-width-struct-growth-3264-the-dominant-class)
- [B. 16-byte PC `Gfx` / `Vtx` vs 8-byte N64](#b-16-byte-pc-gfx--vtx-vs-8-byte-n64)
- [C. Big-endian rodata / ROM data read on little-endian PC](#c-big-endian-rodata--rom-data-read-on-little-endian-pc)
- [C2. Port-layer / SDL shims](#c2-port-layer--sdl-shims)
- [D. N64 hardware idioms fast3d does not emulate](#d-n64-hardware-idioms-fast3d-does-not-emulate)
- [D2. The HUD/model "X-mirror"; RESOLVED](#d2-the-hudmodel-x-mirror-d114d116-resolved-it-was-an-upside-down-capture)
- [D3. GCC/mingw makes an all-non-negative `enum` UNSIGNED](#d3-gccmingw-makes-an-all-non-negative-enum-unsigned)
- [D4. N64 "interrupts off" must be a real lock on PC](#d4-n64-interrupts-off-is-not-free-on-pc-it-must-be-a-real-lock)
- [D5. Loop bounds that assume linker adjacency of two globals](#d5-loop-bounds-that-assume-linker-adjacency-of-two-file-scope-globals)
- [D12. Collapsing an LOD binding to tile 0 breaks a DETAIL binding](#d12-collapse-an-lod-binding-to-tile-0-is-wrong-for-a-two-texture-detail-binding-d236)
- [D13. Per-render accumulation is not associative (1 vs 2–3 ticks/frame)](#d13-per-render-accumulation-is-not-associative-the-ports-1-tickframe-can-reach-states-the-n64s-23-ticksframe-never-did-d329)
- [E. Process / method notes](#e-process--method-notes)

## A. Pointer-width struct growth (32→64): the dominant class

A decomp struct with pointer fields, or one pun-allocated into a fixed
N64-sized hole / hardcoded byte count, is **larger on x86-64**. Reading it
from ROM bytes misaligns; allocating it N64-sized overruns adjacent
state.

- Symptom: garbage pointer deref, corrupted neighbor field, delayed
  fault far from the cause.
- Fix: store embedded ROM addresses as `u32`, cast at use site (PD ground
  truth); or give real inline storage / `sizeof()`-based alloc under
  `#ifdef PORT`.
- Instances: D53.2 (ModelSlot pun), D56 (watch Model raw offsets), D57
  (rwdata record count), D67 (image_entry), D79 (bg_room_data), D98
  (struct player alloc), D100 (player.model inline Model), D101/D102
  (ModelNode*/weapon Model puns), D115 (gunfire THROW* raw offsets),
  D140 (watch Model punned into a `struct player` field-run: PC
  `sizeof(struct Model)` grows so the "fields" that aliased `.render_pos` /
  `.scale` / `.animframe1` on N64 no longer overlap → NULL `render_pos` →
  pause-menu crash; fix = real inline `struct Model` + pool, redirect the
  named reads to the member; same as D100/D102),
  D119 (`weapons_held[]->chr` punned as `ChrRecord*` to read
  `.act_*.attack_item`; aliased `WeaponObjRecord.weaponnum` at 0x80 on
  N64 via act-union@0x2C+84; act union moves to ~0x38 on PC).

**A1. Raw-byte or mistyped aliases into a union/struct whose true field
shifted because a sibling member widened; the silent variant.** The nastiest
members of this class do not crash: a literal byte
index into a union that overlays pointer-bearing structs still *reads*, it
just reads the wrong byte, so the game runs and merely behaves wrong. Grep
for hardcoded indices into any `padding[]`/`u8[]` union arm.

- **D209** (the D193 root cause, and the highest-impact instance found so
  far): `self->act_ubytes.padding[45]` aliased `act_gopos.unk59`, the
  SPEED tier. `act_gopos` = `{coord3d@0, StandTile *@12, waypoint *@16,
  waypoint *[6]@20, u8 curindex@44, u8 unk59@45}` on N64; at 64-bit the
  three pointer members widen and `unk59` moves 45 → 81, so the literal 45
  lands on **byte 5 of `waypoints[1]`**. With a low-4GB arena
  (`0x00000000_70xxxxxx`) that byte is **always 0x00**; a stable, plausible
  value, not garbage. Effect: the locomotion-animation selector received
  tier 0 forever and every AI character in the game was bound to a *walk*
  animation; since GE travel is anim-root-motion driven, all AI moved at
  walk pace on every level. No crash, no log, no NaN; it took a runtime
  probe comparing the *commanded* tier (named field, correct) against the
  *bound* animation (alias, wrong) to see it.
- **D210** (sibling, found by the post-D209 sweep): `chrToPatrol` inits
  `act_patrol.lastvisible60` via `act_init.padding[0x13]` (union byte `0x4c`).
  `act_patrol` starts with a `patrol_path *path`; widens 4→8, so `padding[0x13]`
  no longer hits `lastvisible60` (now `0x50`); it lands in `waydata` and
  `lastvisible60` is left uninitialised → the patrol "haven't seen the player
  recently" timer reads garbage for the first ticks. Fix: named field under
  `#ifdef PORT`. **NB the alias need not land on a *pointer byte*** (as D209
  did); here it lands on a plain float that just isn't the field intended.
  The tell is the same: a hardcoded index into `padding[]` right next to
  named writes of the *same* arm. The rest of the `padding[N]` sweep
  (`chrlvTickAnim`/`chrlvTickDead` → `act_anim`/`act_dead`, both pointer-free)
  is layout-stable.
- **D255** (a mistyped-field variant, not a raw-offset variant — same
  mechanism, different syntax): `vtxstore_fix_refs` read a record's
  `Model*` through `((Model*)((ChrRecord*)prop->chr)->chrflags)` —
  `ChrRecord.chrflags` is typed `CHRFLAG`, a **4-byte enum**. On 32-bit
  N64 the cast is bit-exact; on 64-bit PC it reads only the pointer's
  low 32 bits and zero-extends, discarding the real high bits. The
  truncated result is `(nil)` whenever the real pointer's low 32 bits
  happen to be zero — which read exactly like a legitimate NULL-model
  case, and cost two prior investigation sessions chasing a
  "destroy-path race" theory before the field itself was the suspect.
  **Tell that generalizes past D209/D210's `padding[N]` shape:** it
  doesn't have to be a raw numeric offset — a field that is *correctly
  named* but *undersized/mistyped relative to a pointer it's secretly
  meant to hold* (an enum, a `u32`, a `s32` doing double duty as a
  pointer slot) is the same bug through a different syntax. Fix: read
  through the correctly-typed sibling field (`ObjectRecord.model`)
  instead, `#ifdef PORT`, N64 line/cast kept verbatim under `#else`.
  §F **D255** (M-140).
- **D392** (the firing-guard pose variant): `chrlvUpdateAimendbackShoulders`
  reads `((f32*)arg1)[12/13/16/17]` into a
  `weapon_firing_animation_table` whose *first* member is a union of a
  `s32` and a `ModelAnimation *`. N64's 4-byte union places those slots at
  `max_up/max_down/free_arm_frac_up/free_arm_frac_down`; on PC the 8-byte
  union shifts the floats, so the raw indices read `aim_end_frame/max_up/
  max_right/free_arm_frac_up`. The wrong aim clamp bends the torso ~49° and
  pushes the hands through it. Under `#ifdef PORT`, use the four named
  fields; retain the raw indices for N64. §F D392.

**Lesson.** When a value reads as a clean constant (0, 1, NULL) rather
than garbage, a pointer byte is a prime suspect; the high bytes of a
low-4GB heap pointer are all zero, so a misaligned or truncated read
looks like a legitimate "feature off" / "not set" value. **Tell-tale
signs of this pattern, any one of which should trigger an A1-first
check before assuming a bug is genuine game-logic behavior:**
- The observed value is **byte-exact-looking but wrong from the very
  first call/frame** — not intermittent corruption, not "usually right
  but occasionally wrong."
- A **raw/literal offset or byte-width read** into a union or struct
  that has **any pointer member**, anywhere in that union/struct's
  layout (not just the field being read) — the read doesn't need to
  touch the pointer itself; any member *after* one that widened is at
  risk.
- A field that is **correctly named but too narrow to hold what it's
  actually storing** (an enum/`u32`/`s32` reused as a truncated pointer
  slot — the D255 shape, distinct from D209/D210's literal-offset shape
  but the same underlying cause).
- The resulting behavior is **deterministic and internally
  self-consistent, but demonstrably not what the N64 original would
  produce** — the code isn't crashing or producing garbage, it's
  confidently doing the wrong (but stable) thing.
- Prefer the named field (or a correctly-typed sibling field) under
  `#ifdef PORT`; the alias/pun is only correct at 32-bit pointer width.
  Verify every caller reaches the site with the union/struct arm you're
  naming actually active.

**Distinguish from D284** (`port/src/random.c`'s MIPS64
shift-emulation bug): same *epistemic* shape — deterministic,
self-consistent, silently not-N64 — but a different *mechanism*
(instruction semantics, not struct layout/pointer width) and,
critically, **entirely inside `port/`, no `src/game` touch at all**.
D284 was never a rule-2 question in the first place; don't fold it
into this catalogue's "looks like game logic, is really ABI"
framing — it never looked like game logic to begin with.
- **Open landmine:** raw hardcoded-offset accessors into `struct player`
  / `struct hand`; see `docs/dev/AUDIT-M6-player-offsets.md`.
- **D126 corollary; a trailing runtime list pointer in a ROM-serialized
  record.** If a fixed-size ROM record ends with a `T *next` (or `*child`,
  `*parent`) that game code *writes* while walking the setup stream
  (linked-list build), that field is 4B/end-of-record on N64 but widens to
  8B and 8-aligns on PC; the store spills past the N64 record size into
  the *next* record and silently corrupts a polymorphic walk downstream
  (type byte clobbered → wrong strides → wrong command indices → wrong
  pointer resolution, crashing far away). Offline converter (`d*_emit.py`)
  MUST emit these at the real PC `sizeof` with the pointer slot widened +
  the matching `#ifdef PORT` `sizepropdef`/stride. Instances: `d88_propdefs.py`
  types 30/32/33/35 (`criteria_*` / `setup_objective_text` `->next`),
  22 (`TagObjectRecord.NextTag`, already handled). Check every record type
  the walk can see for a `set_parent_*` / `*_entry_parent` writer.

- **D132 corollary; a `union { T *ptr; s32 IndexN; }` field is 8B/8-aligned
  on PC even when the ROM image only ever stores the `s32`.** `LinkRecord`
  (`first`/`Index1`), `LockDoorRecord`, `SafeObjectRecord` etc. pack their
  index words tight (4B) in the N64 setup stream, but the compiler places
  each `IndexN` in the LOW 4 bytes of an 8-byte-aligned pointer slot
  (`Index1`@8 not @4, `Index2`@16 not @8, then a trailing `*next`). A
  converter that lays them at N64 4-byte offsets makes `pdef->Index1` read
  `Index2`'s value and `Index2` read 0 → the record's validity guard fails
  and switch-doors / dual weapons / locked doors / safes silently never
  initialise (usually non-crash, because the failed guard also skips the
  pointer stores). Fix: emit each `IndexN` at PC offset `8 + 8*(N-1)` and
  size the record with the widened unions + trailing `*next`
  (`d88_propdefs.py` types 14/19/38/44; proposed in §F D132, not yet
  applied). Grep every ROM-serialized record for `union {` with a pointer
  arm. NB `[u16 ID][s16 x]` NOT in a union (e.g. `TagObjectRecord`) stays
  at offset 4; only the pointer union forces the 8-align.
- **D130 corollary; in-place N64→PC struct-array re-layout aliases when the
  stride grew less than the read span.** A ROM struct array widened on PC
  (`fontchar` 24→32B, `romdataFixupFont`) is often re-laid-out *in place*:
  for glyph `i`, `dst = base + PCstride*i`, `src = base + N64stride*i`, so
  `dst − src = (PCstride−N64stride)*i`. For small `i` that delta is *less
  than the per-element field-copy read span*, so `dst` overlaps `src`, and a
  forward field-by-field `*dst_k = f(*src_k)` loop overwrites a not-yet-read
  `src_j` (`j > k`). Result: later fields of the first few elements come out
  as `f(f(earlier field))`; e.g. glyph 1's `width` became `bswap(bswap(index))`.
  Iterating elements backward does NOT help (the overlap is *within* one
  element). Fix: read every source field of the element into locals first,
  then write. Grep every `romdataFixup*` / in-place relayout for a
  read-write loop whose `dst`/`src` can alias for low indices.
- **A negative/OOB index into a widened struct array is fatal on PC, benign
  on N64.** `chars[*text - 0x21]` with a control byte (`*text < 0x21`) reads
  before `chars[0]`. On N64 that hits the adjacent 4-byte-field kerning table
  (small values → a garbage-but-TMEM-valid glyph); on PC the struct's 8-byte
  `pixeldata` reads a wild pointer → fast3d AV. Latent in `textrelated.c`
  (`textRender*`/`textMeasure` ASCII paths); a `GLYPH_IDX` clamp fixes it if
  a level actually feeds a control byte to the HUD text (none do yet; D130
  was a font-relayout bug, not this).

- **D131 corollary; `osVirtualToPhysical()` truncates a compiled-symbol
  pointer to 32 bits.** The port shim is `(u32)(uintptr_t)va` (`libultra.c`).
  For a runtime DRAM pointer (`0x70xxxxxx`) the cast is lossless; for a
  **compiled module symbol** (`.bss`/`.rodata` matrix, e.g.
  `&dword_CODE_bss_8007A100` in `explosionRenderPropSmoke`) it drops the
  `0x1_00000000` module high word, so the GBI w1 becomes `0x40xxxxxx` and
  `seg_addr()` hands fast3d a wild pointer → AV in `gfx_sp_matrix` /
  `gfx_sp_vertex`. Same class as D94 (`chraction.c:1243`), but in a DL word.
  ~30 latent sites (`grep 'osVirtualToPhysical(' src/game/{explosion,glass,glass2,blood_animation,bondview2}.c`),
  each armed only when that effect first draws. Fixed once in `seg_addr()`:
  restore the high word for a fallthrough `w1 ∈ [0x40000000, 0x70000000)`
  (module is fixed-based at `0x140000000`; DRAM/KSEG0/segmented/phys are all
  handled in earlier branches). `gSPDisplayList(&globalDL_0xNNN)` is NOT
  affected; the port's `Gwords.w1` is 64-bit and `gDma1p` stores the full
  pointer; only `osVirtualToPhysical` truncates.

- **D177; a struct passed as `s32 *` and integer-indexed past a leading
  pointer member.** `stanCheckLinkedSpecialTile` takes the caller's
  `struct StandTileLocusCallbackRecord { s32 *rooms; s32 count; … }` typed
  as `s32 *outFlags` and does `outFlags[1] = 1`. On N64 `[1]` is `count`; on
  PC `rooms` is 8 bytes so `[1]` is its *high half* and `count` moved to
  `[2]`; the write is silently lost, the reader (`->count`) sees 0. Two
  tells for this class: (a) a function parameter typed `s32 *` / `u32 *` /
  `void *` that is really a named struct (check what the caller passes and
  what other consumers cast it to); (b) the matching stack local declared as
  a small "placeholder while matching" struct whose N64 size equals the real
  record; it silently under-allocates once any member widens. Fix both:
  cast to the real type + write fields by name, and declare the local as the
  real struct, under `#ifdef PORT`. (`[0]`/`rooms` often still works by luck
  on LE, low half at +0, which masks the bug for one of the two fields.)

- **D248; a hardcoded byte offset used to index "one struct past the end of
  the array" desyncs from a real field write once the struct grows.**
  `OSScClient` (`src/sched.h`) is `{next; msgQ;}`, 8B on N64 / 16B on PC.
  `osScAddClient()` deliberately writes a per-client flag into the *next
  array element's* first field (`c[1].next = next`) instead of adding a
  real member; cheap on N64 since the caller over-allocates the array by
  one slot. The reader, `__scHandleRetrace`, doesn't index the struct back;
  it recomputes the same address by hand as `*((s32*)client + 2)` (a
  hardcoded 8-byte offset). That offset only equals `sizeof(OSScClient)`
  (and thus `&client[1]`) when pointers are 32-bit. On PC it lands 8 bytes
  into `client[0]` itself, inside `msgQ`, a real non-NULL pointer, so the
  flag reads as permanently "set" for every client, silently collapsing a
  60Hz/30Hz per-client split onto whichever branch a nonzero flag takes.
  **General tell:** any place a struct is deliberately under-declared and a
  sibling array slot is used as ad-hoc extra storage (`c[1].field`,
  `arr[i+1].x`) is fine as a *write* (indexing scales with the real
  `sizeof`), but a matching *read* done via a raw `(T*)p + N`/byte-offset
  cast instead of `p[1].field` will silently desync once the struct's size
  changes across the port. Fix: always index the struct on both ends
  (`client[1].next`), never hand-roll the byte math; it's the direct
  decompilation of what the write side already does, `#ifdef PORT` with the
  N64 hand-rolled offset kept verbatim under `#else`. §F **D248**.

- **One layout bug often has sibling call sites.** D264 fixed a
  cross-global `ModelRenderData` template read in the watch item preview;
  the identical read in `watchRenderController` (`D_80035D04 + 0x3c`) stayed
  broken until D290. When fixing a raw-offset global read, grep for every
  other read of the same globals (`D_80035D00`/`D_80035D04` here) before closing.

- **When a split N64 struct is made inline on PC, its placeholder fields
  become dead, and any code still reading them reads uninitialised memory.**
  D100 turned `player.model` into a real inline `struct Model`, but the
  decomp's `field_59C..field_650` placeholders (raw N64 offsets into that
  model) stayed as separate fields. `bheadAdjustAnimation` kept reading
  `field_5C0` (= N64 `model.animframe1`) and `animFlipFlag` (= `model.gunhand`),
  which nothing ever wrote (D336: garbage anim frames, Frigate scene wrecked,
  sensitive to memory layout). After inlining a split struct, grep every
  placeholder in the old range and remap each read to the real field.
  Diagnostic tell: a hardware watchpoint on the "poisoned" field sees *no
  writes at all*.

### A-dup. Renaming an IDO duplicate member re-points every read of it (D307)

IDO accepts a struct that redeclares an inherited member name (`inherits ObjectRecord;` then its own `pad`); GCC rejects it, so the port renames one. **The rename changes which field existing code reads**: on N64 the later declaration shadows the inherited one, so `rec->pad` meant the derived record's own field. After renaming it (`lookpad`), unchanged game code silently binds to the inherited field instead. D307: `setupCctv` read the mount pad as the look-at pad and every security camera faced its wall. When a port rename resolves a duplicate, grep every `->name` on that struct type and decide per site which field N64 meant (PD's named-field sources are the tie-breaker).

### A-cnt. A record's "count" field may not count what the converter copies (D303)

The offline model converter sizes each record's trailing arrays from its count field. Check what the *runtime consumer* does with that count before trusting its name: GE's op-22 `DisplayListPrimaryRecord.numVertices` is really the number of star-flash ARMS, and `dorottex()` reads `count*4` vertices (PD names it `stargunfire.unk00` and reads `unk00*4`). Sizing by the field name dropped 3/4 of every muzzle star; the missing vertices came from neighbouring sidecar bytes and drew as spikes. For every record type, derive the copied extent from the reading loop, and cross-check PD's typed struct.

### A-buf. Growing one region of a shared buffer must move every hard-coded offset after it (D342)

When a PC-larger asset gets a bigger reservation inside a shared scratch buffer (D45: the wallet model 0xA000 -> 0x17000 in `ptr_logo_and_walletbond_DL`), grep for every other user of that buffer that computes a fixed offset (`base + 4096*10`). Those still point into the old boundary and silently overwrite the enlarged asset; the corruption only shows when the asset is not reloaded.

**A1 cross-tag (D441, 2026-09-30):** the 32→64 widening of `(u32)`/`(s32)` *pointer casts* (rebase arithmetic on RAM copies, segment/anim-table bases) is the same class. Pattern: `#ifdef PORT` `(uintptr_t)` arm + untouched `#else`. Exception: `(s32)&ANIM_DATA_x` is an intentional offset (D34: 4 GiB-aligned base, low 32 bits = segment offset) — widen only the *base* it is added to, never the offset. Census of the remaining ~185 sites in the touched files is still owed (D441).

**A1 cross-tag (D457, 2026-09-30): a pure pointer-width retype can change behaviour by shifting the allocation layout.** Widening `struct player` (+32 B) / `struct Model` (+16 B, inline x4 in player) flipped the default-boot file-select menu to an all-black frame (no crash, identical log) while `-level_09` was fine; allocating the player block at its old size restored it. The menu depends on the MEMPOOL_STAGE layout (player block precedes `g_GfxBuffers[0]`, D98) through something address-sensitive. After any struct widening, run the default-boot menu with a `GE_PCDUMP` frame (not only a level) and check the frame extrema, not just rc. Also: a hardcoded record stride (`vtxstore.c` `n * 0x14` for a record that is 0x18 bytes on x86-64) is a silent overrun that widening makes worse; grep literals near allocs of retyped structs.

**A1 cross-tag (D441, 2026-10-03): the read side, `s32` back to a pointer, sign-extends.** An arena pointer stored in an `s32` (a local, a global, a field, a function parameter named like an id: `pathid`, `opcode`, `resolution`, `helddst`) truncates harmlessly below 4 GiB, but `(T *)s32` and the implicit `s32` -> `T *` conversion (a `-Wint-conversion` "makes pointer from integer", no cast to grep for) sign-extend bit 31. Invisible while the arena sits below 0x80000000; the tier-1 test build (`GE_HIGHARENA_BASE=0x90000000`) turns each one into a 0xffffffff9xxxxxxx fault, in crash order. Fix: `(T *)(uintptr_t)(u32)(EXPR)` under `#ifdef PORT`. Also grep the port layer for address-range **upper bounds**, not only base literals: fast3d's DRAM-vs-C-array texture test ended at a `0x90000000` literal, so with the arena moved there every DRAM texture was bswapped (mirrored texel pairs, no crash). Ranges must come from `portaddr.h` (base + `PORT_DRAM_SIZE`). And pin `GE_RSEED` + `GE_INPUTSCRIPT` before diffing level frames between builds: unseeded runs differ every frame.

**A1 cross-tag (D588, 2026-10-07): re-basing a LIVE host pointer through `portN64ToHost` mis-maps a native (out-of-window) pointer that *collides* with the D131 image-rel range.** `texSetBitstring` took the compressed-source cursor as an `s32` and re-based it (`portN64ToHost((u32)pos)`) — correct for an in-window (macOS) pointer whose low 32 bits are a genuine N64 offset, but wrong for a **native** pointer (e.g. the Windows libwinpthread worker-thread stack at `0x618d…`–`0x620d…`, whose low 32 bits fall in `[0x40M,0x70M)`): `portN64ToHost` maps it onto the PE image (`imagebase + (low32 − 0x40M)`), landing past the image end → deterministic SIGSEGV in `texReadBits`. Rule: a *stored N64 u32 field / DRAM address* is the legitimate `portN64ToHost` re-base input; a *live host pointer* must be carried at full pointer width (take the parameter as `u8 *` / `void *` under `#ifdef PORT`) so no truncate-then-rebase happens at all. Grep for `portN64ToHost((u32)<live-ptr-param>` — the feeder `rzipGetSomething()` (truncating `s_rz_nextin` to `s32`) was the second site. §F D588.

**A1 cross-tag (D590, 2026-10-08): the same collision, one site up the call chain, and the general diagnostic tell.** `load_bg_file` reads its stack `header` array through `PORT_N64PTR(void, ptr_bg_data)` where `ptr_bg_data` is a full-width host `bg_addr_t` (D457) — the truncate-then-re-base maps the bg-load worker stack onto the PE image and faults at `header[1]`. **Diagnostic tell for the whole class: if the fault address equals `imagebase + (low32(faulting pointer) − 0x40000000)` — i.e. the top 32 bits were dropped and the remainder re-based into the D131 image-rel window — the bug is a live host pointer fed through `portN64ToHost` / `PORT_N64PTR`, not a game-logic fault.** The check is a one-line arithmetic compare against the crash log's FAULT ADDR (Windows: `ge007.crash.log` prints both; `R8`/`RSP` in the same record give the raw pointer) — far cheaper than rebuild-and-run hypothesis testing. `PORT_ADDR_STRICT` does NOT catch this variant: strict only rejects u32s that map to no known N64 region, and a colliding in-window low32 passes it (a clean strict run is path-coverage evidence only). The legitimate `PORT_N64PTR` operand is a *stored N64 u32 field or DRAM address* (ROM-serialized records); a stack array, a `mempAllocBytesInBank` result, or any D457-retyped host pointer must not go through it. §F D590.

**A1 cross-tag (D591, 2026-10-08): host-space vs N64-raw-space mixup in a range *classification* test (not a rebase) — bswaps every in-window source on the `PORT_ADDR_BASE != 0` platform.** `gfx_tex_source_is_c_array` (`port/fast3d/gfx_pc.cpp`) stripped `PORT_ADDR_BASE` first (putting the pointer in N64 raw space, `0x70xxxxxx`), then compared against **host-space** bounds — `PORT_DRAM_V1_BASE`/`PORT_DRAM_K0_BASE` are `PORT_ADDR_BASE + 0x70000000`/`+ 0x80000000` (`port/include/portaddr.h`), i.e. `0x100070000000` on arm64 macOS. At `PORT_ADDR_BASE == 0` (x86_64) the two spaces coincide and the test is accidentally correct; at 16 TiB the raw pool offset is *above* the raw cart window and *below* the host-space DRAM bases, so every DRAM and cart texture source fails all three range checks and falls through to the C-array default — `gfx_tex_normalize_source` then hands fast3d a `PD_BE32`-swapped copy of the whole texture pool (the D589 confetti / D219-M-114 pink-HUD symptom class; a clean rev32 in the import-time dumps while the decode-time pool stays byte-identical). **Diagnostic tell: a texture-format-dependent byte-reversal that appears on *one* platform, with the pool-write side proven clean (decode-time dumps byte-identical) — check the platform-gated *classification* of the source address, not the writer; and on any `PORT_ADDR_BASE != 0` build, grep for range tests that strip the base before comparing to `PORT_DRAM_*` bounds (or, conversely, compare a raw offset to host bases). The test must use one space end to end: the host pointer against host-space bounds, or the raw offset against raw bases.** §F D591.

**A1 cross-tag (D595, 2026-10-08): the simplest member — a plain `(s32)` *read* of a live host pointer as the rebase *base* (no `portN64ToHost`, no classification), silently identity on x86_64 and wrong at `PORT_ADDR_BASE != 0`.** `initResolveAnimTable` (`src/game/initactorpropstuff.c`) resolves the `StruckAnim` reaction tables (`death_stagger`, `g_HitReactionTable[*].{death,flinch}Anims`) as `struck_anim = base + offset`, where `base` is the live host pointer `ptr_animation_table` (`mempAllocBytesInBank(…, MEMPOOL_PERMANENT)`) and `offset` is a small N64 `PTR_ANIM_*` (e.g. `0x1C`). The PORT path read the base as `(*((s32 *)entries))`: on x86_64 the PERMANENT bank is s32-low (`0x70xxxxxx`) so the 4-byte read is identity; on arm64 macOS (`PORT_ADDR_BASE` = 16 TiB, `0x10007xxxxxx`) it drops the high 32 bits, so every `struck_anim` landed in bogus low memory and the first AI hit/stagger/death reaction (`triggered_on_shot_hit → modelSetAnimation2 → modelSetAnimFrame` deref of `anim->unk07`) SIGSEGV'd. **Diagnostic tell: an arm64-only NULL/garbage-pointer fault in an *animation / table-resolution* path where the pointer is `base + small-rom-offset` and `base` is a `mempAllocBytesInBank` result — grep the `(s32)`/`(u32)` reads of such bases (the sibling sites `bondhead.c` / `bondview2.c` already use a full-width `(uintptr_t)&ptr_animation_table->data`; `initResolveAnimTable` was the one still on the `(s32)` form).** Fix: read the base at full width (`(*entries).struck_anim`), add the offset as `u32`; identity on every `PORT_ADDR_BASE == 0` platform. §F D595.

## B. 16-byte PC `Gfx` / `Vtx` vs 8-byte N64

Any buffer reservation, `memcpy` size, slot stride, or pool budget
expressed in N64 `Gfx`/`Vtx` units is **half-size** on PC.

- Instances: D50.6 (texCopyGdls copied only w0 of each 16-byte slot),
  D58 (DL reserve 0x100→0x200), D85 (`bgWidenRoomGdl` 8→16 + bswap),
  D95 (2× master-DL buffer + raised mempool ceiling).
- **D135 corollary; an unported GBI *parser* (not just a buffer size).** Code
  that walks a DL command stream with raw byte/word indices into an 8-byte N64
  `Gfx` (`*(s8*)gdl` for the cmd, `((u32*)gdl)[1]` for w1, `((u8*)gdl)[5..7]`
  for `G_TRI1` vtx indices, `((u32*)gdl)[0/1]` nibble reads for `G_TRI4`) reads
  the wrong bytes of the PC 16-byte `{u64 w0; u64 w1}` slot and desyncs on the
  first command → walks off the DL → wild deref. The N64 32-bit words survive
  in the LOW dword of each 64-bit field, so the mechanical port is: `u32 w0 =
  (u32)gdl->words.w0; u32 w1 = (u32)gdl->words.w1;` then replace every raw
  access with the equivalent shift/mask on w0/w1 (BE byte `i` of a word →
  `(word >> (8*(3-i))) & 0xff`). `gdl++` (advances by `sizeof(Gfx)`) is already
  correct. Watch `(s32)ptr` truncation in vtx-base math and `x | 0x80000000`
  KSEG0 folds (identity on PC; just drop the OR, and guard segmented w1).
  Also raw-index **writes** into static DLs: D465 (`unk_092E50.c` water
  controller patched `((u32*)dl)[8]`, meaning N64 `Gfx[4].w0`, which hit
  `Gfx[2]` on PC; use `dl[n].words.w0` instead).
  Instances: `bgTestHitOnObj` (`propobj.c`, FIXED); `bgTestRayIntersectionInRoom`
  + `bgTestBulletHitBackground` tail (`bg.c`, D154; ported M-28, re-audited +
  bug-fixed M-30, playtest-gated).
  PD ground truth: `pd_port` uses `gdl->dma.cmd` + `GFX_W0_BYTE(i)`/`GFX_W1_BYTE(i)`
  macros (`3-i` / `11-i` on 64-bit LE).
- **D154 corollary; the PC `Gdma_le` shim's `.par` is NOT the N64 params byte.**
  When porting a room/model DL GBI parser, only `.dma.cmd` is safe to read
  through the `port/shim/PR/gbi.h` `Gfx` union: that shim lays `Gdma_le` out as
  `par:24` (bits 0-23 of word0 = the *packed length* from `gDma1p`), `cmd:8`
  (bits 24-31). The N64 `Gdma` has `cmd:8` (byte 0) then `par:8` (**byte 1**,
  bits 16-23 = the `((n-1)<<4)|v0` G_VTX params). So an N64 `((u8*)gdl)[1]` /
  N64-semantics `.dma.par` becomes `((u32)gdl->words.w0 >> 16) & 0xff` on PC;
  **`gdl->dma.par` gives bits 0-23 (length), and `& 0xf` on it is always 0**
  because `len == 16*n`. The original D154 port had exactly this bug (vtxoff
  forced to 0). Same trap in `bgBuildRoomVtxBounds` (`gdl.dma.par>>4&0xf`
  reads PC bits 4-7 = `n&0xf`, not N64 bits 20-23 = `n-1`): for n ≤ 15 it
  happened to read the whole block (+1 vertex), but for n = 16 (the common
  authored size) it collapsed to `numvertices=1` → single-point batch bounds
  → the per-batch AABB pre-test in `bgTestBulletHitBackground` rejected the
  batch → its wall triangles were never ray-tested: D312 projectile
  pass-through + D313 missing bullet impacts (FIXED 2026-09-18, recover the
  params byte via `((u32)gdl->words.w0 >> 20) & 0xf`). Rule: for
  anything but the opcode, extract the bit-field explicitly from
  `(u32)gdl->words.w0` / `.w1`, don't trust the named `.dma.*` sub-fields.
  Also: a `words.w0 << k >> m` bit-extract idiom that relied on 32-bit
  truncation on N64 must be `(u32)`-cast first on PC (`words.w0` is 64-bit).
- **Also bites RAW hardcoded struct-stride writes, not just Gfx/Vtx.**
  D128: `sub_GAME_7F0B37EC` did `((u8*)g_BgPortals)[(portal<<3)+6] |= 2`;
  the N64 `bg_portal_data_entry` is 8B (`ptr@0, cr1@4..cb2@7`), but on PC
  the widened `offset_portal` ptr makes it 16B (`cr1@8..cb2@11`), so the
  write landed in the middle of another portal's pointer. Fix = use the
  struct accessor under `#ifdef PORT` (every other site already does:
  `g_BgPortals[portal].controlbytes1 |= PORTALFLAG_SPECIAL`). Grep for
  `<< 3` / `* 8` / `+ 6` style raw offsets into any struct that gained a
  pointer field.
  D141: `set_enviro_fog_for_items_in_solo_watch_menu` (`gunfire.c:1720`)
  indexed a `ModelNode*` array (`ModelFileHeader.Switches`) as
  `*(ModelNode**)((u8*)Switches + j + 0x48)` with `j += 4`; the `0x48`/
  `0x5c` and the step are 4-byte-pointer constants. PC 8-byte stride → wrong
  + misaligned slot → bogus non-NULL node → crash in `modelGetNodeRwData`.
  Fix: `Switches[18 + (j>>2)]` / `Switches[23 + (j>>2)]` under `#ifdef PORT`
  (`0x48/4=18`, `0x5c/4=23`). Grep every `(TYPE**)((u8*)arr + <const>)` and
  `arr[i << k]` where the array element is a pointer.
  D191: `bondviewSelectCuff` (`bondview2.c`); the **same** `Switches`
  array, missed by D141. `offset = switchindex << 2` then
  `base = (ModelNode**)((u8*)switches + offset)`, deref'd `base[0..5]`. On PC
  the 8-byte slot stride makes `base[N]` a half-word-swapped pointer
  (`0x70267a90` → `0x70267a9000000000`) → crash in `modelGetNodeRwData` when
  the player fires with a fresh-save Bond model (Bunker ii first guard,
  Statue post-cutscene). Fix: `offset = switchindex * sizeof(ModelNode *)`
  under `#ifdef PORT`. When you fix one `arr[i<<2]` pointer-array site, grep
  the whole file; these travel in packs.

## C. Big-endian rodata / ROM data read on little-endian PC

ROM assets and compiled-in `.rodata` are big-endian. Anything not run
through a converter or a runtime bswap fixup reads scrambled.

- `f32` values are BE **word pairs**; a naive byte reversal off-by-one
  corrupts every float: D73 (sinf/cosf `du` pairs → `DVAL()` macro),
  D112 (`d43_emit.py put_f32` `src[doff:doff+4][::-1]`).
  - **D73 scope is now settled (M-32 D75 triage):** the whole
    `src/libultra/gu/` tree is endian-clean; only `sinf.c`/`cosf.c` used the
    `du` union and both are `DVAL()`-wrapped; `rotate/perspective/ortho/
    lookat/scale/translate/mtxutil/normalize/align` use plain float literals
    or pure integer bit-packing (`FTOFIX32`+shift/mask). The game's own
    `matrixmath.c` (`matrix_4x4_set_lookat*`, `_set_projection`,
    `_f32_to_s32`) is likewise native-LE (D114). **Do not re-audit gu or
    matrixmath for a "float endianness" bug**; if a matrix comes out wrong
    on PC the cause is upstream data, a struct-field pun (D100/D140/D156),
    never these files. (The "D114/D116 viewport mirror" example is withdrawn;
    M-33/D168 showed D114/D116 were an upside-down `GE_PCDUMP` capture, not a
    real flip.)
- Header offset tables / pointers: D54 (cseq ALMidiHdr), D68
  (Globalimagetable), D87 (ramromfilestructure), D88 (Usetup* tables).
- Negative-terminated index chains (`PointUsage[]`) in converted model
  rodata cycle forever if element endianness/stride is wrong: D120
  (opcode-0x18 collision record, `d43_emit.py`; guarded, not fixed).
- Packed bitfields cross byte boundaries differently: D78 / D83
  (StandTile id/room, header mid/tail).
- **Rule:** prefer an offline sidecar converter (D43, D69, D88 pattern,
  `tools_pc/d*_emit.py`) over a runtime fixup for a whole format.
- **D139; `(u8)word` / `(s8)word` to grab "the first field" of a struct
  reads the WRONG byte on LE.** N64 code that does `(u8)obj[0]` (obj a
  `u32*`) to read a byte-3 field of a big-endian header word; e.g. the
  propDef type in `[u16 extrascale][u8 state][u8 type]`; gets the low byte,
  which is the *last* BE field. On LE it's `extrascale`. `cleanupObjects`
  did this for its walk-termination + type dispatch → never saw
  `PROPDEF_END` → ran off the blob → freed garbage → crash on stage unload.
  Fix: use the struct member (`pdef->type`) like every other consumer.
  Grep for `(u8)*`/`(s8)*`/`& 0xff` on a `u32`/`s32` that's really a
  serialized multi-field word; especially GBI-word and header-word reads
  that were never routed through a converter or `#ifdef PORT`.
- **D150; `langGet()` NULL flows into a `str*` primitive.** The watch
  BRIEF/OBJECTIVES pages (and `front.c` mission text) build their strings with
  `strcpy`/`strcat(buf, langGet(id))`. `langGet` returns NULL on PC for any
  bank the current menu flow never loaded (D129/D143); N64 always resolves
  these ids so the decomp never guards. `strcat(buf, NULL)` then derefs 0.
  Fix = NULL-tolerant `strcpy/strncpy/strcat` under `#ifdef PORT` in `str.c`
  (NULL src → empty string, NULL dst → return). **Gotcha:** these are
  `__nonnull__` **builtins** to GCC; a plain `if (src == NULL)` on the
  parameter is deleted as provably-dead (confirmed in `-Og` disassembly:
  no `test` emitted). Launder the pointer through an empty `__asm__("":"+r"(p))`
  (`GE_IS_NULL()`) so the guard survives. Same class as the D143 textRender
  NULL guards. Audit any hand-rolled libc primitive in `src/` that a port
  NULL can reach.
- **D219 (M-112; the finding itself resolved in M-115, kept as a triage lesson), "the shared texture decoder is proven correct" is
  a claim about *pixel format*, not *compression method*, and the two are
  independent knobs on the same runtime `texLoad`.** `src/game/image.c`'s
  non-zlib texture decompressor reads a per-image 4-bit `TEXCOMPMETHOD_*`
  from the bitstream (uncompressed / huffman / huffman-per-channel / RLE /
  lookup / huffman-lookup / RLE-lookup / huffman-blur / RLE-blur) independent
  of the 4-bit pixel-`format` (RGBA32/16, IA16, I8/4, CI8/4 …). Two textures
  sharing a pixel format can still take completely different code paths:
  `_HUFFMAN`/`_HUFFMANPERHCHANNEL`/`_RLE` go through `texChannelsToPixels`
  (per-channel planes in R,G,B,A order), while `_LOOKUP`/`_HUFFMANLOOKUP`/
  `_RLELOOKUP` go through `texBuildLookup`+`texInflateLookup*` (a packed
  color table, bits read directly in final pixel layout). "Every other
  RGBA16 texture in the game renders correctly, so the decoder can't be the
  bug" is **not** a valid inference unless you've confirmed the *comparison*
  texture used the *same* `TEXCOMPMETHOD_*` as the suspect one; they can
  silently diverge into different functions despite an identical
  `G_IM_FMT_RGBA,G_IM_SIZ_16b` DL declaration. Also: whether a texture's
  `G_SETTIMG` marker is baked directly into a compiled display list
  (`gsDPSetTextureImage(...IMAGESEG(id))` in `assets/*.c`, fixed up by
  `gimgFixupGlobalimagetable`'s DL-bswap pass) vs. synthesized at runtime
  from an `sImageTableEntry`'s `index` field (`texSelect`,
  `src/game/othermodemicrocode.c`) is a real, checkable difference in
  *resolution* path worth ruling in/out early; but both funnel into the
  same `texLoadFromDisplayList`→`texLoad` call, so it is a weaker lead than
  the compression-method one. See `docs/dev/findings.md` D219 for the full
  writeup and an env-gated (`GE_D219RAW`) diagnostic left in the tree to
  check this on the next session that can capture runtime output.
- **D157; a small value in the LOW BYTE of a BE `s32` word, read as `s8` at
  the word's last offset, reads 0 on LE after the converter byte-swaps it.**
  Same family as D151/D139. `struct objective_entry.difficulty` is `s8` at
  offset 0xF; the underlying type-23 propDef word 3
  (`MissionObjectiveRecord.MinDificulty`) is a BE `s32` whose value (0..3) sits
  in byte 0xF on N64. `d88_propdefs.py` `_bswap32`'s the word (correct; it IS a
  32-bit field), moving the value to byte 0xC on LE, so the `s8`@0xF read yields
  0 for *every* objective. Consequence was total: `get_difficulty_for_objective`
  → 0 for all → `objectiveIsAllComplete()` on Agent evaluated objectives that
  should be difficulty-gated out → never TRUE → `end_of_mission_briefing()` (the
  campaign-unlock EEPROM write) never fired → **no solo level ever unlocked the
  next.** Fix: reorder the struct's post-swap tail under `#ifdef PORT` so the
  named byte reads offset 0xC. **Grep every struct that reads a sub-`s32` field
  as `s8`/`u8`/`s16`/`u16` at a NON-zero in-word offset; after a converter
  bswap that offset is wrong.** Offline tools have the same trap
  (`dump_objectives.py` read byte 0xC = BE high byte = always 0).

- **D159; an N64 "pre-swap for the RDP" texture massage is poison on PC because
  fast3d doesn't emulate the RDP.** `texSwapAltRowBytes` (`image.c`) pairwise-swaps
  the 8-byte (`u32`) groups of every **odd** texture row before upload, to cancel
  the N64 RDP's odd-line TMEM address XOR (address bit 2) that fires during
  4-byte-word `gDPLoadBlock` loads of I/IA/RGBA16 formats. fast3d has **zero**
  odd-row handling, so the pre-swapped odd rows upload scrambled → an 8-texel
  "venetian blind" / interlace comb. Invisible on small or distant textures,
  glaring on large 1:1 front-end images (wallet-Bond photo, passport crest).
  Fix: `#ifdef PORT` no-op the function; fast3d wants a plain linear image.
  General rule: any `src/` routine whose comment or shape says "for the RDP /
  TMEM / N64 hardware" and that reorders/massages bytes is a **port-layer**
  candidate (same family as the K0-fold and interrupt-mask shims), not game
  logic; audit `image.c` / `tex.c` for others (`texAlignIndices` row padding is
  load-bearing and must stay; the swap is not).
- **D160; a "propDef command-index walk desync" is only possible when `sizepropdef()`
  and the offline converter disagree on a record size.** Since D122/D126/D132 closed
  every gap, `d88_propdefs.PROPDEF_PC_BYTES[t] == sizepropdef()×4` for all 48 types,
  the propDef stream tiles byte-exactly, and `setupGetPtrToCommandByIndex` /
  `tagGetCommandIndex` (`object = sizepropdef(object)+object`, `sizeof(PropDefHeaderRecord)==4`)
  walk in lockstep with the converter. Before hypothesising a propDef walk desync for a
  new symptom (M-31 exhaustively re-verified: every record type, all 21 levels,
  byte-exact tiling), run the stride cross-check first; if it's clean, the bug is
  elsewhere. The Dam rappel cutscene (D148) reached this wall: data path proven intact;
  residual cause is runtime AI-script control-flow / `CAMERAMODE_POSEND` cinematic
  render (D75 family). `GE_D160=1` diagnostic ships; needs a live Dam-to-exit playthrough.
  **M-106 addendum:** independently re-derived (not just re-cited); `CutsceneRecord`
  (propDef type 46) has zero pointer/union fields, so it cannot exhibit this class at
  all; confirms the M-31 stride audit rather than superseding it. D148/D160's residual
  cause is still unlocated (needs the live trace); see D173 for a related negative
  result on the puppet-position side.
- **D132/D126 corollary; a zeroed ROM-serialized pointer-width tail slot is not
  automatically a converter bug; check the N64 source literal first (M-106).**
  Before assuming an offline converter wrongly zeroed a widened pointer field
  (the D122/D126/D132 "dead-on-load" pattern), grep the asset `.c` source tables
  (`assets/obseg/**/*.c`) for that field's literal initialiser. `PadRecord.stan`
  (`src/bondtypes.h:1744-1751`) looked exactly like a D126/D132 miss (a ROM-
  serialized tail pointer, zeroed by `tools_pc/d88_emit.py`'s `emit_pad()`),
  but every `PadRecord` in every checked setup table (`UsetupdamZ.c` etc.) initialises
  `stan` to literal `0`; N64 never carried a live pointer there either, so the PC
  zeroing is byte-identical to ground truth, not a regression. The tell that saves
  the trip: if the *source*, not just the ROM binary, always writes `0`/`NULL` for
  a field, it was never "dead-on-load" in the D123-corollary sense (a field that
  reads a real small int/id before being overwritten); it's simply always
  runtime-computed, on both platforms, and a NULL seed into whatever consumes it
  is the original game's normal case, not a port defect.
- **D151; a ROM-serialized `s32` slot decoded by the struct as `[u16 hi][u16 lo]`
  reads zero on LE.** N64 code frequently splits a 32-bit setup-stream word into
  `u16 reserved; u16 realvalue;` where the useful value is always small and lands
  in the **low 16 bits of the big-endian word**. The offline converter correctly
  `_bswap32`'s the word (it IS a 32-bit field), which puts the value in the low
  bytes; but the struct still reads `realvalue` from the *high* offset → 0.
  Instances: `struct watchMenuObjectiveText.text` / `struct objective_entry.text`
  (propDef types 35 / 23); every watch briefing + objective line rendered blank
  (`langGet(0)` → NULL). Fix: `#ifdef PORT` widens the field to a full `u32` at
  the word offset; converter unchanged. Grep every ROM-serialized struct for a
  `u16 reserved`/`u16 pad` immediately before a `u16` the runtime actually reads.
- **Python slice-assignment width is a silent corruptor** (D125):
  `out[a:a+8] = b"\x00\x00\x00\x00"` on a `bytearray` does NOT raise; it
  deletes `(8 - len(rhs))` bytes, shrinking `out` and shifting everything
  after `a` down. A widened pointer/`stan` slot filled with a 4-byte
  literal shrank `d88_emit.py`'s output 4 B per pad; once `len(out)` fell
  below a later region's write offset, `out[off:off+n] = data` clamped to
  an empty range at the current end and *inserted* there; string blobs
  drifted, boundpad names truncated (`p138d2`→`8d2`), `stanPackId` rejected
  → door `model=NULL` → crash. When emitting into a pre-sized bytearray,
  every `out[a:b] = rhs` MUST have `len(rhs) == b - a`; grep the emitter
  for width-mismatched slice writes when a converted region lands wrong.
- A one-shot "sync patched values from the ROM copy into a compiled
  shadow array" pass must key its slot-detection on a field that is still
  intact *at sync time*. D124: `gimgSyncCompiledGlobalDLs` looked for the
  `0xABCDxxxx` IMAGESEG marker in the ROM copy; but `texLoad()` had
  already overwritten every one of those with a real pointer, so the sync
  silently copied nothing and the compiled `globalDL_0xNNN` explosion
  DLs kept their link-time markers (latent on *all* levels; only tripped
  when an explosion/smoke/particle DL is first drawn). Detect the slot
  from the *destination* (compiled) array, which still holds the marker.
- A polymorphic-record converter with a per-type handler table + a
  "generic" fallback silently corrupts any type the table forgot: the
  fallback's word-granular bswap is wrong for sub-word fields. D122;
  `d88_propdefs.py` had no arm for 6 `inherits ObjectRecord` propDef types
  (TINTED_GLASS/VEHICHLE/AIRCRAFT/TANK/AUTOGUN/AMMO); the generic arm
  bswap32'd the `[s16 obj][s16 pad]` word as one u32, putting the model id
  in the wrong half → OOB table deref. When you add a converter, enumerate
  *every* `type` byte a level can emit and assert the handler set is
  total; `[u16|u16]` / `[s16|s16]` packed words need a half-swap
  (`_hh_word`), never a 32-bit swap.
- **D123 corollary:** a pointer-width tail slot is **not always
  runtime-populated**. Some hold a small *integer id* in the ROM image
  that game code reads via that same field before overwriting it
  (`VehichleRecord/AircraftRecord.ailist`: `prop.c:1764/1786` does
  `x->ailist = ailistFindById(x->ailist)`). A converter that lumps every
  pointer-width tail slot into one "widen 4→8B, emit zeroes" bucket
  destroys the id → `ailistFindById(0)` silently returns global list 0
  (`GAILIST_AIM_AT_BOND`) → `ai()` runs a CHR aim list with a NULL chr →
  NULL deref in `chrIsNotDeadOrShot`. Before zeroing a widened slot,
  confirm the setup code writes it unconditionally; if it reads-then-writes,
  emit the value (`_bswap32` into the low 4 bytes, LE). Decide per field,
  not per type.

- **Audit for ROM segments loaded raw with no fixup at all** (D178). Every
  `_fileNameLoadToAddr()` / `_fileNameLoadToBank()` call site loads a raw
  big-endian ROM image; the ones with a `struct` overlay need a BE→LE pass
  and there is nothing in the load path that supplies one; the fixups are
  bolted on per call site (`langFixupLoadedBank()` in `language.c`,
  `romdataFixup*()` in `port/src/romdata.c`). The briefing segment
  (`Ubrief*Z` = `u16 brief[4]` + 10 × `{u16 textid; u16 difficulty}`) had
  none for a year, and its failure mode is silent and *split*: a swapped
  string id (`0x2C04` → `0x042C`) still passes `!= 0`, so the loop body
  runs and `langGet()` quietly returns NULL → **blank text, not a crash**
  (that was the whole of the D143 "briefing/objective text is blank"
  residual); and a swapped small enum (`0x0001` → `0x0100 = 256`) turns a
  `>=` difficulty gate into an always-false filter, so lines silently
  *vanish* rather than render wrong. When a screen renders its own
  chrome/headers correctly but the file-driven rows are empty, suspect the
  raw file, not the renderer: dump the first words of the loaded blob and
  look for a byte-mirrored constant you can recognise from the asset `.c`
  source in `assets/obseg/`.

## C2. Port-layer / SDL shims

- **Darwin assembly uses Mach-O symbol spelling.** GAS absolute symbols that
  are `.global foo` / `.set foo, address` on ELF/PE must become `.globl _foo`
  / `.set _foo, address`; Darwin also rejects the ELF `.section .data`
  spelling used by these symbol-only files. Generate transformed build-tree
  copies rather than changing the cross-platform source files (D294).
- **Darwin GCC cannot lower ELF-style `#pragma weak alias = target`.** It can
  ICE in `assemble_alias`; compile generated copies with those pragmas removed
  and provide Mach-O indirect symbols (`.set _alias, _target`) separately
  (D294).
- **Mach-O's default `__PAGEZERO` reserves the entire low 4 GiB.** A build
  can compile and link successfully yet fail every fixed N64 mapping at
  runtime (`0x10000000`, `0x70000000`, `0x80000000`). Link with
  `-Wl,-pagezero_size,0x10000` so null-page pointers remain protected while
  the cartridge and DRAM ranges are available (D294).
- **Darwin has no `MAP_FIXED_NOREPLACE`; a fixed-address hint can relocate.**
  Once `__PAGEZERO` is deliberately bounded below the cart range, use
  `MAP_FIXED` for the `0x10000000` cartridge mapping. Retaining the advisory
  hint silently falls back to a heap ROM and later crashes on direct absolute
  ROM-symbol reads (D294).
- **AppKit event polling is main-thread-only.** This port has both a host-main
  `videoPumpEvents()` loop and fast3d's render-thread event pump. The latter
  must be disabled on macOS or `SDL_PollEvent` raises
  `NSInternalInconsistencyException`; the main-thread loop already handles
  the complete event set (D294).
- `#include <PR/os.h>` in a port `.c`/`.h` that also sees `<errno.h>`
  breaks: `OSContStatus`/`OSContPad` have a `u8 errno;` field vs errno.h's
  macro. libultra.c wraps the include in `#pragma push_macro("errno")` /
  `#undef errno`; cleaner for a new module is to duplicate the handful of
  `CONT_*` bits it needs (D118 `input.c`).
- GE's aim model is **mode-dependent** (`bondview2.c bondviewProcessInput`):
  in **hipfire** (`!insightaimmode`) yaw = analog stick-X ("natural turn")
  and pitch = **digital C-up/C-down only** (stick-Y is move fwd/back); in
  **aim mode** (R held) yaw *and* pitch are analog; stick pushed past ±60
  → proportional `(stick-60)/10`; and **C-up/C-down mean crouch/lean/zoom,
  not aim**. So the mouse→pad map must also be mode-aware: aim mode pushes
  the stick into the 61..80 band and emits **no** C-buttons (emitting C-down
  for "look down" while aiming = crouch, D118c); hipfire keeps the digital
  C-button pitch. `input.c` reads its own RMB/LShift state as the mode proxy
  (exact for hold-to-aim; a toggle scheme needs `g_CurrentPlayer->
  insightaimmode`). GE's native pitch is **inverted** (C-up → look down);
  hide it so mouse-down looks down; `MouseInvertY` flips (D118, M-24).
- **N64 A/B bit names are not modern pad A/B semantics (D393).** GE's
  gameplay `GE_CONT_A` cycles weapons and `GE_CONT_B` contextually uses or
  reloads. Assigning Xbox A/X both to native A and B/Y both to independent
  crouch leaves *no* use button. For modern controls, map A to a dedicated
  use edge, X to a dedicated reload edge, B to crouch, Y to a weapon-cycle
  edge; preserve native accept/cancel bits in front menus/watch/tank. Track
  held buttons across UI transitions so closing F10 does not trigger an
  unexpected use/reload/cycle.
- `osContGetReadData(pad)` must fill **one OSContPad per channel**
  (`MAXCONTROLLERS`-long array), not just controller 0; joy.c passes the
  whole `samples[i].pads` array (D118).
- Controller state has one source: `port/src/input.c`. `libultra.c`'s SI
  section marshals `inputComputePad()` into `g_contPad[]`; it is driven by
  `osContStartReadData` (per logic tick), no separate `video.c` frame hook.
- **The in-level watch/pause is not a "menu" to `input.c`** (`current_menu`
  stays `RUN_STAGE`), but it reads the stick as **discrete** input: ±0x2E
  on X picks an option value or flips a page, and Y scrolls rows. Any path
  that turns a continuous device (the mouse) into stick deflection must be
  gated off there (`!outside_watch_menu || pause_state`), or small hand
  motion becomes phantom menu choices. D330/#103: mouse → legacy stick
  fallback silently reset Auto-Aim/Look-Ahead to OFF. The direct-write
  look paths already gate on this; the fallbacks must too.

- **A port-side shadow of game data must be re-synced every time the game
  re-derives the original, not just the first time.** D252: `texReset()`
  re-resolves the global image DLs' texture pointers on *every* stage load;
  the compiled shadow copies (`gimgSyncCompiledGlobalDLs`, D68) only accepted
  a write while a slot still held its unresolved marker, so every stage after
  the title kept pointers into freed memory. It looked fine until the new
  stage overwrote that region (rainbow explosions mid-level). Key a sync on
  *which slots* are synced (learned once), never on "still unresolved".
  Headless `-level_XX` boots hide this class (the first stage is the level
  itself): repro through a real boot → title → level sequence.

- **A texture re-declared in another format must be normalised with the geometry it was IMPORTED with (D245).** GE's sky water loads a CI8 image and draws it through an RGBA16 tile; fast3d imports it as CI8 (D229) but its triangle path computed the UV divisor from the RGBA16 tile (half the width) and the whole mip-chain height (43 rows, not the 32-row mask period). Anything that changes the importer's format/extent must change the tri-path `tex_width/tex_height` with it, and wrap must equal the N64 mask period.
- **CPU-built RDP triangles need float vertices, not `Vtx` (D245).** Where GE builds RDP edge/texture coefficients on the CPU (sky/water), 32-bit S/T and positions are normal; squeezing them through s16 `tc`/`ob` costs visible precision on horizon-scale geometry. Use `G_FLOATVTX_EXT` (`port/include/floatvtx.h`).
- **A first-run-only preset is skipped forever by any earlier launch that created the ini, and window keys are not an "untouched" signal (D283).** Seeding values *before* `configLoad()` only works when no `ge007.ini` exists; one launch in a different environment (SteamOS Desktop Mode has no `STEAMOS`) writes a plain ini and the preset never runs. Apply presets *after* the load, record a one-shot flag key, and gate on keys the user must change deliberately (`Video.Fullscreen`, `Window.Maximized`) — `Window.Width/Height` are rewritten from the live window on every clean exit (`videoSaveWindowState`), so "still at default" never holds for them.

**SDL3 on macOS: a GL swap with VSync can wait forever (D952).** SDL3's Cocoa backend implements the GL swap interval itself: `SDL_GL_SwapWindow` waits, with no timeout, for a tick from a `CVDisplayLink` that SDL creates and starts once, with the context. If that link never runs (seen when the game starts while the display is asleep), the first swap never returns: black window, zero frames, every other thread waiting behind the render thread. Tells: `sample` shows `Cocoa_GL_SwapWindow -> SDL_WaitCondition*` on the render thread and the process has no `CVDisplayLink` thread. Fix pattern: leave SDL's interval at 0 and set `kCGLCPSwapInterval` on the context with `CGLSetParameter`, which waits in the driver (SDL2's behaviour). Reproduce with `pmset displaysleepnow` before launching.

## D. N64 hardware idioms fast3d does not emulate

- **Appending a port-owned 2D overlay to the game frame: hook inside
  `gfx_run()`, not `videoSubmitCommands`.** `gfx_run()` (`gfx_pc.cpp`) is
  monolithic; it does `start_frame` → `gfx_run_dl` → `gfx_flush` →
  `end_frame` → `swap_buffers_begin` in one call, and the game DL is executed
  from `osSpTaskStartGo` (`libultra.c`), *not* through `videoSubmitCommands`
  (which is dead). So a second `gfx_run()` per frame is not possible (it swaps
  buffers). The clean seam is a one-line C hook between `gfx_run_dl(commands)`
  and `gfx_flush()` that runs a second `gfx_run_dl()` on a port-built DL when
  non-NULL (D184, F10 options overlay). The overlay DL is self-sufficient:
  `gDPPipeSync` + `gDPSetCycleType(G_CYC_1CYCLE)` + `gDPSetTexturePersp(G_TP_NONE)`
  + a full-screen `gDPSetScissor` + `microcode_constructor()` (the game's own
  2D combiner/rendermode prologue), then `gDPFillRectangle` / `textRender`
  (game symbols, extern'd like `input.c` externs `current_menu`; UI, not
  logic). 2D pixel space is `viGetX()` x `viGetY()`. Return NULL when the
  overlay is closed so the frame is byte-for-byte unchanged.

- **Verbatim RDP triangle commands chopped into `gImmp1(G_RDPHALF_1/_CONT/_2)`
  pairs** (GE's `skyRenderTri`/`skyRenderFull` hand-build an edge-walked
  `G_TRI_FILL`/`G_TRI_SHADE_TXTR` for the modified RSP ucode to reassemble) are
  silently dropped by fast3d; it has no RDP triangle rasteriser. Substitute a
  normal `gSPVertex` + `gSP*Triangle` batch behind `#ifdef PORT`: if the game
  code already screen-space-projected the verts, re-emit them under a
  `guOrtho(l,r,b,t,…)` + identity modelview matching the projection's pixel
  extents, `#else` keeps the stream verbatim (D176(a), M-46). **Caveat
  (D176(a), fidelity pass):** a plain `w=1` ortho is only correct when every
  vertex in the primitive really does share one depth/scale. The RDP's own
  coefficient block for this idiom carries `S·w′/T·w′/w′` per vertex (a real
  perspective-correct texture unit divides it back out per pixel) whenever
  the upstream game math computed S/T from a *world-space* projection without
  dividing by `w` itself (GE's sky does; `unk20/24` are texel coords on the
  world cloud-plane intersection, not pre-divided). Re-emitting those under
  `w=1` makes fast3d's GPU pipeline interpolate texture coords *linearly in
  screen space* instead of perspective-correctly; invisible when the
  primitive's per-vertex `w` barely varies, but a primitive spanning
  near-camera to horizon-grazing geometry can have >30x `w` spread between
  its own vertices, and linear interpolation then smears the entire S/T
  delta evenly across every pixel instead of concentrating it near the
  far/horizon vertices; reads as "tiles too densely / scrolls too fast"
  everywhere instead of a gentle gradient. Fix: build a small custom
  projection matrix that gives each vertex its real `w` (any per-vertex
  camera-space `w` the game math already computed) while keeping the same
  screen-space `x,y` (`clip.xy = ndc.xy·w`, `clip.w = w`; the GPU's normal
  divide recovers the intended `ndc.xy` regardless of `w`, only the
  interpolation changes); `Vtx.ob[]` is `s16` so pre-scale by a per-primitive
  `wScale` and have the matrix multiply it back in. **Follow-on caveat
  (D227, M-95): compute that `wScale` once per shared-vertex group, not
  once per triangle.** If a decompiled routine fans one shared vertex pool
  out across several separate calls to a per-primitive perspective-
  correction helper (one call per triangle instead of one call for the
  whole fan) and each call derives its own scale factor, two triangles
  sharing an edge/vertex can each independently pick a different scale;
  and because the scale feeds into a low-precision (`s16`) vertex field,
  the same logical vertex quantizes to two slightly different values
  depending on which call computed it. The position math stays exact for
  any scale (it's just a rescale that cancels out algebraically), so this
  isn't a logic bug and won't show up as wrong geometry; it shows up as a
  visible crack/seam at the shared edge, easy to misread as "two separate
  things happening" rather than one quantization mismatch. Fix: hoist the
  scale computation to scan every vertex in the whole shared group once,
  before the per-triangle calls, and thread that one value through instead
  of letting each call recompute its own. **Follow-on caveat #2 (D227,
  M-98): fixing ONE per-primitive-derived quantity this way doesn't fix
  every one.** The same routine can derive more than one such "shared state
  from the whole vertex group" value; GE's sky code also floors S/T into a
  per-primitive range fold to keep it in `s16` (`floorf(minS/64)*64`,
  `sky.c`'s `skyPortRenderPoly`). Sharing `wScale` across the fan and
  leaving the fold per-call left the exact same seam-shaped bug alive one
  field over: nominally-identical shared vertices still bake different
  absolute values (here, off by an exact multiple of the fold period) into
  each triangle's own vertex buffer. When you find one "derive this from
  only my local call's inputs, should derive from the whole shared group"
  bug in a routine, grep the same function for every other value computed
  the same way (any per-call min/max/floor/round over a subset of a larger
  shared vertex/primitive pool); don't assume fixing the first one you
  found closes the whole defect class.
- Z buffer cleared by pointing the color image at it + fill-rect → does
  nothing in fast3d; must emit `G_CLEAR_DEPTH_EXT` (D105).
- LOD / detail mip tiles: fast3d fabricates a crop when detail textures
  are off → force base tile (D107).
- **A CI-format tile drawn with the TLUT disabled (`G_TT_NONE`) is not a
  palette texture**; the N64 RDP feeds the raw TMEM texel straight into the
  color pipe, i.e. a CI8+`G_TT_NONE` tile behaves as I8. fast3d's
  `import_texture()` dispatched purely on `tile.fmt` and did a palette lookup
  against a stale `rdp.palette` → garbage (D161, GE Depot ceiling = blue
  speckle). Fix: when `rdp.palette_fmt == G_TT_NONE`, route CI4/CI8 → I4/I8.
- **CI texture cache must key on palette CONTENT, not just the TLUT source
  address (D217).** GE assembles weapon/character model DLs in scratch arena
  RAM and reissues `gDPLoadTLUT` from a *repeated* source address with different
  palette content between materials and frames. fast3d keyed CI textures on
  `{texel addr, palette_addrs[0/1], palette_index, size_bytes}` with no content
  check → a later material takes a stale cache HIT and samples the GL texture
  decoded for an earlier palette. Fix: FNV-1a the 512-byte `rdp.palette` in
  `gfx_dp_load_tlut` (rare vs draws) and fold that hash into the CI cache key.
- **GE model-DL TLUT payloads carry a 2-entry leading zero pad (D217, still
  open).** Every larger weapon/chr model TLUT decodes with `entry[0]==entry[1]
  ==0x0000` and real colour from index 2. `count=1` model TLUTs that feed
  palette index 0 (solid-fill weapon parts; the PP7 grip) are the canary: if
  the port's model-TLUT source pointer is even 4 bytes off, index 0 reads
  adjacent texel/blob bytes and the part renders a wrong flat colour (green on
  Facility/Depot, black-by-luck on Bunker1) while larger tiles look plausible
  because they never index the low entries. Fix is upstream (segment resolution
  or `tools_pc/d43_emit.py` blob placement), not in the fast3d decode.
  **M-88 correction: the "segment resolution / `d43_emit.py` blob placement"
  theory above is refuted.** Traced the full reference chain: model files
  store textures as a numeric `TextureID` (`ModelFileTextures`,
  `src/bondtypes.h`) into the **global** `Globalimagetable` (fixed once at
  runtime by `port/src/gimgfixup.c`, D68; not per-model, not per-level, and
  not touched by any `tools_pc/d43_*.py` script); pixel+palette bytes are
  decoded fresh each level load by `texInflateZlib`/`NonZlib`
  (`src/game/image.c`) into a runtime pool, with the palette appended after
  the pixel data (`tex->unk0a` records the boundary); there is no
  ROM-serialized or offline-converted "model-TLUT source pointer" to be off
  by 4 bytes. **General rule this adds to the catalogue: a "same asset,
  different bytes on different levels" symptom for a texture/model resource
  does NOT imply an offline-converter/sidecar bug**; GE's model and image
  pipelines resolve almost everything through small numeric IDs into
  shared, runtime-decoded pools; the offline `tools_pc/d43_*.py` scripts
  only ever touch model *geometry* (nodes/GDL structure/vertex data), never
  texture or palette content. Before chasing a converter offset for a
  texture-content bug, first prove the content is even sidecar-owned (grep
  the relevant `d43_*.py`/`d88_*.py`/`d69_*.py` for the field name; if it
  isn't there, the bug is runtime: `src/game/image.c`/`tex.c` (decode) or
  `port/fast3d/gfx_pc.cpp` (RDP emulation)). Current leading hypothesis for
  the real mechanism (unconfirmed, needs a fast3d-side probe out of this
  session's scope): `gfx_dp_load_tlut`'s palette-source addressing
  (`port/fast3d/gfx_pc.cpp:2202`) uses `pitch = rdp.texture_to_load.width +
  1` from the preceding `gDPSetTextureImage`, which `texWriteLoadToTmemAddr`
  (`src/game/tex.c:503,519`) always calls with a literal `width=1`; a
  software-RDP approximation that may not correctly reproduce hardware
  LOADTLUT byte-addressing for this width=1 special case. See
  `docs/dev/findings.md` §D217 "M-88" for the full trace + empirical
  `GE_TEXDUMP` repro (BUNKER1 `pal[0]=0001` vs FACILITY `pal[0]=1a00`,
  exact match to the originally reported bytes).
- **RC3 / D167; GL `GL_REPEAT` wraps at the uploaded image size; the N64 RDP
  wraps a render tile at `1<<masks` (`= ceil(log2(dim))` for GE, `texDimensionToMask`).**
  Equal for power-of-two textures, so this is invisible almost everywhere; but a
  non-PoT wrapping surface (Depot's 65×65 / 96×48 room textures) repeats at the
  next power of two on console and one image-width too soon in the port ("textures
  repeat oddly", squashed pattern, wrong seam). fast3d didn't even keep `masks`/
  `maskt`. Fix lives behind `Video.WrapFix` (default OFF, `GE_WRAPFIX` env
  override): store the mask, fold the UV at `1<<mask` in the hoisted per-texunit
  pre-wrap block, clamp the no-real-texels `[dim,1<<mask)` overflow band to the
  edge. The overflow band is a TMEM smear on real hardware; not exactly emulable
  in a fixed GL sampler, so this is an approximation. Any new fast3d UV/wrap work:
  the tile `mask` fields are the wrap period, NOT the tile-window or image size.
- K0 segment-address folds (`OS_K0_TO_PHYSICAL | 0x80000000`) and
  hand-inlined `BG_SEG_TO_PTR` need the `(u32)` 32-bit wrap the macro has
  (D58, D84).
- Portal near-plane: z==0 clip points project to ±1e20; x86-64 float
  garbage can come back `min>max` / non-finite and slip past a
  degenerate-box check that clamps to full-screen on N64 (D106).
- fast3d CPU-side "trivial reject" (`v1->clip_rej & v2->clip_rej &
  v3->clip_rej` in `gfx_sp_tri1`) trusts per-vertex outcodes (`x<-w`,
  `x>w`, etc.) that are only valid half-space tests when `w>0`. A vertex
  behind the camera (`w<0`) flips the comparison sense, so its outcode can
  be wrong; if that spurious bit happens to match the other two (correct)
  vertices', the AND-reduction drops a triangle GL's own clipper would
  have rendered correctly. Bites large near-camera polygons (room
  walls/ceilings close to a doorway) far more than small prop models;
  reads as "background geometry flickers away, props keep drawing" (D233).
  The backface-cull code right below already special-cases this same
  w-sign hazard for its cross-product sign; the trivial-reject block
  didn't. Fix pattern: skip the AND-test (don't trivially reject) whenever
  any vertex has `w<0`; safe, since it only ever adds triangles, never
  drops more. General lesson: any CPU-side "skip this triangle" heuristic
  in fast3d needs the same w<0-behind-camera exemption the existing
  backface culling already has, or it'll silently eat near-camera geometry
  exactly where a port is most likely to get scrutinized (doorways,
  tight corridors).
- `gfx_sp_tri1`'s `G_CULL_BOTH` backface-cull cross-product (`gfx_pc.cpp`,
  right below the D233 trivial-reject guard) divides raw vertex `w` with
  no epsilon guard. A vertex at/near `w≈0` during a near-plane crossing
  can NaN/Inf the cross product, which silently fails both the
  `cross<=0` and `cross>=0` cull branches and lets a triangle draw that
  should have been backface-culled — a candidate for D288 (Silo intro
  stray triangle), not yet confirmed against a live repro (M-152). Unlike
  D233's fix, this one hasn't been shown to actually fire yet; it's a
  code-review lead, not a confirmed mechanism.
- **When chasing a missing UI element, split "game logic decides to draw
  it" from "fast3d actually rasterizes it."** This codebase's decomp side
  for menu/watch item rendering is consistently byte-matched and rarely
  at fault; the recurring bug class is a combiner/blend-mode or
  texture-format edge case in `port/fast3d/gfx_pc.cpp` for a one-off
  translucent/`PROP_TYPE_PLAYER` draw that doesn't share a code path with
  the common in-level rendering (D172 particle color, D217/D228 CI/IA16
  palette, D229 water blend, D233 invisible-through-doors, and D290's
  leading hypothesis — the watch controller graphic's fade-in uses a
  low-alpha `PROP_TYPE_PLAYER` combiner state nothing else exercises).
  Confirm the `src/game/` side is clean first (item ID, resource-table
  entry, model header, generic equip/gate pipeline) before spending time
  in fast3d — but once it is, look there, not back at the decomp logic.
- **`portHeartbeatCheck` (`port/src/libultra.c:218`) hard-caps at 3
  reports total per process lifetime, by design** ("stop after a few
  reports"). When chasing a long-idle hang (D287), "the heartbeat stopped
  logging" is that cap firing, not evidence the hang resolved, worsened,
  or changed mechanism — don't read silence from this diagnostic as a
  signal. Gate a raised/unlimited report count behind its own env var for
  these investigations instead of trusting the default cap's silence.
- **Before citing a `scratch/*.log`/`.txt` capture as "evidence" in a
  finding, grep it for the specific numbers/strings the write-up claims**
  (D287): a file with the right name on disk is not proof it holds the
  claimed capture — this one turned out to be an unrelated normal-exit
  run, not the freeze it was cited for, and the mistake propagated
  through the entry unnoticed until a later static pass checked.
- **D74 wrap-block is DEAD CODE** (`gfx_pc.cpp:1546/1551`): guard is
  `cms & G_TX_WRAP` but `G_TX_WRAP == 0`, so always false (line 1887 does
  it right with `cms == G_TX_WRAP`). And if it did run it indexes
  `tex_width2[i]` etc. (arrays `[2]`, per-texunit) with the *vertex* loop
  index `i` 0..2 → OOB. Latent; harmless for CLAMP glyphs, would matter
  for wrapped textures on tris. Reworked M-30 (hoisted out of the vertex loop,
  indexed by texunit, gated on `Video.WrapFix`); RC3/D167 adds the non-PoT
  mask-period case to the same block. Still default OFF.

- **`assert()`-based `SUPPORT_CHECK` is a silent no-op in the release build.**
  `port/fast3d/gfx_pc.cpp:39` defines `SUPPORT_CHECK(x)` as `assert(x)`, and the
  PC build compiles with `NDEBUG`. Every `SUPPORT_CHECK` in the file therefore
  documents an assumption that is *never* enforced; when it is violated the
  code silently reads wrong data instead of aborting. Seven of them assert
  `full_image_line_size_bytes == line_size_bytes` in the `import_texture_*`
  family (D183); treat any `SUPPORT_CHECK` as a **TODO comment**, not a guard.
  Corollary for triage: "there is an assert for that, so it can't be happening"
  is never valid reasoning in fast3d.

- **Diagnosing a "wrong texture" needs the *raw importer input*, not the
  uploaded RGBA.** `GE_TEXDUMP` dumps the post-decode image, which cannot
  distinguish "the decoder is wrong" from "the source bytes are garbage".
  `GE_TEXRAW=1` (D183) dumps the bytes as handed to `import_texture_*`. The
  cheap offline test on such a dump: compute the mean vertical
  neighbor-difference at every candidate row pitch; a correctly-pitched real
  image has a sharp minimum at its true pitch (≈0.2–0.7 on a 0–15 nibble
  scale), a pitch/shear bug has the minimum at a *different* pitch, and genuine
  noise data is flat (~3.7) at every pitch. That three-way split settles
  decode-vs-pitch-vs-source-data in one pass with no rebuild.

- **D219; a runtime bitstream decoder that stores a "wide" (>1 byte/pixel)
  reconstructed value via a native machine write needs an explicit
  byte-order fixup on PC; a compile-time C-array asset does not. And the
  fixup is per *importer family*, not per texture: scope it by pixel
  format, never by texnum range or compmethod (M-113/M-114/M-115).**
  `src/game/image.c`'s texture decompressor (`texReadUncompressed`,
  `texChannelsToPixels`, `texBuildLookup`, `texInflateLookup`,
  `texInflateLookupFromBuffer`) builds each wide pixel as a shifted-OR
  integer and does a native store; correct on N64 (native == big-endian),
  byte-reversed on x86-64. This is the **opposite** of the usual "BE ROM
  data read as LE" direction in this section: here the PORT *host* writes
  native-endian and a downstream *shared, otherwise-correct* consumer has
  opinions about byte order. The trap M-113→M-114 hit: the fast3d importer
  family is NOT uniform. `import_texture_rgba16`/`_ia16` (G_IM_SIZ_16b:
  RGBA16, RGB15, IA16) read the pool as **manually big-endian bytes**
  (`(addr[0]<<8)|addr[1]`) → the decoder must store `bswap16(value)`;
  `import_texture_rgba32` (G_IM_SIZ_32b: RGBA32, RGB24) does `PD_BE32()`
  on a **native** u32 load → it wants host-order words and a store-time
  swap *inverts* them (that was the muzzle-flash-blue/ammo-pink
  regression). So the correct scope is the decoded `TEXFORMAT_*` (which
  every call site already switches on), not compmethod (the fire frames
  span LOOKUP/RLE/HUFFMANBLUR/RLELOOKUP) and not a hardcoded texnum range.
  Static `assets/*.c` C-array textures don't hit this because
  `gfx_tex_normalize_source` (D71) already normalizes them upstream of
  `import_texture_*`; only assets that are BOTH genuinely multi-byte-per-
  pixel AND decompressed at runtime through `texLoad`'s bitstream path are
  exposed. Offline ROM census (M-115): 94 such images; the 16-bit family
  is exactly `IMAGE_FIRE_0..14` + texnum 1198–1201/2430/2510–2523, and
  every ammo/flare/crosshair/muzzle-flash wide-pixel image is RGBA32.
  **Only the fire frames were eyeball-verified (M-115); texnum
  1198–1201/2430/2510–2523 were corrected by the importer contract, not
  seen on screen.** If a sprite in any level ever renders with wrong or
  inverted colors, check first whether its texnum is in that list (and
  decode it with `GE_D219RAW=1` against `scratch/d219_census.txt`).
  General rule for this bug class: before "fixing" a shared decoder's
  byte order, enumerate **every consumer** of the buffer and check which
  endianness each one assumes; the fix belongs at the store site, keyed
  on the format each consumer family expects.
  Final state (M-115, resolved): `PORT_PIXEL16` = bswap16 under `#ifdef PORT`
  (16-bit family only), `PORT_PIXEL32` = identity, wrapped around every
  wide-pixel store in the five functions above; CI/I4/I8/IA4/IA8 (single
  byte, no byte order) untouched. The intermediate history (M-113's blanket
  swap regressing muzzle flash/ammo HUD (M-114), reverted to identity, then
  M-115's format-scoped re-application) is in `docs/dev/findings.md` D219.

- **The tile's declared format is not the source data's format when GE's
  custom ucode transforms TMEM at load time (D229).** `texSelect`
  (`src/game/othermodemicrocode.c`) loads CI8 water images with
  `gDPSetTextureImage(CI,16b)` + `gDPLoadBlock` (the 16b is only the
  4KB-per-block load convention: lrs counts 16-bit units, so 700 × 2 = 1400
  bytes of raw 8-bit indices), and GE's RSP ucode expands indices→RGBA16 in
  TMEM at load; after which `sub_GAME_7F09343C` (`src/game/unk_092E50.c`)
  re-declares the slot as RGBA/16b and samples blue. fast3d has no such
  transform: it trusted the tile declaration, read index byte-pairs as
  16-bit texels (g = 2·idx mod 32 dominates → green mottle), and the water's
  pre-existing `sinf()` PRIM_LOD_FRAC cross-fade read as "pulsating". Fix
  (`port/fast3d/gfx_pc.cpp`, M-116): record the `G_IM_FMT` of each
  SetTexImage into `LoadedTexture.src_fmt` at load time; in `import_texture`,
  an RGBA/16b tile whose slot's last load came from a CI source routes
  through the CI8 palette import; the port equivalent of expand-at-load.
  Fires only on a genuine format disagreement, so real RGBA16 textures are
  untouched. **General rule:** when a GE draw declares a tile format that
  looks wrong for the data it loaded, suspect the ucode's load-time transform
  (ginit.s is missing from this repo; the expansion lives there), not UV,
  shade, or the combiner.

## D14. LOD tile selection is a 2-cycle-only RDP feature; stale `G_TL_LOD` must not affect 1-cycle texture rectangles (D341)

`G_TL_LOD` is sticky other-mode state. Game code that draws a 1-cycle texture rectangle after an LOD-textured draw never clears it, because on the RDP it is irrelevant outside 2-cycle mode. fast3d's LOD/detail tile folding (D107/D236) must therefore not run for 1-cycle texrects, or they sample a neighbouring tile's stale declaration. Related: textures the CPU rewrites in place at recurring addresses (dyn pool) need a content-hashed cache key, and remember game code reaches them through the 0x80000000 KSEG0 mirror.

## D12. "Collapse an LOD binding to tile 0" is wrong for a two-texture DETAIL binding (D236)

**M-198 (finding D236 pass 26).** GE's `texLoadFromGdl` resolves a room DL's
`G_NOOP` texture reference through one of three handlers, chosen by
`in->words.w0 & 7` (`src/game/tex.c`):

| type | handler | TMEM layout |
|---|---|---|
| 0 `TEXTURETYPE_LOD` | `texHandleType0` | ONE load block at TMEM 0; tiles 0..n are LOD levels **of that one image** |
| 1 `TEXTURETYPE_DETAIL` | `texHandleType1` | TWO load blocks: the **detail** texture at TMEM 0, the **base** image at TMEM `texGetSizeInBytes(detail,0)` on tiles 1.. |
| 2 `TEXTURETYPE_MIPMAP` | `texHandleType2` | as type 0 |

fast3d's `gfx_lod_tile_offset` (`port/fast3d/gfx_pc.cpp`) folded **every**
`G_TL_LOD` draw to tile 0, on the reasoning (D107) that "GE loads the whole mip
chain at TMEM 0". That is true for types 0 and 2 and **false for type 1**,
where TMEM 0 holds the detail texture and the image you actually want is on
tile 1. The port therefore drew the detail texture in place of the base image —
and never even *imported* the base image, so every probe looking for it came
back empty.

On Surface 1 this was the whole of D236: all four treeline cards
(`tex1198`–`tex1201`, RGBA5551 64×17 cut-outs) are type-1 bindings sharing one
detail texture, `tex2465` — an opaque 32×32 IA8 noise tile. Result: an opaque
tiled noise wall where the treeline belongs, for 20+ investigation passes.

**Tells.** (a) A texture the game demonstrably decodes into the pool is never
imported by the renderer — that is a *binding* bug, not a decode, alpha, mip or
geometry bug, and no amount of work on the texture's contents will move it.
(b) The wrong thing drawn is itself a real, correctly-decoded texture from the
same draw — look for a second texture bound by the same command.

**Discriminating the two layouts at draw time.** Prefer an invariant that a mip
chain can never satisfy. Tiles 1.. of a type-0/2 binding are LOD levels of tile
0's image, so they necessarily carry the **same `fmt`/`siz`**; a type-1 pair is
two unrelated textures and generally does not. Deliberately choose the
asymmetric test — a mip chain can never trip it, and a detail pair that happens
to share a format merely keeps the old behaviour. Two weaker discriminators
were tried live and both misfire: "tile 1 sits at a different TMEM address"
matches ordinary mip chains (their levels are at different TMEM offsets too),
and "tile 1's TMEM slot has a registered load" matches them as well, because
`rdp.loaded_texture[]` is persistent state that is never cleared between binds.

## D2. The HUD/model "X-mirror" (D114/D116): RESOLVED, it was an upside-down capture

**M-33 (finding D168).** There was no mirror. `gfx_opengl_dump_bound_fbo`
(`port/fast3d/gfx_opengl.cpp`) wrote `glReadPixels` output; bottom-row-first,
GL origin; straight into a top-row-first P6 PPM, so **every `GE_PCDUMP` and
F12 capture was vertically flipped**. Sessions M-6/M-7/M-8/M-11 kept finding
`textRenderGlyph` → GBI → fast3d → `buf_vbo` → GL **each verified
non-mirrored**; because nothing *was* mirrored; they were staring at
upside-down screenshots of asymmetric content (text, ammo digits, guard skins,
the Nintendo logo) and reading "inverted" as "X-mirrored". The developer
confirms the game renders correctly on real hardware.

The lesson worth keeping: **when every stage of a pipeline probes clean but
the output "looks wrong", suspect the observation tool before adding a
correction.** A cosmetic defect that no probe can localise after four sessions
is a strong signal that the defect isn't in the code. Fix: PPM writer now
emits rows top-to-bottom; `tools_pc/golden/*.png` were flipped to match.

## D3. GCC/mingw makes an all-non-negative `enum` UNSIGNED

The N64 toolchain treats `enum` as signed `int`; GCC on the PC target gives
an enum whose enumerators are all ≥ 0 an **unsigned** underlying type. Any
descending loop that relies on the counter going negative to terminate then
spins forever:

```c
for (s = SP_LEVEL_EGYPT; s >= SP_LEVEL_DAM /* == 0 */; s--)   // never ends
```

- Symptom: a silent hang (kernel-heartbeat stall, no crash log) inside a
  loop over an enum range; the counter holds a huge value in gdb.
- Instances: **D417** (`enum PROP`: `getPropForHeldItem()` returns -1 for the
  fist and callers test `prop >= 0` -> unsigned enum lets -1 through ->
  `modelLoad(-1)` crash in any 2P+ stage; sentinel `PROP__PORT_SIGNED`);
  **D142**; `LEVEL_SOLO_SEQUENCE` in
  `fileGetHighestStageDifficultyCompletedForFolder` froze the SELECT FILE
  screen. `DIFFICULTY` was already safe (`DIFFICULTY_MULTI = -1`).
- Fix: add a never-used negative sentinel enumerator under `#ifdef PORT`
  (`SP_LEVEL__PORT_SIGNED = -1`); forces the type signed, first real
  enumerator stays 0, `sizeof` stays 4, no stored value changes. Audit any
  `enum` used as a descending / `>= 0` loop counter or in ROM-serialized
  structs where signedness matters.

## D4. N64 "interrupts off" is not free on PC; it must be a real lock

`osSetIntMask(OS_IM_NONE) … osSetIntMask(saved)` on N64 makes a region
atomic w.r.t. every interrupt (audio, VI, SI). libaudio, the scheduler and
a few others use it as their **only** mutual-exclusion primitive. On PC the
"audio interrupt" is a real preemptible thread (`amMain`), so a no-op
`osSetIntMask` shim = no mutual exclusion = concurrent linked-list mutation.

- Symptom: hang (spin) inside a list walk that another thread is editing;
  e.g. **D147**: `alEvtqPostEvent` (main thread, via `sndPlaySfx` on a door
  close) vs `sndRemoveEvents` (`amMain`) on the same `ALEventQueue`.
- Fix: `osSetIntMask` → one process-wide **recursive** mutex.
  `OS_IM_NONE` acquires; the `OS_IM_ALL` token returned from that call is
  what every paired restore passes, so `OS_IM_ALL` releases; other specific
  masks (`OS_IM_VI`) pass through. Safe because the decomp never blocks
  while holding `OS_IM_NONE` (N64 contract).
- **D152; the recursive-mutex model is fragile; it CAN deadlock.** The
  "decomp never blocks while holding `OS_IM_NONE`" assumption fails on
  heavy `ALEventQueue` paths: libaudio has unbalanced / early-`return`
  `osSetIntMask` calls, and a transient thread can acquire `OS_IM_NONE`
  and exit without the paired `OS_IM_ALL`, leaving `s_imLock` owned forever
  → every later `alEvtq*` on `mainThread` + `amMain` blocks in
  `pthread_mutex_lock` → hang. Seen on the **mission-failed audio
  fade-out** (`sndSetScalerApplyVolumeAllSfxSlot` → per-frame
  `alEvtqPostEvent` storm) = permanent black screen. **Mitigation shipped
  (M-28):** `osSetIntMask` now tracks owner/depth under a short bookkeeping
  mutex + condvar; a waiter blocked > 2 s **steals** the section and logs
  the stale owner + the stealing caller's return address. Self-heals any
  leak (worst case ~2 s audio hiccup). Proper narrow fix (dedicated
  `ALEventQueue` lock) still owed; do it once the steal-log names the
  leaking call site. §F D152.
- **D152 addendum (M-31 static audit).** Every `osSetIntMask(OS_IM_NONE)` in
  the *compiled* audio code was audited: `event.c` (`alEvtqNextEvent`,
  `alEvtqPostEvent`; its lone early `return` at `event.c:86` **does** restore
  first; `alEvtqFlush`, `alEvtqFlushType` likewise), `csplayer.c` `__CSPRepostEvent`,
  `synaddplayer.c` `alSynAddPlayer`, `snd.c` `sndRemoveEvents` / `sndSetupSound`
  / `sndDeactivateAllSfxByFlag`. **All balanced on every path**; the §F guess
  "libaudio has unbalanced early-return mask paths" is *not* borne out. Two
  real problems remain and were fixed `#ifdef PORT`:
  (1) `sndSetSfxSlotVolume` (`snd.c`) walks the live `ALSoundState` list and
  posts to the shared `ALEventQueue` **without** holding `OS_IM_NONE`; unlike
  its structural twin `sndDeactivateAllSfxByFlag`, which does. On PC that is an
  unguarded walk racing `amMain` *and* one lock acquire/release per matching
  sound; during the mission-failed fade (`sndSetScalerApplyVolumeAllSfxSlot`
  → `sndApplyVolumeAllSfxSlot` → this, per frame) that is a per-frame
  lock-acquire storm; exactly what the §F dump means by "hammers the queue
  hard enough that the lock is left owned." Fix: hold the mask once across the
  whole walk (nested `alEvtqPostEvent` then hits the recursive fast path);
  also wrap `sndApplyVolumeAllSfxSlot`'s slot loop so the whole update is one
  recursive hold.
  (2) The actual leak is the "transient thread acquired `OS_IM_NONE` and
  exited" case (the dump shows `New Thread`/`exited` churn). `portThreadWrapper`
  now calls `imThreadExitRelease()` after the thread's entry returns: if that
  thread still owns `s_imHeld`, release the orphaned section immediately (+
  `LOG_ERROR`). Removes the wedge *and* the 2 s steal hitch, and stops the
  re-wedge that happens when a new host thread reuses the dead thread's
  pthread id and `imAcquire` mis-detects recursion. Steal-lock stays as the
  last-resort backstop for a genuinely unbalanced same-thread path.
  **Rule:** when two sibling functions walk the same list and post to the same
  queue, they must take the same lock; grep for one holding `OS_IM_NONE` and
  the other not.

## D5. Loop bounds that assume linker adjacency of two file-scope globals

N64 decomp sometimes ends an array walk with `end = &nextGlobal;` where
`nextGlobal` is the *next* file-scope definition in the `.c`. The N64
toolchain emits `.data`/`.bss` in source order so `&nextGlobal ==
array + ARRAY_COUNT(array)`; mingw/GCC on the PC target **reorders**
globals, so `end` can land before the array (loop runs 0–1 times) or far
past it (walk off the end).

- Instance: **D164**; `constructor_menu00_legalscreen` (`front.c`) bounds
  the 12-line legal-screen text loop on `&legalscreen_MRD`, which mingw
  links 0x60 bytes *before* `legalpage_text_array` → only line 1 renders
  (== the D76 "disclaimer half-drawn" bug; it was never an image-table
  issue). Fix: `#ifdef PORT` uses `array + ARRAY_COUNT(array)`.
- Instance: **D491**; the same assumption in struct reads, not loop bounds:
  `*(coord3d *)&D_80044904` (bg.c portal bbox seeds) and
  `*(coord3d *)&D_80035EA4` (gunfire.c casing rot) read three separately
  declared scalars as one struct. mingw emits such runs in **reverse** order,
  so the read picks up a different neighbour. `-Warray-bounds` flags these
  ("partly outside array bounds of 's32[1]'"); confirm with `nm -n` on the
  exe. Fix: `#ifdef PORT` reads each named global.
- Grep for `= &` / `(TYPE *)&` on the RHS of a loop-terminator compare, and
  any `for`/`while`/`do` whose end pointer is the address of a *different*
  symbol than the one being iterated.

## D6. Non-void function with no `return`; latent until `-O2`

The decomp has a handful of functions declared to return a value (often
`Gfx *`) whose body ends without a `return`; the IDO/N64 build happened to
leave the intended value in `$v0` (usually the result of a tail call), and
the caller's `x = f(...)` kept working by luck. GCC on the PC target does
too **at `-Og`**, but at **`-O2`** the return register is genuinely
undefined and the caller reads garbage. When the value is a display-list
cursor, the caller then keeps writing the DL from a stale offset and
overwrites whatever the function just emitted; the emitted primitive
silently disappears.

- Instance: **D187**; `set_rgba_redirect_generate_microcode()`
  (`src/game/gunfire.c`), the sole emitter of the HUD ammo-type icon.
  Invisible under `-Og`; vanished the day release switched to `-O2`
  (`34885535`). Fix: `return` the tail call under `#ifdef AVOID_UB`
  (`#else` keeps the N64 body verbatim).
- Instance: **D77**; `sub_GAME_7F0C0BF0()` (`src/game/mp_music.c`), a
  one-line wrapper around `get_mTrack2Vol()` with no `return`. Every
  in-level music trigger (`set_missionstate()`'s MISSION_STATE_1/4 cases;
  i.e. the only path that starts a level's background track; the front-end
  menu/intro music bypasses this and calls `musicTrack1Play()` directly,
  which is why menu music worked while level music didn't) feeds this
  garbage/zero return straight into `musicTrack1ApplySeqpVol()` /
  `musicTrack3ApplySeqpVol()`. The result isn't a missing on-screen
  primitive but a **silent audio channel that still runs**: the compact-seq
  player keeps processing note-on events (visible in a `GE_AUDIOTRACE`
  `[MUSICNOTE]` capture with normal-looking key/velocity data) but every
  note's synthesized volume is scaled by the zeroed track volume, so nothing
  reaches the mixed output. A per-note trace alone looks completely healthy;
  the tell is a *track/channel-level* gain feed with a missing `return`
  upstream. This class isn't limited to display-list cursors; audit any
  `-O2`-only "quietly broken but not crashing" symptom for the same shape.
  Fix: `return` under `#ifdef AVOID_UB` (`#else` keeps the N64 body).
- Instances (latent, 2026-09-25 Q7 warning audit): `constructor_menu07_missionsel()` and
  `constructor_menu0D_missioncomplete()` (`src/game/front.c`), both `DL = f(DL)` at the
  caller. Currently harmless: old/new objects disassemble identically at `-O2` (GCC
  keeps `frontDrawCursor()`'s result in `rax`), but a clang/arm64 build is not bound
  by that. `return DL;` under `#ifdef AVOID_UB`. A `-Wreturn-type` sweep lists the
  remaining candidates; the other 7 current hits have callers that ignore the value.
- The one flagged in-source with an explicit comment is
  `grep -rn "missing a \"return\"" src/` (`gunfire.c`). Others (like D77's)
  exist without the banner; suspect this class whenever an `-O2` build
  silently drops or mutes a small on-screen/audio element that an `-Og`
  build shows/plays correctly. One-line `#ifdef AVOID_UB` fix each.
- Not caught headless by a symbol/link check or a default-config framediff
  (the missing primitive is often small). Needs an `-O2` build + an eyeball
  or a targeted crop diff.

## D7. `va_list` is an ARRAY type on x86-64 SysV; never take `&` of a by-value `va_list` param

On Windows x64 `va_list` is a scalar (`char *`), so passing a `va_list`
parameter by value and later taking its address (`&args`) to hand a helper a
"pointer to the list" happens to work. On the **x86-64 System V ABI**
(Linux/macOS) `va_list` is `__va_list_tag[1]`, an array, so a by-value
`va_list` parameter has already decayed to `__va_list_tag *`. `&args` is then
the address of the *local pointer slot*, not the argument list, and a helper
doing `va_arg(*args, …)` walks garbage → segfault. Latent at `-Og`, fatal at
`-O2`.

- Instance: **D188**; the IDO printf engine `_Printf`
  (`src/libultrare/libc/xprintf.c`) passed `&args` to `_Putfld`; crashed at
  boot on Linux `-O2` via `bossInitMainthreadData` → `sprintf`. Fix: under
  `#ifdef PORT`, thread a real `va_list *` from the top (`sprintf.c` passes
  `&args` of an actual `va_list` object; `_Printf` takes `va_list *` and
  passes it straight through). `#else` keeps the ROM-matching body.
- Rule: to share one arg-walk between functions, pass `va_list *` explicitly
  from the outermost `va_start` scope. Never `&` a `va_list` that arrived as
  a parameter. `va_copy` into a fresh local is the other portable option when
  the callee must not disturb the caller's position.
- Same "works on MinGW, UB on SysV, exposed at `-O2`" shape as D6; suspect
  this class for any Linux-only crash whose backtrace runs through
  `xprintf`/`_Putfld`/`vsnprintf`-alikes.

## D8. Latent fixed-size stack-buffer over/under-runs; fatal only under a stack protector

The decomp has a class of local scratch buffers that game code writes a few
slots past (or before) the declared bounds; e.g. a traversal stack whose
bail check is looser than its array size, or `&buf[i*3]` with `i` starting at
-1. The N64 build and the MinGW/Windows build have **no stack protector**, so
the overrun lands in adjacent stack scratch and is (in practice) harmless;
the Windows build is stable over thousands of frames. **Ubuntu's gcc default
is `-fstack-protector-strong`**, which places a canary right after the buffer
and turns every such overrun into a fatal `*** stack smashing detected ***`
`__stack_chk_fail`.

- Instances (D189): `stan.c` `sub_GAME_7F0B1DDC` `StandTile *tileStack[39]`
  (bail is `if (cat >= 41)`, checked once per outer loop → writes `[40..]`);
  `bondview2.c` `bondviewCalcIntroSwirlCamera` `f32 pointbuf[10]` written
  `[-3 .. 11]`.
- Instance (D295/M-148): `front.c:2616` `char difficultytext[4]` receives
  `strcpy("00 Agent")`/`strcat("\n")` — the NUL lands exactly on the adjacent
  `textpos.p[0]` (y-coord), which is then re-stored; when y ≥ 0x80 the string
  carries a high-bit byte into `textRender` → JPN-glyph path → NULL deref of
  `g_JpnCacheCacheItems` (`language.c:320`). Same class, different fatality:
  no canary involved — the clobbered *neighbour* changes control flow. On N64
  the identical overflow is cosmetic (the JPN-cache pointer is valid memory in
  any language); the crash severity is a PC artifact of that global being NULL
  outside Japanese mode.
- Instance (D420): `mpmenu.c` `mp_watch_menu_display` `char rankbuffer[4]`
  receives "Rank: 1st" / "P<n> KILLS"; GCC puts `scores[4]` next to it, so
  the MP Scores page printed the rank text's bytes as numbers (1932599354 =
  ": 1s"). Tell: a displayed number whose hex is printable ASCII from a
  neighbouring string. Widened to `[64]` under `#ifdef PORT`.
- Fix policy: **`-fno-stack-protector` globally** (`CMakeLists.txt`) so Linux
  matches the N64 and MinGW builds; the code is byte-matched to the ROM and
  cannot be "fixed" per site without diverging. Where a case is cleanly
  bounded and the buffer is pure local scratch (never escapes, no ABI role),
  widening it under `#ifdef PORT` is also fine (`tileStack[64]`).
- A hardened Linux build (re-enabling the protector) would need the whole
  class swept first. Grep heuristic for new instances: any Linux-only
  `__stack_chk_fail` / `__fortify_fail` in the backtrace, in a `sub_GAME_*` or
  other byte-matched function, during stage load or the first few frames.
- Distinct from D7 (`va_list` UB) and D6 (missing `return`) but the same
  "works on N64 + MinGW, fatal on hardened Linux" shape.

## D9. Changing a PRNG/CRC implementation invalidates persisted derived state — save checksums are de facto file format

D284 (M-139b) fixed `port/src/random.c`'s `dsll32`/`dsrl32` semantics and the
entry claimed "savegames unaffected (seed isn't save state)". It was wrong:
`fileGenerateCRC` (`src/game/crc.c`) — the per-slot validation checksum checked
by `fileValidateSaves` (`file2.c:544`) — runs `randomGetNextFrom` off its own
**local constant seed**, so every stored slot CRC is a fingerprint of the PRNG
implementation that wrote it. Verified against a real v0.2.x save (GitHub #87):
pre-fix PRNG reproduces all five stored CRCs bit-exact, post-fix matches zero →
first launch of any post-fix build **silently wipes every existing player's
entire campaign** (D295 M-148). Generalizable rule for this port: before
changing anything that feeds persisted derived state (PRNG, CRC/hash routines,
endian/byte-order helpers used by serializers), audit *all* consumers whose
output is stored on disk — not just the in-memory streams. A "port-only" fix to
a checksum primitive is a save-file-format break unless old and new outputs are
made mutually acceptable (dual validation / one-time migration).

## D10. A "skip to state X" port shortcut must replicate every side effect of the screens it skips, not just the terminal flags

D216's `Game.SkipIntro` jumps straight from boot to `MENU_FILE_SELECT`,
skipping the legal screen + Nintendo/Rare/GoldenEye logo attract loop, by
directly setting the handful of state-machine flags (`is_first_time_on_main_menu`,
`prev_keypresses`, `maybe_is_in_menu`, `menu_update`) that the normal intro
path would have arrived at. Its original comment claimed this "reuses the
game's own post-intro route" — true for the menu *flags*, but the skipped
`init_menu00_legalscreen()` also has a one-time side effect with no flag of
its own: it calls `fileValidateSaves()`, the only place `saves[]` is ever
populated from EEPROM. Skipping it left `saves[]` all-zero, and file-select's
unguarded `fileGetIsCheatUnlocked()` crashed selecting any folder except the
one a zeroed `save_data` happened to decode to (D299). Generalizable rule:
when adding a port shortcut that jumps over N64 screens/states, enumerate
every side effect those screens' `init_menuXX_*()`/`update_menuXX_*()`
functions perform — not just the menu-transition flags — and replicate the
non-flag ones (data loads, one-time validation, subsystem init) explicitly.
Grepping the skipped `init_*`/`update_*` functions for calls with no
matching state flag is the concrete check.

Second instance (D479): the `GE_STARTMP` split-screen harness skipped the
file-select screen, whose init sets `selected_folder_num = -1` for an MP
launch. The harness left the boot default `FOLDER1`, so every stage load ran
`fileLoadSettingsForFolder(0)` against an unvalidated (all-zero) `saves[]`
record: options 0, i.e. ammo counter, sight and auto-aim off in harness
matches only. A real menu launch never applies a Bond file in MP. Symptom
looked like a HUD bug; the tell was that it never reproduced from the menu.

## D11. A chr's own per-tick animation-position logic can silently overwrite an AI script's scripted position in the same frame (D243)

`chrTick` (`src/game/chr.c:2442`) always runs one of three `chr->actiontype`-
gated branches (`ACT_ANIM`/`ACT_STAND`/else, `chr.c:2578-2616`) that call
`chrUpdateAnim`/`modelTickAnim` — ordinary per-chr animation/locomotion
logic with no check for whether the chr is currently being driven by a
scripted cutscene camera/AI-script position write instead. If something
else (an AI script's `GOTO`/teleport, a cinema-pad move, D243's
`CHR_BOND_CINEMA` teleport) writes `prop->pos` earlier in the same frame,
`chrTick`'s own animation-position write can silently overwrite it before
the model transform is computed — two writers racing for the same field
within one tick, no error, no crash, just whichever runs last wins. This
produced D243's "frozen render position that doesn't track the smooth
scripted sweep" symptom: a first pass (M-159) wrongly attributed it to
the on-screen/frustum-visibility gate (`posIsOnScreen`) skipping the
render-transform refresh on off-camera ticks — REFUTED by a live capture
that logged BOTH the pre-`chrTick` position (from the AI script, smoothly
sweeping) and the post-`chrTick` position (frozen) for the same frame
numbers, with the visibility gate returning true throughout. **The
generalizable check:** when a rendered position looks "frozen" or
lagging behind a scripted/AI-driven `prop->pos`, don't assume a
visibility/culling gate is skipping an update — log the same field both
immediately before and immediately after the suspect tick function to
see whether something *inside* that function is overwriting it. A
visibility gate stopping updates and a competing writer stomping them
produce the same visual symptom but need opposite fixes.

**Update (same D243 investigation, later in the same project's life): fixing the field you found the bug in doesn't mean you've fixed what's rendered — check which field the CONSUMER actually reads.** Having found `chrTick` overwrites `prop->pos`, two live-playtest cycles were spent neutralizing exactly that overwrite (save/restore `prop->pos` around `chrTick`) — it worked completely (confirmed in logs: the field went smooth) and yet the visible symptom (camera shake) was completely unchanged. The reason: the camera's look-at filter doesn't read `prop->pos` at all — it reads `field_488.pos`, a *different* field written from a *different* data path (`render_pos`, the model's animated-skeleton transform, computed independently of `prop->pos` inside the same function). Both fields happened to show the same "period-4 cycling" symptom, which made them look like one bug through a probe that only logged `prop->pos` — they were two independent outputs of the same underlying animation-tick call, and only one of them was what actually got rendered. **The generalizable check, sharpened:** once you've confirmed a field is being overwritten, don't assume that field is what the visible symptom's consumer (a camera filter, a draw call, a collision check) actually reads — trace the consumer's own read site explicitly and confirm it's the same field before spending a live-test cycle suppressing the wrong one. A quick static check (grep the consumer's exact read expression) is far cheaper than a live playtest.

**Update 2 (same investigation, immediately after): freezing a *value* and freezing a *pointer target* are different operations — treating them the same crashed twice.** Extending the same freeze technique to `render_pos` (a `Model*` field, unlike `field_488.pos` a plain value) by skipping the call that reassigns it (`subcalcmatrices`) seemed equivalent to M-167's "skip the write" but wasn't: `render_pos` is a pointer into a per-tick dynamically-reallocated arena, and skipping its reassignment only works if the pointer it's left holding is still valid — which depends on model lifecycle, not just on this tick's logic. Two fixes in a row tried to detect "is it safe to skip" by inspecting either the pointer's *value* (a sentinel check, `!= NULL && != -1`) or a *cached identity* (comparing the pointer against a remembered "already validated" pointer) — both crashed, because **the allocator reuses model-pointer addresses across genuinely different logical model instances**: a freshly-`CREATE`d model can land at the exact address a previously-removed model occupied, so both the sentinel check and the identity check wrongly conclude "this is already valid" for an instance whose `render_pos` is still an uninitialized tombstone. This is the same "don't guess validity from a value that can coincidentally look right" trap as the paragraph above, encountered a second time from a different angle (a *pointer's* target identity, not a *field's* content). **The robust fix:** never skip the call that establishes the pointer's validity — let it always run — and apply the freeze as a *contents* copy afterward, on top of a buffer that's now unconditionally guaranteed valid. If you must "hold something steady" and that something is reached through a pointer that some other code reassigns, freeze the *pointee's bytes*, not the *act of assignment* — the assignment is usually also the thing keeping the pointer sane.

## D12. Depth precision: the port matches N64 exactly — z-fighting seen on PC is probably faithful (D306/D308)

When a user reports z-fighting, do NOT assume the software renderer has less depth precision than the RDP. Verified for GE: the RSP's vertex transform (`rsp/graphics/gmain.s`) writes post-transform x/y/z/w back to the vertex buffer as **full 32-bit 16.16 fixed-point** (`sdv` stores), not s16 8.8 — the RDP interpolates from full-precision NDC and quantizes once, into its 24-bit z-image. The port keeps floats through `gfx_sp_vertex` and writes a `GL_DEPTH24_STENCIL8` buffer: same or better precision at every stage, same near/far. So coincident geometry authored into the level fights on both platforms; a PC-only explanation needs positive evidence (an N64 reference of the same spot), not just the existence of the symptom. A mitigation like switching to 32-bit float depth would *reduce* fighting but diverge from N64 behavior — that's a rule-2-style decision, not a silent fix.

**Probe technique that worked (vs. three variants that didn't):** detecting z-fighting from emitted triangles requires filtering out (a) tessellation gradients — adjacent tris of one surface have near-equal depths by construction — and (b) camera-motion coincidences — as the camera moves, unrelated world points pass through the same screen cell and their depths happen to sit close. What survives both: a coarse screen-cell grid keeping a short per-cell depth history, flagging only **non-monotonic** (a-b-a) oscillation within a small tolerance that **recurs many times at the same cell**. Monotonic drift = gradient; one-off close pairs = motion artifact; sustained recurrence = a real fight. `GE_ZF` in `port/fast3d/gfx_pc.cpp` implements this (`GE_ZFTOL` tolerance, `GE_ZFBOX` region filter). **Caveat (M-201):** `GE_ZF` actually quantises NDC z to ±255, not 24 bits, so at its default tolerance it flags unrelated nearby surfaces; treat a hit as a lead, not proof. Before calling anything "z-fighting", check the separation against the near plane: at close range 24-bit depth resolves far finer than any non-coplanar model parts, so "whole surfaces in the wrong order" there is depth *state* or geometry, not precision. Use `GE_D306C` (per-triangle depth-state census) for that; D306 turned out to be authored geometry seen from an unusual camera.

## D13. Per-render accumulation is not associative: the port's 1 tick/frame can reach states the N64's 2–3 ticks/frame never did (D329)

GE on N64 renders gameplay at ~20–30 fps, so `g_ClockTimer` (= `speedgraphframes`, 60 Hz ticks per rendered frame) is normally 2–3. The port at 60 fps gives 1. Code that folds `numticks` ticks into **one** downstream call is not equivalent at different granularities. `modelTickAnim` sums `playspeed*speed` over the ticks, then makes one `modelSetAnimFrame2WithChrStuff` call, which only moves `framea`/`frameb` when `floor(frame)` crosses an integer. At speed < 1 and 1 tick/frame a clamped (`framea == frameb`) non-looping anim never crosses, so it stays pinned even after its endframe is raised. At 2+ ticks it crosses on the next frame. Result: permanent guard freezes on PC (D318/D320) that the console could not sustain.

- **Tell:** a state that holds forever at 60 fps, is frame-exact (integer frame, `fa == fb`), and has a per-tick step < 1.0 unit.
- **Repro correctly:** force the granularity with `GE_D318B_CLK=N` (TEMP probe, lockstep N ticks/frame) and A/B N=1 vs N=2. Wall-clock runs on a slow host (WSLg renders ~5 fps → mixed clk 1–6) and `GE_DETERM=1` (advances per VI-retrace request, also mixed clk) both give uncalibrated results.
- **Where else to look:** any `for/while (numticks)` accumulator followed by a single threshold/floor consumer; D193 (AI locomotion rate) and D243 (cutscene `numticks` bursts) touched the same axis from the other side.
- **Frame-counter gates (D427/D451):** a gate that reads the current `g_ClockTimer` to rescale a frame counter (`88C % (rate*(clk>=2?1:2))`) is only exact at steady pacing. Prefer the tick accumulator already kept beside the counter (`field_890`) and test for a threshold *crossing* (`t/P != (t-clk)/P`): stateless and exact on average at any pacing.

## D15. A texture-rectangle idiom that is sub-1-native-pixel tall relies on the RDP's floor-based fixed-point scanline stepping — now replicated in `gfx_draw_rectangle` (D397, RESOLVED 2026-09-28)

GE's front-end vertical-gradient trick (`titleRenderFolderMenuBackgroundLines`,
`src/game/title2.c`) draws a tall image as 299 separate 1-scanline-tall
`gSPTextureRectangle`s, one per source row, each tinted by a per-row
interpolated `gDPSetPrimColor`. The lower-right Y coordinate uses the
universal N64 idiom `((y+1)<<2)-1`, which in U10.2 units is **3, not 4** — a
0.75-native-pixel-tall rect, not 1.0. This is correct *on real hardware*
specifically because the RDP's scan converter steps by truncating
(flooring) the fixed-point Y to an integer scanline before testing coverage,
so `y*4+3` still falls in scanline `y` and nothing else — the "-1" is a
hardware-truncation idiom, not a literal float height.

`gfx_pc.cpp`'s `gfx_draw_rectangle` does not replicate that truncation: it
converts the U10.2 corners straight to continuous NDC floats
(`ulyf/lryf = ±(y / (4·HALF_SCREEN_HEIGHT)) + 1`) and hands them to the GPU's
own continuous rasterizer, which uses pixel-center/coverage rules, not
floor-stepped scanlines. A rect that is 0.75 (native) pixels tall, stacked
299 times with each row offset by exactly 1.0 native pixel from the last,
does not reliably rasterize as "exactly the one scanline the N64 idiom
intended" under a continuous rasterizer — whether a given row rounds to 0 or
1 device pixel depends on where its fractional edges land relative to the
device pixel grid, and that phase drifts row-to-row (worse under any
non-integer native→window viewport scale, `gfx_adjust_viewport_or_scissor`'s
`ratioX`/`ratioY`). Stacked over ~300 rows filling the screen, sporadic
per-row rounding reads as a periodic horizontal comb/interlace — this is the
leading mechanism for D397's "interlaced" file-select background and intro
gun-barrel, and is a **first-render, not re-entry-triggered** artifact
(unlike D182), because it is a rasterization property of the geometry itself,
not stale state.

**Tell:** any GE front-end/menu draw that fakes a large image or gradient by
stacking many independent 1-scanline (or otherwise sub-1-native-pixel-tall)
`gSPTextureRectangle`s rather than one multi-row texture — the `(<<2)-1`
lower-right idiom is the signature to grep for. A single such rect is
invisible (sub-pixel rounding on one edge); many stacked ones make the
rounding pattern visible as banding.

**Fix (landed 2026-09-28, RESOLVED):** `gfx_draw_rectangle` (`gfx_pc.cpp`) now replicates the RDP truncation. After the sub-pixel offset is applied, it floors the U10.2 top edge to its scanline and the bottom edge to the *last covered* scanline — the RDP scanline range `[top_scan, bot_scan+1]` — before converting to NDC: `top_scan = uly>>2`, `bot_scan = (lry-1)>>2`, then `uly = top_scan<<2`, `lry = (bot_scan+1)<<2`. This is a **no-op for whole-pixel rects** (their edges are already `4k`/`4k−1`, and the `(<<2)−1` bottom idiom already yields `bot_scan` = the intended last row), so only sub-pixel-tall strips change. **Confirmed by a falsifiable 3-scale PCDUMP test:** the comb period is fixed at ≈3 *native* rows across 640/1024/1280 (window-period = 3×scale) — the beat of 0.75-px strips at a 1.0-px pitch — exactly the fixed-point-flooring signature, ruling out the scale-invariant LERP/CC factor. Verified by playtest: gun-barrel + file-select gradient render clean, comb gone.

**Not the cause (checked and ruled out for D397):** the CC/LERP scaling of
`ENV_ALPHA` as `value/255.0f` (`gfx_pc.cpp` around the `G_CCMUX_ENV_ALPHA`
case) is byte-identical to the Perfect Dark PC port's (`gfx_pc.cpp` in the
local `pd_port` checkout) — same formula, no special-cased "5-bit RDP
coefficient" scaling in either port. The real RDP color combiner's A/B/C/D
inputs are 8-bit values (PRIM/ENV alpha come from an 8-bit `gDPSetEnvColor`
field); there is no coarser-precision quirk to correct here. A uniform
darkening from a nonzero `ENV_ALPHA` LERP factor is very likely faithful
(possibly authored/original-dev-intentional tinting), not a bug — do not
"fix" it without an N64/1964-GEPD reference screenshot proving otherwise.

## D16. Split-screen: port-side "one full-screen viewport" assumptions break 2P+ (D418)

Two traps from the #99 split-screen bring-up:

- **Safe-area crop (`gfx_adjust_viewport_or_scissor`) caches the LAST SP
  viewport's Y range and stretches it over the whole window.** Right for the
  solo 220-line viewport, wrong for 2P+ (each player's viewport is a sub-rect):
  every player's view filled the window and the last-drawn (order is shuffled
  per frame, `get_nth_player_from_shuffled`) covered the rest -> alternating
  full-screen flicker. Fix = `gfx_set_split_screen()`. Any new port feature that
  assumes "the viewport is the screen" needs the same 2P+ gate.
- **Per-frame port hooks must sit on the path frames really take.** The
  scheduler calls `gfx_run` directly (`port/src/libultra.c`), NOT through
  `videoSubmitCommands`; a hook placed only in the latter silently never ran.
  Log once on the first state change when adding such a hook.

Debug recipe that found it: capture consecutive frames after the stage starts
(GE_PCDUMP range, or the harness `GE_STARTMP=<players>[,<stageIdx>]` +
`GE_MPVIRT=<players-1>` to start a match with no one at the menu) and look at
them — the symptom was obvious in one montage.

## D17. Un-stubbing a `-1` sentinel re-activates every dormant consumer of the value (D431/D434)

A port stub that forces a value to `-1` (D154 `texnum`, D135) can hide latent layout bugs in its other readers. When restoring a real value, grep ALL readers of the field first and check each for raw-layout reads and table-bounds assumptions. Instance: D431 made light-fixture hits return real image ids, which reached `chrprop.c`/`propobj.c` reading `((u8*)&g_Textures[n])[0] & 0xf` as a hit type -- on PC byte 0 is the low byte of `dataoffset` (LE bitfield layout, D67), so it indexed `g_HitTypeSounds[13]` with 0..15. Use the `.hitTexture`/`.hitSound` bitfields (as `chr.c` does).

## D18. A port feature that widens a shared range (draw distance, FOV) leaks into gameplay through every reader of the state it widened (D466)

`Video.DrawDistance` scaled the one far-clip value that both the renderer and gameplay read, so `room_rendered`, `PROPFLAG_ONSCREEN`, `CHRFLAG_HAS_BEEN_ON_SCREEN` and the fog intensities all grew with it, and AI scripts ("on screen", "seen", target-in-sight, spawn out of view) fired earlier than on N64. Rule: when adding a "see farther / wider" option, grep every reader of the state it feeds and split render from gameplay; the render consumer keeps the extended value, the gameplay readers get a stored copy computed at the authored value.

- **Tell:** `PROPFLAG_ONSCREEN`-style flags are dual-use (render gate AND AI input), so never gate the flag itself; store a separate verdict bit.
- **Techniques that worked:** run the original traversal twice with a port flag that pins the single far read (a static read, never `viSetZRange`) and snapshot the result; keep the "gameplay verdict" in an unused bit of a u8 flag byte (`prop->flags & 0x80`) written by every setter of the dual-use flag; store the authored fog values at load time instead of recomputing from the live multiplier.
- **Triage trap:** check whether a `PROPFLAG_*` hit is on `prop->flags` (runtime u8) or on `obj->flags` / pdef flags (u32 definition bits) before treating it as a reader (`propobj.c:8417`, `prop.c` 233-467 are the latter).
- **Remaining class member:** FOV/widescreen widening of `camIsPosInScreen` and `c_lodscalez` (D222).
- **Fixed-size per-frame budgets are readers too (D500):** the dyn.c vtx pool (`-mvtx`, as low as 40 KB) is bump-allocated with no bounds check and sized for what the N64 could see; widened views overran it (Aztec triangles). Look for unchecked per-frame pools sized by per-level tokens when a widening feature shows corruption only in busy scenes.
- **A pixel ratio is not a fog factor (D503):** "~97% fogged" was a pixel-colour ratio; derive any fog snap cutoff from measured vertex fog, not from it. And before blaming fog for a far object, do the cheap 4:3 + N64-FOV test: if it vanishes, the cause is the widened frustum, not fog.
- **Reveal, not regression (D503):** the N64's 16-bit framebuffer hid 2-5 level differences (near-full fog against haze); 32-bit output shows them, plus the room-scissor edges of nearly fogged objects. Measure pixel values against the fog colour before blaming draw distance.

## D19. A "click after the shot" report needs the trigger-hold duration, not just the state machine (D433/D467)
State-machine audits of a gun's fire/dry-fire path (GE: `gunTickHandState`, CLICKY weapons) are tick-driven and match the console at any tick/frame ratio; an extra click/sound that appears "with the shot" is usually the trigger still being down when the recoil state ends (about 14 ticks for the Golden Gun). Measure with `GE_STARTWEAPON` + `GE_INPUTSCRIPT` holds of 4/9/16 frames and a `state/mag/88C/890/clk` log at the sound-play sites before suspecting the audio layer; and remember `GE_QUITFRAME` counts frames from boot, the level's `g_GlobalTimer` starts ~270 later.

## D20. Running an RCP task inline on the scheduler thread delays retrace delivery (D481)
The N64 scheduler (`src/sched.c` `__scMain`) both starts RSP/RDP tasks and forwards each VI retrace to the game. On hardware the task runs on separate processors, so the scheduler is never busy. If the port executes the task synchronously inside `osSpTaskStartGo`, any retrace that arrives during it reaches the game late, and `boss.c`'s half-frame tick gate then skips the following retrace (33 ms frames). Tell: frame rate stuck below 60 at every graphics setting, moderate render and GPU times, and the lost frames failing the tick check (`skip_tick`), not the pending-gfx check. It only shows when the task takes a large fraction of a frame (slow hardware), so a fast dev box never sees it. Run hardware-side work off the scheduler thread and signal completion with the same events the hardware would.

## D21. `gDPLoadBlock` with dxt = 0 depends on the RDP's odd-row TMEM read swap; static assets need it emulated, the tex.c pipeline must not get it (D75)

The RDP swaps the two 32-bit halves of every 8-byte group on odd TMEM rows when *reading*, and compensates on *load* only when LoadBlock's dxt counter advances. A `gsDPLoadBlock(..., dxt = 0)` of a multi-row image therefore samples as "memory with odd rows pair-swapped". Rare's compiled-in assets that load this way (the Rareware logo's RAREWARE text, `DL_RAREWARETEXT`) are pre-swapped in the data and look scrambled ("interleaved/combed", identical at every texture-filter setting) if fast3d uploads them linearly. `tex.c` uses dxt = 0 for the whole runtime texture pipeline too, but there `texSwapAltRowBytes` was the matching pre-swap and D159 no-ops it, so those images are already linear. fast3d (`import_texture`) therefore swaps only dxt = 0 loads whose source is a compiled-in C array (`gfx_tex_source_is_c_array`). Generalisable tells: a texture that looks identically garbled at filter 0/1/2, interlaced along ROWS with a 2-texel horizontal shift, drawn from `assets/*.c`; decode the C array offline both ways before suspecting filtering/clamp. Counting how often a new texture-path branch fires on a level boot (a temporary env-gated log) caught a ~300-per-level over-reach before it shipped.

## D22. Per-frame counters: gate them with `portN64FrameStep()` (D486)

Decomp code that advances a counter once per *call* (per rendered frame) instead of by `g_ClockTimer` runs 2-3x faster in real time at the port's 1 tick/frame (and every frame when uncapped, `clk == 0`). D486 found three on the explosion/turret path: autogun shot counter (`unkAC++`), explosion part spawning, explosion/smoke shake decay. `port/include/porttick.h` `portN64FrameStep()` is the shared Rule-2 gate: true on every call at >= 2 ticks/frame (N64-identical), every second tick below, so the counter keeps the N64's 2-ticks-per-frame pace (the D427/D451 reference). If the gated counter also scales a per-event quantity by `g_GlobalTimerDelta` (autogun damage per shot), charge the full 2-tick frame on gated calls or the rate halves. Verify by A/B at `Video.FpsCap` 60 vs 30: the two must match. Any such gate is game logic and needs Rule-2 sign-off.

## D23. Region bring-up: tooling and port code silently assume NTSC-U (D258)

PAL/JP had never been built. What broke was all port-side: (1) asset emitters hard-coded `scripts/filelist.u.csv` (so on a PAL/JP ROM they would use US offsets with no error); (2) `romdata.c` treated "not PAL" as NTSC-U (rejecting a JP ROM's country byte); (3) port code referenced globals that exist only under a region-specific define (`LEFTOVERDEBUG` is US/JP-only), which surfaces as a PAL-only link error; (4) the decomp's PAL/JP filelists were incomplete and mislabelled. With a real ROM, prove every filelist row by bytes (same-name US file comparison, constant-shift search, header-walk for variable files) instead of trusting labels. Whenever port code touches a symbol inside a `#if` region block, check all three `REGION_DEFS` sets.

## D24. Decomp out-of-bounds writes that the N64 stack layout absorbed (D490)

Some decomp functions write past a local array in edge cases. On the N64, IDO's stack layout put a padding local (often a `pad[]` the decomp keeps for matching) right after the array, so the overflow was harmless. GCC lays the stack out differently, so the same write corrupts a live neighbour. D490: `sub_GAME_7F03ECC0` writes up to 6 entries into `s32 rem[4]` when an object's bbox is flat, overwriting `pts[0]` and giving every glass pane a phantom collision vertex (guards circled pads they could not reach). Tells: a bug that only appears for degenerate inputs (flat or zero-size boxes, coincident points); a value that is exactly 0 or a tiny denormal where a real number belongs; a `pad[]` local next to a fixed-size array in the decomp. Fix pattern: enlarge the array under `#ifdef AVOID_UB`, keep the original under `#else`, change no reads, so the result matches the N64's uncorrupted path.

Also the read side: D496 (`generate_language_specific_text_for_weapon` strcat'd onto an uninitialised caller stack buffer for 3+ players; init under `AVOID_UB`).

## D25. Cross-platform goldens: a fixed frame stem is only comparable at settled gameplay (D521)

`GE_PCDUMP`/`GE_QUITFRAME` step the port's *sim* frame counter (`port/src/video.c:1406` `++frames`, one per `portRenderGfxTask()` at `port/src/libultra.c:1256`), and retrace messages are dropped at the posting site when the game's queue is nearly full (`port/src/libultra.c:753`), so a slow box stretches wall time without advancing `frames` -- frame stems are comparable, wall time is not. What is NOT comparable is any stem inside the intro flyby, whose settle point is wall-clock paced (D117): on a ~54 fps Linux box the flyby was still running at frame 900 (settles ~830-1130 run to run) while the Windows golden at 900 was settled, which reads as a 92.9% "different scene" delta if reported bare. Tells: over-tol2 % >30% at one stem and 1-7% at the next; phash Hamming in the 80s; a dense dump whose consecutive diffs sit at 80-95% and drop to 1-5% once settled. Never compare across platforms with `GE_DETERM=1` (call-sequenced retraces: stable run to run, different frame -> sim mapping). Before calling a residual band a renderer bug, classify it: a constant ~20 delta confined to a screen band (Archives' top 3 grid rows, all three stems) is systematic and needs a same-sim-state capture pair; a uniform d 3-6 over the whole frame with cell means <= 11 (Cuba) is the dither/quantization noise floor. **RESOLVED 2026-10-05 (D525):** both residual bands were *save state*, not renderer — the pair that closed them was a re-round of the whole linux set with `data/ge007.eep` pinned present (Archives 19.956-24.554% -> 3.590-3.859%, worst cell 50.8 -> 2.31; Streets 1200's 16.0-148.4 cell-mean band -> 3.616-3.983%, worst cell 4.43). The diagnostic tell that separates the two: re-capture one side with the save present and the band collapses to the noise floor, while a renderer defect survives identical sim state.

## D26. Never bound a host address with an absolute number (D573)

A plausibility guard written as `p < 0x10000 || p >= 0x400000000ULL` encodes today's layout (DRAM at `0x7000_0000`, cart at `0x1000_0000`). It silently rejects every real pointer once the arena moves (macOS `PORT_ADDR_BASE`, the D441 above-4-GiB tier), and it accepts any unmapped address below the bound. Test the actual windows with `portAddrIsMapped()` (`portaddr.h`: DRAM arena views + mapped cart image). Tells: a feature that goes completely silent or blank (all SFX, all text) on one platform or arena flavour while the rest of the game runs; a guard comment that names the windows next to a literal that does not.

## D27. Rendering one display list twice: per-frame renderer state must not advance per pass (D578)

Frame interpolation (D578) draws each game DL several times. Everything a fresh frame starts from has to be the same for every pass: emulated RSP/RDP state, segment table, viewport caches, and the GL backend's noise seed (`frame_count` in `gfx_opengl.cpp`, which advances in `start_frame` and seeds dither noise; letting it advance per pass changed thousands of pixels on early-level frames). Do NOT restore caches that mirror live GL state (`rendering_state`). Tells: a pass-0 vs pass-N diff (`GE_INTERP_SELFCHECK`) that is large on a few frames (noise, dithered alpha) or 1-4 px on rare frames (a DL relying on the texture left bound by the previous frame). Also: never re-read a game DL after posting SP/DP done; draw every pass before it.

## D29. A "default depends on whether the user chose" needs the load-time `seen` flag, not the value (D578)

`configLoad` writes the registered defaults to a missing ini *before* subsystems init, so by `videoInit` the file already contains every key and its value cannot tell "fresh" from "chosen". Use `configIntKeyWasLoaded(key)` (the per-option `seen` flag from the last load) for fresh-install-only defaults (gamescope VSync off), and re-`configSave()` if the override must persist. Likewise a new sentinel for an existing numeric key (FpsCap Auto = -1) must not reuse 0 when old inis already give 0 a meaning, and the registered min must be widened or the load clamps it away.

## E. Process / method notes

- **Never `exit()` while another thread may be inside the GL driver (D344).**
  The GL context lives on the render (scheduler) thread; quit events arrive on
  other threads. Request the quit (`videoRequestQuit`), let the render thread
  `glFinish` + unbind at a frame boundary and park, then exit from the host.
  An unclean GL teardown bugchecked the maintainer's PC (0x119, HAGS on).
  Harness runs should end with `GE_QUITFRAME=<n>`, not a `timeout` kill.
- **Headless front-end scripts: turn the mouse off (D343).** In menus the
  pointer follows the real OS mouse (WI-2 absolute tracking), so the desktop
  mouse moves the in-game cursor mid-`GE_INPUTSCRIPT`. Put
  `[Input] MouseEnabled = 0` in the pinned test ini. Script "frames" were
  about one per rendered frame on the file select screen; calibrate with a
  log, not by assumption.
- **Per-slot headless scripts: `GE_INPUTSCRIPT_P1..P3` drive seats 2-4.**
  Same entry syntax as `GE_INPUTSCRIPT` (slot 0); "frame" counts that
  controller's reads. Mouse tokens and CHOLD/CREL are ignored on slots 1-3
  (one warning per script). Recipe for a scripted 4P split-screen run:
  `GE_STARTMP=4,<stage> GE_MPVIRT=3 GE_INPUTSCRIPT_P1=... GE_INPUTSCRIPT_P2=... GE_INPUTSCRIPT_P3=... GE_QUITFRAME=...`.
- **`textMeasure` height is 0 without a trailing newline (D343).** It only
  counts completed lines. Measure `"text\n"` when you need a height (front.c's
  folder text does this); the width is unaffected.
- **Periodic audio glitches: measure the host audio device before touching
  the pipeline (D322).** A clock-regular overflow/garble pattern (~5 min period,
  ~45 s bursts, independent of level and load) looked like a port timing beat
  and cost several game runs to chase. `tools_pc/sdl_drain_monitor.c` opens SDL
  exactly like `port/src/audio.c` with no game and no window; on the
  maintainer's Focusrite USB interface it showed the same ~312 s drain dips
  (to 88 %) outright, and running it on several SDL backends at once showed the
  culprit was SDL2's WASAPI path, not the device (DirectSound was clean; the
  port now prefers it on Windows). Run it first on any "audio gets garbled"
  report, and compare backends with `SDL_AUDIODRIVER` before blaming the hardware.
- Investigation loop is: reproduce → env-gated capped probe → root-cause
  → narrow `#ifdef PORT` fix → visual verify (`GE_PCDUMP` +
  `tools_pc/pixcount.py` vs `docs/reference/n64-footage-*`).
- gdb **launch** mode is too slow for timing-dependent faults; gdb
  **attach** to an already-running process is fine and fast.
- Check the [Perfect Dark port](https://github.com/perfect-dark-pc-port/perfect_dark) for the PD analogue before
  writing anything new; same Rare engine family.
- Don't re-investigate a closed §F finding or re-derive a format spec
  that already has a converter.
- **When re-implementing a ROM bitstream/codec offline, PORT the derivation
  from the decomp; never reconstruct it from the comment.** A half-right
  bitstream parser in this codebase does not fail loudly — it returns
  confident, plausible, wrong output. Three hits in four D236 passes:
  (1) a texture-header parse that omitted the leading control byte
  (`image.c:2568`) still produced sensible-looking formats and dimensions,
  and was only caught by counting implausible entries (1020/2699 vs 1/2699
  when correct) and noticing the format nibble only ever took values
  0/4/8/12 — the tell that a field was straddling a boundary;
  (2) omitting the per-image byte-align at the end of each LOD
  (`image.c:1096`: discard the partial byte, and skip a whole byte when
  already aligned) silently desynchronised every LOD after the first;
  (3) `texInflateRle`'s run-length `fudge` was *guessed* from the doc comment
  instead of ported from the loop at `image.c:1605`, and still decoded
  images — just with the wrong alpha coverage (66.7% vs the correct 43.1%).
  Practical rules: copy the arithmetic statement-for-statement even when it
  looks like it could be closed-formed; build a cheap global plausibility
  counter into the tool and print it every run; and cross-check one decoded
  artifact against an independent expectation (here, that a LOD chain's
  dimensions halve exactly and its alpha coverage stays roughly constant)
  before trusting any number the tool emits.

- **A negative result from a diagnostic is worthless until the diagnostic has
  been shown capable of producing the positive.** Two independent hits: D219's
  "verify diagnostic caps exempt the real target signature before trusting
  'clean'", and D236 pass 21, where a static setup scanner located GE's `PROP`
  enum with `startswith("typedef enum PROP")` — which matches
  `typedef enum PROPFLAG` hundreds of lines earlier, yielding an enum with **no
  `PROP_*` members at all**. Every prop id then resolved to `?` and every
  "foliage props placed" count came back 0, which is exactly what a clean,
  meaningful negative looks like. Build the positive control **into** the probe:
  have it print what it is capable of matching (`foliage props recognised (9):
  …`) and fail loudly when that set is empty, so the failure mode cannot be
  read as a finding. Applies equally to grep-based audits over generated C,
  where near-miss identifier prefixes (`PROP` / `PROPFLAG` / `PROPDEF_TYPE`) are
  the norm.

- **`docs/dev/findings-index.csv` is generator-derived** (`tools_pc/gen_findings_index.py`): the status cell is normalised from the `## Dxx` entry's §F summary-table row in `findings.md`, so hand-editing the CSV is silently reverted on the next regen (hit live in the D219/D252 M-158 session). Update the table row, then run the generator.
- **Every game launch rewrites `data/ge007.eep`** (the eeprom shim stores on
  every write; validation resets, cheat patches and normal saves all write).
  When restoring a specific save artifact for a controlled test (e.g. an issue
  reproduction), restore it *after* any sweep/verify run — or re-hash after
  each run — not before: `tools_pc/level_sweep.sh` alone boots the game 21
  times against `data/` and will clobber a pre-run restore (caught live in the
  D295 M-149 session; "verified" must mean checked at report time).
- **The port is NOT frame-deterministic** (D117): `osGetCount()` is
  wall-clock on PC, and GE is a variable-timestep sim
  (`frametiming.c waitForNextFrame` → `deltaFrames` = 60 Hz ticks of real
  time elapsed per render), so "frame N" differs 15–40 % between runs. Use
  `tools_pc/framediff.py <ppmdir>` (structural: 16×12 grid mean-color +
  non-clear-% + aHash, `--mask X0,Y0,X1,Y1` for the HUD, `--update` to
  refresh `tools_pc/golden/`); NOT an exact compare. A `GE_DETERM=1`
  fixed-tick mode was assessed not-narrow (redesigns retrace/tick
  semantics); design is in §F D117 if someone picks it up, after which
  `framediff.py --exact` becomes usable.
- **A "deterministic boot" flag (`-level_XX`) pins the level and starting
  state, but NOT the camera's later path through it — don't assume two
  captures from the same boot flag are comparing the same view.** D236
  pass 10 (M-155) found a render-mode-class triangle count that looked
  "run-to-run dependent" across separate captures using the same
  `-level_36` boot; three independent re-launches (including one with a
  full `GE_INPUTSCRIPT` sustained-rotation sweep) actually produced
  byte-identical, fully deterministic per-frame counts — the real
  variance was the boot's own scripted intro camera walking from an
  outdoor room into an indoor one at a fixed frame, and the two captures
  being compared had sampled before vs. after that walk (or against an
  unrelated live/free-play session entirely). **Before concluding a
  count/state is nondeterministic across runs of the same boot flag,
  correlate against a room/position probe (`GE_D104`-style) in the SAME
  run** to rule out "the camera simply isn't where you assumed it was
  yet" before chasing an instantiation or streaming bug.
- **A level's opening cutscene is not necessarily input-inert, and
  `GE_INPUTSCRIPT` stick holds during it are not necessarily useful.**
  D236 pass 11 (M-155): holding `SUP`/`SDOWN` from frame 0 of the
  `-level_36` deterministic boot changed which room the player occupied
  at the very first probe sample (`curRoom` 12/7/13 depending on the held
  direction) — the pre-transition window is NOT purely camera-scripted
  with input discarded, as pass 10 might suggest. But none of forward,
  backward, or a `START`-skip attempt could keep the camera in the
  outdoor room past the scripted indoor transition, which fired at
  roughly the same real time regardless of held direction and *earlier*
  when `START` was pressed to skip faster — i.e. the transition looks
  timer/event-driven, not distance-to-a-trigger-driven. **Don't assume a
  scripted sequence's transition point is walkable-around just because
  input has *some* visible effect during it** — test whether the specific
  transition you care about is time-gated vs. position-gated before
  investing in a nav script to avoid it.
- **Anything blocking on the scheduler thread throttles the whole sim**
  (D186, cf. D134). The gfx task runs synchronously on `src/sched.c`'s
  thread, and that same thread delivers VI-retrace events; any `sysSleep` /
  busy-wait on that path (frame-rate cap, a lock, an asset load) stops
  retrace delivery, so every game thread blocked on `osRecvMesg(retraceQ)`
  stalls with it. On console the CPU never waits on RSP/RDP/VI. A PC frame
  cap must therefore drop *presented* frames without sleeping that thread;
  `Video.FpsCap < 30` is currently just refused (clamped to uncapped) as a
  stopgap.
- **D24-implications; host-scheduling nondeterminism / fake priority
  semantics:** the pthread kernel does not enforce N64's 0–31 priorities
  (`osYieldThread` = `Sleep(0)`), so interleavings impossible on console can
  occur, and frame timing has host jitter. When a flaky timing bug appears
  (especially Phase 3 audio underruns), reach first for host thread
  priorities (`SetThreadPriority`: scheduler thread time-critical, tick
  normal) and the deferred `GE_DETERM` mode (D117); not for kernel changes.
- **A verification tool that shares the code's indexing convention proves
  self-consistency, not correctness** (D206; cost eight sessions). The port
  played every SFX one bank slot too high. Real cause: `struct
  ALInstrumentAlt_s` (`src/snd.h`) is a cast alias over the on-disk
  `ALInstrument`, and its `soundArray` member sits at struct offset **12** on
  N64 (three 4-byte words) but **16** on PC (8-byte pointer + 8-byte
  alignment). On N64 that offset-12 array deliberately aliases the on-disk
  `bendRange`/`soundCount` words so `soundArray[N]` == on-disk entry `[N-1]`
  (GE's `SFX_ID`s are 1-based by design); on PC the alias is broken and every
  ID resolved one slot high. It survived M-68/M-70's "exact match" of 200+
  requests because `exact_match.py` compared each runtime voice against a ROM
  decode *of the requested index* with a decoder that walked the bank
  0-based; `diff_bank.py` likewise walked N64 and PC layouts with identical
  indexing. Both faithfully reproduced the bug and reported a pass. Two rules:
  (1) when validating a **mapping** (index → asset, id → record, offset →
  field), the reference must be produced **independently of the code's own
  accessor**, an external rip, a published table, a hand-decoded sample, or
  the test only confirms the code agrees with itself; (2) when a count and an
  enum disagree by one (261 bank entries vs 262 `SFX_ID` members), suspect a
  **pointer-width struct-layout shift** in a ROM-serialized struct (the D3x
  class) before anything subtler; check every cast-alias struct's member
  offsets at 32- vs 64-bit.
- **`getenv()` is expensive on Windows (a locked, locale-aware linear scan
  via msvcrt.dll); never call it uncached inside a per-frame, per-draw-call,
  or per-item hot path** (D250, M-120). Dozens of `GE_*` debug-probe checks
  across the codebase already follow the safe pattern
  (`static int x = -1; if (x < 0) x = getenv("GE_X") != NULL;`), but a
  handful in `port/fast3d/gfx_pc.cpp`'s `import_texture()` (runs on every
  texture bind) and per-triangle/per-`G_SETCOMBINE` combine-mode checks
  didn't. A live WPR/xperf CPU trace (Microsoft public symbols resolved via
  `-symbols`) on a texture-heavy level found `msvcrt.dll!getenv` alone
  eating **50% of the hot render thread's total CPU time**; the game's own
  code was only 5%. Fixing the caching took the same scene from a hard
  ~45-50fps ceiling to a rock-solid 60fps, at every resolution tested, with
  zero other changes. The lesson generalizes: **any new `GE_*` env-gated
  probe added to a function that runs more than roughly once per frame must
  cache its `getenv()` at that call site**, following the existing pattern;
  don't assume "it's just a debug check" makes it free. `tools_pc/perf.ps1`
  (sister script to `debug.ps1`) automates this exact trace-and-analyze
  workflow for the next time a "runs slow but sim/GL-visible-cost checks out
  fine" report shows up.
- **Count a probe's events by its canonical one-per-call line, never by a bare
  field match** (D204, then D205/M-73 which re-made the identical mistake on the
  identical sound index). `GE_AUDIOTRACE` emits *two* lines per `sndPlaySfx`
  (a `dumppos=... bank=...` line and a `sndPlaySfx: t=... soundIndex=...` line),
  so `grep -c soundIndex=109` reports exactly double the truth. D204 already
  corrected M-63's "idx 109 fired 94 times in 60 s" on these grounds; M-73 then
  built a whole root cause ("guards stuck re-triggering, 256x/29.7 s") on the
  doubled count and pinned it on converted collision geometry, which M-74
  withdrew. Two general rules: (1) grep the timestamped call line
  (`sndPlaySfx: t=`), not the field; (2) **before calling a rate anomalous,
  compare it to the rate the data says is legal**; the "barrage" was ~6x
  *under* the AK47's own `SoundTriggerRate` ceiling, which one lookup in
  `assets/obseg/gun/gunWeaponStats.inc.c` would have shown. Corollary: a
  perfectly monotone index sweep in a trace looks like a broken `random() % n`
  but is often a deliberate round-robin counter in ground-truth code (e.g.
  `male_guard_yelp_counter`, `chraction.c:2454`); check the selector before
  reporting it.
- **"Regression vs. steady state" is decided by a build-and-compare, not by
  reading an old handoff line** (D133). Handoff prose like "the entire intro
  renders" is often aspirational; the author's intent, not a measured coverage
  number. Before bisecting a suspected render regression: `git worktree add` the
  commit whose handoff made the claim (COPY `data/`, never junction; see the
  data-dir-junction-hazard memory), build, capture the *same* `GE_PCDUMP`
  window, `pixcount.py`. A **pixel-identical** non-clear count on a static 2D
  screen (e.g. the legal/disclaimer framebuffer, 6677 px here) across two
  independently-built binaries proves the path is unchanged → not a regression,
  don't bisect. Clean up the worktree with `git worktree remove --force` (safe
  only because `data/` was copied).
- **D134; a dropped `OS_MESG_NOBLOCK` "interrupt" event is a permanent
  stall, and it looks exactly like D117 flakiness.** The port's SP/DP
  task-done events shared the scheduler's 8-slot `interruptQ` with the 60 Hz
  VI pacemaker. A gfx task runs the whole frame *synchronously on the sched
  thread*, so a slow frame lets the pacemaker fill the queue and the done-post
  is silently discarded → `curRSPTask` never clears → no further frames
  (`frames=2` heartbeat, retrace queue pinned `valid=8/8 ret=-1`). Rule:
  classify every posted event as **droppable** (retrace; N64 drops these too)
  or **must-arrive** (task done, DMA done); a must-arrive event needs
  guaranteed delivery, and `OS_MESG_BLOCK` is wrong whenever the poster runs
  on the queue's only consumer thread (self-deadlock); drop the oldest
  droppable message instead, and reserve slots in the pacemaker.
  **Before blaming a hang on D117 / machine load, run it N times and count**:
  this reproduced 2 of 3 boots on an idle machine and had been written off as
  sweep flakiness for ~8 sessions.
- **Watch item: `osYieldThread` = `Sleep(0)`.** The one place we fake
  cooperative behavior. If a level-sweep hot loop misbehaves under host load,
  this shim is the first thing to inspect. Keep as-is until then.
- **D155; an unclamped per-frame `deltaFrames` from wall-clock `osGetCount()`
  spirals the sim into a "hang".** The N64 was VI-locked so `waitForNextFrame()`
  never returned more than ~2 elapsed frames. On the port `osGetCount()` is
  wall-clock (D117), so any real-time stall (asset load at a stage/cutscene
  boundary, host thrash) makes `nextFrameTime` → hundreds/thousands. That value
  flows through `speedgraphframes` → `g_ClockTimer` and drives *every*
  `modelTickAnim` `while (numticks--)` and `for (i=0; i<g_ClockTimer; i++)` loop
  in the sim → one render becomes seconds of catch-up → heartbeat "hang", and
  the slow frame feeds an even bigger delta next time → unrecoverable. Symptom
  in a hang dump: `mainThread` parked in `modelTickAnim`/`modelConstrainOrWrap
  AnimFrame` under `chrTick`/`playerTick`/`lvlRender` across every dump. Fix:
  clamp `nextFrameTime` under `#ifdef PORT` in `waitForNextFrame()`
  (`FRAMETIMING_PORT_MAX_CATCHUP` = 6). Any other place the port lets an N64
  "number of elapsed ticks" value run unbounded is the same latent trap; grep
  for `g_ClockTimer` / `speedgraphframes` / `lvupdate*` consumers that loop.
  §F **D155**.
- **D156; a NaN / blown-up `f32` frame or speed drives an unbounded
  frame-stepping loop → hang.** `modelSetAnimFrame2WithChrStuff`'s `while (1)`
  (`model.c:3131`) walks one anim frame at a time from `framea` to `frameb`;
  `frameb` comes from `modelTickAnim`'s `frame += playspeed * speed` per tick.
  A cutscene anim transition with a near-zero blend/`timespeed`/`unkb0`
  denominator (`model.c:3436`/`:3477`, guarded `> 0` but not against tiny
  values) makes `model->speed`/`playspeed` huge or NaN → `frameb` huge/NaN →
  `floorFloatToInt` garbage → ~2^31 iterations → frozen (`frames=N` constant
  in the hang dump, distinct from D155's slowly-incrementing spiral). Fix:
  `#ifdef PORT` finiteness+magnitude guards (`!(x > -1e6f && x < 1e6f)` also
  catches NaN) on `frameb` before the loop and on `frame`/`frame2` before they
  reach `model` state. **When an N64 float pipeline feeds a loop bound or an
  array index on PC, guard it**; the console's fixed timestep + bounded
  anim/physics data never produced the degenerate value, so the decomp never
  checks. Suspect a misaligned `Model`/struct field (D100/D140 pun family) as
  the NaN source before blaming the data. §F **D156**.
- **D247; a visual "defect" report can be faithful, unmodified N64 behaviour;
  check the decomp's own constants before assuming a port bug.** User reported
  black bars top/bottom of the screen. The obvious port-side suspects (a
  present/letterbox path, a framebuffer-vs-window size mismatch) were all
  clean; no code anywhere sets `G_ASPECT_MODE_EXT` for GE, so fast3d never
  letterboxes. The real cause: `bondviewGetCurrentPlayerViewportHeight()`
  (`bondview2.c:7858`) returns `VIEWPORT_HEIGHT_DEFAULT` = 220 of 240 NTSC
  scanlines (`fr.h:34`, ~92% fill) whenever `PLAYER_OPTION_SCREEN` is
  `SCREEN_SIZE_FULLSCREEN`, the decomp's own default value, unmodified,
  no `#ifdef PORT` in sight. `VIEWPORT_HEIGHT_FULLSCREEN` (304, no inset) is
  a trap name: it's only reachable via the unrelated `cameraBufferToggle`
  branch, not normal solo play. This is GoldenEye's real TV-safe-area
  letterboxing, present on original hardware. Ruled out a stale EEPROM
  `Screen=Wide/Cinema` setting from earlier sessions as an alternative
  explanation by reproducing identically on a fresh EEPROM. **Lesson:**
  before chasing a `port/` fix for a rendering "bug," grep the reported
  geometry (viewport height/width, screen offset, etc.) back to its decomp
  origin; a visually surprising but *exactly reproduced* N64 quirk isn't a
  port defect, and the fix is to close the finding, not to write code.
- **D195; a targeted decomp-side fix (D72) blanket-disabled a whole PC-side
  feature instead of gating it on the GBI bit that actually distinguishes the
  broken case from the working one.** `gfx_sp_vertex()`'s PD-inherited
  envmap (`G_TEXTURE_GEN`) UV-generation block was removed wholesale to fix
  the Rareware logo (D72.1), on the reasoning "GE never generates texture
  coordinates from vertex normals." That's true for the logo specifically
  (lit, but doesn't set `G_TEXTURE_GEN`) but false for the engine in
  general: GE uses real RSP envmap generation for every shiny/reflective
  material (gold/silver weapon skins, chrome trim, reflective glass), all of
  which DO set the bit. Deleting the feature instead of gating it on
  `rsp.geometry_mode & G_TEXTURE_GEN` (which the reference PD port already
  does correctly) silently broke every one of those materials game-wide;
  they'd sample a fixed, usually-dark corner texel forever, reading as solid
  black. **Lesson:** when a PD-inherited block causes a wrong result for one
  specific draw, check what GBI bit *that draw* fails to gate on before
  assuming the whole mechanism doesn't apply to GE; a feature real N64
  hardware supports and GE's own assets exercise is not "PD-only" just
  because the first investigation happened to hit it on a draw that
  shouldn't have taken that path. §F **D195**.
- **D228; when two decode paths exist for the same underlying format,
  check them against each other for a swapped byte order, not just against
  the spec.** `palette_to_rgba32`'s `G_TT_IA16` branch (CI texture whose
  palette is intensity-alpha, not RGBA16) read `intensity = palentry & 0xff`,
  `alpha = palentry >> 8`; exactly backwards relative to the *already
  correct* direct-IA16 decode (`import_texture_ia16`) a few lines above it
  in the same file, which reads `intensity = addr[2*i]` (first/high byte),
  `alpha = addr[2*i+1]` (second/low byte), matching what `gfx_dp_load_tlut`'s
  `PD_BE16` byte-swap actually produces. A dim, fully-opaque texel (e.g.
  intensity=0x58, alpha=0xff) decoded backwards as bright and
  mostly-transparent; read as "white missing-texture patches" (AK47 and
  other metallic weapon materials, whose grayscale-metal-plus-opacity look
  is a natural fit for IA16 palettes). Two importers for the same source
  format existing side by side in one file is exactly the situation where
  one silently drifts from the other; when investigating a decode bug, diff
  the suspect path against its sibling path for the same format before
  re-deriving the bit layout from scratch. §F **D228**.
- **A Claude Code session's default `Bash` tool is NOT the MSYS2 MINGW64
  shell the build needs, even when `uname -a`/`$MSYSTEM` claim it is (M-140).**
  On this box the tool's shell is Git-for-Windows Bash (root mounted from
  `C:/Program Files/Git`), which sets `MSYSTEM=MINGW64` and reports
  `MINGW64_NT-...` from `uname` for compatibility — both of AGENTS.md's own
  “are you in the right shell” checks pass while `cmake`/`ninja`/`gcc` are
  still missing from `PATH` (they resolve at `/c/msys64/mingw64/bin` and
  `/c/msys64/usr/bin`, not `/mingw64/bin` — that path exists but is a
  Git-Bash stub, not the project's real MSYS2 install). Symptom if you build
  anyway with only Git-Bash's own `gcc`/toolchain state: `cmake: command not
  found`, or (if some `gcc.exe` further down PATH resolves) every compile
  fails with `Cannot create temporary file in C:\Windows\: Permission
  denied` — a native Windows exe's `GetTempPath` falling back to `C:\Windows`
  because the child process doesn't actually see a usable `TMP`/`TEMP` the
  way it does when launched from a real MSYS2 shell window. Fix: explicitly
  `export PATH="/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH"` (adjust if
  MSYS2 is installed elsewhere) before `./build-pc.sh`/`ninja`/`cmake` in any
  Claude Code Bash-tool session; do this once per session, first thing, not
  reactively after a mystery failure. Also: `cd` with a *backslash* Windows
  path (`cd C:\Users\...`) is unreliable in this same shell and can silently
  mis-parse to a mangled path on a later command in the same tool call —
  prefer `cd /c/Users/...` (forward slashes) for the build working directory.
  **The PATH fix alone can still leave the *link* step broken (M-141):**
  compiling succeeds but `ld.exe` fails with `cannot find @C:\Windows\Temp\
  ccXXXX: Invalid argument` if `TMP`/`TEMP` are unset or point at a
  non-writable/non-real path like a literal `C:\Windows\Temp` string — the
  response-file `ld` uses for the link command has to land somewhere this
  shell's child process can actually write and re-read. Fix: `export
  TMP=... TEMP=...` to a real writable per-session directory (the Claude
  Code scratchpad path works well) before `ninja`/`build-pc.sh`, not just any
  Windows-looking path string.
- **A backgrounded `ge007.x86_64.exe` launch from this Bash tool does not
  reliably die to `pkill -f ge007.x86_64.exe`** (M-155, D288 session): the
  process appears in `ps aux` as bare `ge007.x86_64`, no `.exe` suffix, so
  the `-f` pattern match on the full name silently fails and the game
  window (and its log-writing) keeps running well past the intended
  `sleep N` capture window — one session let a stray instance run ~90s
  longer than intended before it was caught. Use `taskkill //F //IM
  ge007.x86_64.exe` instead to reliably terminate it from this shell, and
  `ps aux | grep -i ge007` to confirm before moving on — don't trust a
  `kill`/`pkill` exit code alone.
- **Headless visual verification of a rendering bug is possible without a
  live human** (M-156/M-157, D252/D219 sessions) — combine `GE_INPUTSCRIPT`
  (scripted controller input, e.g. `Z` pulses to fire a weapon) with
  `GE_PCDUMP="lo-hi:step"` (writes `./ppm/frame_NNNNNN.ppm` — NOT a separate
  configurable output dir, just `./ppm` relative to cwd; `GE_MKDIR` creates
  it) in the *same* run, then actually open the resulting PPMs (Python
  `PIL.Image.open(...).convert('RGB')` reads them fine, no format quirks)
  instead of only grepping a probe's text log. A text-only probe proves a
  code path fired; it does not prove what ended up on screen — several
  long-OPEN findings (D290/D291/D294, and D252/D219's whole "rainbow
  particle" family before this session) were stalled for lack of eyes on
  the actual pixels, not for lack of a working probe. Build a low-res
  contact-sheet montage first (tile many frames small, e.g. 160×120, to
  scan for the moment of interest cheaply) before zooming into individual
  full-res frames — full Dam/Bunker1 frames are 3072×1728, too large to
  eyeball one at a time across a whole capture window.
- **A crash fault address of `0xffffffffffffffff` on x86-64 usually means a
  non-canonical #GP from a garbage-high-bits pointer (bits 63:48 not a sign
  extension of bit 47), not a computed `-1` sentinel** (cross-validated
  against the sibling GEVR VR port, same decomp lineage — see
  `scratchpad/GEVR-TRIAGE.md` item C; we independently hit the same register
  shape in D191). Two companion habits worth keeping: re-read map anchors
  from the freshly rebuilt map after every rebuild (a stale map silently
  resolves the wrong symbol), and confirm the fault PC actually disassembles
  on an instruction boundary before trusting a resolved symbol.
- **Frame-rate assumptions — read before proposing any non-60 Hz mode**
  (cross-validated against GEVR, `scratchpad/GEVR-TRIAGE.md` item B). GE's
  logic is delta-scaled through `g_GlobalTimerDelta` (~216 call sites); the
  PAL build (×1.2) is a shipping proof that delta-scaled code tolerates
  other rates. But: **Bond's walk is frame-rate dependent by construction**
  — `MoveBond` (`bondview2.c`) is an exponential approach toward a target,
  advanced once per frame with no timestep, so convergence is measured in
  frames, not seconds (GEVR measured ~1.487× walk speed at 90 Hz vs 60 Hz,
  ≈90/60 exactly). Turn/aim *is* delta-scaled; walk is not. High-refresh or
  uncapped presentation modes are therefore out of scope without a
  game-logic change, which is forbidden — we tick at fixed 60 Hz (D52
  pacing) by design, not as a limitation to fix. Also: `g_ClockTimer` must
  stay integer (24 iteration sites depend on it); of 44
  `/g_GlobalTimerDelta` divide sites, 40 are guarded (three different
  spellings) and 4 are not (front-end cast camera `front.c:8271-8273`,
  `propobj.c:~2393`) — those 4 rely on div-by-zero yielding NaN/inf without
  trapping on both MIPS and x86-64 SSE, matching retail behavior; do not
  "fix" them.

- **x64 Windows backtraces: unwind with the PE's .pdata, never walk RBP.**
  `-fno-omit-frame-pointer` on MinGW-w64 GCC does not give an RBP chain:
  most prologues set `RBP = RSP + N` (Win64 allows an offset frame
  pointer), so `[RBP]` is not the saved RBP and a manual walk dies at
  frame 1. `RtlLookupFunctionEntry` + `RtlVirtualUnwind` from the
  exception CONTEXT is reliable and needs no dbghelp/symbols (crash.c,
  2026-09-30). Print `va = preferred ImageBase + RVA` per frame so
  `addr2line -e ge007.x86_64.exe` resolves it even if the image was
  relocated. Test with `GE_CRASHTEST=<N>`.
- **Crossing msys -> native: pass files, not quoted strings; get paths from
  bash's own `pwd -W`.** The msys argv conversion re-escapes embedded `"`
  as `\"`, which `cmd.exe` does not understand, so an inline
  `cmd //c "... \"C:\path\" ..."` silently never runs (build-pc.sh's TMP
  probe was dead this way). And with Git Bash plus MSYS2 `usr/bin` on one
  PATH, `/tmp`, `mktemp` and `cygpath` can belong to different runtimes
  (different Windows dirs). Never trust `command -v cmake` for the MSYS2
  toolchain either: a pip-installed cmake can shadow it (2026-09-30).

### Poll-thread input must never re-point `g_CurrentPlayer` (D419)

`inputComputePad` runs on the scheduler thread (`joyPoll`), a real pthread, not the game thread. Any save/swap/restore of `g_CurrentPlayer`/`player_num`/`g_playerPerm` from there races the game tick's own `set_cur_player`: the restore can leave the game thread on the wrong player and it then spins in list walks that compare against `g_CurrentPlayer->...` (seen: `bondinvCycleForward` infinite loop after a split-screen respawn). Resolve the owning player explicitly (`g_playerPointers[slot]`) and touch its fields directly; for game functions that take no player argument, present a native button bit instead of calling them.

**A1 cross-tag (D492, 2026-10-03): serialized multi-byte fields are host-endian in this port.** Structs copied raw to a file (the EEPROM save via `geEepromRW`) store s32/u16 fields little-endian, while N64 images are big-endian. A raw-byte CRC over the region gives the same value on both, which hides the difference until the stored checksum words themselves are compared. Tell: data that is intact but fails validation, with `calc_crc` equal to the big-endian reading of the stored word. Any field inside the CRC range must be swapped *before* recomputing the checksum.

**A1 cross-tag (D455, 2026-09-30):** an exe-static address (array/global/function in `.data`/`.rodata`/`.text`) held in a `u32`/`s32` truncates on Windows (image base `0x140000000`; Linux 0x20000000 hides it). Binary tell: `mov r64,[rip+.refptr.X]` ... `mov r32,r32` before the pointer is used or passed. The address load may precede a `jmp` join, so an adjacent-instruction scan misses it; follow jumps. A census of the whole exe found only the D454 site; `_*Segment*` linker symbols are ROM constants (`.set` in `romassets_u.s`), not exe addresses, and are benign in `(u32)` casts.

**`GE_MEMPREDZONE=1` (D464): catch allocator overruns deterministically.** Set it before any run to pad every `mempAlloc*` block with a 64-byte pattern trailer and check at level unload, every 60 frames and on orderly quit. A hit prints `MEMPREDZONE: HIT ... caller=0x<addr>`; resolve with `addr2line -f -C -i -e build-pc/ge007.x86_64.exe 0x<addr>` to the allocation site, then compare its size expression with `sizeof` of how the buffer is indexed (an N64 literal stride vs a widened struct is the D461/D462 class). Zero hits is only "no overrun reached the trailer"; whole-bank allocations are unpadded until shrunk. Unset = one cached branch per allocation.

**Data-driven input mapping: factor the pure core, keep the old code as a test oracle (D469).** To refactor a hard-wired input block into a table without changing default behaviour, move the decision into a pure function over (raw source bits, bindings, previous-state, incoming mask) and keep a verbatim transcription of the old block next to it, used only by an env-gated boot self-test (`GE_PADMAPTEST`) that compares them exhaustively over the (small) input space. 2^15 source combinations x prev x ctx x incoming masks is ~21M cheap calls, ~1 s, and gives a byte-identity proof no live pad is needed for. Watch the side inputs the old code mutated implicitly (here the incoming `button` mask: the southpaw swap acted on keyboard fire too, so the pure function takes it as a parameter). Table edits arrive from other threads: the poll thread must rebuild into a spare buffer keyed by a cheap config signature and publish by atomic pointer, never parse (no `strtok`) or re-point shared state in place.

**Audio device/gain changes belong on the producer thread (D470).** The SDL audio path is a queue (`SDL_QueueAudio`), fed and sized only from `audioSetNextBuffer`/`audioGetAiLengthBytes`. To change the device live, have UI/event threads only set atomics and do the close/reopen at the top of `audioSetNextBuffer`; never close `dev` from the UI thread. Apply master gain to a scratch copy (never the game's buffer) and pass the original pointer through at 100 so the default stays byte-identical. `SDL_AUDIODEVICEREMOVED.which` is the opened device id for output devices.

**Overlay/menu input must name its owner pad; never hard-code seat 0 (D472).** When several pads can open a shared UI, keep a per-pad edge array (one shared `prev` flag masks edges and double-toggles), record the opener, and resolve the effective owner (opener -> lowest attached -> 0) at read time so a detach cannot strand the UI. Port-layer 2D that must pillarbox under native widescreen: wrap it in `PORT_HUD_ASPECT(CENTER)` and map the mouse through `vis = (4/3)/portNativeAspect()`.

### The options row table has two UIs; new row kinds need a front-end answer (menu PD alignment)
`port/src/optionsoverlay.c`'s `rows[]` is consumed by the F10 overlay and by `frontoptions.c` through the `optionsRow*` accessors. A row kind that only one UI understands (separator, Back, hub-only actions) must be hidden from the other in `optionsRowIsShown()`, and should be a `ROW_ACTION` with a key prefix so the section-reset and reset-probe loops (which skip `ROW_ACTION`) stay correct. Moving a row between sections silently changes what that section's "Reset to defaults" resets: re-run `GE_WSPROBE_RESET` after any regroup.

### Never put a blocking vsync swap ahead of the draw the game is waiting on (D578)
A render worker that must post "task done" after drawing must not swap (a blocking VSync present) before the draw: under a compositor (gamescope) each swap blocks a full refresh and the game misses retraces while CPU/GPU idle. Draw, post done, then present; derive interpolation alphas from predicted vblanks (swap-return times), not a free-running timer.

## D28. A "fall back to exact" gate on a per-tick rate needs a graded response, not a cliff (D578)

**Revised (D958):** grading by pulling the in-between alphas toward 1 spaces a tick's images unevenly (0.75 / 1.0), which reads as a double image at 120 Hz; even spacing matters more than a smaller blended offset. Fix the hole at its source (REACH) and keep only a hard exact cutoff. Check that your motion metric sees the alphas actually drawn.

A fallback that turns interpolation off for the whole frame above a low threshold (1.5 deg/tick view turn) fired on ordinary stick turns (9-64% of frames on a 90 Hz Deck). Prefer pulling the blend alphas toward 1 in proportion to threshold/measured (bounded offset, still smooth) and reserve full fallback for genuine cuts. Also: the display list references live game memory, so deferring a draw past SP/DP done is unsafe without copying every referenced buffer.

A second, unscaled cliff hid behind the first: the modelview 6 deg/tick gate set "exact" directly, so softening the projection check changed nothing. When softening a fallback, grep every writer of the fallback flag. Also: a per-pass cost estimate must divide by passes actually drawn (discarded restarts included) and clamp single outliers, or one exact restart collapses the pass budget (D578).

## D30. Detect "the culled set changed" from a stable per-item id in the DL, not from matrix pairing (D578)

When a game builds its visible set and per-item clip rects for the current camera only, an interpolated pass cannot repair a changed set. The cheapest exact detector is a per-item marker already in the DL (GE: `gSPSegment(14, room vertices)` before each room's `gSPDisplayList`; the base is unique per room). Record the sorted unique ids per game frame and compare prev -> cur; do not infer it from matrix-pairing counts (rooms share matrices). Clip rects derived from a recursive portal descent are path-dependent intersections, so they cannot be recomputed per portal in isolation.

## D31. A render worker must not read live game state; snapshot it on the game thread at task submit (D578)

With the D481 render worker the game thread is already building frame N+1 (running `bgDetermineVisibleRooms`, resetting per-frame arrays, replacing matrices) while frame N is being drawn. Any port-side code that re-derives something from game globals at draw time (here: replaying the portal traversal) sees a half-updated mix: counts and arrays disagree mid-compare, matrices point at the next frame's allocation. Capture what the replay needs on the game thread at the one synchronous point per frame (`osSendMesg(sched_cmdQ, gfx task)` in `rspGfxTaskStart`; recognise it by `msg == g_gfxTaskSettingsList`), key it by the display-list pointer, and read only the snapshot (plus truly static level data) on the render side. A probe that compares live game output with a replay will report "extra/missing" noise that is really this race.

## D32. A replay of game code at an interpolated camera needs the camera in the game's own matrix convention (D578)

GE folds the camera lookat into the room projection (`field_10E0 = lookat * persp`) while `field_10CC` is the world-to-view matrix bg.c culls with, in a different (unscaled, un-offset) position space. To get the second at a blended camera from the first: `L = P * persp^-1` (row vectors; `matrix_4x4_multiply(a,b,r)` means `r = b*a`), take rotation and camera position from `L`, convert the position delta back with the world scale (`D_800364CC`), rebuild `field_10CC`. Verify the derivation on exact frames first (derived rotation == `field_10CC` rotation, `(cam - model_pos) * scale == derived position`): both held to 1e-5 / 3e-3, which also proves the multiply-order and layout assumptions before any blended frame is trusted. Accept a projection pair as "the room projection" only when that rotation check passes, and cache the replay per pass: pure-perspective and HUD loads between room draws must not flip a room's scissor between two code paths.

## D33. "Enable depth clamp" is not a fix until you find every far-plane reject, and read the matrix layout before editing a column (D578)

A GL-side `GL_DEPTH_CLAMP` is moot when the software RSP already drops whole triangles on the CPU (`z > w` CLIP_FAR trivial reject): audit CPU rejects before blaming or relying on the GL clip stage, and check whether the clamp is already globally on. Separately, when patching a perspective matrix that GE pre-multiplies by a lookat (`lookat * persp`, row vectors), the z column is `A*L[i][2]` for the basis rows and `A*T.z + B` for the translation row (T is nonzero: the lookat is built from camera-minus-model-origin). Reading row 3 as `k*L[2]` is a column-vector habit; the result is a heading-dependent tilt, not a clean plane shift.

## D34. Diagnose "geometry vanishes" by counting outcomes and capturing the frame, not by switching features off one at a time (D578)

Eight A/B switches on a visual dropout (far clip, depth, cull, scissor, projection lerp ...) all failed to move it; two cheap instruments did what they could not. Per-room triangle fate counters (seen / rejected by plane / culled / eye-crossing / emitted), compared between the suspect pass and the reference pass of the SAME frame, showed the CPU side was equal and eliminated a whole class at once. Two traps: (1) log both directions (or an aggregate), never only the losses, or selection bias manufactures a "systematic loss"; (2) an automatic capture trigger must be insensitive to legitimate change. An interpolated image can only contain what the previous and current exact frames contain, so "differs from BOTH neighbours" isolates real glitches, whereas "differs from the exact frame" fires on every camera turn and burns the capture cap.

## D35. A CPU-side clip must clip where the GPU would, and the GPU runs with depth clamp (D579)

`GL_DEPTH_CLAMP` is on globally (`gfx_opengl.cpp`), so GL never clips at the near plane: geometry between the eye and the near plane is drawn, as on the N64. The D543 CPU clip, added to stop attribute extrapolation across the camera plane, cut at `z = -w` and so deleted exactly that geometry, and a wall the player hugs vanished (#150, a v0.5.0 regression). The cut belongs at the camera plane (`w = eps`), with fog for clip-created vertices evaluated at `max(z/w, -1)` so the near-plane haze is unchanged. Before adding any CPU reject or clip, check which GL clip stages are actually live; see also D33.

## D36. Under VRR the swap is not a clock: pace presents from one continuous grid (D583)

With G-Sync/FreeSync a blocking swap returns when *we* present, so swap-return gaps measure our own cadence; any scheduler that derives its period or phase from them (or rebuilds its slot grid per game tick from the last swap) feeds back and wobbles, and a VRR OLED shows every frame-time change as a brightness change. Present from one continuous grid at the display period, snapped to exactly tick/N when within ~1% (no beat between the game clock and the display clock), re-anchored only on a real stall; never drop a queued present when a new game frame arrives (ring), base the ready time on the measured whole-frame draw (capped, so load frames are not learned), and avoid letting a queued present fall due during the next frame's draw. Measure cadence with a gap histogram, not presents/s alone.

## D37. Interpolation gates: never normalise a tiny measurement by (1 - alpha) near 1, and measure before any widening (D583)

A per-tick rate estimated as offset / (1 - alpha) amplifies anything that is not proportional to (1 - alpha): float rounding in an acos (~0.05 deg) and a fixed offset added by a later step (the far-clip widening read as 0.16 deg) became 1.5-3 deg/tick on passes with alpha just under 1, and every such frame was redrawn from scratch for a change nobody could see. Measure on the value before any post-processing, and only where the denominator is large or the measurement well above its noise. Count what each gate costs (redraws per 10 s), not just how often it fires.

## D38. Pair cameras by nearest, not one-to-one; and an exact fallback should draw once (D583)

GE loads the same camera projection once per room/object (~60 per pass). Pairing each load one-to-one with the previous frame's loads runs out of partners whenever the count changes (a set of rooms entering or leaving view) and pairs the leftover with another kind of projection: one object is drawn at the wrong camera or depth on an in-between present and appears to flicker in step with the room change. Pair a camera with the nearest previous camera even if already claimed, and give identical source matrices an identical result within a pass (memo). Separately: when a frame falls back to exact, draw the exact image once and copy it to the remaining present slots; redrawing n identical passes is pure cost.

## D39. Behind-camera triangles still need a facing test: use det[x y w], not "skip" (D584)

Dropping the cull for triangles with a vertex at w < 0 (because x/w is undefined there) draws both faces of two-faced translucent walls (Cradle catwalks) and reads as flicker at every frame rate. The homogeneous determinant det[x y w] is the correct facing test for any w: for all w > 0 its sign equals the NDC cross, and for mixed w it equals the classic XOR behind-eye flip, with no division. Also: when bisecting on a test box, use builds made from a known commit; a backup's file name is not its provenance (D584 lost one round to a mislabelled binary).

## D40. Deck draw cost: count before optimising, and never redraw past the budget (D583)

On the Deck (Game Mode: stderr is dropped, so instruments must go to ge007.log via sysLogPrintf), a heavy pass is ~6 us per batch, and batches track texture changes about 1:1. A counter at the top of `import_texture` counts lookups, not uploads; split hits, misses and time before concluding anything. "Skip the rebind when the same texture is re-issued" looked like a win on paper and changed nothing: consecutive batches really use different textures. For interpolation, any decision that redraws a whole pass (softened restart) must check the measured pass time against the refresh budget first: one slightly-off in-between image is invisible, a missed present is not.

## D41. A long frame time on one render thread is not draw cost until you line presents up against draws (D583)

**Also (D958):** a "slow texture import" may be the driver, not your decode: one `glGenTextures(1, ...)` blocked 20-86 ms a few times per level load on NVIDIA while the next call took microseconds. Time GL object creation separately from decode, and generate names in bulk outside the draw path.

Before optimising a "slow" interpolated frame, check what its time contains: with one worker that both draws and presents, a frame's measured draw includes nothing but work, yet the presents queued behind it go out late by up to the whole draw, and the symptom (uneven 8/14 ms gap pairs at full present rate) looks exactly like an over-budget pass. Profile on-CPU time (`perf` works on SteamOS, `perf_event_paranoid` 2 is enough for your own process) and rule out the GPU clock (QAM Manual GPU Clock) before touching batching; then log each draw's start/end next to each present's due/late time (`GE_INTERPLOG=<n>`). On the Deck in Game Mode, gamescope only shows windows Steam launched: a harness started over ssh runs hidden and throttled, so launch through a Steam shortcut (`tools_pc/deckrunner.sh`).
## D42.. Combiner alpha only reaches the framebuffer through the blender: no FORCE_BL, no blend (D414)

fast3d's `use_alpha` (blender inputs CLR_MEM/1MA) is a heuristic for "this is an alpha-blended draw". On the RDP the blender only acts on interior pixels when `FORCE_BL` is set (or via coverage/`CVG_X_ALPHA`); a render mode with XLU-style inputs but no `FORCE_BL` is opaque regardless of combiner alpha. Vanilla GE never noticed because its combiner alpha there is `SHADE` alpha (255). A mod's DL with cycle-2 alpha `(0,0,0,0)` drew fully transparent = black. GL blend is now gated on `FORCE_BL | CVG_X_ALPHA`.

**Tell:** rasterized with correct depth, immune to vertex-shade boosting, correct raw texels, black output. **Bisect fast:** output raw `texVal0/texVal1` in the fragment shader (bypasses combiner + blend); if that is right, the fault is combiner or blend state, not textures.

## D43. A capture taken through the feature under test is not ground truth (D628)

`GE_TEXDUMP` dumps what the GL upload receives, which is the *texture pack's*
image whenever a pack supplies that texnum - so dumps captured with
`Video.TexturePack` set cannot validate a pack join: the hold-out compares the
pack PNG with a dump of itself and scores a perfect 1.000. 52 of 346 dumps in
one such set were pack-substituted, and the false "pack and ROM textures are
the same size" premise read off them then gated the matcher down to nothing
(real packs are 4x-128x upscales). Two habits avoid the whole class: capture
ground truth with the feature OFF (and record in the dump dir which switches
were set), and before trusting a precision number, check that the hold-out's
dims/format still look like the *source* data rather than the replacement.
A 100 % score on a derived metric is a circularity smell, not a result.

## XBLA CAFF/Xenos reader is shared (port/src/xblacaff.c)

The CAFF container + Xenos texture decoder live in `port/src/xblacaff.c`
(`xbcaff*` / `xbtex*`), oracle `tools_pc/xbla/{caff,x360tex}.py`. Check any change with
`python tools_pc/xbla/xbcaffcheck.py <default.bin>` (needs numpy; builds the C side with
mingw gcc). Quirk: writing C source from a Python/heredoc generator on Windows mangles
`\0` and `'\'` escapes and emits CRLF; verify with `od -c` and `grep -c $'\r'`.

## XBLA rendergraph walk is shared (port/src/xblamesh.c)

`xbmeshBuild()` ports `tools_pc/xbla/xbla_rooms/mesh.py` `xbla_mesh()`/`material_texture()`;
check with `python tools_pc/xbla/xbmeshcheck.py <default.bin> <uvscale>` (needs numpy). Quirks
carried over on purpose: the ibs table is first-wins (`setdefault`); prim 13 emits all (0,1,2)
tris then all (0,2,3) tris (not interleaved); vertex colour bytes are A B G R. Writing the
Python-side check via a shell heredoc that also pipes to `python -` hangs the tool shell; use
the file-write tool for source files.

- **Host buffers referenced from GBI words must live at or above 4 GiB (D913).** fast3d's `seg_addr()` passes a `w1` through untouched only when it is >= 4 GiB; anything lower is decoded as an N64 segment/DRAM/cart address. The port reserves only parts of the low 4 GiB (DRAM, cart, stacks), so plain host `malloc()` can return e.g. `0x71482268`, which then reads as garbage (XBLA prop stand-in tile -> AV in `gfx_tex_normalize_source`). Runtime-built vertices, display lists and texture images go through `xblaArenaAlloc()` (`port/src/xblaarena.c`, mapped at a 64 GiB+ hint). A headless run can pass by allocation luck; this crashed only on the maintainer's run.
- **Port-side growth of a STAGE-bank budget must leave the level load what the N64 bank left it (D929).** boss.c sizes the room pool and dyn.c the display-list halves *before* `lvlStageLoad` runs, so any scale-up (D294 pool scale, the XBLA route's every-room pool, D917's x8 halves) clamped only to "bank minus a little" starves the load: `mempAllocBytesInBank` spins = a black window, `frames=0` heartbeat, a `memp OOM` line. Keep the load its N64-equivalent leftover (+ margin for PC struct growth) and log the need against the pool (`every room X KB, room pool Y KB`; `STAGE bank after level load`). A level that loads by luck at one `-ma`/`-mgfx` pair (Surface) fails at the next (Surface 2).
- **XBLA dump: the route reads `new/background/<dir>/default.bin`, not `original/` (D929).** Host oracles pointed at `original/` see a different, smaller mesh (Bunker 4913 vs 23717 tris, other shader literal counts) and every per-triangle comparison fails.
- **Never pass XBLA-arena memory through `osVirtualToPhysical` (D946).** It is `portHostToN64`, which truncates anything outside the DRAM window / image to 32 bits; arena pointers (>= 4 GiB) go into GBI words raw (`w1` is `uintptr_t`). A truncated address can land inside the DRAM window and read garbage without crashing - the D930 sky passed its smoke that way.
- **CAFF asset ids are 1-based (D934).** A file record's asset id names table entry `asset - 1` (Dab `caffAssetName`); reading entry `asset` gives the *next* asset's name. C = Python oracles cannot catch it when both readers share the mistake - check a name rule against a file whose names you know (the window prop: pane `_0x05828295.bin`, reflection map `_0x00B5FD45.bin`). Our `XbTex.name` keeps the old reading only because the texture-map guard and `xbla_map.csv` were written from it; name rules use `aname`.

## XBLA material pass is shared (port/src/xblamat.c)

`port/src/xblamat.c` ports the triangle passes Dab's `gebeanstage.c` `build()` runs (markBacked
gebeanstage.c:1794, markFights :1861, markDecals :2046, clampCutouts :2292)
against `tools_pc/xbla/xbla_rooms/` (mesh/emit/decals). Check with
`python tools_pc/xbla/xbmatcheck.py <default.bin> <uvscale>` (needs numpy +
mingw gcc on PATH; builds `tools_pc/xbla/xbmatcheck.c`). Carried over on
purpose: the grid cell-product is `long` where Dab keeps `s32`
(`xblamat.c:65`) because the product can overflow s32 before the >4096 check.
Known Dab-vs-Python delta: Dab's `decalOnOther`/`markDecals` keep back-to-back
candidates (cosang <= -DECAL_COS) unless *both* triangles are culled
(`backed||fights`), while the Python `decals.mark_decals` skips all
back-facing pairs. On the Dam level that is 9/110444 triangles (all C=1/py=0,
cosang ~= -1.0); the driver gates on the Dab rule (0 diffs) and reports the
strict comparison informationally. float32 vs float64 shows no observable
difference on Dam.

## XBLA level deal is shared (port/src/xblalevel.c)

`port/src/xblalevel.c` ports the build() level route of Dab's `gebeanstage.c`
(takeBackdrop :2184, the deal + far-triangle move + per-room lists
:3115-3203, the hidden-room test :3197-3225 with fileTriNearBean :549)
against `tools_pc/xbla/xblevelcheck.py` (N64 file-room seg vs XBLA mesh;
backdrop ordinals vs `backdrop.classify`, the deal vs a brute-force point-
triangle distance over every file triangle, s16 fit, conservation,
optional offline-assign comparison). Quirks the oracle pinned down:

- **The room boxes are the room file's own boxes, not the grid's.** Dab's
takeBackdrop level extent comes from `g_Rooms[r].bbmin/bbmax` (the room
file's bounding boxes: every file triangle). `xbmGridAdd` skips a triangle
that spans more than 4096 cells, so deriving the boxes from the grid (the
first draft of `xblvFileFinish`) under-reports the extent and changes the
backdrop's `past > size/3` test. They are accumulated per triangle in
`xblvFileAddTri` instead; a room with nothing keeps min > max.
- **The walk includes water.** `xblevelcheck.c` builds the mesh with
XBMESH_WATER: Dam has 20000 stride-36 water triangles (material's last
picture as the colour) that Dab's collect() deals like any other triangle;
the Python side must pass `water=[]` to `mesh.xbla_mesh` to match (110444
tris, not 90444).
- **`outside == total` short-circuits the reach test.** A picture is the
backdrop when every one of its triangles is outside the level's X/Z extent,
regardless of how far it reaches past. Dam's ordinal 45 (64 triangles,
all outside) rides this branch with `past` 5883 < size/3 6287.
- **XBLV_DBG:** `xblvTakeBackdrop` prints the decision inputs of every
flagged material (total/outside/past/reach/size) on stdout, env-gated,
before the oracle's counts line.

## XBLA C files: the N64 headers shadow libc in the game build

`include/stdlib.h` and `include/math.h` (the N64 decomp's) win over the host headers when a
`port/src/*.c` file is built into the game, so `qsort`, `floorf`, `fabsf`, `sqrtf`, `roundf`,
`realloc` etc. come out as implicit declarations. GCC happens to fall back to the built-in
signatures for some of them, but not all. Host oracles (`tools_pc/xbla/*check.c`) build with the
real headers and hide this; declare what you use with `extern` (see the top of `xblamesh.c`,
`xblamat.c`, `xblaleaf.c`) and grep the game build log for `implicit declaration` in new files.

## XBLA runtime rooms: serve a room whole, and GE's opcodes are signed (D914)

- **GE's GBI opcode macros are `s8`.** `G_ENDDL` is `(G_IMMFIRST-7)` = `(s8)0xB8`, so
  `(uintptr_t)G_ENDDL << 24` sign-extends into a 64-bit Gfx word (`0xffffffffb8000000`) and
  fast3d ends the list with D146 `unknown GBI opcode 0xffffffb8`. Port code that builds raw Gfx
  words from GE's opcode macros casts through `uint8_t` first; `gSP*` macros mask and are safe.
- **A served room loads whole or not at all.** `bgLoadRoomModelData` checks each part (Vtx,
  primary, secondary) against what is left of its block on its own. The N64 file's rooms always
  fit, but an HD room's Vtx can miss a first load's block (`memaGetLongestFree`) while its display
  list still fits, and the room is then drawn with segment 0x0E = 0 (a fault at the D441 DRAM
  base 0x90000000). Anything that replaces room data with something bigger must check the whole
  size up front (`xblaLevelRoomNeed`) and size the room pool for it (`portRoomPoolScale`).
**"Faithful" input mode = emit native bits and add nothing (D643).** A port that routes pad buttons to PC *actions* (dedicated use/reload calls, crouch, gadget cycle) cannot also claim to be the N64 pad: the game's own handlers (e.g. B = use-else-reload) only run on the native bit, so a button bound to two actions double-fires, and a fixed menu lockout reinterprets faces. For a strict mode, give the published bind table a native-button layer, zero every port-action mask in it (so side paths that read the action bitset, like a dedicated use/reload hook, go inert without being touched), and make the pure mapper `orig`-flagged and context-free; prove it with the same boot self-test (per-source table across stage/menu/tank). Also stop role-swapping sticks to match the game's selected style: a virtual pad keeps left = analog, right = C.

## D44. RDP IA4 is I3:A1; a decode tweak justified by "hardware layout" needs a texel dump (D644)

IA4 = 3-bit intensity + 1-bit alpha (nibble = I<<1 | A). An I2:A2 decode (D266) turned the A=0 nibbles 2/4/6 into semi-opaque black and drew the file-select crest on a dark square. When a texture's transparent texels render opaque, histogram the raw nibbles/bytes (`GE_TEXRAW` + `GE_D526` for the draw's fmt/oml/comb) before touching blender or alpha-compare code: the importer's alpha expansion is the cheapest suspect.

## D45. Interpolating GE: rooms carry the camera in the projection, props carry it in the modelview (D954)

GE loads two projections per view: `field_10E0` = perspective * lookat for rooms (modelviews are scale*translation), and the plain perspective `projmatrix` for chrs, doors, props, glass, explosions and the gun (camera baked into each modelview; LOD reads `-m[3][2]` as view depth). An interpolator that blends only the projection moves the rooms and leaves every prop at the exact camera, which reads as props flickering against the world at high frame rates only. Give the plain perspective the room camera blend (`P * R^-1 * Rb`, row vectors, `R = L * P`), and stop before anything camera-attached (the gun inherits the loaded projection; its `gSPPerspNormalize` marks the boundary). Check the matrix order at runtime (`R * P^-1` affine) instead of assuming it.

## D46. GE models are matrix-skinned; every view matrix is relative to the current room's origin (D955)

Chrs and objects load per-joint matrices from `model->render_pos` through segment 3 (`gSPSegment(3, render_pos)` in `subdraw`); the vertices are the model file's shared static arrays, so per-object identity lives in the matrix block, not in vertex buffers (interpolate matrices, keyed by (Model*, joint); never by draw ordinal, which shifts with LOD, weapons, hats and decals). Those matrices have the camera baked in, and every view matrix (rooms, props, the lookat in `field_10E0`) is relative to `current_model_pos`, the current ROOM's origin, which jumps at a room change: anything that compares matrices across ticks must rebase by the camera delta and treat a room change as a discontinuity.

## D47. A pointer the game thread snapshots for the render worker must be proven fresh, not just in range (D956, D957)

`model->render_pos` is written only when the model is drawn; an on-screen prop that was not drawn this frame keeps old slot contents (D956: the Deck crashed decoding float bits as an address). "Points into this frame's half of the dyn pool" is necessary but not sufficient: the halves alternate, so a block last drawn an even number of frames ago passes and now holds unrelated data. Prefer render-side proof (the frame's DL actually loaded that block) over game flags such as `PROPFLAG_ONSCREEN`, and treat non-finite floats from such a block as untrusted (NaN passes every `<`/`>` gate). Write the range test as `p >= lo && p < hi && (hi - p) / size >= n`, never `p + n * size > hi`: a pointer of -1 (or a sign-extended 0xffffffff after widening) wraps the sum and passes (D958). A serial bumped once before the writes is not a seqlock; bump odd before and even after with release/acquire, and fill an array entry before publishing the count.

## D48. GE prop child lists are newest-first: walk `->prev` (D957)

`chrpropReparent` (`chrprop.c`) makes `host->child` the newest child and chains older siblings through `prev`; the head's `next` is NULL. Every game walk uses `child = child->prev` (`propobj.c:1021`). A port-layer walk with `->next` sees only the newest child.

## D49. Kill switches guard the first read, and hot-path probes cache their getenv (D956, D957)

`GE_INTERPOBJ_OFF` skipped the blend but still decoded `render_pos`, so it would not have avoided the D956 crash: check a switch before the first read of the data it guards. A debug probe's `getenv()` inside `import_texture()` (runs on every texture change) recreates the D250 ~50% render-thread cost: cache it in a static, and grep new `getenv(` calls in `port/fast3d` before each release.

## D50. Port tables filled by a per-frame render hook need a valid flag and a reset (D957)

If game code reads a port-side table that a render-time hook fills (D466's room table, read by AI in `propsTick`, which runs before `bgLevelRender`), the first tick after a level load or a live toggle reads the previous contents. Give the table a valid flag, reset it on level load and on activation, and fall back to the game's own value until the first store.

## D51. Convert-then-overwrite must prove the backup before touching the original (D957)

A save converter that writes `x.bak` and then truncates `x` must check the backup write and close (disk full, permissions) and should write the result to a temp file and rename it, so no failure leaves zero good copies.

## D52. A shared N64 fallback macro is identity only where the original was a plain cast (D957)

`#define PORT_N64PTR(T, x) ((T *)(x))` in a file's `#else` keeps the N64 build byte-identical only at sites that were already plain casts. Replacing `PHYS_TO_K0(x)` (or any other conversion) with it silently changes the N64 build (D957 R12, `texSelect`). When a game line needs a different PC expression, `#ifdef PORT` the line and keep the original in `#else`. Related: build every "is this mapped" test from the same base-aware constants the mapping used (`CART_HOST`, not `CART_BASE`), and give target-side scripts a stated list of required POSIX tools (stock macOS has no `timeout` or `md5sum` and ships bash 3.2).

## D53. Dropping a per-frame clear makes every render target's lifetime your problem (D957)

D579 removed the port's per-frame color clear to match persistent N64 VRAM. That is only correct while the targets really persist: FBOs reallocated on resize / fullscreen / MSAA change (`glTexImage2D(..., NULL)`) and the default framebuffer after a swap hold undefined contents. Clear once after every (re)allocation. Related: helpers that return one static buffer (`sysResolvePath`) must not be called from more than one thread; and agent role files rot like code, so grep them when a probe family is retired.

## D54. `#include <math.h>` in port code gets the GAME header; implicit declarations truncate returns (D973)

The `-I include` path puts the decomp's constants-only `include/math.h` ahead of the system one, so a plain `#include <math.h>` leaves `floor`/`sqrt`/`tanf`/... implicitly declared. Built-ins still get correct code (GCC says "incompatible implicit declaration of built-in"), which hides the problem. A non-built-in implicit declaration is `int`-returning: a `u8`/`bool` return reads undefined upper bits of `eax`, and a pointer return is truncated to 32 bits. Use `port_math.h` (`#include_next`), declare every cross-file call, and keep `-Werror=implicit-function-declaration` on `port/src` (CMakeLists.txt). Don't add that error to the decomp's own files.

## D55. GCC 14 + a new glibc turn the shadowed-libc gap into a build break; and the game owns a function called `exit` (D982)

Port files get only the libc prototypes `port/shim/stdlib.h` declares explicitly (the decomp's `include/stdlib.h` shadows the host one, D38/D324). Under GCC 14 an undeclared call is a hard error. glibc 2.39 (Ubuntu 24.04) leaks no prototypes, so a missing shim declaration breaks the Linux build, while older glibc (CI) and MinGW (`-Wno-error=implicit-function-declaration`) let it through as an implicit `int f()` (§D54). When a port file calls a new libc function: declare it in the shim (K&R form) or locally, and build once on a current glibc. Two traps: (1) **never declare libc `exit` in the shim**, because the game declares its own `void exit(void)` (`src/game/initBondDATAdefaults.h`); declare it in the port TU. (2) `_GNU_SOURCE` works only above the FIRST system header, and `platform.h` includes some. Keep it file-local, because a global define breaks `libultra.c`.

## D56. A mod importer must never fall back to "serve the raw bytes" for a file class the PC reads only converted (D984)

Models (`C/G/P…Z`) and bg/stan/setup files reach the PC loaders only as converted sidecars; raw N64 bytes produce wild promoted pointers (`modelPromoteNodeOffsetsToPointers`). An importer that judges "changed" from **raw** bytes but "convert" from **converted** bytes lets a file that was recompressed but is otherwise identical leak into the raw path. Equal content can have different compressed bytes, for example when an editor re-saves every file. Classify by file class first: a sidecar-class file is converted or skipped, never served raw.

## D57. A mod-facing config keyed by raw engine enum values needs the importer to resolve and echo the name (D994)

A wrong id in a hand-written config is not a parse error: it silently retunes a *different* weapon/ammo type, and the failure surfaces much later as "the feature doesn't work at all". Two GE enums make this near-certain, because both have a zero slot nobody wants: `ITEM_IDS` starts at `ITEM_UNARMED = 0` (so the PP7 is 4, and the gun you actually spawn holding on the Dam is `ITEM_WPPKSIL` = 5), and `AMMOTYPE` starts at `AMMO_NONE = 0` (so 9mm is 1, rifle 3). Both the M4 test config *and* the shipped example documented "9mm = 0". Resolve ids against a table generated from `src/bondconstants.h`, accept the symbolic name, echo `weapon 13 = ITEM_M16` on every import, and warn on the zero slot and on out-of-enum ids.

Second half of the same lesson: **pick a test value that is observable without a second system**. A raised magazine size cannot show until the player carries that much ammo (`mag = min(carried + mag, MagSize)`), so "the mag still says 7" proves nothing. A value *below* vanilla (magSize 3) shows at spawn with no ammo logistics at all — and can be read from a headless run instead of a by-eye pass.

## D997: port-built display lists must use only opcodes the software RSP decodes; views into a parsed file die with it

**Port-emitted GBI is checked against `port/fast3d`, not the GBI headers.** A port layer that writes its own display lists (XBLA characters, props, rooms) can call any `gDP*`/`gSP*` macro the headers offer, but the software RSP only decodes what GE's microcode emits. `G_SETBLENDCOLOR` (0xF9) has no case. D146 then ends the list there and logs `unknown GBI opcode … ending DL` (20 times at most), and the list's own trailing state resets never run, so the state leaks into whatever draws next. Tell: a D146 line whose `w0`/`w1` decode to a command you wrote yourself. Before emitting a new command from port code, grep `gfx_pc.cpp`'s opcode switch for it.

**A header struct that points into a parsed buffer must not outlive the buffer.** `XbTex.gpu` is a view into the CAFF's bytes, so freeing the CAFF leaves every saved `XbTex` dangling. A decode added later in the same function (D940's screen fit) read freed memory and crashed only one level (Silo); on the others the freed pages were still mapped. Free the container where the last view is freed, and treat a crash on a single level after a pass was "added late in the build" as a lifetime bug first.

## D999: every place that turns an N64 physical offset back into a host pointer must use the same bound; a size cached at first load outlives a rebuild

**One bound for "physical".** fast3d converts `OS_K0_TO_PHYSICAL` values back to host pointers in two places: `seg_addr()` (command operands) and `G_MW_SEGMENT` (segment bases). They disagreed (16 MB against 8 MB). That only showed once the big XBLA layout put real data above 8 MB: rooms loaded there drew from raw low addresses. Tell: a fault address in 0x00800000-0x00ffffff (an untranslated physical offset; the DRAM view is at 0x70000000). Any new "is this physical?" test must use `PORT_DRAM_SIZE`.

**GE caches a room's block size at its first load** (`cur_room_totalsize`) and reuses it for every later load. Port code that rewrites room data after level load (the XBLA door pass) must update that cache, or a room that grew is refused forever: on the draw list, never loaded, invisible. Tell: `GE_D104=1` prints `FAIL xbla need=N size=M` for the same room every frame. Don't reset it to -1 under an every-room load budget: that path takes the longest free block per load and runs the pool dry.

## D58. GoldenEye draws first-person guns with no depth buffer; a replacement mesh must bring its own (D1002)

`gunRenderFirstPersonGunModels` sets `renderdata.zbufferenabled = 0`: the N64 gun lists are authored to draw correctly in list order, and the gun always lands over the world. Any substitute geometry for a first-person model (an HD mesh, a model pack) has no such order, so drawn the same way its back faces and inner parts show through. Give it depth of its own: clear depth (`G_CLEAR_DEPTH_EXT`) once before the first replaced list, then `G_ZBUFFER` + Z_CMP/Z_UPD render modes on its lists. That keeps "over the world" and sorts the gun against itself. Pieces still drawn by the N64 lists after it (the muzzle flash) stay depth-less and lie on top, as on the N64. Second half: GoldenEye loads every gun into the **same** per-hand `ModelFileHeader` (`copy_of_body_obj_header[hand]`), so anything cached by header pointer must also key on the file in it. The intro does the same to Bond (D1003): `solo_char_load` loads his body, head and held gun into header *copies*, so a lookup by the original's address never finds them - map copies back to their originals at load, and compare only the file-naming fields (`numRecords` changes at runtime).

## D59. "Missing" distant geometry may be fully fogged in the sky's colour; switch fog off before chasing the mesh (D1005)

Fully fogged geometry takes the fog colour, and GoldenEye's outdoor fog colour is its sky colour, so a fogged mountainside reads as holes onto the sky - and if some of its triangles get less fog than their neighbours, as a scatter of floating triangles. Before tracing rooms, deals, matrices and depth, run the view once with `GE_NOFOG=1` (and `GE_NODEPTH=1`): if the geometry appears, it was there all along. D1005 spent a dozen runs ruling out loading, data and transforms first. The general method that got there: reproduce the reported camera exactly (F12 logs a `GE_CAMVIEW`), then one A/B switch per hypothesis, cheapest first, and an offline render of the dumped data as ground truth.

## D60. Give an agent eyes with a view list and an A/B contact sheet, not one screenshot per run (D1031)

A visual question ("does this door draw wrong, and which switch fixes it?") costs a maintainer round trip unless the agent can place the camera itself. `GE_SHOTLIST` + `GE_PROPDUMP` + `tools_pc/spotcheck.py` do it: find the target by model name in the prop dump (never guess coordinates), orbit it, run once per env-switch variant, and read ONE labelled sheet; the per-cell pixel-diff % against the first variant answers "does this switch change anything here" without looking (0.00% = it does not, so it is not the cause). Level numbers are `-level_NN` stage ids (Facility is 34, Bunker 1 is 09): check `verify.sh`'s table. Wait ~400 frames before the first shot or the mission title card is in the frame.

## A live swap of file-table content must reset the per-file cached size (D1041)

`resource_lookup_data_array[row].poolRemaining` is the decompressed size of the LAST load of that file, and `fileIndexLoadToBank`/`fileIndexLoadToAddr` reuse it as the allocation size of the next load (the D48.3 class). Re-pointing a row's `hw_address`/`rom_size` at different bytes (a mod swap) without clearing `poolRemaining`, `pc_size` and `rom_remaining` under-allocates or over-allocates the next load. Also: `rommodTotalSize() != 0` doubles as the "a mod is active" switch for the D411/D412 texture-DMA guards, so a bound check on the cart mapping must use `rommodCartExtent()`, never the total. Files a stage never re-reads (the seven text banks `langInit()` loads into PERMANENT) cannot be swapped live.

### Harness-detection quirks (D1044)

- The player struct's `cameramode` is only 0 / 1 (1 = the cutscene camera `GE_CAMVIEW` borrows); the game's `enum CAMERAMODE` (INTRO, SWIRL, FP...) lives in the global `g_CameraMode`. "Gameplay began" is `g_CameraMode == CAMERAMODE_FP`.
- At gameplay start some prop models are not instantiated: `Model::obj` holds a small offset, not a pointer; guard before dereferencing in dev dumps.
- Hiding a chr for a background pass: `chr->chrflags |= CHRFLAG_HIDDEN` (the AI hide command's flag). Clearing `PROPFLAG_ENABLED` (`chrpropDisable`) blacked the whole frame.
- Whole headless-capture passes occasionally come out black (about 3 in 14 runs, cause unknown); sample and rerun the pass, do not trust a single sweep.


## D61. Mod data is untrusted input: check each manifest number once, in one helper, and bound the inflate by its buffer (D1045)

The game's C loaders and the manifest reader were written for our own emission, so every number went straight into a cast. A hostile or corrupt mod turns each cast into a fault. The bounds fuzzer `tools_pc/modfuzz.py` found these on the pre-D1045 build: a hang, access violations and divides by zero.
- **JSON numbers into `(int)`/`(u32)`.** A negative, huge or infinite double is undefined behaviour or wraps. `rommodNum()` checks every field once, at parse time: the field must be a number, finite, integral where an integer is wanted, and in range. A failure logs one ERROR line that names the field and its value. Note that this build's `strtod` rejects the `NaN` token, but it accepts `1e999` (infinity).
- **`offset + size` in u32 wraps.** The GF64 sidecar total wrapped and the game hung at boot. Sum band ends in 64 bits.
- **A manifest's claim about a vanilla table is not a bound.** `fog.vanilla_rows` was trusted, so a 400-row fog table wrote past `fog_tables`. Count the compiled table instead (up to its Id-0 row). The game walks that table to the Id-0 row, so a full-size replacement must keep one.
- **A list the game counts and then takes a modulo of must not be empty.** An empty or negative-first head list is a divide by zero in `chraction.c`.
- **A refused mod must reset all of its parsed state.** A texture table parsed before the refusal kept `rommodTextureCount()` non-zero, which switched the D412b DMA guard on for the vanilla game (the D1042 class).
- **GE inflates in place with no output bound.** The PC's zlib backend (`rzdecomp.c`) can bound a mod file, because the DMA that just landed gives both the compressed size and the end of the buffer (`load_resource`, bg rooms). The bound applies only when that DMA read the mod's own bytes, so vanilla decompression is unchanged.
- **Fuzz through `Game.Mod`, not `--mod`.** `--mod` exits rc 1 on a refusal; the configured-mod path falls back to vanilla, which is the behaviour under test.

## D62. Start a port-side worker thread before the first frame, and spawn console helpers without a window (D1046)

The first `SDL_CreateThread` while the game was rendering held the render worker about 80 ms (D583 "pickup" 80921 us; draw and shaders normal). Later thread work in the same session cost nothing. A worker that starts on demand mid-game (a drop, a download, a converter run) should be created idle at startup and woken with a condition variable. Most likely cause: DLL thread-attach work under the loader lock, the GL driver's included (unproven). Second half: the game is a GUI-subsystem exe, so a console-subsystem child (`ge007-convert.exe`) started with plain `CreateProcessW` gets a new console window, which can take the focus from the game mid-session. Pass `CREATE_NO_WINDOW` for anything started while the game window is up.

## D64. An archive front end can name a mod after the ARCHIVE, not whatever happens to be inside it; classify before you know the root (D1049)

A `.zip`/`.7z` dropped in for import has no name of its own once unpacked — the file inside carries the uploader's own naming (`Goldfinger64_1_0.xdelta`, not `goldfinger64`), which the user never sees and has no reason to expect as their mod's name. Pick the mod's final name (`<root>/<archive-stem>`, or `<archive-stem><candidate's-own-extension>` for a file so the normal "strip the last extension" stem rule lands back on it) from the ARCHIVE's own filename, computed before the archive is even opened, and carry it through unchanged regardless of what the scan finds inside. The alternative — naming the mod after whatever file a folder/archive happens to contain — is the existing rule for a dropped *folder* holding one patch (unchanged here), and the two rules coexist on purpose: a folder's own name is usually meaningless (`Downloads/`, a temp extraction), while an archive's filename on a mod site IS the mod's name.

**Classification needs a writable root before anything about the drop's contents is known.** A plain patch/`.z64`/folder drop doesn't care where it ends up until after it is classified (the existing code picked the mods root last). An archive does: it has to be extracted somewhere first to see what's inside, and that somewhere has to be a place the process can actually write — so the root pick has to move earlier, ahead of classification, for every kind of drop (reordering it only for the archive case would leave two different call orders to keep straight). The staging folder it extracts into is then just another temp-and-rename pair, cleaned up on every exit path (success, refusal, or a later check failing) the same way the rest of the drop pipeline already handles its own temp copies.

**"Exactly one candidate, at the top or one folder in" naturally resolves a real-world archive without hand-tuned rules.** A community patch site's zip often nests `expanded/` and `original/` folders, each with a current build plus an `archived_releases/` subfolder of old ones. Depth-limited to one level, the scan finds exactly the two *current* builds (one per top folder) and ignores the archived ones two levels down — not because anything named "archived_releases" specially, but because the depth cap did the filtering for free. An unlimited-depth scan would have found eight candidates and refused every real import; depth 0 alone would have found zero (both current builds are one folder in). Picking the depth cap is picking how deep a "this is clearly the one mod, just wrapped" structure is allowed to go before it becomes "I can't tell which of these you meant."

## D65. A per-row mod-content validator can only compare against vanilla ground truth once the thing it would compare against has been mapped (D1050)

`rommodRequest()` (which validates a mod's own rows, `rommodCheckRow`) runs in `main()` *before* `romdataInit()` maps the base ROM, because `romdataInit()`'s cart-base reservation size depends on the mod's already-packed size — the two calls can't be reordered. At the point a row is checked, `file_resource_table[].hw_address` is still its compile-time placeholder symbol (`&LarchE` from the generated `file_resource_table.inc.c`, an address with no real backing bytes for a PC build), not a mapped cart address; `resource_lookup_data_array[].rom_size` is 0 (it is filled by `obInit()`, which runs later still, during gameplay init, and which also applies any active mod's own table patches — not a vanilla read even once it has run). A content validator for a mod's row can therefore only check what is self-contained in the row's own decompressed bytes at that point; any "does this match/exceed vanilla" check needs vanilla data that is not live yet. Tell: a validator wired into the same function that does the manifest/stream checks (correct for those, since the mod's own packed image is all they need) silently finds nothing to compare against for a cross-check against compiled/ROM state — not a crash, just the comparison branch's guard (`if (vanilla_n) ...`) never firing, so it looks like untested code if you didn't log the skip. Fix/pattern: either keep the validator to self-contained checks (what D1050's text-bank validator does, see findings D1050) or re-run the comparison in a second pass *after* `romdataInit()`, which needs a hook on the other side of that boundary — a bigger change than the row check itself. Grep for any new mod-content validator that reads `file_resource_table`/`resource_lookup_data_array` from inside `rommodRequest()`'s call chain; it needs this same caveat or a selftest to prove which state it actually saw.

## D66. A once-per-poll overwrite of a game value that the game itself damps once per tick is the same bug on every input device, not a mouse-specific one (D332/D1051)

D332 root-caused and fixed this for the mouse: a game tick damps a value (`pos = pos*damp + turn`) on its own schedule, and a port input poll runs on a different, independently-drifting schedule. If the port *writes* the damped value directly once per poll, the displayed result is `write * damp^k` with `k` — the number of ticks between two of the port's writes — varying frame to frame, because poll cadence and tick cadence drift in and out of phase. The fix isn't "write less often" or "predict `k`" (both tried and reverted, D332) — it's to stop writing the damped value at all. Supply the game's own tick with a *turn* (an input, not the output), at a damp close enough to zero that the tick converges to the supplied turn in about one tick regardless of how many ticks elapse before the next poll runs. Once one input device (the mouse, via `aimGepdAccumulate` + a `#ifdef PORT` hook calling into the game's own damped-update function) was ported this way, a **second** device (gyro, D1048) was added later by a different session, read the existing direct-overwrite code already in that function as "the" model, and copied it — reproducing the exact bug D332 had already fixed for the first device, because the fix lived in a different branch of the same function (gated on a setting, `pdMouseAimEnabled()`) that the new code didn't check. **Generalisable check:** when a second input source feeds a value a game tick independently damps/integrates, grep for every *existing* write site of that value before adding a new one — if one of them already switched from "overwrite the result" to "supply the tick's input," the new device needs the same branch, not a parallel copy of the old (buggy) one.

## D67. "Gap to the next table entry" is not a file's real size — only ever lean on it where the table is *proven* contiguous (D1052)

A self-test that needs a vanilla file's real size, with no size field available at that hook point, is tempting to fake from `file_resource_table[ti+1].hw_address - file_resource_table[ti].hw_address` — the next table slot's address minus this one's. D1050's text-bank selftest does exactly this, and it is correct there: all 88 vanilla language banks (44 × 2 columns) happened to pass, because the table lists each language bank's byte range in ROM *contiguously* with its neighbour. Reusing the identical technique for a different file class (D1052, stage-setup files) silently breaks: `UsetupsevbunkerZ`'s gap-derived size (6704 bytes) undershot its real compressed size (7125, from the asset manifest) by 421 bytes — a different file sits between them in ROM order even though the table doesn't say so. The result is not a clean failure: `rzInflateToBuffer` happily "succeeds" on the truncated input and returns a *shorter, completely different* decompressed blob (41056 instead of 47540 bytes, wrong content from byte 0), because a deflate stream cut short mid-block decodes as "whatever that prefix happens to mean," not as an error every time. **Tell:** a selftest bug here does not look like a bug — it looks like the checked-against file genuinely failing the check (plausible-looking, wrong, byte-swapped-looking offsets), which is indistinguishable from the validator itself being wrong unless you independently re-derive the real file's bytes from the asset manifest/pipeline and compare by hand. **Generalisable check:** before reusing a "gap to the next entry" size trick for a new file class, either confirm that class's table is contiguous in ROM the same way (not provable by inspection — it has to be demonstrated, as the 88/88 bank pass does implicitly), or get the real size from the asset manifest/pipeline instead of guessing it from table adjacency.

## D68. Two processes' "frame N" are not the same instant: align a cross-process trace on an event both sides share, not on the local frame counter (D1066)

A netplay divergence trace that pairs host and client lines by their own in-stage frame counter measures the difference in WHEN each process entered the stage (seconds, when one side joins after the other) as if it were a position gap -- the first join of the stage-27 walk reported a 170-unit "divergence" that was a ~12-frame wall-clock offset. Re-base one side's counter on an event both observe at (nearly) the same moment (here: the host zeroes its counter on the first MOVE of the stage, which the client sends from its first in-stage frame). The same trap applies to any two-process A/B (screenshots, hash streams): compare at a shared event, then report the residual offset.

## D69. A virtual (network) player needs the game's *controller-count* gate satisfied, not just a pad sample in its slot (D1067)

The MP setup refuses N players unless `joyGetControllerCount() >= N + 1` (front.c), and that count comes from the port's controller mask (input.c `connectedMask`), not from whatever fills the pad ring. A netplay seat whose sample is injected at the ring (libultra.c) but whose controller is not reported present is invisible to the menus: the second player can exist in a forced stage (`GE_FORCE2P`, which writes the player-count globals directly) yet be unselectable from the real MP setup. Report the virtual seat in the mask for the session's lifetime and request a rescan on every session change. Related: a stage-follow for the second machine is the same global writes the START tab makes (`gamemode`, `selected_stage`, `briefingpage`, `frontChangeMenu(MENU_RUN_STAGE, 1)`), so it can be done from the port layer without touching the menu code.

## D70. Co-op on a solo stage: verify spawn separation on a short, fine-grained trace before any long run (D1073)

Two bodies on one pad block each other, so every later check (walking, AI, hashes) is wasted. On Bunker 1 the second player landed on pad 0 for two stacked reasons: the synthesized pad was not on reachable floor, and the client's first own-seat snap used a STATE record from before the host placed the seat, after which the host adopted the client's POS. Run `GE_NETTRACE=5` for ~1100 frames and read the wire 0/1 positions of the first 30 frames (host and client) first. Also: a per-viewport hook (`chrTick`, `objTick`) runs once per viewport pass at 2P, so anything that advances state there (timers, `ai()`, animation `tickamount`) double-ticks unless gated on the shuffled-position-0 pass; a hook in a once-per-frame function (`chrpropTick`) cannot use the pass test, because the current player is indeterminate there.

## D75. A key-gated probe must count its precondition key-independently, cap its log per frame, and reject degenerate boxes (D1122)

The Dam grate gate asked for "portal-clipped scissors seen with the key **off**" and got nothing: the probe's only
log site sat inside the widening function, which returns before touching a counter when the key is off, so the
key-independent `portal_scissors` counter (incremented in `gfx_dp_set_scissor`) was never printed. Three rules, all
now in the D1122 probe: (1) a counter that proves a *precondition* (a portal clip happened, a box was
sub-rectangular, a render mode matched) is incremented where the precondition is observed and **printed at frame
end**, never from the enabled-effect branch — otherwise the OFF arm of an option gate is mute and you cannot tell
"inert" from "not measuring"; (2) a capped "first N events" log must be capped **per frame or per level load**:
the first N events of a process are boot and loading screens, and there all 24 slots went to frames 0-1 with
degenerate sub-pixel boxes (`game_box=(0,0 0x0) -> view=(0,0 0x0)`, 500 "widened" batches before frame 21), so not
one gameplay draw was ever described by a log line; (3) a sub-rectangle test that only checks the *view* is
non-empty accepts a near-zero *game* box — reject `width < 1 || height < 1` unless you mean it, because such a box
has nothing to un-clip and only pollutes the counts. Diagnostic tell: your probe prints nothing on the OFF arm, or
prints only frame-0 lines.

## D76. Run the OFF-vs-OFF control before believing an ON-vs-OFF pixel delta — the Dam golden window is not bit-reproducible (D1122)

Two key-**OFF** runs of the identical recipe (`-level_33`, `GE_RSEED` pinned, `GE_INPUTSCRIPT=20:START`,
`GE_PCDUMP=1500-1700:100`, `Video.FpsCap = 60`, isolated work dir) differ from each other by 202 / 371 / 164 px
out of 307200 (0.066 % / 0.121 % / 0.053 %, maxchan 83-163) at the three golden stems — while two runs of the same
level in a *moving-camera* window (`GE_INPUTSCRIPT=20:START;3000:SLEFT;4600:SNONE`, `1500-2600:50`) compare
`0/307200 px, maxchan 0` on all 23 frames. So: the Dam spawn window has real run-to-run variation, the later pan
window does not, and an ON-vs-OFF delta the size of the control spread proves nothing. Corollaries: (a) a golden
gate verdict (`worst_cell` identical, `PASS`) is evidence of *safety* only, never of an option doing its job; (b)
name the change with a capture pair in a window whose own OFF-vs-OFF control is zero, then localize the changed
pixels (`scratch/.../diff_localize.py` prints the bbox and writes an off|on|mask crop strip) rather than reading a
percentage; (c) a camera-static window cannot show an artefact whose defining property is that it *slides with the
camera* — check what the input script actually moves (the `GE_INPUTSCRIPT` stick tokens turn; they do not strafe)
before concluding a headless window "covers" the spot.

## D77. `VERIFY_INI_EXTRA` needs real ANSI-C quoting, and an option gate must read back the ini it staged (D1122)

`VERIFY_INI_EXTRA=$'[Game]\nMissionTimer = 1' ./tools_pc/verify.sh dam --json` works (`Game.MissionTimer` is a
registered key; the example originally here named `QoLGrateClip`, which was **pulled** in D1124 and is now refused as
an unknown key — the quoting lesson stands, the key does not). Quoting the `$'…'` inside
double quotes writes the literal `$'` and trailing `'` into the staged ini, so the section header never registers
and the key lands in the wrong section. The port fails closed — the pulled key printed `config: unknown key
'Video.QoLGrateClip' (ignored)` — and the value stays at its registered default, so an "option ON" run silently
measures the OFF path and both arms agree. Verify an option gate by grepping the run's own `data/ge007.ini` for the
key **with the intended value and section** (and for `unknown key`) before trusting the verdict. Related: `verify.sh` deletes its temp work
dir, so when a gate has to *name* a change rather than only verdict it, stage the run in your own work dir
(`scratch/.../probe_run2.sh` copies verify.sh's recipe — 640x480 defaults-only ini, pinned `GE_RSEED`, canonical
`tools_pc/golden/ge007.eep`, `Video.FpsCap = 60`, `DeckPresetApplied = 1`) and keep `ppm/` + `run.log`.

## D78. A geometry test that mixes `int16_t` x/y with `uint32_t` width/height wraps unsigned on `y - height`, and float32 rounding hides the wrap (D1124)

`port/fast3d/gfx_api.h` `XYWidthHeight` is `int16_t x, y; uint32_t width, height;`. In
`gfx_qol_portal_clip_raw` (`port/fast3d/gfx_pc.cpp` — **removed** with the pulled `Game.QoLGrateClip` row, D1124;
the type and the lesson both still exist in the tree) the vertical edges are computed as `v.y - v.height` and
`r.y - r.height`: the `int` is converted to **unsigned** first, so any box whose height exceeds its y wraps to
~4.29e9, and assigning that to a `float` (24-bit mantissa, 256 ulp near 2^32) rounds *both* wrapped values to the
same number. Both vertical comparisons in the predicate then compare equal, so the "not a sub-rectangle of the
view" rejection and the "already the whole view" rejection are decided by the bottom edge alone. Tell: a box that
plainly sticks out of the view is accepted as a clip -- `(-3,-22 646x524)` vs view `(-3,0 646x480)` classifies as
a portal clip (standalone repro `scratch/out/fasttrack-2026-10-23/t2b-probe/clipraw_test.cpp`). Diagnostic rule:
in any rect helper over this struct, cast both operands before subtracting -- `(float)r.y - (float)r.height` --
and when a rect test "passes" on a box that obviously fails, check the operand types before the geometry. Same
family as §A1 (a typed-width misread, not a logic bug): here it is signed/unsigned width inside a port-layer
struct rather than a 32->64-bit layout change.

## D79. A probe line that prints every field as `%.0f` can be lying: `XYWidthHeight` holds `int16_t`/`uint32_t`, and a "pending record" armed by one event and logged by a later flush must be cleared when it is not armed (D1124)

Two ways the D1122 widen line mis-reported its own data, both fixed with the D1124 census: (1) its rect fields were
printed `%.0f` while the struct fields are `int16_t x, y` and `uint32_t width, height` -- varargs promote them to
`int`/`unsigned`, `printf` reads a `double`, and the output is garbage that *looks* degenerate (`(0,0 0x0)`), so
"the game submitted a zero box" was partly a format artefact rather than a real boot-time box. Print rect fields
with `%d`/`%u` plus explicit casts, and when a probe reports suspiciously degenerate values, check the format
against the field types before believing the game. (2) The record armed at widen time and logged at the batch's
flush was left holding the previous event whenever the per-frame log cap declined to arm it, so a logged line
could describe an earlier draw's texture/box; the non-armed branch must invalidate the pending record too
(`s_qol_pending.valid = false`). Generalise: any "record now, print later" probe needs an explicit invalidate on
every path that does not arm it, and a flush-time tri count is only trustworthy if the record is committed by the
scissor/state change that actually started the batch (D1124 commits it in `gfx_apply_scissor`, after the widen
decision, and counts `buf_vbo_num_tris` at the flush that ends it).

## D80. Dam scripted runs land in two reproducible families — pair a pixel gate *within* a family before reporting a delta (D1124)

Repeated `-level_33` runs on the same pinned `GE_RSEED`, same ini, `Video.FpsCap = 60`, same input script are **not
noisy**: they fall into two deterministic families. Within a family two runs are **byte-identical** (0 px over the
whole capture, e.g. `panon` vs `panoff2` = 0 px over 8 frames); across families they differ on **95-97 % of pixels
per frame** with a full-frame bbox (2 290 609 px in the `3050-3400:50` window). That is what makes an option gate
look "noisy" and then look "effective": an ON run and an OFF run drawn from different families produce a huge
number that has nothing to do with the option, and the same pair repeated inside a family produces exactly 0. Rules
that follow: (1) before comparing an ON arm to an OFF arm, hash a few frames of each and only compare arms of the
same family, or run the **OFF-vs-OFF control pair first** and require it to be 0 px (D76) — if the control is
non-zero you are cross-family and the ON number is meaningless; (2) a cross-family number is not "the artefact"
even when it is enormous — the earlier D1122 read of 10-156 px/frame and this read of 2.29 M px are both family
choice, not the key; (3) a capture set that must gate a small visual change should pin the family, e.g. by
matching a first-frame hash against the committed golden family rather than accepting whatever the run landed in.
Diagnostic tell: two identical recipes give you either 0 px or ~95 % per frame, never a small middle number — the
distribution is bimodal, and any "small percentage" result means you averaged or paired across families.

## D81. Headless camera turns need the mouse token, not the stick token — and a panned run is not byte-reproducible even when its game-state trace is (D1125)

Two harness traps hit while diagnosing the Dam guard-tower artefact (`## D1125`), both about *how you prove a
drawn-set change headlessly*:

- **`GE_INPUTSCRIPT` stick-X tokens do not turn the first-person camera.** The recipe the grate work used
  (`20:START;3000:SLEFT;4600:SNONE`, `FpsCap = 60`) was believed to be a camera pan; it is not. The tell was
  cheap and unambiguous once looked for: the `GE_D104` per-room portal screen boxes in `src/game/bg.c` stayed
  byte-identical every logged frame from `f=661` to `f=2401`, and the two runs that used it agreed byte-exactly
  at shared stems. The tokens that *do* turn the view in a headless run are the scripted mouse deltas
  `MDX<n>` / `MDY<n>` (`port/src/input.c`, the D337 sustained-scripted-mouse path that sets `mouseGrabbed`),
  because the port's in-level aim is the D194 mouse-aim model. Before spending a run on "pan across the wall",
  prove the turn happened (camera line via `GE_SHOTFRAME=n`, or any per-frame integer state that must move).
- **A `MDX`-panned run is not byte-reproducible.** Two runs of a *fully identical* recipe (`-level_33`, pinned
  `GE_RSEED`, same ini, same `GE_PCDUMP=1100-1300:5`, same `GE_QUITFRAME`) differed on **41/41** dumped stems by
  182-193 k px per frame (~60 % of the frame, full-frame bbox) — yet their `D104` drawn-room lists and portal
  boxes were **identical at every logged frame** (`f=1171 … r124(ld=2 1,10-4,120) r125(ld=2 1,94-4,118)`,
  `f=1201 … 4 rooms`) and their census class histograms matched too. So the aim drifts at sub-unit precision
  while the integer game state does not: the pose is the variable, not the simulation. Consequences: (1) any
  pixel gate on a scripted turn window must establish an in-family control pair *first* (§D80 rule 1) or it is
  measuring pose, not the thing under test; (2) for a visibility/culling question, prefer the **game-state
  trace** (drawn-room list + per-room portal boxes via `GE_D104`, `GE_QOLGRATE` class histograms), which is
  reproducible across runs and costs no captures; (3) an intra-run temporal diff on a turning camera is ~94 %
  of pixels per 10 frames and cannot isolate a local change — compare a fixed crop against a static-camera
  baseline, or hold the camera still and change the state some other way.

Diagnostic tell: stick-token "pan" recipes give identical portal boxes; `MDX` runs give identical *logs* and
unreproducible *pixels*. If a diagnosis needs both, split them: one run for the state trace, one pair for the
pictures, and pin the picture pair's family by first-frame hash (§D80 rule 3).

## D82. A probe env var that *writes* options invalidates a `ge007.eep` byte comparison

`GE_WSPROBE_RESET=1` performs a real "reset to defaults" action, so it rewrites the saved options and
`ge007.eep` comes out different from a run without it — 2048 bytes either way, different bytes. A "this
feature writes no save bytes" gate (the D442 pattern: byte-identical `ge007.eep` before/after) is only valid
when **both sides ran the same probe env set**. Pair it like: `run-off` = staged canonical eep, no probe env,
default ini; `run-on` = same staged eep, same probe env, only the feature key added. Anything else measures
the probe, not the feature. (`run-g1-default` vs `run-eep-off`/`run-eep-on` in
`scratch/out/fasttrack-2026-10-23/`: the first pair differed by the reset selftest; the clean pair is md5
`a2ddbb37de9550e1f66bd73b12bf7b03` on both sides.)

**Diagnostic tell:** an eep comparison "fails" while both runs played the same script, and the differing bytes
sit in the options block rather than the progress block.

**Same class, wider than the reset selftest:** `GE_PRESETPROBE` and `GE_OPTIONTREEPROBE` also rewrite the work dir's
options on exit, so *any* run that used them is unusable as an eep/ini byte gate unless the control side ran them too
(the 2026-10-23 T8 matrix runs all rewrote `ge007.ini`). Gate design rule: pick the probe set first, then run both
sides of any byte-comparing gate with that same set.

## D83. Release-artifact gates need symbol/unit evidence, not string greps — and the build dirs lie

Recorded 2026-10-23 (v0.7.0 T8 build matrix, `scratch/out/fasttrack-2026-10-23/T8-buildmatrix.md`). Four recurring traps
in the faithful-vs-online packaging gates:

1. **String greps false-positive on the D1055 netplay-leakage gate.** `grep -ac enet` / `netcoop` / `netplay` on a
   *faithful* exe returns hits from innocent in-tree code (`countsAsPenetration`, `static int s_netplaySession` in
   `port/src/input.c`). The gate that actually proves absence is a triple: string counts **and** `nm` symbol counts
   **and** the compile-unit list (`build-pc/.ninja_log` shows 0 net/enet units). Report all three or the verdict is a
   grep artifact.
2. **Region and online artifacts are not distinguished by file name.** `BIN_NAME` appends `.pal`/`.jpn` for the other
   regions but nothing for the online build: `build-pc/ge007.x86_64.exe` (faithful) and
   `build-pc-online/ge007.x86_64.exe` (netplay) are the same file name in different directories. Any packaging glob or
   "just copy the exe" step can overwrite faithful with netplay silently.
3. **Build dirs accumulate stale binaries.** `build-pc/` carried ten `ge007*.exe` leftovers (previous-day `.pal`/`.jpn`,
   plus `.v060rel`/`.htl`/`.abpad`/`.d489`/`.latest` probes). A gate that checks "an exe in `build-pc/`" can pass on a
   binary that predates the change under test. Name artifacts by exact path **and** md5, and build each region in its own
   `BUILD_DIR`.
4. **`VERSION_HASH` is configure-time** (`git rev-parse` at configure), so an incremental build stamps a sha older than
   the code it just compiled, and a dirty-tree build stamps something that never existed as a commit. Use it as a
   provenance *hint*, and prove currency with exe mtime vs. source mtimes plus a behaviour probe (the D1126 log lines),
   not with the embedded stamp.

## D87. Region gates need a staged ROM — and the ROMs hide in gitignored `scratch/` trees

Recorded 2026-10-23 (v0.7.0 T8 build matrix + T11 JPN gate). Four facts that cost us a day of wrong conclusions:

1. **This repo needs `.z64`, which is big-endian**, for every region (`docs/building.md`). A `.n64` copy is the
   byte-pair-swapped layout and will not work: the headers differ visibly — `.z64` starts `80 37 12 40 00 00 00 0f`,
   `.n64` starts `37 80 40 12 00 00 0f 00`. Swapping adjacent byte pairs converts `.n64` → `.z64`. Endianness is a
   container property here, not a region property: JPN needs exactly what NTSC and PAL need.
2. **Region ROMs live in gitignored places.** A valid big-endian `ge007.jpn-final.z64` has been sitting under a probe's
   staged data dir in `scratch/` since 2026-10-02, and a bounded search of `data/` plus the repos root therefore reported
   "no JPN ROM on this box" — which produced a whole day of "JPN is build-only" reasoning. **Search `scratch/*/data/`
   too** before concluding a ROM or an extracted sidecar set does not exist.
3. **A mismatched ROM fails loudly, so treat it as a real gate.** `port/src/romdata.c` checks the cartridge ID and the
   country byte at `0x3E`: a JPN executable given the NTSC ROM exits `rc 1` with "the ROM on disk is NTSC; this
   executable is JPN. Run ge007.x86_64.exe instead.", and NTSC bytes renamed to the JPN filename are rejected with
   "country byte at 0x3E is E, expected J". Nothing renders, nothing is partially mapped. Read the region banner
   (`starting (<region>, …)`) before believing any cross-region measurement (§D86).
4. **Extracted sidecars are trusted, not proven.** `data/pccg-<romid>` / `data/pcmodels-<romid>` manifests record no
   source hash of the ROM they came from, so a sidecar set can silently belong to an older or different ROM. Record the
   source ROM's md5 when you extract, and when a region gate's evidence depends on sidecars, name which set was loaded
   (the log prints sizes and the mapped address, which is enough to tell JPN from NTSC).
## D85. Our own audio corpus contains engineered drop storms — read the instrument before the bug

Recorded 2026-10-23 (T4 audio diagnosis, `scratch/out/fasttrack-2026-10-23/T4-audio-diagnosis.md`, `## D1128`). Four
traps that will make any future audio diagnosis wrong:

1. **`GE_DETERM` and the co-op harness logs produce drop storms by construction** — 89 existing logs in this tree show
   1 025-1 921 dropped blocks each. Those are the determinism harness forcing the audio path, not audio bugs. Exclude them
   before counting anything. **And `GE_DETERM` is presence-based** (`g_determEnabled = getenv("GE_DETERM") != NULL`,
   `port/src/libultra.c:429`), so `GE_DETERM=0` turns deterministic pacing **on**: a wall-clock control must *unset* it
   (`env -u GE_DETERM -u GE_DETERM_TRACE`), not set it to 0. A "control" arm written as `GE_DETERM=0` measures the storm.
2. **The loss counter used to report only every 128th event**: `port/src/audio.c` gated its one drop line on
   `else if (dropCount++ % 128 == 0)`, so one logged `drop=4` could represent hundreds of real loss events — every
   dropout count quoted from a pre-2026-10-23 log understates the loss. **Fixed 2026-10-23 (`## D1130`)**: the first 8
   drops are logged individually and then one per 128, so a count now means what it says (the storm tail still reports
   per 128 by design; an old log's count never does).
3. **`GE_D204`'s `rt=` is cumulative**, so a single reading tells you nothing about when the drift happened — convert to a
   per-window instantaneous ratio (`inst_rt`) before concluding "audio ran in real time".
4. **Staged runners must pass an ABSOLUTE exe path.** A relative path yields a one-line `run.log` and rc 0, which looks
   like a clean run that produced nothing (this bit both the T4 lane and `t7run.sh`).

Also worth remembering: `presents=` cadence lines are only emitted by the diagnostic builds, so a plain play log may have
no frame-rate line at all — read the `D578 interp:` line instead when present.

## D84. A staged run is not the certified run — check what the staged ini did *not* inherit

Recorded 2026-10-23 (v0.7.0 T7 battery, `scratch/out/fasttrack-2026-10-23/T7-measurement.md`). Two gates in this repo certify a *condition*, and a hand-built staged run silently certifies a different one:

1. **`verify.sh` pins `Video.FpsCap = 60`; a staged run does not.** A hand-run PAL Dam soak reported `PERFSTAT presents=120.0/s` — the >60 Hz interpolation path (D578/D583 territory), not the condition the golden gate certifies. Before comparing two runs, read the `presents=` rate out of both logs: if they differ you are comparing frame schedules, not builds.
2. **Every scripted run rewrites its own ini** (the log line `config: wrote data/ge007.ini`), so a staged run is never a clean byte-state baseline for an ini/eep comparison, and a "defaults unchanged" claim needs a matched control (§D82).

**Also:** the scripted-run knob is `GE_INPUTSCRIPT` — `GE_LEVELSTART` (used in a few older briefs, including one written
this week) is not a real knob; a script that "ran" without visibly moving the camera may simply have been ignored. And a
piped `./exe | head` masks a missing-DLL startup failure as rc 0 — check the log file exists before believing the exit
code.

## D86. A cross-region probe stages its ROM by ROMID, not by exe — read the banner before believing a mismatch test

Recorded 2026-10-23 (T11 JPN runtime gate, `scratch/out/fasttrack-2026-10-23/T11-jpn-gate.md`).

1. **The staged pair, not the exe argument, decides the region under test.** `T8-probe.sh` /
   `t7run.sh`-style runners copy `data/ge007.<ROMID>.z64` + `pccg-<ROMID>` + `pcmodels-<ROMID>` into
   the run dir and take the exe as a separate argument. Passing the *target* region's ROMID while
   handing over the exe under test stages a **matched** pair, so a "wrong region" probe silently
   becomes a passing control: a JPN exe launched with `ROMID=jpn-final` boots, renders and looks
   exactly like "the port accepted a foreign ROM". A real mismatch probe stages the *foreign*
   region's ROMID and sidecars with the exe under test.
2. **Prove the pairing out of the log, not out of the command line.** First line
   `starting (<region>, <sha> <codename>)` plus `romdataInit: ge007.<id>.z64 (<N> bytes) mapped …`.
   Where the names look right but the content differs, the byte counts are the tell: JPN sidecars
   are 1 320 288 B (`pcmodels`) / 3 658 354 B (`pccg`) against NTSC 1 317 104 / 3 658 154, mapped at
   a different address (`pccg` 0x10D42560 vs 0x10D418F0).
3. **Fast-fail probes need `rc`, and a detached runner does not give one.** A start/poll/stop runner
   (which exists to keep bash calls short and one-process-at-a-time) records liveness, not the exit
   code. Wrap startup-failure probes synchronously — `timeout 90 <absolute exe> -level_33; echo rc=$?`
   — and gate on `rc`, the `[ERROR]`/`[WARN]` lines, `frames=0` and no `ge007.crash.log`. "Exited at
   once with no window" is a *rejection*; "ran until the watchdog" is a *silent acceptance*, and the
   two are only distinguishable if `rc` and the frame count are both read.

**Useful fact found while gating:** the JPN/NTSC mismatch is rejected on both paths, before any
window is created (`port/src/romdata.c`: `romHeaderValid()` + `siblingTagFromRomOnDisk()` /
`romdataRegionReexec()`), `rc=1` — a foreign ROM under its own name gives
`romdataInit: the ROM on disk is NTSC; this executable is JPN. Run ge007.x86_64.exe instead.` (naming
the sibling exe the user should run, when that sibling is not next to this binary), and the same
foreign ROM mislabeled as `ge007.jpn-final.z64` gives `romdataInit: ge007.jpn-final.z64 rejected:
country byte at 0x3E is E, expected J`. No silent acceptance, no partial map.

## D88. A frame-cap pin is only an exact-path pin when it equals the *region's* sim rate

Recorded 2026-10-23 (v0.7.0 breadth gate + the first PAL pixel golden, `## D1129`).

1. **`FpsCap = 60` in a gate ini does not mean "exact frames".** D578 interpolation runs
   whenever presents outrun the sim. NTSC/JPN simulate at 60 Hz, so a 60 cap is the exact
   path; **PAL simulates at 50 Hz** (`REFRESH_PAL`), so the same cap asks for 60 presents
   over 50 sim frames and every capture becomes a blended in-between frame. The port says
   so out loud — read it before trusting a capture set:
   `video: frame interpolation on: 60 fps presents, 50 Hz sim (FpsCap 60, display 120 Hz, VSync 1)`.
2. **Measured on Dam** (`-level_33`, pinned `GE_RSEED`, canonical eep, `20:START`, window
   `1500-1700:100`, three staged runs per setting, framediff tol 2): `FpsCap = 60` spreads
   **0.04-0.09 %** between two runs and **2.45-2.54 %** against the third (the third left the
   family); `FpsCap = 50` spreads **0.010-0.013 %** on every pair, and a later independent
   capture reproduces the committed set at **0.035-0.039 %**. A gate pinned below the sim rate
   measures display timing, not rendering.
3. **Rule now encoded in the tools:** `verify.sh --region ntsc|pal|jpn` and `capture_p7.sh`
   pin `FpsCap` from the romid (ntsc/jpn 60, pal 50), and both flag the blended path on the
   verdict/result line instead of letting it read as render drift.
4. **Region goldens are separate sets, and the separation is load-bearing.** A PAL frame is a
   different picture at the same stem; an NTSC capture compared against `dam/win-pal` gives
   0/3 frames within threshold. That mismatch is the *expected* answer to a cross-region
   comparison and the falsification proof that the sets are genuinely different — never read it
   as a regression, and never point a region gate at another region's goldens.
   **But a cross-region match is not automatically a wiring error either:** the same NTSC run
   compared against `dam/win-jpn` *passes* (3/3), because JPN ships the same level art at the same
   60 Hz timing and its real differences live in the text banks and menu/HUD content. Ask which
   region property the level actually exercises before calling either result suspicious: a golden
   only falsifies separation where the regions genuinely render differently (PAL's 50 Hz timing does
   at every stem; JPN's Dam frames do not), so the JPN golden is an asset-decode gate and its region
   proof stays in the log (banner + `romdataInit` + sidecar sizes + wrong-region rejection).
5. **Windows capture rails that bite:** the game exe needs `/mingw64/bin` **first** on PATH for
   its runtime DLLs, and that mingw python has no Pillow, so `capture_p7.sh` now takes
   `CAP_PYTHON=<python-with-Pillow>` rather than assuming PATH order is free. And a rail's `rc`
   is destroyed by a pipe (`verify.sh … | head -4; echo $?` reports `head`'s 0): gate a
   must-fail rail by running it into a file and reading `rc` directly.

## D89. `./build-pc.sh <region>` without `BUILD_DIR=` reconfigures the faithful gate dir

Recorded 2026-10-23 (while rebuilding the region artifacts for the `## D1130` audio change).

`build-pc.sh` takes the romid as its **argument** and the build dir from the
**environment** (`ROMID="${1:-ntsc-final}"`, `BUILD_DIR="${BUILD_DIR:-build-pc}"`). So
`./build-pc.sh pal-final` builds a PAL binary **into `build-pc/`**: it reconfigures that
dir's cache to `pal-final`, links `ge007.pal.x86_64.exe` (the output name is per-region,
`CMakeLists.txt` `OUTPUT_NAME "${BIN_NAME}"`) beside the faithful `ge007.x86_64.exe`, and
leaves `build-pc/CMakeCache.txt` pointing at the wrong region for every later NTSC gate.
Region builds therefore need the env form: `BUILD_DIR=build-pc-pal ./build-pc.sh pal-final`.

Tells and rails:
- `verify.sh`'s D981 guard is the backstop and it fires: `error: build-pc is configured for
  pal-final; the gate needs ntsc-final`. Since D1129 the guard compares against the
  *selected* `--region`, so it also refuses a pal gate running out of an ntsc-configured dir.
- `ls -la build-pc/*.exe` + the cached `ROMID:STRING` is the two-second check before citing any
  gate run — a build dir can hold a correct-looking faithful exe while being configured for
  another region (§D83's "the build dirs lie", one level deeper).
- A region rebuild is not incremental in practice: switching romid recompiles ~300 targets
  (region-conditional `#ifdef VERSION_*` arms), budget 90-120 s per region, not "one file".

## D90. A subagent's pixel gate is contaminated by its own inference — run golden gates in the lead's foreground, and never read an unreproduced sweep REGRESSION as code (D1131)

Recorded 2026-10-23 (R1 RC-matrix lane, `## D1131`).

The same faithful NTSC binary, built once at `91966b71`, produced two opposite Dam verdicts minutes
apart:

- `11:49` — `verify.sh dam --json` → **PASS `worst_cell=0.40125`** (bit-for-bit the long-standing
  baseline).
- `11:51` — inside the lane's `verify.sh sweep -j 1` → **`dam: REGRESSION frames=3 worst_cell=7.79375`
  … `16967/307200 px over tol (5.523 %, maxchan=207)`** — a content-magnitude difference, not a colour
  drift.
- `12:5x` — the lead's single-level rerun → **PASS `0.40125`** again. The row never reproduced.

**Mechanism.** The gate ran inside an *async subagent* hosted on the same local inference backend and the
same GPU. While the game run is in flight, the child is generating tokens for its next poll/turn —
exactly the load the golden gate's "GPU idle, `-j 1`" rule exists to exclude (D966 class, §D84's
"staged run ≠ certified run"). Frame pacing shifts, the `GE_PCDUMP` stride lands on different sim
frames, and a scripted-camera level reports a large per-pixel diff. Nothing in the tree changed: the only
code delta since the baseline was `port/src/audio.c`'s log counter.

**Rails.**
1. **Pixel gates belong to the lead's foreground** (or a detached run polled at long bounded intervals
   with no reasoning work in between). A lane may *build* artifacts and run selftests; the 21-level sweep
   and any golden verdict should be re-run by the lead before they enter a report. This is the D966 rule
   restated for the subagent case: the contention source is now the agent, not a second game process.
2. **A REGRESSION row is a hypothesis until it is re-run single-level** (`verify.sh <level> --json`).
   AGENTS' cadence already says this; the new part is *why* it pays: an async lane can generate a
   REGRESSION it cannot reproduce, and the honest read is the rerun.
3. **`worst_cell` is not the gated quantity.** `framediff.py` reports `cells_over` / `worst_cell` as a
   coarse grid diagnostic; the verdict comes from the per-pixel fraction of ≥2-channel-deviation pixels
   against the per-level limit (`verify.sh` `golden_tolpct_for`: 1.0 %, 3.0 % for jungle/surface2, unset
   for cuba). Same sweep: `streets` `worst_cell` read 6.47625 (PASS) and its paired rerun read 1.881875,
   while its gated fraction stayed under 1 % both times — the coarse number is run-variable on
   moving-camera levels (§D81: a panned run is not byte-reproducible). Quote the gated number, keep
   `worst_cell` as a trend signal, and re-run a level whose `worst_cell` moves a lot even when it passes.
4. **Write lane reports incrementally** (already a rule, and it paid): the R1 runner process died before
   its final report, and `MATRIX.md` survived with G1-G3 complete plus a verdict line per gate, so the
   harvest was two missing gate blocks rather than the whole lane.


## D91. A feedback lock whose sensor reads its own actuator shows it in the phase log: identical consecutive samples are the tell — and the exact frame-cap path runs two pacemakers (D1132)

Recorded 2026-10-23 (the `## D1132` D600 diagnosis, no code changed).

**Tell 1 — identical samples with a live nudge.** A pacing lock that logs `phase/err/nudge` every N frames
betrays its reference frame. If `t` is anchored to the display, `err` must move by
`nudge − (P_panel − P_tick)` us per frame — here `nudge = -4` over 300 frames means `err` should fall ~1.4 ms.
The log showed `phase=1532 err=32 nudge=-4` **twice in a row, bit-identical** (samples 301 and 601). That is
only possible when the sampled grid is generated by the chain being nudged: the nudge moves the tick *and*
the swap return together, so the phase is invariant and the lock saturates its own clamp. Cheap test: log two
samples 300 frames apart before theorising about the display.

**Tell 2 — a vblank skip has an arithmetic signature; pipeline steps do not.** With `P = 16666` and a 120 Hz
panel (8333 us vblanks), a genuine one-vblank skip must show `phase ± 8333 mod P` (~9833 in the observed
band). The measured jumps were `-2710 … -3452` us, i.e. ~0.4 P — cluster width is the giveaway that the cause
is pipeline latency, not the refresh grid. Write down the aliasing prediction first; if the numbers miss it,
drop the aliasing hypothesis instead of subdividing it.

**Tell 3 — the exact path has two pacemakers and a stale comment says otherwise.** `videoApplyFpsCap`
computes `target = hz > 0 ? 0 : (cap > vi ? vi : cap)` (`port/src/video.c:1234`), so with interpolation off
and `FpsCap <= vi` it calls `gfx_set_target_fps(cap)`, and `port/fast3d/gfx_sdl2.cpp:625` then runs
`sync_framerate_with_timer()` before every swap (its `previous_time = t` re-anchors late, no back-fill). The
comment at `gfx_sdl2.cpp:60-65` — "fast3d's internal busy-wait sync is disabled to avoid double-pacing" —
describes the interpolated case, not the shipped default. When diagnosing pacing, read the **effective**
value (`gfx_sdl_get_target_fps`) rather than trusting the comment.

**Tell 4 — census the corpus you already have before spending a run.** The question "does the D600 guard
ever fire when interpolation is on?" was answered from logs already on this box: 297 `run.log` files, 52
guard-fires, 31 interpolation-on runs, **0** overlap. State the denominator (long ≥2000-frame runs vs short
probes behave differently: 184/213 vs 58/9 in the lane's own split) or a census number looks like a rate.

**Tell 5 — never read a guard's log line as its diagnosis.** `disabled (swap may not block on vblank)` was
false on the box that printed it: `VSync 1`, swap interval 1, 3840x2160 @ 120 Hz, swap returning once per
game frame. A guard's message names the author's hypothesis, not the measured condition.

## D92. A pacing fix that removes a second pacemaker shows up as a collapse in the reported frame time — and a sensor quantized to the refresh period stays blind to a sub-refresh actuator (D1133)

Recorded 2026-10-23 (the `## D1133` D600 fix lane; `port/src/video.c`, `port/src/libultra.c`,
`port/fast3d/gfx_sdl2.cpp`).

**Tell 1 — a pacing wait inside the swap is billed to "render" time.** With fast3d's
`sync_framerate_with_timer()` engaged, Dam's `frame N rendered in …` read 14.0-15.5 ms and the perf line
read `run=12-14 ms`; with it declined (kernel tick as sole pacer) the *same* level reads 0.9-1.6 ms and
`run=0.3-0.9 ms`. Nothing was rendered faster — the accumulator's sleep was inside the bracketed window.
Never compare "frame rendered in X" across builds that differ in *who* paces; compare the
`interval=…ms (… fps)` and the spike histogram instead.

**Tell 2 — predict the sensor's response quantum before blaming a second pacemaker.** A swap-return phase
sensor on a VSync'd display resolves to the refresh grid (8333 us here), while the D600 actuator is capped
at ±100 us/frame and the frame chain carries ~8 ms of slack inside each 2-vblank cell. Removing the second
pacemaker therefore did *not* make the phase respond: 598 accepted samples, all saturated at `+100 us`, total
phase drift −16 us. A lock whose correction is smaller than its sensor's quantum cannot converge, however
many pacemakers you remove — the remaining fix is to lock against a measured `k·V`, not to hunt for more
double-pacing.

**Tell 3 — a phase acceptance window keyed to the sim period quietly loses coverage when the chain becomes
display-gated.** The same `FpsCap 60 VSync 1` Dam run accepted ~2700 of 2700 swap gaps (±10 % of
`g_tickIntervalUs`) with two pacemakers and 598 of 2700 with one. Any pacing statistic built on
"accepted samples" must log the **accept rate** too, or a fix that changes the swap cadence looks like it
changed the lock's behaviour when it changed the sampling.

**Tell 4 — make a runaway guard measure its own premise, and never let it end a session.** The hardened
D600 guard accumulates, over a window of ≥300 same-sign saturated samples, the phase movement it *commanded*
(Σ nudges) and the movement it *observed* (Σ wrapped phase steps), and triggers only when observed ≈ 0 while
commanded ≥ 3 ms — i.e. it fires on the self-reference, not on saturation alone (a `+100/-100` limit cycle
resets the window instead of counting). Triggering unlocks for a cooldown and **re-arms once**; only a second
trigger leaves the pacemaker free-running. Corollary for any two-clock design: the *ownership* decision is
configuration (VSync on/off, `GE_NOTICKLOCK`, `GE_DETERM`, requested rate vs sim rate), never a guard's
runtime state — otherwise a guard flip mid-session hands pacing to an accumulator with a stale `previous_time`.

## D93. A hand-rolled libc extern is only correct on the platform whose `size_t` it happens to match — and a region gate will never catch it (D1134)

Recorded 2026-10-23 (the `## D1134` macOS build failure).

**Tell 1 - `unsigned long long` in a hand-rolled libc prototype means "this has only ever been built on
Windows".** `extern void *malloc(unsigned long long size);` matches MinGW's `size_t` exactly, so the Windows
build stays silent; AppleClang (and Linux) use `unsigned long`, and clang treats a mismatch against its *builtin*
declaration as an error. Where a port file must declare libc by hand - because the decomp's N64 stub headers
shadow the host ones - type it `size_t`, never a concrete width, and do the same for `calloc`'s two size
arguments.

**Tell 2 - never re-declare a function a system header may define as a macro.** On the macOS SDK `snprintf` is a
fortify macro, so `extern int snprintf(char *, size_t, ...)` expands to an argument list containing
`__builtin_object_size` and fails to parse: "expected declaration specifiers". Either include the header and keep
your hands off, or include neither. The breakage appears only on the platform that fortifies.

**Tell 3 - a `#ifdef PORT` block in a game file is still game code.** Repairing a declaration mismatch there is
ABI/plumbing, not behavior: keep the edit inside the existing `#ifdef PORT`, change no call site, and say why in
the comment. `src/game/bgroomtrans.c` was the first file to fail; the identical pattern in `port/` files is
easier to fix but the same class.

**Tell 4 - the tempting fix can be the bug.** Routing C translation units to the generated `hoststdlib.h` (the
route `port/shim/stdlib.h` already uses for C++) re-creates the collision the shim exists to prevent: the decomp's
`include/stdlib.h` `lldiv_t`/`ldiv_t` typedefs clash with the host's once the host stdlib is in the TU first. That
variant broke the Windows PAL and JPN builds before being reverted. Read why a shim exists before bypassing it.

**Tell 5 - our verification ritual is a region gate, not a platform gate.** Three `REGION_DEFS` builds, per-file
`gcc -fsyntax-only` and the golden sweep all passed while the macOS arm64 build had been broken at the tip for
days, and CI configures ntsc only. Anything touching `#ifdef PORT` libc declarations, system headers or
compiler-specific spelling needs at least one non-GCC build (macOS arm64 on the mac track, or clang in WSL) before
it counts as verified.

## D94. A Linux artifact built on a newer glibc than its target dies at exec on a versioned symbol — the build box is part of the platform gate (D1135)

Recorded 2026-10-23 (the `## D1135` Deck deploy failure).

**Tell 1 - the failure is at load time, not build time.** The exe links and runs fine on the build
box; on the target every invocation exits 1 with nothing in the game log. `ldd <exe>` says only
`/usr/lib/libm.so.6: version 'GLIBC_2.43' not found`; `ldd -r <exe>` names the actual symbol -
`undefined symbol: sqrtf, version GLIBC_2.43`. Always use `-r` on the target.

**Tell 2 - compare the two ceilings before shipping.** Build side:
`strings <exe> | grep -oE 'GLIBC_2\.[0-9]+' | sort -V | tail -1`. Target side: `ldd --version`.
If the build ceiling is above the target's, the artifact cannot run, and a stock `sqrtf` is enough
to lift the ceiling — glibc version-marks its math symbols, so nothing in our code did this.

**Tell 3 - a distro upgrade silently re-bases your artifact ceiling.** The Deck-routed build had lived in
WSL Ubuntu for months; that distro is now Ubuntu 26.04 (glibc 2.43, gcc 15.2), while the Deck is
SteamOS holo (glibc 2.41) and the last artifact that worked there maxed at `GLIBC_2.38`. The gate
is now: build the Deck/Linux release artifact in **WSL Ubuntu-24.04** (glibc 2.39, gcc 13.3 -> max
`GLIBC_2.38`), and bundle with `tools_pc/bundle-linux.sh` (it also fixes `RUNPATH=$ORIGIN`, which is
what makes the bundled `libSDL2-2.0.so.0` resolvable - SteamOS ships no system SDL2).

**Tell 4 - a platform gate has two halves.** D1134's lesson was the *compiler* half (a non-GCC build is
required for any `#ifdef PORT` libc declaration or system-header change). D1135 adds the *loader* half:
a Linux artifact must be produced on a toolchain whose glibc is at or below the target's.

## D95. A capture sweep's frame count means nothing without the dump window's expectation, and a reused capture dir actively lies (D1135)

Recorded 2026-10-23 (reading the previous session's partial macOS sweep).

**Tell 1 - `frames=3` is the healthy value for a golden window.** `GE_PCDUMP 900-1500:300` produces
exactly three frames; `tools_pc/level_sweep.sh` spells the rule out as
`EXPECT_FRAMES = (end - start) / stride + 1`, and the committed golden sets are 21 levels x 3 stems
x 3 platforms. A short frame count is only the D117/D134 "renders a few frames then dies" tell when
it is **below** that expectation.

**Tell 2 - clear the capture dir, or the count is a history accumulator.** A sweep that only
`mkdir -p`s its per-level capture dir reports last week's frame count for a level that captured
three frames today (the macOS `dam` run reported 1351 while its window produced 3), and a stale
`crash.log` left in the dir reads as a crash that never happened. Fresh dir per level, and delete
any copied crash log before the run.

**Tell 3 - `[NOTE] frame N rendered` is not a completion line.** Those notes print on the harness's
300-frame stride, so a run that quits correctly at frame 1502 shows `1500` as its last note; using
`last rendered < quit frame` as a stall test mislabels a complete sweep as stalled. Completion
evidence is the complete frame set **plus** the orderly `video: quit requested (GE_QUITFRAME)` line.

## D96. A Deck game run is only a Deck game run if the runner launched it — and a job line is a string, not a shell command (D1136)

Recorded 2026-10-23 (the `## D1136` Deck pixel-gate tooling lane; tooling only, nothing measured).

**Tell 1 - a gate that ssh-launches a Deck run is measuring its own harness.** An ssh-started
game on the Deck runs hidden and throttled by gamescope; that is the entire reason
`tools_pc/deckrunner.sh` exists (Steam launches the runner, and the runner's children are shown
and paced). So any Deck gate must **queue jobs through the runner** and wait for the
`~/lb/<job>.finished` markers. A runner that is not up SKIPS the row with that reason; silently
falling back to an ssh-launched run produces a wall-clock-paced run whose sim state at a given
stem drifts, i.e. fabricated REGRESSION rows (same family as §D90 and D966).

**Tell 2 - tilde and parameter expansion do not happen inside a queued job line.** The runner
does `args=$(head -1 "$job")` then `bash levelbench.sh … $args`; the job text is only
word-split, so `--dir ~/lb/gate` reaches the tool as a literal `~/lb/gate` and `cd` fails.
Resolve the remote home once (`ssh <host> 'echo "$HOME"'`) and write absolute paths into the job
line, or pass paths relative to the game dir the runner cds into.

**Tell 3 - `levelbench.sh` changes the input-script clock, and a pixel-parity job has to undo
it.** `levelbench` always exports `GE_INPUTSCRIPT_MS=1` (wall-clock ms slots — what its
`fight`/`turn` scripts want), while `verify.sh`'s golden recipe lets script slots step **sim
frames**. Extra `ENV=VAL` arguments land last in levelbench's `env … "$@"`, so a pixel job line
carries `GE_INPUTSCRIPT_MS=0` to reproduce the gate's timing. Same shape as §D95: a harness's
convenience default is not the gate's recipe.

**Tell 4 - a guard function that ends with `echo "<reason>"` returns 0 and silently permits the
thing it refused.** `capture_p7.sh`'s `baseline_guard` printed the refusal and then handed back
`echo`'s status, so `reason=$(baseline_guard x) || refuse` never refused. A guard must end with an
explicit `return 1`, and extractable guard logic should be exercised directly (source the
function, point its root at a scratch tree, test both arms) rather than assumed — that is how this
one was caught.

## D97. A runner sweep needs one work dir per job, and a zero-frame capture is a platform failure with a name (D1137)

Recorded 2026-10-23 (the first real Deck pixel sweep, run by the lead through `deckrunner`).

**Tell 1 — a clean exit rewrites the harness's pinned ini.** The game writes its own full default
`data/ge007.ini` on exit. Point 21 runner jobs at one shared work dir and only the *first* job
runs with your `640x480 / FpsCap = 60 / DeckPresetApplied = 1` pin; jobs 2..21 run with the
game's rewritten ini and nobody prints a warning. `verify.sh` is immune because it stages a fresh
temp dir per level; a serial runner has no such step, so the gate must stage a seed dir and copy it
per level (`gate_deck_pixel`, `<wd>/_seed/data` → `<wd>/<name>/data`).

**Tell 2 — a killed run keeps writing frames that the next job adopts.** With a shared `ppm/`, a
run the watchdog kills can still be writing `frame_*.ppm` when the next job starts, and the harness
`mv`s whatever is in `ppm/` into that job's output. Measured tell: a 3-frame window that held 5
frames (its own 1000/1200/1400 plus 900/1500 from a dead default-window run).

**Tell 3 — zero frames has two Deck signatures, and neither is the level's fault.** (a)
`[WARN ] dump_bound_fbo: glReadPixels err 0x506 (640x480)` — the readback of the default
framebuffer is refused in some states, frames run but nothing is written (`port/fast3d/gfx_opengl.cpp`
binds `GL_READ_FRAMEBUFFER 0` + `glReadBuffer(GL_BACK)`). (b) no warning at all: the run stalls
after `D974 focus change: present pacing re-measured` and never reaches the dump window before the
watchdog. Both look identical from the summary (`frames=0`), so the gate must compare the frame
count against the window's expectation — that is what turns them into FAIL rows instead of passes.

## D98. A GL error you did not drain is somebody else's error, and a fallback capture source is only proven by a same-frame A/B (D1139)

**Tell 1 — `glGetError()` reports the oldest unpaid error, not your call's.** A capture helper that
calls `glReadPixels` and then `glGetError()` reports whatever error is sitting in the queue — which
can come from a blit or a state call hundreds of GL calls earlier. Our Deck line
`dump_bound_fbo: glReadPixels err 0x506` was therefore evidence about *a* failure, not about the
readback. Rule: any helper that reports a GL error starts with `while (glGetError()) {}`.

**Tell 2 — the same code number can name two different bugs in the same file.** 0x506
(`GL_INVALID_FRAMEBUFFER_OPERATION`) already appears in `port/fast3d/gfx_opengl.cpp` as the symptom of
an incomplete multisample renderbuffer (the `GL_MAX_SAMPLES` clamp). A code is not a diagnosis: log the
state (`glCheckFramebufferStatus` on the read binding, `GL_SAMPLES`, `GL_DOUBLEBUFFER`, viewport vs the
requested size, `GL_RENDERER`, GL version) next to it, capped so a failing sweep cannot flood its own
log.

**Tell 3 — "the same pixels by a different entry point" must be measured, per frame.** A
window→private-FBO `glBlitFramebuffer` copy is byte-identical to a window `glReadPixels` (0/921 600
bytes at 640×480, MSAA 2), so it is a faithful substitute when the window read is refused — Blit and
ReadPixels are separately restricted. A *second* MSAA resolve is **not** identical to the resolve the
port already did into the window: 1.57 % of bytes differ, maxchan 56, all at geometric edges. So a
fallback that re-resolves a multisample FBO yields a picture, not a gate-grade frame, and the capture
must print which source wrote the file.

**Tell 4 — a two-run A/B measures the run family, not the mechanism.** Comparing two runs' captures to
compare two readback paths silently compares §D80's run families instead (Dam scripted runs are
byte-identical within a family and 95-97 % apart across families). Prove a source-equivalence claim in
one run, on one frame: read both sources and diff them in-process (`GE_PCDUMP_AB=1`).

**Tell 5 — a gate that deletes its captures cannot answer questions about frames.** `verify.sh`
removed its temp work dir after every level, so every follow-up question about the frames themselves
(a REGRESSION to inspect, a level that captured zero frames, a source A/B) required a re-run, and a
re-run is a new run family. `--keep-caps DIR` now retains `ppm/` + `run.log` per level.

## D99. A compressed file's served size is a delta refined by the inflate cursor, not a stored number (D1141)

Recorded 2026-10-24 (the D1141 dereference fixture, lead + lane).

The C1 file table stores no per-file size: `tools_pc/modtable.py` derives it from the next row's
offset (a counter-order delta) and then *reduces* it by the deflate stream's `unused_data`. Three
consequences for anything that edits cart bytes:

1. Writing a shorter stream **in place** (padding the rest with zeros) changes the served size with
   no cart repack — the refinement does it for you. That is how a fixture can shrink a file.
2. The delta **overstates** a padded file: measured slack on vanilla ntsc is 0-15 B per RZ file, and
   647 of 727 rows get refined. Padding is never file content; a tool that treats the delta as the
   true length will read zeros as data.
3. A raw-class RZ row whose stream is longer than the row's byte range silently reads the **next**
   file's bytes. Check the stream end, not just the header magic.

Diagnostic tell: an inflate that "succeeds" at exactly the caller's buffer size, or a modded file
whose decoded bytes match vanilla while its gameplay effect is missing, means the delta was trusted.

## D100. A raw-class text-bank row is boot-resident: it cannot be swapped mid-session (D1141)

Recorded 2026-10-24 (D1141).

`rommodIsBootResident()` deliberately classifies the seven `langInit()` banks as boot-resident, so a
mod that patches one answers `GE_MODSWAP` with "it replaces a text bank that is loaded once at boot"
and is applied only when selected at boot (`Game.Mod` in `$S/ge007.ini`, D977). Same restart-only
rule already applies to model/level sidecar mods. Diagnostic tell: a mod whose compiled table is
clearly patched (`table patched (N entries ...)`) but whose text never changes mid-session.


## D101. A compositor-scaled session does not scale the capture, and a cross-platform pixel delta is only interpretable after every knob is measured from artifacts (D1142)

Recorded 2026-10-24 (the D1137 follow-up lane: Deck recipe audit + Dam A/B at tip `0d24e429`).

**Tell 1 — read the header, not the log.** Under gamescope `-w 1280 -h 800 --max-scale 2` the Deck
capture is still the **pre-scale window image**: the port logs `video: 640x480 window (native 640x480)`
and every `GE_PCDUMP` file is `P6 640 480 255` (921 615 B). `framediff.py` never resizes — a scaled
capture would exit 3 with `FAIL <stem>: size WxH vs golden WxH`, so a *percentage* anywhere in a
cross-platform table already proves the dimensions matched. The 1280×800 Deck case is the *preset*
configuration (no `DeckPresetApplied = 1` in the ini → the D283 preset rewrites the window), not a
property of running on a Deck.

**Tell 2 — "which readback source wrote this file" must be measured per platform, not inherited.** On
Windows the game-FB source differs from the window read (~14 500 bytes / 640×480, D1139); on the Deck
`GE_PCDUMP_AB=1` reports the window read, the window→capture-FBO blit **and** the game-FB source all
byte-identical (radeon's MSAA resolve reproduces itself where NVIDIA's re-resolve does not). And a build
that *failed* the window read (`glReadPixels err 0x506`) produced frames **byte-identical** to the current
window-read captures. So capture-path differences are real but must be A/B'd in-process on the target box
before being blamed for a pixel band.

**Tell 3 — before believing a cross-platform pixel delta, inventory the knobs from the artifacts.**
Measured equal on both sides: PPM dimensions, ini text, `GE_RSEED`, per-level `--script`/`--dump`,
`FpsCap == the region's sim rate` (no interpolation flag on either side), MSAA level in the post-run ini,
and the tip sha printed in both run banners. The only real difference found was `VSync 1` vs the Deck's
default `VSync 0`, with no measurable effect. Cheap invariance controls that pay for themselves: (a) swap
the installed save and re-capture — the Deck's own save vs the canonical `tools_pc/golden/ge007.eep`
changed **0 pixels** at the Dam stems, so a stray save is not a hidden knob; (b) diff the same build's two
repeats to get the noise floor before quoting any "delta" (measured: Windows 0.000 %, Deck ≤0.012 %).

**Tell 4 — a tol-2 / 1 %-of-pixels pixel gate is a same-vendor gate.** Same tip, same frames, same save:
Windows-vs-its-own-goldens 0.009–0.012 %, Deck-vs-its-own 2.3–2.7 %, **Deck-vs-Windows 3.4–3.9 %** with
`maxchan` 235–240 at geometric edges while the structural tier is clean (phash ≤1, worst cell dmean ≤8.9
against a threshold of 40). That sits inside the long-recorded cross-platform spread (0.380–5.120 %), so a
Deck pixel FAIL is a **baseline decision**, not a rendering defect — and a re-baselined Deck set is only
comparable with Deck captures.

**Tell 5 — a one-sided cross-platform delta is proven by the triangle, not by the percentage.** Four numbers
answer "staleness or platform?": A-vs-own-golden, B-vs-own-golden, A-vs-B-golden, A-vs-B-at-the-same-frames. If
the flagged side reproduces its own repeat at 0.000 % while the other side sits 0.01 % from its own golden **and**
~2.5 % from the flagged side's golden, then that golden lies on the *other* side of the vendor gap and the flagged
side is the one that moved — that is a real one-sided difference, not the band (Archives: Deck 21.6 % vs its own
goldens, Deck 23.7 % vs a same-code Windows capture, Windows 0.01 % vs its own, Windows 2.5 % vs the Deck's;
`## D1142` follow-up lane). Reading only "X % vs the baseline" cannot distinguish the two.

**Tell 6 — `maxchan` and phash separate content-phase from shading at the same cell verdict.** Both classes can
leave `cells>thr=0` (structural PASS), so look one level down: a vendor/AA difference gives `maxchan` ~75–120 and
**phash 0** (the picture is perceptually identical), while an animation/sim-phase difference on the same level gives
`maxchan` ~200 with **phash 12–19 of 256** (something is lit/unlit or drawn/not drawn). When the structural tier
passes but phash is far from 0, hunt in sim state (pacing/seed/timers), not in the GL state (measured on Archives,
`## D1142` follow-up lane).

## D102. A queued runner job is positional, and a second live runner will claim the same job (D1142)

Recorded 2026-10-24 (same lane; both defects hit live Deck jobs and were reported, not fixed).

**Tell 1 — the level number must precede the `ENV=VAL` tail.** `levelbench.sh` parses options until the
first non-option (`*) break`) and takes that token as `<level>`, so a job line ending
`… GE_RSEED=0x… GE_FAKE_DECK=0 GE_INPUTSCRIPT_MS=0 33` yields `LVL=GE_RSEED=0x…` (the seed is silently
never exported) and `env` then tries to *run* `33`: measured `exit=127`, zero frames, and
`run.txt` reading `level=GE_RSEED=0x0123456789abcdef … extra env: … 33`. Correct shape:
`--dir … --exe … --secs N --script raw:… --dump … 33 GE_RSEED=… GE_INPUTSCRIPT_MS=0` — options, level,
then env. `tools_pc/release_gate.sh gate_deck_pixel` wrote it in the broken order until 2026-10-24 (§D96 tell 2
is the same family: a queued job line is a string, and its argument grammar is not the gate's).

**Tell 2 — two `deckrunner.sh` instances both take the same job, and the loser destroys the winner's
output.** The runner does `ls ~/lb/queue/*.job | head -1`, `mv` it to `done/`, then
`rm -rf ~/lb/<name>` before running. With two Steam-launched runners alive, both select the same job: one
reads it after the `mv` and runs levelbench with **empty args** (`usage:` + exit 2), while its `rm -rf` can
delete the other's out dir mid-run. Observed as duplicated `run.txt` lines and two `done` lines for one
job name. Gate rule: check `pgrep -af deckrunner.sh` shows exactly one runner before queuing, and treat a
job whose out dir contains a `run.txt` from an empty-args invocation as void, not as a zero-frame level.

**Both fixed 2026-10-24.** `gate_deck_pixel` emits `--dump … 33 GE_RSEED=… GE_FAKE_DECK=0
GE_INPUTSCRIPT_MS=0` (options, level, env), and `deckrunner.sh` now `flock`s `~/lb/runner.lock` — a second
instance logs and exits instead of draining the same queue. Verified against a stand-in binary: broken
order `exit=127` with the game never launched; fixed order `level=33`, `-level_33`, seed exported,
`exit=0`; and two concurrent instances of the fixed runner - one stayed, one exited, the lockfile held the
winner's pid.

**Two tells that survive the fix.** (1) Probe runner liveness as `pgrep -af 'bash .*deckrunner.sh'`:
`pgrep -a deckrunner` matches **nothing**, because the process is `bash /home/deck/deckrunner.sh`, and Steam's
`reaper SteamLaunch AppId=… -- /home/deck/deckrunner.sh` lines appear in `-f` output and must not be counted
as extra runners. (2) `~/deckrunner.sh` on the Deck is the copy Steam launches: a fix to
`tools_pc/deckrunner.sh` takes effect only after it is copied there **and** the runner is restarted, because
a live runner keeps the code it booted with. Diagnostic residue to look for: the race prints the same job
line and the same `done` line twice in `~/lb/runner.log` for one job name, and a `run.txt` showing
`level=GE_RSEED=…` means something is again emitting a level-last job line (an old script, an old runner, or
a hand-queued job copied from an old report).

**Tell 3 — a stale `runner.lock` is not a live holder, and a runner stopped by an external flag leaves no `exit` line.**
After the queue drained, `~/lb/runner.lock` still contained a pid with no `/proc` entry and no `fuser` holder: the
flock was free and the file was just text. Prove liveness with the pgrep, then — if the pgrep is empty but the log
ends in `deckrunner: up <time>` — look for the runner's own stop flag rather than assuming a lock problem or
deleting the lockfile (deleting it fixes nothing and destroys the evidence of who held it). Diagnostic shape:
several `up` lines in a row, one `another runner holds …; this instance exits`, then silence = the maintainer
launched repeatedly and the survivors were stopped by a flag or by the lock, not by a crash.

## D103. Before blaming rendering for a cross-platform pixel delta, locate it spatially and run a knob ladder (D1143)

Recorded 2026-10-24 (lead follow-up to the D1142 Archives A/B, tip `f13b5ade`).

**Tell 1 - same-frame comparison assumes same *state*; a cross-offset sweep separates a clock offset from a
real divergence in one computation.** Capture the same wider window on both sides (`--dump 860-1100:20`)
and match each frame of A against frames of B at offsets ±60. Three outcomes, each meaning something:
a low percentage at a constant offset (the Deck lagged Windows by ~+60 frames early); a low percentage at
offset 0 for some frames and a flat floor at every offset for others (the *states* diverged - this is what
Archives did from frame 940 on); or uniformly in-band (an ordinary vendor difference). A single
same-frame number cannot tell these apart, and misreading it is how a harness artifact gets filed as a
rendering bug.

**Tell 2 - map the difference before theorising about it.** A per-row over-tolerance profile plus a coarse
heat map put 84.4 % of the Archives frame-900 difference in rows 30-129 with rows 0-29 and 130+ matching:
a caption panel, i.e. content. Pair it with a colour test: if the per-channel *median* delta is 0 with a
large sd and a fitted per-channel affine transform makes the mismatch *worse*, it is not a colour, gamma
or precision issue and no amount of shading investigation will explain it. `maxchan` near 200 with
`cells>thr=0` in the structural tier is the same tell from the other direction: big local deltas, no
structural damage.

**Tell 3 - eliminate knobs cheapest-first, and prove the knob actually changed.** The ladder that applied
in one sitting: `VSync`, `DeckPresetApplied`, script timing mode (`GE_INPUTSCRIPT_MS`), controller count
(`GE_MPVIRT=1` on the other side), MSAA count, save, seed, readback path. Two disciplines: (i) record the
*effective* environment in the run record - `levelbench.sh` now prints `input env (effective)` because it
used to force `GE_INPUTSCRIPT_MS=1` and a job's own `GE_INPUTSCRIPT_MS=0` silently overrode it, so a knob
you believed you changed may have been changed already, or may not have changed at all; (ii) test the
hypothesis *forward* on the cooperating side too - `GE_MPVIRT=1` on Windows produced `mask=0x3,
2 controller(s)` and byte-identical frames, which closed the pad-count hypothesis without touching the
Deck.

**Tell 4 - a pacemaker that reports failure is not automatically the cause.** On the Deck, `VSync = 1`
made the D600 lock fail loudly (`1.50 refresh periods per frame`, `lock disabled for the session`) while
the captured frames stayed byte-identical. A scary log line and a null pixel effect can coexist; the
verdict has to come from the frames.

## D104. Rewriting this repo's history: `git fast-export` drops signatures, and the `=` form of `.mailmap` is inert (D1144)

Recorded 2026-10-24 (from the v0.7.0 hygiene-rebuild rehearsal, tip `af8bb0b9`).

**Tell 1 - a full-history `git filter-repo` run silently un-signs commits, and that moves public tags.**
`filter-repo` works through `git fast-export`, which does not carry `gpgsig`. This line has six signed
commits (`fda76b69`, `56b574cb`, `39d4f8d0`, `8e4c3cfc`, `b2d5551e`, `99bc2a3a`; committer
`GitHub <noreply@github.com>`, `%G?` = `E`), all *below* the public `v0.6.0` tag. Exporting them stripped
one signature, that commit became the root cause of a 1084-commit cascade, and `v0.6.0` moved off its
published sha. The rewrite log looks innocent. Diagnostic to keep: after any filter-repo run read
`.git/filter-repo/first-changed-commits` (it must list exactly the commits you meant to touch) and run
`git merge-base --is-ancestor <public tag commit> <newtip>`.

**Tell 2 - range-limit the rewrite, and unaffected commits keep their shas.** `--refs '<base-sha>..<ref>'`
exports only the in-range commits, so everything at and below the public base is never re-serialized;
fast-import re-serializes unchanged commits byte-identically (99 in-range commits kept their shas in the
rehearsal, and `84d8ed43` - the one contributor commit in the range - kept its sha, author, date and
patch). Only the re-authored commits and their descendants churn: 564 of 663 here, because the first stray
identity sits six commits into the range.

**Tell 3 - `=` in a mailmap is Mercurial syntax, and it is inert in both tools.** This repo's `.mailmap`
used `Good <good@> = Bad <bad@>`. `filter-repo`'s `MailmapInfo` regex reads the bad-side *name* as
`= Bad`, so its `translate()` never matches; git's own mailmap engine ignores those entries too. The file
looked maintained while `git shortlog -sne` kept listing the stray identities for months. Use git's form,
bad side email-only - `Good Name <good@e> <bad@e>` - and verify behaviourally with
`git check-mailmap '<bad> <bad@e>'` plus a `shortlog -sne` over a range known to contain the strays, never
by reading the file.

## D105. A cleanup glob eats the directory you just created, and an upload into a directory your own cleanup removed fails silently in a queue-based gate (D1144)

Recorded 2026-10-24 (the first real `release_gate.sh deck` run, tip `ae6f4e6b`).

**Tell 1 - order the clean before the stage, and never rely on a glob excluding what you just made.**
`gate_deck_pixel` ran `mkdir -p $wd/_seed/data && rm -rf $wd/*/` - `_seed/` matches `$wd/*/`, so the seed
directory was deleted in the same command that created it. Every later step then failed on a missing
directory (the cart copy, the pinned ini, all 21 per-level copies), while the queue kept accepting jobs
whose `--dir` did not exist. The runner exits 0 for those jobs, so the only visible end state was
`0/21 jobs finished after 3019s (deckrunner stalled?)` after 50 minutes of Deck time burned on empty
runs. Diagnostic: a queue-based gate must be read at the *job* level (`~/lb/<job>/summary.txt`, the
work dir contents), not at the row level - a row that says "stalled" may be a staging failure on our side.

**Tell 2 - in a per-level-copy layout, an asset uploaded outside the seed is invisible.** The same
function scp'd the golden `ge007.eep` to `$wd/data/`, but each job's data dir is copied from
`$wd/_seed/data`, so no run ever had a save; and `$wd/data` did not exist anyway. When a gate stages one
seed and fans it out, every asset must be proven to be *inside* the fan-out source - check by listing the
leaf job dir, not by watching the upload succeed.

**Tell 3 - dry-run the row before burning hardware time.** `release_gate.sh --dry-run deck` prints the
exact ssh/scp/job-line plan; running it first would have shown the bad staging order without spending
half an hour of Deck battery on 21 doomed jobs.

## D106. A release-bundle dependency check that reads resolved *paths* instead of the *import table* will miss the exact DLL it exists to catch; and two encoding gotchas silently invert such a check (D1147)

Recorded 2026-10-24 (v0.7.0 Windows bundle pass, tip `5e45a166` + `tools_pc/pe_imports.py`).

**Tell 1 - verify closure from the binary's import table, not from a resolver's paths.**
`bundle-win.sh` copied its DLL allowlist from `$MINGW/bin` and then "checked" with `ldd`, flagging a
dependency only when `ldd` resolved it under a `mingw64` path. `SDL2.dll` resolves from `build-pc/`
(next to the exe), so a zip with no `SDL2.dll` at all passed its own guard and printed the gap as an
informational note. Ground truth is `ge007.x86_64.exe`'s PE import directory: read it
(`tools_pc/pe_imports.py`, stdlib-only), subtract the Windows-system allowlist, and require the rest to
be physically in the bundle — fail closed. Symptom to remember: **a Windows zip whose exe exits 127 /
"DLL not found" on a clean machine is a bundler bug, never a game bug** (the D969 class, recurring).

**Tell 2 - "the package isn't installed" is often "the wrong shell".** The same `bundle-win.sh` run
inside real MSYS2 MINGW64 finds `/mingw64/bin/SDL2.dll` (SDL2 2.32.10) plus `zlib1.dll`,
`libwinpthread-1.dll`, `libgcc_s_seh-1.dll`; from Git-Bash, `/mingw64` is Git's own mingw and has none
of them — and no `objdump`, `strings` or `pacman` either, so the box looks like it is missing packages
when it is missing the environment. Diagnostic before believing a toolchain gap: `echo $MSYSTEM
$MINGW_PREFIX; uname -s` (expect `MINGW64`, `/mingw64`, `MINGW64_NT-*`), and `ls /mingw64/bin | grep -i
sdl`. Build scripts in this repo already require the MSYS2 shell; packaging scripts must say so too.

**Tell 3 - PE data directories live at a fixed offset, not at `SizeOfOptionalHeader`.** 112 (PE32+) /
96 (PE32) after the optional-header start. Reading imports at `opt + SizeOfOptionalHeader` yields *zero*
imports with no error — a "closure check" that passes by inspecting nothing.

**Tell 4 - Windows python pipes CRLF.** Names piped out of `python` (Windows build) and compared with
`[ -f ]` never match, while `grep -E '^…\.dll$'` still matches them because grep treats CR as the line
end. The result is a check that flags present files as missing and accepts system names correctly, which
reads like a broken allowlist rather than a line-ending bug. Strip with `tr -d '\015'` (or write LF
bytes explicitly from python).

## D107. A remote gate is only as good as the shell and the shell tools it drives: relative paths, stream choice, ini lifetime, glob semantics and `wc` alignment all turned one healthy arm64 macOS sweep into 21 fake failures (D1148)

Recorded 2026-10-24 (the v0.7.0 macOS gate row, release tip `cbb0017d`).

**Tell 1 - a tool that cds before it creates your output dir makes a relative
`--out` a different directory.** `levelbench.sh` does `cd "$DIR"` (`--dir`) and
only then `mkdir -p "$OUT"`, so `--out gate-33` lands in `<dir>/gatewd/gate-33/`
while the caller reads `<dir>/gate-33/`. Symptom: every row `no summary` on runs
that each captured their frames. Pass absolute paths to anything that changes
directory, and when a row says "no summary", list the remote work dir before
believing it (same family as D968 and §D95 tell 2).

**Tell 2 - on macOS the orderly-exit block is in stdout, not in `data/ge007.log`.**
`video: quit requested (GE_QUITFRAME)` / `video: exiting` are printed to stdout and
absent from the log file, so a completion test that greps only the log reads a
clean quit as a hang. Judge the **union** of the captured log and the captured
stdout - and prefer a tell that survives both.

**Tell 3 - a gate ini written once is pinned for level 1 only.** The game's
`configSave` rewrites the whole `data/ge007.ini` on every clean exit, so a shared
work dir seeded with the pinned defaults runs level 1 pinned and levels 2..N with
the game's own file. Re-write the pin per level, immediately before that level's
run (§D95/D529/D966 family).

**Tell 4 - over ssh to macOS the login shell is zsh, and one non-matching glob
aborts the entire command line.** `rm -rf a b/* && ls` with no match prints
`zsh:1: no matches found: b/*` and removes nothing *and* does not run `ls`. The
same glob inside `$(ls dir/*.ppm | wc -l)` yields noise where bash would give 0.
Wrap remote cleanup and counting in `bash -c "…"`, or avoid globs entirely;
leftover `gate-*` dirs on the remote are the fingerprint of a cleanup that never
happened.

**Tell 5 - macOS `wc -l` right-pads its count, which breaks a string comparison.**
`find … | wc -l` prints `       3` on macOS and `3` on GNU; a harness comparing
that against a computed `3` with `!=` reports `frames=       3 expected=3` for a
level that passed. Normalise (`tr -d '[:space:]'`) and compare numerically. Any
number produced by a tool for human alignment needs normalising before it enters a
comparison.

**Tell 6 - mac gates need a single-writer rule; they currently have none.** Two
`release_gate.sh mac` runs against one `GE_MAC_DIR` share the remote `gatewd` and
the same `gate-<l>` out dir; the second one's staging line `rm -rf gatewd &&
mkdir -p gatewd/data && cp -r …` rebuilds the first one's work dir mid-sweep.
Measured symptom: a summary with no `run.txt` header and a `frames=0` row for a
level that had frames. The Deck gate flocks its runner (§D1142); a mac lane must
either hold the box exclusively or give each run its own work dir.

## D108. A queued gate job that omits its output path silently re-targets the harvest, and harvest paths must be stable across the runner's job lifecycle (D1149)

**The shape.** A gate queues work for a remote runner, each job line spelling `--dir`, `--exe`,
`--secs`, `--script`, `--dump` — and forgetting `--out`. The worker falls back to a **relative**
default output path that it resolves *after its own `cd`*, so the artifacts land nested inside the
job's work dir, while the gate's harvest looks in the runner's job dir and finds only the summary
file. Every verdict the tier then prints is a comparison of an empty set, reported as
`frames=0 expected=3` on every level — indistinguishable, in the printed row, from a platform that
rendered nothing.

**Tells.** (1) A per-level pixel row where *every* level reports the same zero count is a harvest
failure, not a 21-level rendering failure — check for the artifacts on disk before believing it.
(2) Ask what the worker's default output path is, and whether it is relative to the caller or to
the worker's post-`cd` cwd. (3) Spell `--out` **absolutely** in a queued job line even when the tool
"defaults sensibly": the default is only sensible for a human invoking it interactively.
(4) Harvest-side counterpart: a runner may move a finished job's directory (`~/lb/<job>/` →
`~/lb/done/<job>/`). If the gate reads the summary from one location only, its verdict races the
runner's bookkeeping — the captures survive and the summaries vanish, producing `FAIL(rc )` with an
empty reason on every level. Read both locations, or read the location the runner's own cleanup
line names. (5) Cleanup lines are documentation: the fact that this tier's cleanup already removed
`~/lb/done/*` was the clue that a `done/` lifecycle exists.

## D109. A comment typo can delete a validation block, and a comment/doc claim is a checkable fact (D1160 audit of `v0.6.0..main`)

Two related classes surfaced auditing the whole v0.6.0→v0.7.0 range against the tree.

**1. A block comment closed with a lone `*` silently comments out real code.**
`port/src/texpack.c` carried

```c
    /* Sanity: … nothing path-y at all. *      <-- one star, no star-slash
    len = strlen(packName);
    if (len > 64) { … }            /* the length cap      */
    … separator refusal …          /* and the ".." refusal */
```

for fifteen days (`faf23c60`, 2026-10-10 → the D1160 fix): the next real terminator was several lines further down,
so the whole guard — and its three log strings — was inside the comment. The compiler said nothing, because
commented-out code produces no diagnostic at all; the function still "looked" validated when read by eye, and
`Video.TexturePack` reached `opendir`/`fopen` with an unsanitized component.

**Tells.** (1) *Prove a block compiles from the artifact, not from the source*: grep the built exe for a string only
that block prints, and always with a control string from code you know is live —
`grep -a -c "pack name too long" build-pc/ge007.x86_64.exe` → 0 while `grep -a -c "no pack selected" …` → 1 is the
whole proof, in one line. (2) An unterminated comment is *invisible to `bash -n`-class thinking*: a syntax check that
only asks "does it parse" passes, because it does parse. Ask "is this statement inside a comment?", which means
counting star-slashes, not compiling. (3) A stray unused-variable warning near a validation block is a smell worth
following — here `len`/`p` were the only trace.

**2. A claim in a comment, a header, or text the port *writes into the user's folder* is a fact claim, and each of
three shapes is cheap to check.** The audit found no invented feature, but it found several statements that had
stopped being true, most of them in the XBLA default flip (D1126): `port/include/xbla.h` still said "default on"
after `cfgXblaHd = 0`, and `writeReadme` shipped "Archives (.7z, .zip, .rar) are **not read**" to the player in the
same commit range that made `.7z` the *recommended* dump route (`xblaArchiveIsSupported` + `unpackAndFind`), plus
"Options > Video > XBLA HD level", a menu row D1126 removed. The three shapes to test, in order of how often they
rot:

- **"default on/off"** — check the static initializer *and* both `kVideoPresets` columns *and* the overlay's reset
  table. A 0/0 row means *neither* preset turns it on; writing "the Original N64 preset forces it off" hides half
  the behaviour.
- **"Options > …" / "there is a UI row"** — grep the option table for the key; a key appearing only in the reset
  table and the selftest has **no row**.
- **"X is not read / not supported"** — grep for the reader. `.7z`, `.rar`, `.zip` each have their own path here,
  and one entry point naming them in a log line is not evidence about the others.

**Tells.** (1) Every absence claim must come with the command that returned nothing; "I did not find it" is not a
finding. (2) When a feature is **pulled**, sweep for residue in the same commit: ini keys (D1156 found a playtest
checklist sending a tester to `Game.QoLGrateClip`), *function names* (`port/src/input.c` still named
`frontoptions.c cursorToItem`, deleted by D519; the helper `inputMenuPointerLive` now has no caller at all), doc
recipes (`docs/porting-notes.md` §D77, §D78), and shipped text (the `WHAT GOES HERE.txt` strings). (3) A text file
the port *generates for the user* is code: its claims are as load-bearing as a log line and no golden gate ever
looked at it. (4) Text written once is sticky: `writeReadme` bails out if the file exists, so a corrected README
only reaches new installs — say so rather than implying every player gets the fix.

## D110 — a sweep tool's verdict depends on which shell runs it (D1160)

**Class.** The region sweep (`tools_pc/syntax_regions.py`, AGENTS.md verification ritual step 0) replays each file's
real flags from `<build>/compile_commands.json`. Under **Windows CPython** (`…\Programs\Python\Python313\python.exe`)
with `C:\msys64\mingw64\bin` not first on PATH, `gcc.exe` starts and exits **1 with an empty stderr** — its driver
never reaches `cc1.exe` — so *every* file in the sweep reports `FAIL … rc=1` and the tool's summary reads like a
code failure across the whole tree. Run from MSYS bash with `/c/msys64/mingw64/bin` on PATH (or under MSYS python)
the identical set passes.

**Tells.** (1) A sweep where *every* file fails in *every* region is a harness failure, not a finding — real region
breakage is selective. (2) `rc=1` with **no `error:` line** is the driver-failure signature; the tool's own error
filter (`" error: " in line`) prints nothing in that case, which is how it hides the cause. (3) `MISSING`/
`not in the compile set` rows mean the paths were resolved against the wrong cwd — the tool matches
`compile_commands.json` keys, which are absolute, so run it from the repo root with `--build <builddir>`, not from
inside the build dir. (4) When the tool is unavailable or misbehaving, the equivalent check is to replay the exact
per-file command from `compile_commands.json` with the `REGION_DEFS` set substituted (drop the region macros the set
owns, add that set, `-fsyntax-only`) — that is what the tool does, and it is auditable line by line.

**Consequence.** Do not report "region sweep failed" without the stderr, and do not report "27 PASS" without saying
which interpreter/build dir produced it. D1160's sweep was re-run both ways in the same session: the tool under
Windows python reported 27 failures with empty stderr; the same nine files under MSYS bash with the recorded flags
reported 27 passes.

## D111 — a "defaults" action must not erase state the player never saw, and "is the preset active?" must be asked of exactly the keys the preset can write (D1161)

**Class.** A settings UI offers two kinds of action that share a label: *restore the defaults* (a preset button, a section reset) and *change one thing*. If the first kind writes keys that no screen ever displayed, the player cannot know they lost anything, and if the label that reports which preset is in effect is computed over a **different** key set than the action writes, the UI can enter a state it cannot leave.

**The two rules D1161 landed.**

1. **Reach is asymmetric by intent, not by accident.** A *fidelity* switch (here: Original N64) is allowed to be exhaustive — its whole meaning is "nothing non-console stays on", ini-only keys included, and it should name what it cleared. A *recovery* action (here: Modern / the Port-defaults row) is what a player presses to undo a mistake, and must not destroy an opt-in that only an ini editor could have created.
2. **Ownership and preset-ness are one set.** Whatever the action may write is exactly what may make it "inactive". Skip a key on the write path but keep testing it on the read path and the derived label gets stuck: with `Mod.XblaHd = 1` the Display-mode row already read *Custom*, and the only offered way out of *Custom* was the press that wiped the setting.

**Tells.** (1) Two actions with the same wording and different reach — compare them in source before trusting either: a section reset here walked `rows[]` (`optionsoverlay.c:2446-2489`, so an unrowed key is never reset) while the preset walked the key table (`video.c:921-933`). The outlier is the bug. (2) A derived state label the user cannot clear by any available action. (3) A key that is "ini-only" *and* participates in preset comparison. (4) Silence: the action changed a value and nothing logged it.

**The clean way to make the whole problem smaller:** give the opt-in a row that exists **only while the key is non-default** (`.shownWhen` naming the row's own key, `optionsoverlay.c:205-207`). Then hidden ⇔ default ⇔ nothing to lose, so the "should a section reset skip hidden rows?" question dissolves instead of needing an exception list — and a shipped default build still shows nothing, which is what keeps an "experimental, not offered as a setting" decision (D1126) intact while making the opted-in state visible and reversible.

**Traps found on the way.** (a) A self-gated row is wrong for a key whose **default is non-zero** (`Mod.XblaGuns` defaults to 1): gate it on the feature it belongs to instead, or you have re-added the experimental row to the default UI by the back door. (b) A row for a key that decides boot-time layout (`Mod.XblaHd` → `portBigDram`) must be tagged restart and must not claim live application. (c) When a gate asserts the *absence* of a feature from the shipped artifact, check that gate after adding conditional UI: the D1161 selftest run still logs `xbla: experimental importer off`, which is the string `artifact_gates.sh` requires. (d) A dev probe that stays green while behavior changes is worthless — extend the probe in the same commit as the behavior.

**Addendum to §D109 (D1161): a count or absence claim must state its resolution rule.** The D1160
citation-drift measurement was re-run and its own numbers were wrong (1 588 citations, not 1 593; 8 distinct
past-EOF citations, not 9). Cause: a bare `name.c:NNN` citation was resolved against whichever file with that
basename matched first, which put `bondconstants.h:2546` against the 189-line `port/shim/` shim instead of the
`src/game/` header it actually names — turning good citations into false positives — and the audit entry's own
quoted list of bad citations was then counted as a defect. Fixes that made the claim honest: resolve a bare name
against **every** candidate path and call it bad only if **all** of them are too short; separate external
references and deleted-file references from real staleness instead of lumping them into one number; and put the
measurement in a tool (`tools_pc/citecheck.py`) so the next session compares against a number rather than
re-deriving one. Tell: a drift figure that changes when the resolution rule changes was never a measurement.

**Addendum to §D110 (D1163): a compiler that cannot load its own DLLs fails silently, and "FAIL with empty stderr" is not evidence about the source.** `C:\msys64\mingw64\bin\gcc.exe` invoked from a shell whose `PATH` does not include `mingw64/bin` exits 1 and prints **nothing** — verified against a deliberately broken probe file (`int x = "a" + 1;`), and the redirected stderr file stays empty too, so the silence survives `2>file`. It is the `libmpfr-6.dll cannot open` failure class from `AGENTS.md` in its silent form: a visible DLL error becomes an invisible one when the error path itself is what is missing. Tell: *any* syntax sweep or compile that reports failures with no diagnostics — put `mingw64/bin` on `PATH`, re-run, and only then read the result. Two related tells from the same pass: the net layer's `-fsyntax-only` sweep needs `-DGE_ONLINE` and `-Iport/external/enet/include` (its `#include "enet/enet.h"` resolves under `include/`), because those files are excluded from `compile_commands.json` in a default configure and the replayed flags therefore do not describe them; and a `-fsyntax-only` sweep is the *only* fast check available for `GE_ONLINE`-gated code, since the normal build never compiles it at all.

**Addendum to §D110 (D1163 hygiene): agent-authored prose acquires invisible control bytes when a tool round-trip interprets escape sequences.** A tree-wide scan of tracked `*.md` found `docs/dev/findings.md:9028` reading `.<TAB>ools_pc\audiodebug.ps1` and `docs/dev/HANDOFF-ARCHIVE.md:3522,3528-3531` reading `.\tools_pc` + BEL + `udiodebug.ps1`: the intended text was a Windows-style path and a `GECQP01` version byte, but the sequence `\t` had become a TAB and `\a` a BEL somewhere in a write/commit round-trip, silently deleting the `t` and the `a`. The corrupted text still *reads* plausible in a terminal, and `grep audiodebug` still matches — only the path is wrong. Rule: in doc prose and commit messages, write version bytes as `0x07`/`version byte 0x02`, never as a backslash escape; and when a scan is cheap, run it — `any(ord(c) < 32 and c not in "\n\r\t" ...)` over tracked markdown finds the whole class in one pass. Tell: a filename that greps fine but does not exist on disk, or a path with a gap in a known word (`ools_pc`), is escape damage, not a typo.

## D112 — a parser law without a session law: every byte bounded, no sender authenticated (D1164)

**The class.** A hostile-input layer can be written to an explicit parsing law - every payload length checked before use, every field clamped, every unknown kind dropped with a counter-capped log - and still accept *any sender*. The two laws are different: the parser law asks "are these bytes well formed?", the session law asks "is this the peer whose identity was verified?". They are also written in different places, which is why the second one goes missing: the parser law lives in the decode helpers and the per-handler bounds checks, while the session law belongs at the dispatch boundary, and a reviewer reading handlers (where all the careful code is) never sees its absence. In this tree the transport checked the envelope magic and every payload, gated each game-state handler on **role** (`s_role == NP_ROLE_HOST`, `netplayIsHost()`) and assigned the session peer only in the handshake branch - so a second peer on the same port, including one just refused, could drive the live game state for a whole second while already-in-flight datagrams arrived on the unreliable channel.

**Diagnostic tells.** (1) Search for the identity variable and ask where it is *read*: if it appears only in send paths and disconnect bookkeeping, no dispatch depends on it. (2) A handler that begins by checking *its own* role and never the sender's argument is the shape to look for - "who am I" without "who are you". (3) The handshake-accept log and the message-dispatch code being in different functions is the structural tell. (4) The fix is usually one condition at the top of the switch, so a layer that has *no* such condition is not "protected by the handlers", whatever its comments claim.

**Related tells from the same pass.** A mask used as a bounds check aliases rather than rejects: `& 0x3f` against an 89-wide enum maps the top 25 ids onto valid low ones, so the unsafe index becomes safe while the *meaning* silently changes - validate against the enum and leave the previous value alone instead (§D110's class of a check that looks like a check). And a length pre-check computed in the same narrow type as its inputs can be defeated by its own arithmetic: `len_u16 < (u16)(8 + count_u16 * 4)` passes for `count >= 16382`. Widen the comparison, do not trust the narrow one, and never let a cheap early-out be the thing a reader relies on.

## D113 — a gate written against *session* state that protects *stage* state is open the moment a session ends mid-stage (D1171-D1174)

Three instances found in one netplay sweep, all the same shape, all silent until a peer dropped mid-stage:

- `src/game/mp_music.c`'s music-state trap fence (D1078) tested `netCoopActive()`, which is built from session liveness. A peer drop made it false **while the co-op stage was still loaded**, re-arming the retail `while(1)` trap the fence existed to prevent: `kernel heartbeat: no frame rendered for 8015 ms`, mainThread stuck at `set_missionstate+0x250`. Fixed by adding the co-op **run** scope (`netCoopRunScope()`), which is "this machine is inside the run" rather than "this machine has a peer" (D1172).
- `netplayHideSeatView()` hid the mirror seat's viewport when `stage == netplayRemoteViewStage()`. `netplayRemoteViewStage()` is `-1` once the session is inactive, so an abandoned host re-showed the remote seat's viewport for the rest of the stage. Fixed by latching the **stage** (`s_seatViewStage`), because the seat id is destroyed by the drop and the stage is not (D1174).
- The co-op game-mode fences (`coopChrSimBlocked`, `chrCanSeeBond`, the `chrTick` animation gate, the propobj sim-owner gates, `bgfog`, the gun probe) all read `netCoopActive()`. On a drop they flipped to solo form under a still-loaded co-op stage, so the host kept rendering a co-op world with solo rules (D1116, mechanism closed by the host-only orphan latch in D1171).

**Diagnostic tells.**

1. Ask what a predicate is *made of*, not just what it means. `netCoopActive()` reads well as "we are in co-op" and is actually `requested && session-live && 2P-stage && stage != title`; every fence on it inherits the session-liveness term.
2. Two questions were being conflated and needed two predicates: "is this machine still simulating a co-op world" (orphan phase, host-only) and "must this guard stay unreachable until the run is visibly over" (run scope). Latching the wrong side is its own bug: the first attempt latched the client and refused the host, stripping the gates from the only machine that owns the simulation.
3. Measure a gate before theorising about it. `GE_NETSEATVIEW=<anything>` prints the hide decision's inputs (`NETSEATVIEW stage=… remote=… hidden=0|1`), and the flip counter became an assert line before any cure existed.
4. A harness that lives *inside* the condition under test cannot measure its absence: `netCoopProbeFrame()` was called only from the active-session branch, so "what happens after the session is gone" was unmeasurable by construction. Move the probe out of the guarded block, then gate it to the side that owns the state.
5. A mid-stage teardown is a state machine crossing, and a mission-report/front-end pair is a *contract*: clearing the report while the front end is initialising its menu sent the game to the solo mission-failed menu, which dereferences the save folder the netplay launch had cleared (`strcmp` on NULL via `fileGetIndex`) (D1173).

**Second class from the same sweep — never tear down local state that is mid-load.** A follow decision that leaves the current stage to re-enter the *same* stage wedged the client when its own stage load was still running: `kernel heartbeat: no frame rendered for 8013 ms (frames=239)`, threads parked in `pthread_cond_wait`, `D204: audio queue full` on the way in. The rate cap and the duplicate-launch latch did not fix it (D1169); refusing the teardown against an in-flight load did (D1170). Tell: when a "follow the host" path can leave local state, it must be able to tell whether that state is *loading*, not merely whether it is *current* — and a time-bounded "launch in flight" record is enough to answer it.

## D114 — `current_menu` is MENU_INVALID (-1) for a whole stage started by `-level_NN`; any "are we in a stage?" test must accept it (D1200)

**The class.** A direct level boot (`-level_NN`: every harness, sweep, playtest kit and `record.bat` launch) skips the
front end, so the game never assigns `current_menu` and it reads `MENU_INVALID` (-1) for the entire stage. A port-side
test written as `current_menu == MENU_RUN_STAGE` is therefore *false all game long* on exactly the launches developers
and tools use most, and true on the menu path players use. Two instances so far: `input.c` gated the mouse buttons on it
(fire/aim dead while mouse look worked; fixed long ago with `|| current_menu == GE_MENU_INVALID`), and the D579
native-widescreen side clear in `gfx_pc.cpp` ran on every in-stage frame of a direct boot, so wherever a frame left
pixels undrawn the 16:9 sides showed black (D1200, Cradle top corners on fast turns). **Tell:** a bug that only ever
reproduces from the kit / harness and that nobody sees after starting from the menus. **Rule:** test "in a stage" as
`current_menu == MENU_RUN_STAGE || current_menu == -1`, or better, from stage state (`g_CurrentPlayer`, stage id), never
from the front-end variable alone.

## D115 — a per-region scissor substitution covers everything drawn under that scissor, not just the region's geometry (D1199)

**The class.** GE draws each room's props (`chrpropsRenderPass`) right after the room, under the *same* portal scissor
and only a projection load later, and the first-person gun inherits the last room's scissor (it sets none of its own).
So a port-side substitution keyed on "this scissor belongs to room R" — D583's 0x0 hide for a room entering the drawn
set on an in-between present, D578's replayed box — also applies to every chr, object and the gun drawn after it until
the next scissor command. D583's hide made Trevelyan and Bond's gun vanish for one present at 120 Hz (D1199). **Tell:**
a model-only flicker at high fps that the object-blend counters (D955 gate rejects, exact groups) do not explain, on a
model (the gun) that is not even in the object set. **Rule:** decide a room-scoped scissor change per draw class — key it
on the loaded projection (room projection `field_10E0` vs the plain perspective) and re-apply the scissor at the next
projection load, as D1199 does — not per scissor command.

## D116 — to recognise a game display list in the renderer, compare the raw `G_DL` word, not the `seg_addr()` host pointer (D1202)

**The class.** The game emits display-list and segment addresses as `OS_K0_TO_PHYSICAL(ptr)` (`gSPDisplayList`,
`gSPSegment`); the renderer turns that word back into a host pointer with `seg_addr()`. On the 64-bit port the result
is *not* the pointer the game keeps in its own struct (`g_BgRoomInfo[r].ptr_secondary_expanded_mapping_info` and
friends), so a port-side "is this the room's DL?" test written as `subGFX == structPtr` never matches. It fails
silently: the feature is simply inert. D1202's first build found the room 20,000 times per 600 frames and matched its
DL 0 times. **Tell:** a hook keyed on a game pointer that never fires, while a counter one step earlier (the lookup)
does. **Rule:** compare in the game's domain: `(uint32_t)cmd->words.w1 == (uint32_t)OS_K0_TO_PHYSICAL(structPtr)`, the
same convention `interpportal.c` uses for room vertex segments (`vphys`). And give every such hook a counter for each
stage (lookup, hit, match), so an inert hook shows up in the session log.

## D117 — a large `_Thread_local` shrinks every thread's stack on glibc; a small-stack thread (SDL audio) then fails to start (D1225)

**The class.** On Linux, glibc allocates each thread's static TLS block from that thread's own stack. One big
`_Thread_local`/`__thread` object therefore costs every thread its size, and a thread created with a small explicit
stack can no longer be created at all. SDL2 starts its audio thread with a 64 KiB stack; D1046's 64 KiB
`_Thread_local` copy buffer pushed PT_TLS to 66.6 KiB and Linux lost sound on the pulseaudio/alsa drivers ("Couldn't
create audio thread"). Windows and macOS were unaffected, and so were Deck runs, where SDL picks pipewire, which uses its
own thread. **Tell:** a thread-creation failure that is Linux-only and driver-dependent, and a jump in `readelf -lW
<exe>` PT_TLS memsz between two builds. **Rule:** no large thread-local objects in the port. Use the heap, or a plain
static under a lock. `artifact_gates.sh --platform linux` (identity tier) fails an ELF whose PT_TLS exceeds 16 KiB.

## D118 — a synchronous file write on the present thread is a pacing stall, and a context-switch trace names the thread that actually waits (D1239)

**The class.** Any log line written + flushed on the render/present thread can miss a refresh: the kernel may hold
the write for a filesystem journal commit (ext4 `jbd2` measured at ~35 ms on the Deck, inside
`ext4_dirty_inode → wait_transaction_locked / io_schedule` — the same shape any journaling FS can produce).
Nothing in the game code is wrong, `perf report` shows nothing interesting (the thread is *off CPU*), and the
game-side suspects — prediction, priority, vblank model — are all innocent.
**Tell:** cadence gaps cluster where the code logs (level entry, area first-sight, shader warm, warm lists), and a
context-switch trace shows *voluntary* blocks with preemption counts near zero.
**Rule:** logging is queued I/O, never a synchronous write on a timing-sensitive thread; error/fatal paths drain the
queue and then write synchronously so ordering survives. Keep an env switch for the synchronous path
(`GE_LOGSYNC=1`) so an A/B stays possible.
**Diagnostic recipe (works unprivileged with the runner's own tooling):** `perf record -e context-switches -c 1 -g
--switch-events`, then `perf script --show-switch-events -F comm,pid,tid,time,event,ip,sym` and pair SWITCH OUT/IN per
tid: a thread with tens of thousands of 1 ms sleeps and only a handful over 8 ms is *not* the culprit, and the long
waits usually belong to driver worker threads (Mesa `gdrv0`/`gl0`/`cs0`) or the game's message-wait threads — which
means the remaining stutter is on-CPU work, not a block. Thread names matter here: the game's threads are unnamed,
so attribution by LWP order is a guess (ROADMAP P19).

## D119 — a gate that selects artifacts by existence, or a runner that loses the caller's `argv` tail, produces confident readings of the wrong thing (D1240)

**The class.** Three shapes of the same mistake, all found gating one branch. (1) *Selection by existence:*
`bundle-win.sh` packed whatever region binaries lay in the build directories, so an `a47ce708`-named bundle carried
`dab5605e` pal/jpn exes — and `leak`/`selftest`/`soak` all happily passed against them. Only the identity tier, which
reads the embedded stamp, could see it. **Rule:** a packager selects by *provenance* (stamp match), refuses with the
culprit named, and documents a skip instead of shipping an old file. (2) *Path canonicalization:* an absolute
`--build-dir` was prefixed to the repo root, so a tier printed `skipped` forever on a machine that had the file — a
tier that reports nothing looks like a tier that checked something. (3) *`argv` scope:* `levelbench.sh` runs its body
as `run_once()`, and inside a function `"$@"` is the *function's* arguments; the caller's `ENV=VAL` tail was silently
dropped, `extra env:` printed empty, and an 8-run A/B measured the same configuration twice. **Tells:** a summary
line that always prints empty; a harness that claims success while its arms are identical; a bundle whose name and
contents disagree. **Rule:** capture the caller tail once into a named global (`CALLER_ENV=("$@")`, expanded as
`${CALLER_ENV[@]+"${CALLER_ENV[@]}"}` for stock macOS bash 3.2 + `set -u`), and make every A/B record the arm's
environment plus one line from the game log that could only exist if the knob reached the game.
