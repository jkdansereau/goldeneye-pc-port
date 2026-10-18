#ifndef PORT_ROMCONVERT_H
#define PORT_ROMCONVERT_H

/*
 * First-run sidecar conversion — see port/src/romconvert.c. Called from
 * romdataInit() once a valid ROM image is in hand; spawns the bundled frozen
 * converter (ge007-convert) if the pcmodels/pccg sidecars are missing.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* romImg: mapped/read ROM image (country byte at 0x3E selects the region);
 * romRelPath: the "$S/..." / "$E/..." / "./..." path the ROM was opened from.
 * Returns 1 when both sidecars are present, -1 when they could not be
 * produced (caller should abort boot). */
int romConvertEnsureSidecars(const unsigned char *romImg, const char *romRelPath);

/* M2 step B (drop-in mod import): run the converter's --mod-import mode
 * on a full mod ROM (a patch applied in-process by rompatch, or a dropped
 * .z64). baseRomPath: the base ROM on disk (with --mod-import, --rom is the
 * BASE ROM); modRomPath: the staged full mod ROM; name: the mod's stem
 * (<modsRoot>/<name>/); modsRoot: the mods root the source file was found
 * in. Returns the converter's exit code (0 = imported), or -1 when the
 * converter binary could not be found or started. */
int romConvertImportMod(const char *baseRomPath, const char *modRomPath,
                        const char *name, const char *modsRoot);

#ifdef __cplusplus
}
#endif

#endif /* PORT_ROMCONVERT_H */
