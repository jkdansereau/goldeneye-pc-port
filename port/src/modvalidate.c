/*
 * D1050: port-side content validators for a mod's decompressed files.
 * See port/include/modvalidate.h for the contract and the boot-order
 * limit that keeps modvalidateTextBank() to self-contained checks.
 *
 * Order matters: <ultra64.h> must finish first -- its PR/ucode.h anchor
 * pulls in pc_protos.h, which itself includes game/ob.h (see rommod.c).
 */
#include <ultra64.h>
#include "game/ob.h"

#include <string.h>

#include "modvalidate.h"
#include "system.h"

/* D38: <stdlib.h> resolves to the decomp's N64 stubs via the include path;
 * declare the host functions this file uses (rommod.c's own pattern). */
extern void *malloc(unsigned long long size);
extern void  free(void *ptr);
extern int   snprintf(char *str, size_t maxsize, const char *format, ...);

/* src/game/language.c: the 45-bank x {E,J} filename table. Both language
 * columns are checked against a candidate's basename so the validator
 * fires regardless of which column this build compiled live. */
extern void *LnameX_lookuptable[45][2];

/* D1052: src/game/chraidata.c's per-level setup filename table
 * (chrai.h, pulled in above, also brings in bondconstants.h's LEVELID_MAX --
 * the same enum bound prop.c checks against before indexing the table,
 * `stageId <= LEVELID_MAX + 1`). */
#include "game/chrai.h"

/* port/src/rommod.c's own extern-declaration pattern for the compiled
 * per-region file table (src/game/ob.c, assets/obseg/file_resource_table.inc.c).
 * Only used here by modvalidateSelftest(), after romdataInit() has repointed
 * every hw_address at the mapped ROM -- see the header comment. */
extern struct fileentry file_resource_table[];
extern s32 file_entry_max;

/* port/src/rzdecomp.c: like rzCheckStream, but keeps the decompressed
 * bytes (written to `out`, capped at outCap) instead of discarding them. */
extern int rzInflateToBuffer(const u8 *buf, u32 len, u8 *out, u32 outCap,
                              u32 *outSize, const char **why);

/* A vanilla language bank is always well under this; it is also the cap
 * rommod.c applies to a mod's own RZ streams (ROMMOD_MAX_INFLATE). */
#define MODVALIDATE_MAX_BANK (1u << 20)

static const char *modvalidateBasename(const char *path)
{
    const char *s = path, *p;
    for (p = path; *p; p++) {
        if (*p == '/' || *p == '\\')
            s = p + 1;
    }
    return s;
}

int modvalidateIsTextBankName(const char *name, int *bankIdOut)
{
    const char *bn = modvalidateBasename(name);
    int b, c;
    for (b = 1; b < 45; b++) {
        for (c = 0; c < 2; c++) {
            const char *n = (const char *)LnameX_lookuptable[b][c];
            if (n && !strcmp(bn, n)) {
                if (bankIdOut)
                    *bankIdOut = b;
                return 1;
            }
        }
    }
    return 0;
}

/*
 * Mirrors romdataFixupLangBank()'s front-scan (port/src/romdata.c) exactly,
 * read-only: word i is a table entry iff bswap32(word_i) is 0 or strictly
 * between i*4 and blobSize. The scan stops at the first word that fails
 * that test (the first text word). Returns the table length in words; every
 * non-zero entry at index < that length is therefore already provably
 * inside [0, blobSize) by construction -- no separate range check needed.
 */
static u32 modvalidateScanTable(const u8 *blob, u32 blobSize)
{
    u32 i = 0;
    while (i * 4 + 4 <= blobSize) {
        u32 raw = ((u32)blob[i * 4] << 24) | ((u32)blob[i * 4 + 1] << 16) |
                  ((u32)blob[i * 4 + 2] << 8) | (u32)blob[i * 4 + 3];
        if (raw != 0 && (raw <= i * 4 || raw >= blobSize))
            break;
        i++;
    }
    return i;
}

static u32 modvalidateTableOffset(const u8 *blob, u32 i)
{
    return ((u32)blob[i * 4] << 24) | ((u32)blob[i * 4 + 1] << 16) |
           ((u32)blob[i * 4 + 2] << 8) | (u32)blob[i * 4 + 3];
}

int modvalidateTextBank(const char *name, const u8 *decBuf, u32 decSize,
                         char *why, unsigned long whyLen)
{
    u32 n = modvalidateScanTable(decBuf, decSize);
    u32 i;

    (void)name; /* kept in the signature: every caller has it, and a future
                 * per-bank check (see the header's scope note) will want it. */

    /* Every non-zero slot's string must end in a NUL before the bank's end
     * (langGet()/textMeasure() walk to the NUL with no other bound). */
    for (i = 0; i < n; i++) {
        u32 off = modvalidateTableOffset(decBuf, i);
        u32 p;
        if (off == 0)
            continue;
        for (p = off; p < decSize && decBuf[p] != 0; p++)
            ;
        if (p >= decSize) {
            snprintf(why, whyLen, "slot %u's string (offset 0x%x) has no NUL "
                      "before the bank's 0x%x bytes", i, off, decSize);
            return 0;
        }
    }

    return 1;
}

/* D1052: tools_pc/d88_emit.py's header spec -- 10 pointer-shaped fields,
 * 8 bytes each (the N64's 4-byte offset widened to a PC pointer-sized
 * slot, high 4 bytes always zero), low 4 bytes a little-endian byte offset
 * from the start of the (RZ-decompressed) file. Order matches `struct
 * stagesetup` (bondtypes.h) exactly. */
#define MODVALIDATE_SETUP_HEADER 0x50u
#define MODVALIDATE_SETUP_NFIELDS 10

static const char *const kModvalidateSetupFields[MODVALIDATE_SETUP_NFIELDS] = {
    "pathwaypoints", "waypointgroups", "intro", "propDefs", "patrolpaths",
    "ailists", "pads", "boundpads", "padnames", "boundpadnames"
};

int modvalidateIsSetupName(const char *name, int *stageIdOut)
{
    const char *bn = modvalidateBasename(name);
    int i;

    for (i = 0; i <= LEVELID_MAX + 1; i++) {
        const char *n = setup_text_pointers[i];
        if (!n)
            continue;
        /* SP: the table's own name ("UsetupXXXZ"). MP: "U" + "mp_" + the
         * table entry with its leading 'U' dropped ("Ump_setupXXXZ"),
         * src/game/prop.c's strResource assembly. */
        if (!strcmp(bn, n) ||
            (!strncmp(bn, "Ump_", 4) && !strcmp(bn + 4, n + 1))) {
            if (stageIdOut)
                *stageIdOut = i;
            return 1;
        }
    }
    return 0;
}

static u32 modvalidateSetupFieldOffset(const u8 *blob, int i)
{
    return (u32)blob[8 * i] | ((u32)blob[8 * i + 1] << 8) |
           ((u32)blob[8 * i + 2] << 16) | ((u32)blob[8 * i + 3] << 24);
}

int modvalidateSetupFile(const char *name, const u8 *decBuf, u32 decSize,
                          char *why, unsigned long whyLen)
{
    int i;

    (void)name; /* kept for the same reason as modvalidateTextBank's */

    if (decSize < MODVALIDATE_SETUP_HEADER) {
        snprintf(why, whyLen, "is %u bytes, too short for the %u-byte setup header",
                 decSize, MODVALIDATE_SETUP_HEADER);
        return 0;
    }
    for (i = 0; i < MODVALIDATE_SETUP_NFIELDS; i++) {
        u32 off = modvalidateSetupFieldOffset(decBuf, i);
        /* padnames/boundpadnames: 0 = absent (src/game/prop.c checks this
         * before using either). Every other field is used unconditionally,
         * but a mod's own (possibly stripped-down) setup is not required to
         * use every field either -- 0 is accepted everywhere, same as the
         * game's own `if (local_stage->padnames != 0)` pattern applies to
         * its own optional pair; a non-zero value is the only thing that
         * has to land inside the file. */
        if (off == 0)
            continue;
        if (off >= decSize) {
            snprintf(why, whyLen, "field %s offset 0x%x is past the file's 0x%x bytes",
                     kModvalidateSetupFields[i], off, decSize);
            return 0;
        }
    }
    return 1;
}

int modvalidateSelftest(void)
{
    int b, c, fails = 0, checked = 0;

    for (b = 1; b < 45; b++) {
        for (c = 0; c < 2; c++) {
            const char *bn = (const char *)LnameX_lookuptable[b][c];
            s32 ti;
            const u8 *vraw;
            u32 vsize;

            if (!bn)
                continue;
            ti = fileGetIndex((char *)bn);
            /* D1050: resource_lookup_data_array[].rom_size is only filled by
             * obInit(), which has not run yet here (and calling it early
             * would also apply any active mod's table patches -- wrong for
             * a vanilla-only check). Compute the vanilla size the same way
             * obInit() itself does: the gap to the next table slot's
             * hw_address, which romdataInit() has already repointed at the
             * mapped ROM by the time main.c calls this. */
            if (ti <= 0 || ti + 1 >= file_entry_max)
                continue;
            vraw = file_resource_table[ti].hw_address;
            vsize = (u32)(file_resource_table[ti + 1].hw_address - vraw);
            if (!vraw || !vsize)
                continue;
            checked++;

            {
                u8 *buf = (u8 *)malloc(MODVALIDATE_MAX_BANK);
                u32 outSize = vsize;
                const char *why = "";
                int ok;
                char reason[256];

                if (!buf) {
                    fails++;
                    sysLogPrintf(LOG_ERROR, "modvalidate: selftest %s: out of memory", bn);
                    continue;
                }
                if (vsize >= 2 && vraw[0] == 0x11 && vraw[1] == 0x72) {
                    if (!rzInflateToBuffer(vraw, vsize, buf, MODVALIDATE_MAX_BANK, &outSize, &why)) {
                        fails++;
                        sysLogPrintf(LOG_ERROR, "modvalidate: selftest %s: FAIL (vanilla stream %s)", bn, why);
                        free(buf);
                        continue;
                    }
                } else {
                    outSize = vsize > MODVALIDATE_MAX_BANK ? MODVALIDATE_MAX_BANK : vsize;
                    memcpy(buf, vraw, outSize);
                }
                ok = modvalidateTextBank(bn, buf, outSize, reason, sizeof(reason));
                if (ok) {
                    sysLogPrintf(LOG_INFO, "modvalidate: selftest %s: PASS (%u slots, %u bytes)",
                                 bn, modvalidateScanTable(buf, outSize), outSize);
                } else {
                    fails++;
                    sysLogPrintf(LOG_ERROR, "modvalidate: selftest %s: FAIL (%s)", bn, reason);
                }
                free(buf);
            }
        }
    }

    /* D1052: no in-game selftest for modvalidateSetupFile(). The bank
     * selftest above gets each vanilla file's real compressed size from
     * "gap to the next file_resource_table entry's hw_address", which only
     * holds when the table happens to list that file's successor
     * contiguously in ROM -- true for every language bank (88/88 passed
     * above), false for at least one setup file tried here (UsetupsevbunkerZ:
     * gap-derived size 6704 vs the asset manifest's true 7125, a truncated
     * RZ stream that decompresses to the wrong bytes from byte 0). Nothing
     * at this hook point (before obInit() fills resource_lookup_data_array[]
     * .rom_size) gives the real size any other way -- the same "nothing to
     * compare against is mapped yet" shape as D65, for size instead of
     * hw_address. modvalidateSetupFile() itself was checked by hand instead:
     * decompressing UsetupsevbunkerZ straight from data/pccg-ntsc-final/
     * pccg.bin at its manifest.csv offset/size (zlib, raw deflate, skip the
     * 2-byte RZ magic) gives a 47540-byte blob whose 10 header fields (0xa3c0,
     * 0xa034, 0x9c24, 0x28b0, 0xa9c8, 0xaf50, 0x50, 0x1780, 0xa810, 0xa0f4)
     * are all well inside the file, which modvalidateSetupFile() accepts. */
    sysLogPrintf(LOG_INFO, "modvalidate: selftest done: %d checked, %d failed", checked, fails);
    return fails;
}
