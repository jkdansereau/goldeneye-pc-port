/*
 * port/src/eepimport.c — D514: import an emulator (1964 / Project64) .eep
 * save on load, so copying a `GOLDENEYE-usa.eep` in as data/ge007.eep just
 * works (ROADMAP §5a; supersedes the manual tools_pc/eep_convert.py step).
 *
 * Why conversion is needed (D492): the layout is byte-identical on both
 * sides (2048 B; block 0 smallSave, five 96-byte save_data slots from
 * block 4), but this port stores a few multi-byte fields in little-endian
 * host order — per slot chksum1/chksum2 (@0/@4) and options (u16 @12), plus
 * block 0's checksum pair — while emulator saves store them big-endian.
 * The CRC (fileGenerateCRC, src/game/crc.c) hashes raw bytes, so the value
 * is endian-independent; an unconverted save fails validation and every
 * slot is wiped on first boot.
 *
 * Rules (mirror tools_pc/eep_convert.py exactly):
 *   - per region (block 0 + the five slots), convert only regions that
 *     validate in emulator format AND not in port format;
 *   - a region invalid in both is left alone — the game wipes it, as today;
 *   - a port-valid region is untouched (an existing port save therefore
 *     stays byte-unchanged and gets no backup);
 *   - per slot: swap options (it lies INSIDE the CRC range [8..96), so a
 *     plain word swap would still fail), then re-stamp chksum1/chksum2 with
 *     the game's own fileGenerateCRC, stored little-endian; block 0 has no
 *     multi-byte field in its CRC range, so its checksum pair is simply
 *     byte-swapped;
 *   - before writing anything: back up the original bytes to
 *     ge007.eep.emulator.bak (never overwriting an existing backup — .bak2,
 *     .bak3, ...); log one line. Nothing converted -> no write, no log.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ultra64.h>
#include "file.h"   /* save_data, smallSave */
#include "system.h" /* sysLogPrintf */

extern void fileGenerateCRC(u8 *addressA, u8 *addressB, save_data *retval);

#define EEP_SIZE 2048u

static u32 eepBe32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

/* Does region r (len bytes, checksum words at [0..8), CRC range [8..len))
 * validate with its stored words read in `bigEndian` order? */
static int eepRegionValid(const u8 *r, int len, int bigEndian)
{
    save_data calc = {0}; /* only chksum1/chksum2 are read back */
    fileGenerateCRC((u8 *)r + 8, (u8 *)r + len, &calc);
    u32 s1, s2;
    if (bigEndian) { s1 = eepBe32(r); s2 = eepBe32(r + 4); }
    else           { memcpy(&s1, r, 4); memcpy(&s2, r + 4, 4); }
    return s1 == (u32)calc.chksum1 && s2 == (u32)calc.chksum2;
}

/* Convert one region in place from big- to little-endian. */
static void eepRegionConvert(u8 *r, int len)
{
    if (len == 96) { /* save_data: options (u16 @12) is inside the CRC range */
        u8 t = r[12]; r[12] = r[13]; r[13] = t;
    }
    /* checksum pair -> little-endian (block 0: plain swap of both words) */
    for (int w = 0; w < 2; w++) {
        const u8 *s = r + 4 * w;
        u8 o[4] = { s[3], s[2], s[1], s[0] };
        memcpy(r + 4 * w, o, 4);
    }
    if (len == 96) { /* re-stamp AFTER the options swap */
        save_data calc = {0};
        fileGenerateCRC(r + 8, r + len, &calc);
        memcpy(r,     &calc.chksum1, 4);
        memcpy(r + 4, &calc.chksum2, 4);
    }
}

/* ---- D627: DexDrive / GameFAQs `.n64` Controller Pak dumps ---------------
 * Layout (verified from the GameFAQs sample, 36928 B): a 0x1040-byte DexDrive
 * header (starts "123-456-STD"), then the 32 KB Controller Pak (128 pages x
 * 256 B). Pak page 1 = inode table (128 x u16 BE; low byte = next page, 1 =
 * end of chain), pages 3-4 = note table (16 x 32 B: game code @0, publisher
 * @4, start page u16 BE @6). GoldenEye's note has game code 3BADD1E5 and two
 * pages (5 -> 6) holding the 512-byte cartridge EEPROM image, which is the
 * first 512 bytes of the 2048-byte emulator save (rest zero). */
#define DEXDRIVE_MAGIC      "123-456-STD"
#define DEXDRIVE_HDR        0x1040u
#define PAK_SIZE            0x8000u
#define PAK_PAGE            256u
#define GE_NOTE_PAGES       2u
static const u8 kGeNoteCode[4] = { 0x3B, 0xAD, 0xD1, 0xE5 };

/* Extract the GE note from a DexDrive image (n bytes) into out[EEP_SIZE].
 * Returns 1 on success; 0 and *why set otherwise. All offsets bounds-checked. */
static int eepDexDriveExtract(const u8 *f, size_t n, u8 *out, const char **why)
{
    if (n < DEXDRIVE_HDR + PAK_SIZE) { *why = "truncated (no full 32 KB pak)"; return 0; }
    const u8 *pak = f + DEXDRIVE_HDR;
    int start = -1;
    for (int i = 0; i < 16; i++) {
        const u8 *e = pak + 3 * PAK_PAGE + i * 32;
        if (memcmp(e, kGeNoteCode, 4) != 0) continue;
        unsigned sp = ((unsigned)e[6] << 8) | e[7];
        if (sp >= 5 && sp < 128) { start = (int)sp; break; }
    }
    if (start < 0) { *why = "no GoldenEye note in the pak"; return 0; }

    unsigned pages[GE_NOTE_PAGES];
    unsigned npages = 0, cur = (unsigned)start;
    for (;;) {
        if (cur < 5 || cur >= 128 || npages >= GE_NOTE_PAGES) { *why = "bad inode chain"; return 0; }
        pages[npages++] = cur;
        unsigned nxt = pak[PAK_PAGE + cur * 2 + 1]; /* u16 BE entry, low byte */
        if (nxt == 1) break;                        /* end of chain */
        cur = nxt;
    }
    if (npages != GE_NOTE_PAGES) { *why = "GoldenEye note is not 2 pages"; return 0; }

    memset(out, 0, EEP_SIZE);
    for (unsigned i = 0; i < GE_NOTE_PAGES; i++)
        memcpy(out + i * PAK_PAGE, pak + pages[i] * PAK_PAGE, PAK_PAGE);
    return 1;
}

static void eepBackupName(char *backup, size_t sz, const char *path, const char *ext)
{
    for (int n = 1; n <= 99; n++) {
        if (n == 1) snprintf(backup, sz, "%s.%s.bak", path, ext);
        else        snprintf(backup, sz, "%s.%s.bak%d", path, ext, n);
        FILE *t = fopen(backup, "rb");
        if (!t) break;
        fclose(t);
    }
}

/* If `path` is a DexDrive dump, replace it in place with the 2048-byte
 * emulator-format save (original kept as ge007.eep.dexdrive.bak). On any
 * failure the file is left untouched. Returns 1 if rewritten. */
int geEepImportDexDriveSave(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    u8 head[sizeof(DEXDRIVE_MAGIC) - 1];
    if (fread(head, 1, sizeof(head), fp) != sizeof(head) ||
        memcmp(head, DEXDRIVE_MAGIC, sizeof(head)) != 0) {
        fclose(fp);
        return 0; /* not DexDrive: old path untouched */
    }
    /* Cap at 1 MB: real dumps are 36928 B; extra tail is ignored. */
    enum { CAP = 1 << 20 };
    u8 *buf = (u8 *)malloc((size_t)CAP);
    if (!buf) { fclose(fp); return 0; }
    rewind(fp);
    size_t n = fread(buf, 1, CAP, fp);
    fclose(fp);

    u8 eep[EEP_SIZE];
    const char *why = "";
    if (!eepDexDriveExtract(buf, n, eep, &why)) {
        sysLogPrintf(LOG_ERROR, "eep: %s looks like a DexDrive dump but is unusable (%s); left untouched",
                     path, why);
        free(buf);
        return 0;
    }

    char backup[1024];
    eepBackupName(backup, sizeof(backup), path, "dexdrive");
    FILE *bf = fopen(backup, "wb");
    if (!bf) {
        sysLogPrintf(LOG_ERROR, "eep: cannot write backup %s; DexDrive save left unconverted", backup);
        free(buf);
        return 0;
    }
    size_t bw = fwrite(buf, 1, n, bf);
    fclose(bf);
    free(buf);
    if (bw != n) {
        sysLogPrintf(LOG_ERROR, "eep: short write on backup %s; DexDrive save left unconverted", backup);
        return 0;
    }
    fp = fopen(path, "wb");
    if (!fp) {
        sysLogPrintf(LOG_ERROR, "eep: cannot write %s; backup kept at %s", path, backup);
        return 0;
    }
    fwrite(eep, 1, EEP_SIZE, fp);
    fclose(fp);
    sysLogPrintf(LOG_INFO, "eep: extracted GoldenEye save from DexDrive dump (backup %s)", backup);
    return 1;
}

/* Convert an emulator-format ge007.eep at `path` in place. Returns the
 * number of regions converted (0 = nothing done: no file, wrong size, or a
 * save that already is port format / invalid everywhere). */
int geEepImportEmulatorSave(const char *path)
{
    geEepImportDexDriveSave(path); /* D627: DexDrive dump -> 2048 B emulator save first */
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    u8 orig[EEP_SIZE];
    size_t got = fread(orig, 1, EEP_SIZE, fp);
    fclose(fp);
    if (got != EEP_SIZE) return 0; /* not a save file; the loader handles it */

    u8 buf[EEP_SIZE];
    memcpy(buf, orig, sizeof(buf));

    int converted = 0;
    for (int i = 0; i < 6; i++) {
        const int len   = (i == 0) ? (int)sizeof(smallSave) : (int)sizeof(save_data);
        u8 *r           = buf + (i == 0 ? 0 : 32 + (i - 1) * (int)sizeof(save_data));
        if (eepRegionValid(r, len, 0)) continue; /* port format: untouched */
        if (!eepRegionValid(r, len, 1)) continue; /* invalid in both: game wipes it */
        eepRegionConvert(r, len);
        converted++;
    }
    if (converted == 0) return 0;

    /* Backup first, never overwriting an existing one (.bak2, .bak3, ...). */
    char backup[1024];
    for (int n = 1; n <= 99; n++) {
        if (n == 1)
            snprintf(backup, sizeof(backup), "%s.emulator.bak", path);
        else
            snprintf(backup, sizeof(backup), "%s.emulator.bak%d", path, n);
        FILE *t = fopen(backup, "rb");
        if (!t) break;
        fclose(t);
    }
    FILE *bf = fopen(backup, "wb");
    if (!bf) {
        sysLogPrintf(LOG_ERROR, "eep: cannot write backup %s; save left unconverted", backup);
        return 0;
    }
    /* D957 R8: prove the backup is complete before the original is touched. */
    {
        size_t wrote = fwrite(orig, 1, EEP_SIZE, bf);
        int closed = fclose(bf);
        if (wrote != EEP_SIZE || closed != 0) {
            sysLogPrintf(LOG_ERROR, "eep: backup %s incomplete (disk full?); save left unconverted", backup);
            remove(backup);
            return 0;
        }
    }

    /* Write the converted save beside the original and rename over it, so no
     * failure leaves zero good copies. */
    {
        char tmp[1100];
        snprintf(tmp, sizeof(tmp), "%s.tmp", path);
        fp = fopen(tmp, "wb");
        if (!fp) {
            sysLogPrintf(LOG_ERROR, "eep: cannot write %s; backup kept at %s", tmp, backup);
            return 0;
        }
        {
            size_t wrote = fwrite(buf, 1, EEP_SIZE, fp);
            int closed = fclose(fp);
            if (wrote != EEP_SIZE || closed != 0) {
                sysLogPrintf(LOG_ERROR, "eep: converted save write failed; original and backup %s kept", backup);
                remove(tmp);
                return 0;
            }
        }
#if defined(_WIN32)
        remove(path);   /* rename() will not replace on Windows; the backup is verified above */
#endif
        if (rename(tmp, path) != 0) {
            sysLogPrintf(LOG_ERROR, "eep: cannot replace %s; converted copy at %s, backup %s", path, tmp, backup);
            return 0;
        }
    }

    sysLogPrintf(LOG_INFO, "eep: imported emulator save (%d regions converted, backup %s)",
                 converted, backup);
    return converted;
}
