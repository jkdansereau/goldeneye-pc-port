/*
 * D1049: import mods shipped as .zip / .7z. See port/include/modarchive.h.
 *
 * The .7z half calls into xblaarchive.c (the LZMA-SDK reader already vendored for the XBLA release); the
 * .zip half is a reader of its own, written for this port's hardening rules (D1045: mod data is untrusted
 * input). It is NOT Dab's archive.c zip reader ported verbatim - that one loads the whole file into memory
 * and trusts the central directory's claimed sizes with no CRC check (port/src/archive.c in
 * perfect-dark-dabs-mod, MIT, Copyright (c) 2022 Ryan Dwyer; its structure layout and field offsets are the
 * reference this follows, credited in NOTICE). Differences, all load-bearing here: the central directory
 * and each entry's compressed bytes are read in bounded chunks rather than the whole archive at once; a
 * zip64 or multi-disk archive is refused outright instead of truncating a 64-bit size to 32 bits; every
 * entry is inflated through a small fixed buffer with a running CRC32 and a hard cap on the actual output
 * bytes (never the header's claim); and a size or CRC mismatch after inflation stops the whole extraction
 * rather than writing a file whose declared size does not match its measured one.
 */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include "realzlib.h"   /* host zlib (CMake-generated absolute path); <zlib.h> is shadowed for port/ */
#include <dirent.h>
#include <sys/stat.h>

/* D1134: <stdlib.h> above resolves to the decomp's N64 stub -- no allocator there, and no
 * size_t either -- so these host declarations sit after the host headers that provide size_t.
 * Typed with size_t rather than the `unsigned long long` spelling that matched Windows' size_t
 * only: AppleClang errors on the mismatch and -fpermissive is gated to GNU. */
extern void *malloc(size_t size);
extern void  free(void *ptr);
extern void *calloc(size_t n, size_t size);
#ifdef _WIN32
#include <direct.h>
#endif

#include "system.h"
#include "modarchive.h"
#include "xblaarchive.h"

/* Enough for any path a mod archive has business containing. */
#define MA_MAXNAME 512

/* ------------------------------------------------------------------------ */
/* Shared helpers (name safety, directory creation): the same rules as      */
/* xblaarchive.c's archiveNameIsSafe/archiveMakeDirs, kept separate because */
/* this file must build and be usable without the XBLA reader linked in.    */
/* ------------------------------------------------------------------------ */

int modArchiveIsSupported(const char *path)
{
    const size_t n = strlen(path);
    return (n > 4 && !strcasecmp(path + n - 4, ".zip")) ||
           (n > 3 && !strcasecmp(path + n - 3, ".7z"));
}

static int maIsZip(const char *path)
{
    const size_t n = strlen(path);
    return n > 4 && !strcasecmp(path + n - 4, ".zip");
}

/* A name is safe to write under the destination only when it is relative, has no .. component and is not a
 * drive letter / UNC-style path. Anything else is skipped, not sanitised: an archive has no legitimate
 * reason to contain one (D1045's path-escape class, applied here to archive entries). */
/* Windows reserved device names (any case, with or without an extension: "CON.txt" opens the console too). */
static int maIsDeviceName(const char *comp, size_t len)
{
    static const char *const kDev[] = { "CON", "PRN", "AUX", "NUL", NULL };
    size_t stem = 0;

    while (stem < len && comp[stem] != '.')
        stem++;
    for (int i = 0; kDev[i]; i++)
        if (stem == 3 && !strncasecmp(comp, kDev[i], 3))
            return 1;
    return stem == 4 && (!strncasecmp(comp, "COM", 3) || !strncasecmp(comp, "LPT", 3)) &&
           comp[3] >= '0' && comp[3] <= '9';
}

/* Also Windows-safe, per component (lead review, D1049): Win32 strips trailing dots and spaces when it opens
 * a path, so ".. " or "..." would become ".." (a zip-slip the plain ".." test misses); ':' anywhere writes an
 * NTFS alternate stream (or names a drive); device names open the device, not a file. Non-ASCII, control
 * characters and the other characters Windows refuses are rejected too: no mod needs them, and rommod.c's
 * scans are ASCII-only. */
static int maNameIsSafe(const char *name)
{
    const char *p = name;

    if (!name[0] || strlen(name) >= MA_MAXNAME)
        return 0;
    if (name[0] == '/' || name[0] == '\\')
        return 0;
    while (*p) {
        const char *c = p;
        while (*p && *p != '/' && *p != '\\') {
            const unsigned char ch = (unsigned char)*p;
            if (ch < 0x20 || ch >= 0x7f || strchr(":<>\"|?*", ch))
                return 0;
            p++;
        }
        const size_t len = (size_t)(p - c);
        if (len && (c[len - 1] == '.' || c[len - 1] == ' '))
            return 0;   /* also ".", "..", ". .", "..." */
        if (len && maIsDeviceName(c, len))
            return 0;
        while (*p == '/' || *p == '\\')
            p++;
    }
    return 1;
}

static void maMkdir(const char *path)
{
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0777);
#endif
}

static void maMakeDirs(char *path)
{
    char *p;

    for (p = path + 1; *p; p++)
        if (*p == '/' || *p == '\\') {
            const char sep = *p;
            *p = '\0';
            maMkdir(path);
            *p = sep;
        }
}

static void maReason(char *reason, size_t reasonN, const char *fmt, ...)
{
    va_list ap;
    if (!reason || !reasonN)
        return;
    va_start(ap, fmt);
    vsnprintf(reason, reasonN, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------------ */
/* .zip: central directory + per-entry streaming inflate.                   */
/* ------------------------------------------------------------------------ */

#define ZIP_EOCD_SIG     0x06054b50u
#define ZIP_EOCD64_LOCSIG 0x07064b50u
#define ZIP_CDIR_SIG     0x02014b50u
#define ZIP_LOCAL_SIG    0x04034b50u
#define ZIP_EOCD_MINLEN  22
#define ZIP_EOCD_MAXBACK (ZIP_EOCD_MINLEN + 0xffff)
/* The central directory itself: generous for thousands of entries, small enough that a lying cdirSize
 * cannot be used to force a huge allocation before a single entry is even checked. */
#define ZIP_CDIR_MAXLEN  (16u << 20)
#define ZIP_IO_CHUNK      65536

static uint32_t zRdU32(const unsigned char *p) { return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t zRdU16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

/* ofs..ofs+len inside [0, size): written so a huge ofs cannot wrap the addition and pass the check
 * (D1045's "offset + size in u32 wraps" class, applied to zip's own offsets). */
static int zFits(uint64_t ofs, uint64_t len, uint64_t size)
{
    return ofs <= size && len <= size - ofs;
}

struct zEntry {
    char name[MA_MAXNAME];
    uint16_t method;
    uint32_t csize, usize, crc, localOfs;
    int isDir;
};

/* Reads the EOCD record and the central directory into caller-owned buffers. *cdir is malloc'd by this
 * function (caller frees); *numEntries and *cdirLenOut are filled. Returns 1, or 0 with `reason` set. */
static int zOpenDirectory(FILE *f, uint64_t fileSize, unsigned char **cdirOut, uint32_t *numEntries,
                          uint32_t *cdirLenOut, char *reason, size_t reasonN)
{
    unsigned char tail[ZIP_EOCD_MAXBACK];
    uint32_t back = (uint32_t)(fileSize < ZIP_EOCD_MAXBACK ? fileSize : ZIP_EOCD_MAXBACK);
    uint32_t eocd = 0;
    int found = 0;
    uint32_t cdirLen, cdirOfs;
    unsigned char *cdir;

    if (fileSize < ZIP_EOCD_MINLEN) {
        maReason(reason, reasonN, "too small to be a zip");
        return 0;
    }
    if (fseek(f, (long)(fileSize - back), SEEK_SET) != 0 || fread(tail, 1, back, f) != back) {
        maReason(reason, reasonN, "could not read the end of the file");
        return 0;
    }
    for (uint32_t i = ZIP_EOCD_MINLEN; i <= back; i++) {
        if (zRdU32(tail + back - i) == ZIP_EOCD_SIG) {
            eocd = back - i;
            found = 1;
            break;
        }
    }
    if (!found) {
        maReason(reason, reasonN, "has no zip directory (end-of-central-directory record not found)");
        return 0;
    }
    /* A zip64 EOCD locator sits exactly 20 bytes before the EOCD record when one is present. Refused
     * outright rather than read with 32-bit fields that would truncate its real offsets/sizes. */
    if (eocd >= 20 && zRdU32(tail + eocd - 20) == ZIP_EOCD64_LOCSIG) {
        maReason(reason, reasonN, "is a zip64 archive (not supported)");
        return 0;
    }
    if (zRdU16(tail + eocd + 4) != 0 || zRdU16(tail + eocd + 6) != 0) {
        maReason(reason, reasonN, "is a multi-disk archive (not supported)");
        return 0;
    }
    *numEntries = zRdU16(tail + eocd + 10);
    if (*numEntries == 0xffff) {
        maReason(reason, reasonN, "is a zip64 archive (not supported)");
        return 0;
    }
    cdirLen = zRdU32(tail + eocd + 12);
    cdirOfs = zRdU32(tail + eocd + 16);
    if (cdirLen == 0xffffffffu || cdirOfs == 0xffffffffu) {
        maReason(reason, reasonN, "is a zip64 archive (not supported)");
        return 0;
    }
    if (cdirLen > ZIP_CDIR_MAXLEN) {
        maReason(reason, reasonN, "central directory is %u bytes (cap %u)", cdirLen, ZIP_CDIR_MAXLEN);
        return 0;
    }
    if (!zFits(cdirOfs, cdirLen, fileSize)) {
        maReason(reason, reasonN, "central directory offset/size run past the file");
        return 0;
    }
    cdir = (unsigned char *)malloc((size_t)(cdirLen ? cdirLen : 1));
    if (!cdir || fseek(f, (long)cdirOfs, SEEK_SET) != 0 || fread(cdir, 1, cdirLen, f) != cdirLen) {
        free(cdir);
        maReason(reason, reasonN, "could not read the central directory");
        return 0;
    }
    *cdirOut = cdir;
    *cdirLenOut = cdirLen;
    return 1;
}

/* Parses entry `index` out of the central directory buffer; advances *pos past it. Returns 1, or 0 when the
 * directory is exhausted/corrupt (caller stops there; entries already parsed are still used). */
static int zParseEntry(const unsigned char *cdir, uint32_t cdirLen, uint32_t *pos, struct zEntry *e)
{
    uint32_t nameLen, extraLen, commentLen, attrs, versionMadeBy;

    if (!zFits(*pos, 46, cdirLen) || zRdU32(cdir + *pos) != ZIP_CDIR_SIG)
        return 0;
    versionMadeBy = zRdU16(cdir + *pos + 4);
    e->method = zRdU16(cdir + *pos + 10);
    e->crc = zRdU32(cdir + *pos + 16);
    e->csize = zRdU32(cdir + *pos + 20);
    e->usize = zRdU32(cdir + *pos + 24);
    nameLen = zRdU16(cdir + *pos + 28);
    extraLen = zRdU16(cdir + *pos + 30);
    commentLen = zRdU16(cdir + *pos + 32);
    attrs = zRdU32(cdir + *pos + 38);
    e->localOfs = zRdU32(cdir + *pos + 42);
    if (e->csize == 0xffffffffu || e->usize == 0xffffffffu || e->localOfs == 0xffffffffu)
        return 0;   /* zip64 extra field needed: refused by the caller's overall zip64 check already */
    if (nameLen == 0 || nameLen >= sizeof(e->name) || !zFits(*pos + 46, nameLen, cdirLen))
        return 0;
    memcpy(e->name, cdir + *pos + 46, nameLen);
    e->name[nameLen] = '\0';
    e->isDir = nameLen > 0 && (e->name[nameLen - 1] == '/' || e->name[nameLen - 1] == '\\');
    /* Unix symlink: "version made by" high byte 3, mode (upper 16 bits of attrs) S_IFLNK (0xA000). Not a
     * name the archive ever needs to point outside destDir through, and not one this writes verbatim
     * either (D1045-style: skip rather than resolve). */
    if (!e->isDir && (versionMadeBy >> 8) == 3 && ((attrs >> 16) & 0xF000) == 0xA000)
        e->isDir = 2;   /* reuse: "skip, do not open for writing" without calling it a real directory */
    *pos += 46 + nameLen + extraLen + commentLen;
    return 1;
}

/* Inflates (or copies, for method 0) one entry straight from the archive file to `out`, through a fixed
 * chunk buffer, checking the actual decoded byte count against perCap as it goes and the final CRC32/size
 * against the central directory's claim. Returns 1 on a clean, verified entry; 0 on any cap, stream or
 * integrity failure (out is closed and the partial file is the caller's to delete). */
static int zExtractOne(FILE *f, const struct zEntry *e, FILE *out, uint32_t perCap, char *reason, size_t reasonN)
{
    unsigned char inBuf[ZIP_IO_CHUNK], outBuf[ZIP_IO_CHUNK];
    z_stream zs;
    uLong crc = crc32(0L, NULL, 0);
    uint64_t produced = 0;
    uint64_t left = e->csize;
    int zret;

    if (e->method != 0 && e->method != 8) {
        maReason(reason, reasonN, "uses an unsupported compression method (%u)", e->method);
        return 0;   /* caller skips this entry, not the whole archive */
    }
    if (e->method == 0 && e->csize != e->usize) {
        maReason(reason, reasonN, "a stored entry's sizes disagree");
        return 0;
    }

    memset(&zs, 0, sizeof(zs));
    if (e->method == 8 && inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        maReason(reason, reasonN, "could not start inflate");
        return 0;
    }

    for (;;) {
        size_t take = left < sizeof(inBuf) ? (size_t)left : sizeof(inBuf);

        if (take && fread(inBuf, 1, take, f) != take) {
            maReason(reason, reasonN, "compressed stream ends early (truncated)");
            goto fail;
        }
        left -= take;

        if (e->method == 0) {
            if (take) {
                if (fwrite(inBuf, 1, take, out) != take) {
                    maReason(reason, reasonN, "a write failed");
                    goto fail;
                }
                crc = crc32(crc, inBuf, (uInt)take);
                produced += take;
                if (produced > perCap) {
                    maReason(reason, reasonN, "inflates past the %u-byte entry cap", perCap);
                    goto fail;
                }
            }
            if (left == 0)
                break;
            continue;
        }

        zs.next_in = inBuf;
        zs.avail_in = (uInt)take;
        do {
            zs.next_out = outBuf;
            zs.avail_out = sizeof(outBuf);
            zret = inflate(&zs, Z_NO_FLUSH);
            if (zret != Z_OK && zret != Z_STREAM_END) {
                maReason(reason, reasonN, "compressed stream is corrupt");
                goto fail;
            }
            {
                size_t got = sizeof(outBuf) - zs.avail_out;
                if (got) {
                    if (fwrite(outBuf, 1, got, out) != got) {
                        maReason(reason, reasonN, "a write failed");
                        goto fail;
                    }
                    crc = crc32(crc, outBuf, (uInt)got);
                    produced += got;
                    if (produced > perCap) {
                        maReason(reason, reasonN, "inflates past the %u-byte entry cap", perCap);
                        goto fail;
                    }
                }
            }
        } while (zs.avail_out == 0 && zret != Z_STREAM_END);
        if (zret == Z_STREAM_END)
            break;
        if (left == 0 && zs.avail_in == 0) {
            maReason(reason, reasonN, "compressed stream ends early (truncated)");
            goto fail;
        }
    }

    if (e->method == 8) {
        /* A few archivers omit the final empty deflate block for a zero-byte entry; Z_STREAM_END may not
         * have been seen for those. Require it for anything with declared bytes. */
        if (e->usize != 0 && zret != Z_STREAM_END) {
            maReason(reason, reasonN, "compressed stream did not end cleanly");
            goto fail;
        }
        inflateEnd(&zs);
    }
    if (produced != e->usize) {
        maReason(reason, reasonN, "decoded size (%llu) does not match the directory (%u)",
                 (unsigned long long)produced, e->usize);
        return 0;
    }
    if ((uint32_t)crc != e->crc) {
        maReason(reason, reasonN, "CRC32 mismatch after decoding");
        return 0;
    }
    return 1;

fail:
    if (e->method == 8)
        inflateEnd(&zs);
    return 0;
}

static int zExtract(const char *path, const char *destDir, char *reason, size_t reasonN)
{
    FILE *f = fopen(path, "rb");
    unsigned char *cdir = NULL;
    uint32_t cdirLen, numEntries, pos = 0;
    uint64_t fileSize;
    int written = 0;
    uint64_t total = 0;

    if (!f) {
        maReason(reason, reasonN, "could not open the file");
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (long)(fileSize = ftell(f)) < 0) {
        fclose(f);
        maReason(reason, reasonN, "could not read the file");
        return -1;
    }
    if (!zOpenDirectory(f, fileSize, &cdir, &numEntries, &cdirLen, reason, reasonN)) {
        fclose(f);
        return -1;
    }
    if (numEntries > MOD_ARCHIVE_MAX_ENTRIES) {
        maReason(reason, reasonN, "has %u entries (cap %u)", numEntries, MOD_ARCHIVE_MAX_ENTRIES);
        free(cdir);
        fclose(f);
        return -1;
    }

    for (uint32_t i = 0; i < numEntries; i++) {
        struct zEntry e;
        char out[1024];
        char why[160];
        FILE *outf;
        uint32_t localNameLen, localExtraLen;
        unsigned char localHdr[30];
        uint64_t dataOfs;

        if (!zParseEntry(cdir, cdirLen, &pos, &e)) {
            maReason(reason, reasonN, "central directory entry %u is corrupt", i);
            free(cdir);
            fclose(f);
            return -1;
        }
        if (e.isDir)
            continue;   /* real dir (1) or a symlink entry we never open (2) */
        if (!maNameIsSafe(e.name)) {
            sysLogPrintf(LOG_WARNING, "modarchive: skipping %s in %s (unsafe name)", e.name, path);
            continue;
        }
        if (e.usize > MOD_ARCHIVE_MAX_ENTRY) {
            maReason(reason, reasonN, "%s claims %u bytes (cap %u)", e.name, e.usize, MOD_ARCHIVE_MAX_ENTRY);
            free(cdir);
            fclose(f);
            return -1;
        }
        if (total + e.usize > MOD_ARCHIVE_MAX_TOTAL) {
            maReason(reason, reasonN, "unpacks past the %u-byte total cap", MOD_ARCHIVE_MAX_TOTAL);
            free(cdir);
            fclose(f);
            return -1;
        }

        if (!zFits(e.localOfs, 30, fileSize) || fseek(f, (long)e.localOfs, SEEK_SET) != 0 ||
                fread(localHdr, 1, 30, f) != 30 || zRdU32(localHdr) != ZIP_LOCAL_SIG) {
            maReason(reason, reasonN, "%s has no valid local header", e.name);
            free(cdir);
            fclose(f);
            return -1;
        }
        localNameLen = zRdU16(localHdr + 26);
        localExtraLen = zRdU16(localHdr + 28);
        dataOfs = (uint64_t)e.localOfs + 30 + localNameLen + localExtraLen;
        if (!zFits(dataOfs, e.csize, fileSize) || fseek(f, (long)dataOfs, SEEK_SET) != 0) {
            maReason(reason, reasonN, "%s's data runs past the file", e.name);
            free(cdir);
            fclose(f);
            return -1;
        }

        snprintf(out, sizeof(out), "%s/%s", destDir, e.name);
        maMakeDirs(out);
        outf = fopen(out, "wb");
        if (!outf) {
            maReason(reason, reasonN, "could not write %s", out);
            free(cdir);
            fclose(f);
            return -1;
        }
        if (!zExtractOne(f, &e, outf, MOD_ARCHIVE_MAX_ENTRY, why, sizeof(why))) {
            fclose(outf);
            remove(out);
            maReason(reason, reasonN, "%s (%s)", e.name, why);
            free(cdir);
            fclose(f);
            return -1;
        }
        fclose(outf);
        total += e.usize;
        written++;
    }

    free(cdir);
    fclose(f);
    return written;
}

/* ------------------------------------------------------------------------ */
/* .7z: list first (sizes are the SDK's own directory claim, not trusted    */
/* beyond the folder's declared unpack size - see modarchive.h), then let   */
/* xblaArchiveExtractMatching() do the actual decode.                       */
/* ------------------------------------------------------------------------ */

struct sevenZTally {
    uint32_t count;
    uint64_t total;
    uint32_t overEntry;   /* name of the first entry over the per-entry cap, if any */
    char overName[MA_MAXNAME];
};

static void sevenZTallyFn(const char *name, uint64_t size, void *arg)
{
    struct sevenZTally *t = (struct sevenZTally *)arg;
    t->count++;
    t->total += size;
    if (size > MOD_ARCHIVE_MAX_ENTRY && !t->overEntry) {
        t->overEntry = 1;
        snprintf(t->overName, sizeof(t->overName), "%s", name);
    }
}

/* The XBLA reader's own name test is the plain one; a mod archive's entries also get the Windows rules. */
static int sevenZFilterSafe(const char *name, void *arg)
{
    (void)arg;
    if (maNameIsSafe(name))
        return 1;
    sysLogPrintf(LOG_WARNING, "modarchive: skipping %s (unsafe name)", name);
    return 0;
}

static int sevenZExtract(const char *path, const char *destDir, char *reason, size_t reasonN)
{
    struct sevenZTally t;
    int written;

    memset(&t, 0, sizeof(t));
    if (xblaArchiveList(path, sevenZTallyFn, &t) < 0) {
        maReason(reason, reasonN, "could not read the archive's directory");
        return -1;
    }
    if (t.count > MOD_ARCHIVE_MAX_ENTRIES) {
        maReason(reason, reasonN, "has %u entries (cap %u)", t.count, MOD_ARCHIVE_MAX_ENTRIES);
        return -1;
    }
    if (t.overEntry) {
        maReason(reason, reasonN, "%s is over the %u-byte entry cap", t.overName, MOD_ARCHIVE_MAX_ENTRY);
        return -1;
    }
    if (t.total > MOD_ARCHIVE_MAX_TOTAL) {
        maReason(reason, reasonN, "unpacks to %llu bytes (cap %u)", (unsigned long long)t.total,
                 MOD_ARCHIVE_MAX_TOTAL);
        return -1;
    }

    written = xblaArchiveExtractMatching(path, destDir, sevenZFilterSafe, NULL);
    if (written < 0)
        maReason(reason, reasonN, "a block would not decode (see the xblaarchive log line above)");
    return written;
}

/* ------------------------------------------------------------------------ */
/* Public entry.                                                            */
/* ------------------------------------------------------------------------ */

int modArchiveExtract(const char *path, const char *destDir, char *reason, size_t reasonN)
{
    char dir[1024];

    if (!modArchiveIsSupported(path)) {
        maReason(reason, reasonN, "not a .zip or .7z");
        return -1;
    }
    snprintf(dir, sizeof(dir), "%s/x", destDir);
    maMakeDirs(dir);
    maMkdir(destDir);

    if (maIsZip(path))
        return zExtract(path, destDir, reason, reasonN);
    return sevenZExtract(path, destDir, reason, reasonN);
}

/* ------------------------------------------------------------------------ */
/* Candidate scan of an already-extracted tree.                             */
/* ------------------------------------------------------------------------ */

#define MA_MAXCAND 8

struct maCandList {
    int n;
    int kind[MA_MAXCAND];
    char path[MA_MAXCAND][1024];
};

static int maHasModJson(const char *dir)
{
    char p[1200];
    FILE *f;
    snprintf(p, sizeof(p), "%s/.import/mod.json", dir);
    f = fopen(p, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

static void maAddCandidate(struct maCandList *c, int kind, const char *path)
{
    if (c->n < MA_MAXCAND) {
        c->kind[c->n] = kind;
        snprintf(c->path[c->n], sizeof(c->path[0]), "%s", path);
    }
    c->n++;
}

/* Scans one directory's immediate entries (not recursing again): files that `isCandidate` accepts, and
 * subfolders carrying .import/mod.json. `depth1` extends the search one level into each subfolder for the
 * same two things (so a wrapper folder around the patch, or around the mod folder, still resolves). */
static void maScanDir(const char *dir, int depth1, modarchiveiscandidatefn isCandidate, void *arg,
                      struct maCandList *c)
{
    DIR *d = opendir(dir);
    struct dirent *de;

    if (!d)
        return;
    while ((de = readdir(d)) != NULL) {
        char p[1024];
        struct stat st;

        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (de->d_name[0] == '.')
            continue;
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        if (stat(p, &st) != 0)
            continue;
        if (S_ISREG(st.st_mode)) {
            if (isCandidate(de->d_name, arg))
                maAddCandidate(c, MODARCHIVE_FOUND_FILE, p);
        } else if (S_ISDIR(st.st_mode)) {
            if (maHasModJson(p))
                maAddCandidate(c, MODARCHIVE_FOUND_FOLDER, p);
            else if (depth1)
                maScanDir(p, 0, isCandidate, arg, c);
        }
    }
    closedir(d);
}

int modArchiveFindCandidate(const char *root, modarchiveiscandidatefn isCandidate, void *arg, char *out,
                             size_t outN, char *why, size_t whyN)
{
    struct maCandList c;

    memset(&c, 0, sizeof(c));
    if (maHasModJson(root)) {
        maAddCandidate(&c, MODARCHIVE_FOUND_FOLDER, root);
    } else {
        maScanDir(root, 1, isCandidate, arg, &c);
    }

    if (c.n == 1) {
        snprintf(out, outN, "%s", c.path[0]);
        return c.kind[0];
    }
    if (c.n == 0) {
        maReason(why, whyN, "no patch/.z64 file or mod folder (.import/mod.json) found inside");
        return 0;
    }
    {
        char list[400] = "";
        int shown = c.n < 6 ? c.n : 6;
        for (int i = 0; i < shown; i++) {
            char one[160];
            const char *base = strrchr(c.path[i], '/');
            base = base ? base + 1 : c.path[i];
            snprintf(one, sizeof(one), "%s'%s'", i ? ", " : "", base);
            strncat(list, one, sizeof(list) - strlen(list) - 1);
        }
        if (c.n > shown)
            maReason(why, whyN, "found %d candidates (%s and %d more); the archive must hold exactly one",
                     c.n, list, c.n - shown);
        else
            maReason(why, whyN, "found %d candidates (%s); the archive must hold exactly one", c.n, list);
        return 0;
    }
}
