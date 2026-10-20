#ifndef PORT_ROMMOD_H
#define PORT_ROMMOD_H

/*
 * Drop-in mod support (mod-loader M1, C3' design — see
 * docs/dev/notes/MOD-LOADER-C3-REVIEW.md). A prepared mod lives in
 * mods/<name>/ (searched in $S/mods, $E/mods, ./mods) as:
 *
 *   files/<NAME>        one raw file per manifest "files" row
 *   segs/textures.bin  the g_Textures images band (only when the mod
 *                      re-packs g_Textures; the runtime's copy range,
 *                      band_size + 0x20 slack, clamped at the ROM end)
 *   .import/mod.json   manifest (base ROM stamp, per-counter file rows,
 *                      sidecar rows, audio redirect rows) — emitted by
 *                      tools_pc/modprepare.py
 *   .import/modside.bin  PC-layout sidecar image for modded sidecar-class
 *                      files (pcmodels/pccg format; may be absent when the
 *                      mod has none)
 *   IMPORT.txt         human-readable import stamp (importer, base ROM,
 *                      region, source, counts)
 *
 * No mod ROM image is written: rommodRequest() packs the per-file image
 * (16-byte aligned, zero-padded) and maps that pack into the cart-base
 * reservation extension, right after the vanilla pcmodels + pccg sidecar
 * images:
 *
 *   [CART_BASE .. +romSize)            vanilla ROM
 *   [+pcmodelsTotalSize())             vanilla model sidecars
 *   [+pccgTotalSize())                 vanilla bg/stan sidecars
 *   [+texReserve]                      MOD images band copy (only when the
 *                                      mod re-packs g_Textures; kept first
 *                                      so 24-bit texture offsets reach it)
 *   [+rommodTotalSize())               MOD packed image (raw-class files +
 *                                      band when present)
 *   [+modSideTotal]                    MOD sidecar image
 *
 * Runtime precedence per counter: mod sidecar > mod ROM raw > vanilla.
 * rommodPatchTable() runs from the same load_object_fill_header hook as
 * pcmodelsPatchTable()/pccgPatchTable() but AFTER them, so it wins.
 *
 * Vanilla-untouched gate: with no --mod selected every function here is a
 * no-op (zero reservation, zero table patches, empty redirect table) and the
 * build is byte-identical to the pre-mod-loader baseline.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* Called from main() before romdataInit() when --mod <name> is present.
 * Loads data/mods/<name>/.import/mod.json (searched in $S/, $E/, ./ like the
 * other sidecars) and packs the mod's per-file image into memory. Returns 0 on
 * success, -1 on any failure (caller should abort boot), or
 * ROMMOD_ERR_REGION when the mod was prepared for another region: the caller
 * defers that verdict until after romdataInit(), because a wrong-region exe
 * hands off to the right one there (D978), and the right exe loads the mod. */
#define ROMMOD_ERR_REGION (-2)
int rommodRequest(const char *name);

/* Bytes to reserve in the cart-base mapping for this mod (0 when no mod is
 * requested). Queried by romdataInit() before VirtualAlloc/mmap. */
unsigned int rommodReserveSize(void);

/* Copies the packed mod image + sidecar image into the reservation extension
 * at `base` (= CART_BASE + romSize + pcmodelsTotalSize() + pccgTotalSize()).
 * Called from romdataFinishCartMap() after pccgLoadSidecars(). */
int rommodLoadExtension(unsigned int base);

/* Total bytes of the mod region (packed image + sidecar image) once loaded;
 * added to the valid cart range by romdataCartAddrValid(). 0 when no mod is
 * active. */
unsigned int rommodTotalSize(void);

/* Cart address of the packed mod image (0 when no mod is active). */
unsigned int rommodRomBase(void);

/* Extra bytes mempCheckMemflagTokens() must add to the PERMANENT bank while a
 * mod is active (0 otherwise). Mods replace text banks with larger ones: the
 * seven startup language files (LgunE..LmiscE) load into MEMPOOL_PERMANENT
 * before musicSeqPlayerInit(), and GF64's inflate to ~0xB470 vs vanilla
 * 0x3400, overflowing the 352 KiB bank and spinning the music-heap alloc.
 * STAGE absorbs the difference (D36/D37 pattern). */
unsigned int rommodPermanentExtra(void);

/* Number of textures in the mod's g_Textures table (0 when no mod is
 * active or the mod keeps the vanilla table). */
unsigned int rommodTextureCount(void);

/* Capacity-class helper: the compiled texture cap, raised to the mod's
 * table extent only when the mod's g_Textures table is actually live
 * (patch succeeded). Vanilla (or a failed patch) returns `vanillaCap`
 * unchanged, so every compare site stays byte-identical. */
unsigned int rommodTextureCap(unsigned int vanillaCap);

/* D1030 capacity-class helpers: the PC cast-screen model buffer (front.c,
 * 0x25000) and bondview/weapon buffer (gun.c size_item_buffer, 0x23000),
 * raised to the importer's required size (mod.json "limits") only when a
 * mod's models outgrow them. No mod, or a mod that fits: the PC constant,
 * unchanged. The logo/cast allocation (initmenus.c) grows by the cast delta. */
unsigned int rommodCastBufSize(void);
unsigned int rommodItemBufSize(void);

/* One-shot table patch: re-points every modded counter's
 * file_resource_table[].hw_address / resource_lookup_data_array[].rom_size
 * at the mod ROM or mod sidecar image. Must run after obInit() (rom_size is
 * derived from adjacent-entry deltas there) and after pcmodels/pccg patches
 * so the mod wins precedence. */
void rommodPatchTable(void);

/* D988: 1 if the resource named `resname` has a non-zero rom_size in the
 * active file table (vanilla, mod ROM, or sidecar); 0 when absent — a size-0
 * placeholder, as when a mod ships a level-table row without its
 * geometry/setup. Lets level-load crash sites guard against missing mod data
 * (robustness; never fires for a vanilla run, whose files are all non-zero).
 * Must run after rommodPatchTable() (rom_size is the patched value). */
int rommodFilePresent(const char *resname);

/* Audio redirect (C3' R3): if [srcPA, srcPA+size) lies inside a vanilla
 * audio-band range that the mod relocates, return the replacement cart
 * address of the same read in the mod ROM; else 0. Hooked into the PI shim
 * before the bounds check. 0 when no mod is active or nothing matches. */
unsigned int rommodRedirectCartAddr(unsigned int srcPA, unsigned int size);

/* D1045: 1 when a cart DMA at srcPA reads the active mod's own raw files or
 * sidecars; libultra.c tells the decompressor, which then bounds that file's
 * in-place inflate by its buffer (port/src/rzdecomp.c). 0 with no mod. */
int rommodServesCartAddr(unsigned int srcPA);

/* D977: mod management. Game.Mod (ini) names the installed mod to boot with
 * ("" = vanilla); --mod <name> overrides it for one run. A mod is chosen
 * before the ROM is mapped, so a change applies on the next launch. */
const char *rommodConfiguredName(void);
void rommodSetConfiguredName(const char *name);
const char *rommodActiveName(void);     /* "" when no mod is running */
int rommodListRefresh(void);            /* installed mods (mods/<name>/.import/mod.json); returns the count */
const char *rommodListName(int i);      /* valid until the next refresh */

/* D1041: live swap. A files-only mod (it only replaces raw file-table rows,
 * and none of the text banks langInit() loads once at boot) is swapped in or
 * out at the next stage load; any other mod keeps the restart.
 *   rommodRequestSwap  F10 / dev: the mod to run from the next stage load
 *                      ("" = none). Cheap; decides the F10 tag.
 *   rommodSwapApply    top of lvlStageLoad (#ifdef PORT); inert unless a swap
 *                      is pending (also set by GE_MODSWAP=<name>|none at boot).
 *   rommodSwapTag      F10 tag: "(next stage)" when the pending/current choice
 *                      applies live, "(restart)" when it does not.
 *   rommodCartExtent   valid cart bytes past the vanilla images: the boot mod
 *                      region plus the swap arena (reserved only when mods are
 *                      installed or GE_MODSWAP is set). */
void rommodRequestSwap(const char *name);
void rommodSwapApply(void);
const char *rommodSwapTag(void);
unsigned int rommodCartExtent(void);

/* M2 step B: import a drop-in patch (.xdelta/.vcdiff/.bps/.ips) or full
 * mod ROM (.z64) found in a mods root, through the bundled converter's
 * --mod-import mode (see rommod.c's M2 section). Runs once at boot,
 * before rommodRequest(), so a freshly dropped mod is ready to --mod /
 * Game.Mod on this same launch. Returns the number of successful
 * imports (0 = nothing pending, including a missing mods dir). */
int rommodImportPending(void);

/* D1046: import one candidate file `fn` in mods root `root` (the boot scan's
 * per-file step; safe off the main thread: files and locals only).
 * background = spawn the converter without a console window (mid-session
 * imports). Returns one of: */
#define ROMMOD_IMPORT_OK             0  /* imported */
#define ROMMOD_IMPORT_NOT_CANDIDATE  1  /* not a patch/.z64, a dot-file, or not a regular file */
#define ROMMOD_IMPORT_CURRENT        2  /* stamp current or a recorded failure: left alone */
#define ROMMOD_IMPORT_FAILED         3  /* patch/read/stage failure, stamped in IMPORT.txt */
#define ROMMOD_IMPORT_CONVERT_FAILED 4  /* the converter ran and failed (it stamped IMPORT.txt) */
#define ROMMOD_IMPORT_NO_CONVERTER   5  /* not stamped: retried at the next launch */
#define ROMMOD_IMPORT_NO_BASE        6  /* not stamped: retried once the base ROM is present */
#define ROMMOD_IMPORT_NAME_TOO_LONG  7  /* the stem does not fit a mod name */
int rommodImportFile(const char *root, const char *fn, int background);

#ifdef __cplusplus
}
#endif

#endif /* PORT_ROMMOD_H */
