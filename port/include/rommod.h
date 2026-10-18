#ifndef PORT_ROMMOD_H
#define PORT_ROMMOD_H

/*
 * Drop-in mod support (mod-loader M1, C3' design — see
 * docs/dev/notes/MOD-LOADER-C3-REVIEW.md). A prepared mod lives in
 * mods/<name>/ (searched in $S/mods, $E/mods, ./mods) as:
 *
 *   mod.json     manifest (base ROM stamp, per-counter file rows, sidecar
 *                rows, audio redirect rows) — emitted by tools_pc/modprepare.py
 *   modrom.z64   the materialized mod ROM (xdelta-decoded or as-is)
 *   modside.bin  PC-layout sidecar image for modded sidecar-class files
 *                (pcmodels/pccg format; may be absent when the mod has none)
 *
 * The mod ROM is mapped into the cart-base reservation extension, right
 * after the vanilla pcmodels + pccg sidecar images:
 *
 *   [CART_BASE .. +romSize)            vanilla ROM
 *   [+pcmodelsTotalSize())             vanilla model sidecars
 *   [+pccgTotalSize())                 vanilla bg/stan sidecars
 *   [+texReserve]                      MOD images band copy (only when the
 *                                      mod re-packs g_Textures; kept first
 *                                      so 24-bit texture offsets reach it)
 *   [+modRomSize]                      MOD ROM (raw-class file source)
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
 * Loads data/mods/<name>/mod.json (searched in $S/, $E/, ./ like the other
 * sidecars) and the mod ROM into memory. Returns 0 on success, -1 on any
 * failure (caller should abort boot), or ROMMOD_ERR_REGION when the mod was
 * prepared for another region: the caller defers that verdict until after
 * romdataInit(), because a wrong-region exe hands off to the right one there
 * (D978), and the right exe loads the mod. */
#define ROMMOD_ERR_REGION (-2)
int rommodRequest(const char *name);

/* Bytes to reserve in the cart-base mapping for this mod (0 when no mod is
 * requested). Queried by romdataInit() before VirtualAlloc/mmap. */
unsigned int rommodReserveSize(void);

/* Copies the mod ROM + sidecar image into the reservation extension at
 * `base` (= CART_BASE + romSize + pcmodelsTotalSize() + pccgTotalSize()).
 * Called from romdataFinishCartMap() after pccgLoadSidecars(). */
int rommodLoadExtension(unsigned int base);

/* Total bytes of the mod region (ROM + sidecar image) once loaded; added to
 * the valid cart range by romdataCartAddrValid(). 0 when no mod is active. */
unsigned int rommodTotalSize(void);

/* Cart address of the mod ROM copy (0 when no mod is active). */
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

/* One-shot table patch: re-points every modded counter's
 * file_resource_table[].hw_address / resource_lookup_data_array[].rom_size
 * at the mod ROM or mod sidecar image. Must run after obInit() (rom_size is
 * derived from adjacent-entry deltas there) and after pcmodels/pccg patches
 * so the mod wins precedence. */
void rommodPatchTable(void);

/* Audio redirect (C3' R3): if [srcPA, srcPA+size) lies inside a vanilla
 * audio-band range that the mod relocates, return the replacement cart
 * address of the same read in the mod ROM; else 0. Hooked into the PI shim
 * before the bounds check. 0 when no mod is active or nothing matches. */
unsigned int rommodRedirectCartAddr(unsigned int srcPA, unsigned int size);

/* D977: mod management. Game.Mod (ini) names the installed mod to boot with
 * ("" = vanilla); --mod <name> overrides it for one run. A mod is chosen
 * before the ROM is mapped, so a change applies on the next launch. */
const char *rommodConfiguredName(void);
void rommodSetConfiguredName(const char *name);
const char *rommodActiveName(void);     /* "" when no mod is running */
int rommodListRefresh(void);            /* installed mods (mods/<name>/mod.json); returns the count */
const char *rommodListName(int i);      /* valid until the next refresh */

#ifdef __cplusplus
}
#endif

#endif /* PORT_ROMMOD_H */
