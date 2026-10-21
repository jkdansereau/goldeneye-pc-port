#ifndef PORT_XBLA_H
#define PORT_XBLA_H

/* GoldenEye XBLA ("Bean") HD texture importer (runtime half of
 * docs/dev/XBLA-TEXTURES.md). Personal use: the user drops their own,
 * unpacked XBLA files into added-content/; nothing of the game is shipped.
 *
 * xblaInit() runs once after configLoad and before texpackInit:
 *   - creates added-content/ (+ WHAT GOES HERE.txt) beside the exe,
 *   - if Video.TexturePack is "xbla" and a dump is found, decodes the mapped
 *     textures into mods/xbla/textures/<texnum>.png (cached; re-done only when
 *     the table or the dump files change), which texpack then serves.
 * Without the dump or without the pack selected it does nothing else. */

#ifdef __cplusplus
extern "C" {
#endif

void xblaInit(void);

/* HD level + props (Mod.XblaHd, default on; Original N64 forces it off).
 * Mod.XblaDump names the dump folder; empty = found in added-content/.
 * xblaHdOn() is the boot value (setting on AND a dump found), read once:
 * the memory layout (portBigDram) follows it, so a change applies after a
 * restart. The Wanted checks let the prototype env vars override it
 * (GE_XBROOMS / GE_XBPROPS: "0" off, anything else on). */
int xblaHdOn(void);
int xblaHdRoomsWanted(void);
int xblaHdPropsWanted(void);
int xblaHdCharsWanted(void);   /* D949: Mod.XblaChars (GE_XBCHARS overrides) */
int xblaHdGunsWanted(void);    /* D1002: Mod.XblaGuns (GE_XBGUNS overrides) */

#ifdef __cplusplus
}
#endif

#endif
