/*
 * D1050: port-side validators for the *content* of a mod's decompressed
 * files. D1045/D1047 bounds-hardened the mod path's own streams (manifest
 * numbers, pack/sidecar sizes, RZ inflate); this covers the next layer down
 * -- a mod whose streams are valid but whose contents point anywhere can
 * still fault inside the game's own parsers of that decompressed data
 * (docs/dev/findings.md D1045 "Limits that remain").
 *
 * Each validator takes the already-decompressed bytes of one candidate file
 * and returns 1 (ok) or 0 with a reason in `why` (caller logs it). None of
 * these touch src/game; they run port-side, at mod request/check time,
 * before the row is ever handed to a game loader.
 *
 * Scope note (see docs/dev/findings.md D1050): a mod's rows are validated
 * inside rommodRequest(), which main.c runs *before* romdataInit() maps the
 * base ROM (romdataInit's cart-base reservation size depends on the mod's
 * already-packed size, so the order can't flip). file_resource_table[]'s
 * hw_address entries are therefore still their compile-time placeholder
 * symbols at that point, not real ROM addresses -- there is no live vanilla
 * bank to compare a mod's bank against at the point a row is checked. The
 * validator below is restricted to what is self-contained in the row's own
 * bytes (parse structure, NUL-termination); modvalidateSelftest() runs
 * later (after romdataInit) purely to prove those same checks never reject
 * a real vanilla bank.
 */
#ifndef MODVALIDATE_H
#define MODVALIDATE_H

#include <PR/ultratypes.h>

/* 1 and sets *bankIdOut (1..44, matching LnameX_lookuptable) if `name`'s
 * basename is one of the 45 language-bank filenames (either language
 * column); 0 otherwise. Used by the caller to decide whether to route a
 * file/sidecar row through modvalidateTextBank(). */
int modvalidateIsTextBankName(const char *name, int *bankIdOut);

/* Validate a decompressed language-bank blob (`decBuf`[0..decSize)) against
 * the format romdataFixupLangBank() assumes ([u32 BE offsets x N][text]):
 *   - re-walks the same front-scan romdataFixupLangBank() uses to find the
 *     offset-table length N; every non-zero offset at index < N is already
 *     provably inside [0, decSize) by that scan's own break condition, so
 *     there is nothing further to check there;
 *   - every non-zero offset's string ends in a NUL before decSize (langGet()
 *     callers such as textMeasure() walk to the NUL with no other bound).
 * Returns 1 (ok) or 0 with a reason written to why (a whyLen-byte buffer).
 */
int modvalidateTextBank(const char *name, const u8 *decBuf, u32 decSize,
                         char *why, unsigned long whyLen);

/* Runs modvalidateTextBank() over every vanilla language bank the current
 * build's LnameX_lookuptable names, reading each one from the now-mapped
 * base ROM (file_resource_table[]/resource_lookup_data_array[], valid only
 * after romdataInit() -- call this after that, never before). Logs a
 * pass/fail line per bank and a final summary; returns the fail count (0 =
 * every vanilla bank validates, i.e. the checks above never reject real
 * data). Gated by GE_MODVALIDATE_SELFTEST=1 in main.c, which exits right
 * after calling this. */
int modvalidateSelftest(void);

#endif /* MODVALIDATE_H */
