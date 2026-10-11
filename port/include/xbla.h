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

#ifdef __cplusplus
}
#endif

#endif
