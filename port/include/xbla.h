#ifndef PORT_XBLA_H
#define PORT_XBLA_H

/* GoldenEye XBLA ("Bean") HD texture importer (runtime half of
 * docs/dev/XBLA-TEXTURES.md). Personal use: the user drops their own,
 * unpacked XBLA files into added-content/; nothing of the game is shipped.
 *
 * xblaInit() runs once after configLoad and before texpackInit. D1160 re-describes it
 * against the code, because the list below was written before D997's early-out and before
 * D1126 made the HD keys default-off:
 *   - unless the ini selects the xbla pack or one of the HD keys is on, xblaInit logs one
 *     line and returns: no folder, no readme, no dump search;
 *   - only the importer case (Video.TexturePack = xbla) creates added-content/ beside the
 *     exe and writes the WHAT GOES HERE.txt note into it; the HD-only case just searches an
 *     existing added-content/, falling back to data/added-content/;
 *   - with the pack selected and a dump found it decodes the mapped textures into
 *     mods/xbla/textures/<texnum>.png (cached; re-done only when the table or the dump
 *     files change), which texpack then serves.
 * A .7z dump is read (unpacked once into data/xbla-cache/); .zip and .rar are not. */

#ifdef __cplusplus
extern "C" {
#endif

void xblaInit(void);

/* HD level + props (Mod.XblaHd). D1126: OFF by default -- both kVideoPresets rows
 * write 0, so the ini key is the way to opt in; the Original N64 preset also writes
 * 0, like every other preset.  (The comment here used to say "default on; Original
 * N64 forces it off", which had not been true since D1126.)
 * D1161 amended two of those sentences against the tree: the Modern preset no longer
 * claims the key at all (video.c kPortPresetSkips -- pressing Modern leaves an ini
 * opt-in alone, while Original N64 stays exhaustive and logs that it cleared it), and
 * the F10 options now show an "XBLA HD textures" row while the key is on, so an opt-in
 * is visible and reversible without editing the ini. Default off still shows nothing.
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
