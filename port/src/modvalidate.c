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

/* D38/D1134: <stdlib.h> resolves to the decomp's N64 stubs via the include path, so the host
 * functions are declared here (rommod.c's pattern) -- but with size_t, not the
 * `unsigned long long` spelling that matched Windows' size_t only (AppleClang errors on the
 * mismatch, and -fpermissive is gated to GNU). snprintf stays declared: this TU includes no
 * <stdio.h>. */
extern void *malloc(size_t size);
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

/* D1052 follow-up: the setup-class selftest reads each vanilla setup file
 * from the converted pccg sidecar image -- the same bytes pccgPatchTable()
 * re-points the loader at at obInit() (port/src/pccg.c). */
#include "pccg.h"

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

/* One setup name in setup_text_pointers[] is listed twice
 * (UsetupsevbunkerZ: stage 9 and the MP-slot duplicate at stage 21); the
 * selftest validates each distinct file once. Names are copied, not
 * pointed at: the MP candidates live in one reused static buffer, so a
 * pointer list would alias the latest candidate onto every stored slot. */
#define MODVALIDATE_SEEN_MAX 64
#define MODVALIDATE_NAME_MAX 48

static int modvalidateSeen(char (*seen)[MODVALIDATE_NAME_MAX], int n, const char *nm)
{
    int i;
    for (i = 0; i < n; i++)
        if (!strcmp(seen[i], nm))
            return 1;
    return 0;
}

/* D1052 follow-up: run modvalidateSetupFile() over every vanilla stage-setup
 * sidecar the current build names. The bank class above gets each file's size
 * from the gap to the next file_resource_table entry, which is WRONG for setup
 * files (docs/porting-notes.md D67: UsetupsevbunkerZ gap 6704 vs true 7125,
 * decompressing to a completely different blob). These files instead come
 * from the pccg sidecar image at their manifest.csv offset/size --
 * pccgFindBlob() (port/src/pccg.c) serves exactly those bytes: the same
 * image romdataInit() loaded (pccgLoadSidecars, romdata.c) and the same
 * manifest rows pccgPatchTable() re-points file_resource_table[] at at
 * obInit(). Reading them here -- after romdataInit(), before obInit() --
 * needs no init-order change and re-parses no CSV: obInit() is a gameplay
 * entry point (src/boss.c), not a hook a main.c exit path should pull in.
 * MP variants ("Ump_" + name[1:]) are checked the same way prop.c assembles
 * them at load time. */
static int modvalidateSelftestSetups(char (*seen)[MODVALIDATE_NAME_MAX], int *seenN,
                                      int *checked, int *fails)
{
    static char mpname[96];   /* single-threaded selftest hook (main thread,
                                * before any game thread exists) */
    int i, t;

    if (pccgSidecarBase() == 0) {
        sysLogPrintf(LOG_ERROR,
                     "modvalidate: selftest setups: FAIL (no pccg sidecar image "
                     "loaded; the validator has no vanilla data to check against)");
        (*fails)++;
        return 0;
    }

    for (i = 0; i <= LEVELID_MAX + 1; i++) {
        const char *name = setup_text_pointers[i];
        const char *cands[2];

        if (!name)
            continue;
        cands[0] = name;
        snprintf(mpname, sizeof(mpname), "Ump_%s", name + 1);
        cands[1] = mpname;
        for (t = 0; t < 2; t++) {
            const char *nm = cands[t];
            uint32_t vsize = 0;
            const void *vraw = pccgFindBlob(nm, &vsize);
            u8 *buf;
            u32 outSize;
            const char *why = "";
            int ok;
            char reason[256];

            if (!vraw)  /* no ROM file for this name (16 SP names and most MP
                         * variants have none); nothing to validate. */
                continue;
            if (modvalidateSeen(seen, *seenN, nm))
                continue;
            if (*seenN < MODVALIDATE_SEEN_MAX) {
                snprintf(seen[*seenN], MODVALIDATE_NAME_MAX, "%s", nm);
                (*seenN)++;
            }
            (*checked)++;

            buf = (u8 *)malloc(MODVALIDATE_MAX_BANK);
            if (!buf) {
                (*fails)++;
                sysLogPrintf(LOG_ERROR, "modvalidate: selftest %s: out of memory", nm);
                continue;
            }
            outSize = vsize;
            if (vsize >= 2 && ((const u8 *)vraw)[0] == 0x11 && ((const u8 *)vraw)[1] == 0x72) {
                if (!rzInflateToBuffer((const u8 *)vraw, vsize, buf, MODVALIDATE_MAX_BANK,
                                       &outSize, &why)) {
                    (*fails)++;
                    sysLogPrintf(LOG_ERROR, "modvalidate: selftest %s: FAIL (vanilla stream %s)",
                                 nm, why);
                    free(buf);
                    continue;
                }
            } else {
                outSize = vsize > MODVALIDATE_MAX_BANK ? MODVALIDATE_MAX_BANK : vsize;
                memcpy(buf, vraw, outSize);
            }
            ok = modvalidateSetupFile(nm, buf, outSize, reason, sizeof(reason));
            if (ok)
                sysLogPrintf(LOG_INFO, "modvalidate: selftest %s: PASS (%u bytes)",
                             nm, outSize);
            else {
                (*fails)++;
                sysLogPrintf(LOG_ERROR, "modvalidate: selftest %s: FAIL (%s)", nm, reason);
            }
            free(buf);
        }
    }
    return 1;
}

int modvalidateSelftest(void)
{
    int b, c, fails = 0, checked = 0;
    int setupChecked = 0, setupFails = 0;
    char seen[MODVALIDATE_SEEN_MAX][MODVALIDATE_NAME_MAX] = {0};
    int seenN = 0;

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
            /* D1160: this gap is a pointer difference. If a repointed table ever had the next
             * slot below this one, the cast to u32 turned a negative gap into a huge length that
             * the !vsize guard let through, and rzInflateToBuffer below would then walk source
             * memory for that length. Keep the arithmetic signed and refuse a non-positive gap.
             * Latent only: D1050's 88/88 vanilla banks pass in all three regions today. */
            {
                long long gap = (long long)(file_resource_table[ti + 1].hw_address - vraw);
                if (!vraw || gap <= 0)
                    continue;
                vsize = (u32)gap;
            }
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

    /* D1052 follow-up: the setup class (D67: the gap heuristic above does
     * not hold for these; sizes come from the pccg manifest via
     * pccgFindBlob, not table adjacency). */
    {
        int sf = 0;
        modvalidateSelftestSetups(seen, &seenN, &setupChecked, &sf);
        setupFails = sf;
        checked += setupChecked;
        fails += setupFails;
    }

    sysLogPrintf(LOG_INFO, "modvalidate: selftest banks: %d checked, %d failed",
                 checked - setupChecked, fails - setupFails);
    sysLogPrintf(LOG_INFO, "modvalidate: selftest setups: %d checked, %d failed",
                 setupChecked, setupFails);
    sysLogPrintf(LOG_INFO, "modvalidate: selftest done: %d checked, %d failed", checked, fails);
    return fails;
}
