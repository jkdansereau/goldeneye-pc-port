/*
 * Reading the XBLA release straight from its .7z (E1).
 *
 * Ported from the archive module of perfect-dark-dabs-mod (Dab, MIT; port/src/archive.c, the 7z half:
 * archive7zOpen / archiveFindEntry / archive7zStreamFolder / archiveExtract7zMatching), onto the LZMA SDK 9.20 in
 * port/src/external/lzma (Igor Pavlov, public domain, as it came). His comments are kept where they say why.
 *
 * Why extract at all: a .7z is solid, so its files share one compressed block and reading a single picture out of it
 * means decoding everything before it. Unpacking the wanted part once, in order, to a cache folder turns that into the
 * case the decoder is good at and leaves the loaders with the ordinary folder they already read (xbla.c).
 */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

/* D1134: <stdlib.h> above resolves to the decomp's N64 stub -- no allocator there, and no size_t
 * either -- so these host declarations sit after the host headers that provide size_t. Typed with
 * size_t rather than the `unsigned long long` spelling that matched Windows' size_t only:
 * AppleClang errors on the mismatch and -fpermissive is gated to GNU. */
extern void *malloc(size_t size);
extern void  free(void *ptr);
extern void *calloc(size_t n, size_t size);

#include "system.h"
#include "xblaarchive.h"

#include "external/lzma/7z.h"
#include "external/lzma/7zAlloc.h"
#include "external/lzma/7zCrc.h"
#include "external/lzma/7zFile.h"
#include "external/lzma/Lzma2Dec.h"
#include "external/lzma/LzmaDec.h"

/* Enough for any path the release has business containing, and a bound on what a malformed archive can ask to be
 * written. */
#define ARCHIVE_MAXNAME 512

/* The LZMA SDK's method ids for the two coders a solid block is streamed with. */
#define ARCHIVE_7Z_LZMA2 0x21
#define ARCHIVE_7Z_LZMA  0x30101

/* How much decoded data is handed to the files at a time. */
#define ARCHIVE_7Z_CHUNK (1 << 20)

static volatile int g_ArchiveProgressDone;
static volatile int g_ArchiveProgressTotal;

void xblaArchiveGetProgress(int *done, int *total)
{
    *done = g_ArchiveProgressDone;
    *total = g_ArchiveProgressTotal;
}

int xblaArchiveIsSupported(const char *path)
{
    const size_t n = strlen(path);
    return n > 3 && !strcasecmp(path + n - 3, ".7z");
}

/* A name is safe to write under the destination only when it is relative and has no .. component. Anything else is
 * skipped instead of sanitised (Dab archiveNameIsSafe): the release has no legitimate reason to contain one. */
static int archiveNameIsSafe(const char *name)
{
    const char *p = name;

    if (!name[0] || strlen(name) >= ARCHIVE_MAXNAME)
        return 0;
    if (name[0] == '/' || name[0] == '\\')
        return 0;
    /* D1160: the old test rejected only a leading '/' or '\', or an "X:" drive prefix -- so a
     * name that merely STARTS with ':' passed, and nothing caught a component ending in '.' or
     * ' ' (Win32 strips the tail when it opens a path, which is the traversal the plain ".."
     * test misses). ':' is refused anywhere now, for the reason port/src/modarchive.c states at
     * its own stricter twin maNameIsSafe: it writes an NTFS alternate stream or names a drive.
     * Deliberate difference from that function, so the asymmetry is on the record rather than
     * accidental: non-ASCII bytes stay allowed here (a player's own Bean archive can hold them --
     * the 7z reader below decodes UTF-16 names -- and refusing them would break a dump we cannot
     * inspect), and the Windows device-name table stays on the mod-archive path only. */
    while (*p) {
        const char *c = p;
        while (*p && *p != '/' && *p != '\\') {
            const unsigned char ch = (unsigned char)*p;
            if (ch < 0x20 || strchr(":<>\"|?*", ch))
                return 0;
            p++;
        }
        const size_t len = (size_t)(p - c);
        if (len && (c[len - 1] == '.' || c[len - 1] == ' '))
            return 0;   /* also ".", "..", ". .", "..." */
        while (*p == '/' || *p == '\\')
            p++;
    }
    return 1;
}

static void archiveMkdir(const char *path)
{
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0777);
#endif
}

/* Every directory along path, which is a filesystem path with a filename on the end that is not itself created. */
static void archiveMakeDirs(char *path)
{
    char *p;

    for (p = path + 1; *p; p++)
        if (*p == '/' || *p == '\\') {
            const char sep = *p;
            *p = '\0';
            archiveMkdir(path);
            *p = sep;
        }
}

/* needle in name, without case, with '\\' read as '/'. */
static int archiveNameHas(const char *name, const char *needle)
{
    const size_t nlen = strlen(needle);
    const char *p;

    for (p = name; *p; p++) {
        size_t i;

        for (i = 0; i < nlen && p[i]; i++) {
            char a = p[i] == '\\' ? '/' : p[i];
            char b = needle[i] == '\\' ? '/' : needle[i];

            if (a >= 'A' && a <= 'Z')
                a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z')
                b += 'a' - 'A';
            if (a != b)
                break;
        }
        if (i == nlen)
            return 1;
    }
    return 0;
}

/* Entry i's name as ASCII. 0 if it has none. */
static int archive7zName(const CSzArEx *db, UInt32 i, char *name)
{
    UInt16 utf16[ARCHIVE_MAXNAME];
    const size_t len = SzArEx_GetFileNameUtf16(db, i, NULL);
    size_t j;

    if (len == 0 || len > ARCHIVE_MAXNAME)
        return 0;
    SzArEx_GetFileNameUtf16(db, i, utf16);
    for (j = 0; j + 1 < len; j++)
        name[j] = utf16[j] < 0x80 ? (char)utf16[j] : '_';
    name[len - 1] = '\0';
    return 1;
}

struct archive7z {
    CFileInStream stream;
    CLookToRead look;
    CSzArEx db;
    ISzAlloc alloc;
    ISzAlloc allocTemp;
};

static int archive7zOpen(struct archive7z *a, const char *path)
{
    a->alloc.Alloc = SzAlloc;
    a->alloc.Free = SzFree;
    a->allocTemp.Alloc = SzAllocTemp;
    a->allocTemp.Free = SzFreeTemp;

    if (InFile_Open(&a->stream.file, path))
        return 0;

    FileInStream_CreateVTable(&a->stream);
    LookToRead_CreateVTable(&a->look, False);
    a->look.realStream = &a->stream.s;
    LookToRead_Init(&a->look);

    CrcGenerateTable();
    SzArEx_Init(&a->db);

    if (SzArEx_Open(&a->db, &a->look.s, &a->alloc, &a->allocTemp) != SZ_OK) {
        SzArEx_Free(&a->db, &a->alloc);
        File_Close(&a->stream.file);
        return 0;
    }
    return 1;
}

static void archive7zClose(struct archive7z *a)
{
    SzArEx_Free(&a->db, &a->alloc);
    File_Close(&a->stream.file);
}

int xblaArchiveFindEntry(const char *path, const char *needle)
{
    struct archive7z a;
    int found = 0;
    UInt32 i;

    if (!xblaArchiveIsSupported(path) || !archive7zOpen(&a, path))
        return 0;
    for (i = 0; i < a.db.db.NumFiles && !found; i++) {
        char name[ARCHIVE_MAXNAME];

        if (archive7zName(&a.db, i, name))
            found = archiveNameHas(name, needle);
    }
    archive7zClose(&a);
    return found;
}

/* D1049: lists non-directory entries (name + the SDK's own uncompressed size) without extracting. */
int xblaArchiveList(const char *path, xblaarchivelistfn fn, void *arg)
{
    struct archive7z a;
    UInt32 i;
    int n = 0;

    if (!xblaArchiveIsSupported(path) || !archive7zOpen(&a, path))
        return -1;
    for (i = 0; i < a.db.db.NumFiles; i++) {
        char name[ARCHIVE_MAXNAME];

        if (a.db.db.Files[i].IsDir)
            continue;
        if (archive7zName(&a.db, i, name)) {
            fn(name, (uint64_t)a.db.db.Files[i].Size, arg);
            n++;
        }
    }
    archive7zClose(&a);
    return n;
}

/* The next entry at or after i that has data in folder fi, or NumFiles. */
static UInt32 archive7zNextInFolder(const CSzArEx *db, UInt32 i, UInt32 fi)
{
    while (i < db->db.NumFiles && db->FileIndexToFolderIndexMap[i] == (UInt32)-1)
        i++;
    return i < db->db.NumFiles && db->FileIndexToFolderIndexMap[i] == fi ? i : db->db.NumFiles;
}

/* The file entry i goes to: opened under destDir when it is wanted and its name is one to write, NULL when its bytes
 * are to be decoded past. */
static FILE *archive7zOpenEntry(const CSzArEx *db, UInt32 i, const char *path, const char *destDir,
                                xblaarchivefilter filter, void *arg)
{
    char name[ARCHIVE_MAXNAME];
    char out[1024];
    FILE *fp;

    if (!archive7zName(db, i, name) || !filter(name, arg))
        return NULL;
    if (!archiveNameIsSafe(name)) {
        sysLogPrintf(LOG_WARNING, "xblaarchive: skipping %s in %s", name, path);
        return NULL;
    }
    snprintf(out, sizeof(out), "%s/%s", destDir, name);
    archiveMakeDirs(out);
    fp = fopen(out, "wb");
    if (!fp)
        sysLogPrintf(LOG_ERROR, "xblaarchive: could not write %s", out);
    else
        g_ArchiveProgressDone++;
    return fp;
}

/* One solid block, decoded as a stream into the wanted files it holds. -2 when the block is not one this can stream,
 * and the caller extracts it the SDK's way; -1 on a fault in the data. */
static int archive7zStreamFolder(struct archive7z *a, UInt32 fi, const char *path, const char *destDir,
                                 xblaarchivefilter filter, void *arg)
{
    const CSzArEx *db = &a->db;
    CSzFolder *folder = db->db.Folders + fi;
    const CSzCoderInfo *coder;
    CLzma2Dec lzma2;
    CLzmaDec lzma;
    int islzma2;
    UInt64 packLeft;
    UInt64 unpackLeft;
    UInt32 cur, i;
    UInt64 curLeft;
    FILE *fp = NULL;
    Byte *chunk;
    int written = 0;
    int failed = 0;
    int wantedLeft = 0;

    if (folder->NumCoders != 1 || folder->NumPackStreams != 1 || folder->NumBindPairs != 0)
        return -2;

    coder = &folder->Coders[0];

    if (coder->MethodID == ARCHIVE_7Z_LZMA2 && coder->Props.size == 1)
        islzma2 = 1;
    else if (coder->MethodID == ARCHIVE_7Z_LZMA && coder->Props.size == 5)
        islzma2 = 0;
    else
        return -2;

    /* D1213: the archive picks the decoder's dictionary size (up to 4 GiB);
     * refuse anything past 256 MiB rather than let a crafted file allocate it. */
    {
        const Byte *pr = coder->Props.data;
        unsigned long long dict;
        if (islzma2)
            dict = pr[0] > 40 ? ~0ull : (2ull | (pr[0] & 1)) << (pr[0] / 2 + 11);
        else
            dict = (unsigned long long)pr[1] | ((unsigned long long)pr[2] << 8) |
                   ((unsigned long long)pr[3] << 16) | ((unsigned long long)pr[4] << 24);
        if (dict > (256ull << 20))
            return -1;
    }

    packLeft = db->db.PackSizes[db->FolderStartPackStreamIndex[fi]];
    unpackLeft = SzFolder_GetUnpackSize(folder);

    if (LookInStream_SeekTo(&a->look.s, SzArEx_GetFolderStreamPos(db, fi, 0)) != SZ_OK)
        return -1;

    chunk = (Byte *)malloc(ARCHIVE_7Z_CHUNK);
    if (!chunk)
        return -1;

    if (islzma2) {
        Lzma2Dec_Construct(&lzma2);
        if (Lzma2Dec_Allocate(&lzma2, coder->Props.data[0], &a->alloc) != SZ_OK) {
            free(chunk);
            return -1;
        }
        Lzma2Dec_Init(&lzma2);
    } else {
        LzmaDec_Construct(&lzma);
        if (LzmaDec_Allocate(&lzma, coder->Props.data, 5, &a->alloc) != SZ_OK) {
            free(chunk);
            return -1;
        }
        LzmaDec_Init(&lzma);
    }

    /* How many of the block's files are wanted, so decoding can stop after the last of them rather than run on
     * through the rest of the block: the release is one block of 740MB, and what comes after its last wanted file was
     * most of the wait with nothing left to write. */
    for (i = archive7zNextInFolder(db, db->FolderStartFileIndex[fi], fi); i < db->db.NumFiles;
         i = archive7zNextInFolder(db, i + 1, fi)) {
        char name[ARCHIVE_MAXNAME];

        if (!db->db.Files[i].IsDir && archive7zName(db, i, name) && filter(name, arg))
            wantedLeft++;
    }

    /* The block's files in order, each taking the next Size bytes of it. */
    cur = archive7zNextInFolder(db, db->FolderStartFileIndex[fi], fi);
    curLeft = cur < db->db.NumFiles ? db->db.Files[cur].Size : 0;
    if (cur < db->db.NumFiles)
        fp = archive7zOpenEntry(db, cur, path, destDir, filter, arg);

    while (!failed) {
        /* Empty files, and the ones just finished, give way to the next. */
        while (cur < db->db.NumFiles && curLeft == 0) {
            if (fp) {
                fclose(fp);
                fp = NULL;
                written++;
                wantedLeft--;
            }
            cur = archive7zNextInFolder(db, cur + 1, fi);
            if (cur < db->db.NumFiles) {
                curLeft = db->db.Files[cur].Size;
                fp = archive7zOpenEntry(db, cur, path, destDir, filter, arg);
            }
        }

        if (unpackLeft == 0 || cur >= db->db.NumFiles || (wantedLeft <= 0 && !fp))
            break;

        {
            const void *inBuf = NULL;
            size_t lookahead = 1 << 18;
            SizeT inProcessed;
            SizeT outLen = ARCHIVE_7Z_CHUNK;
            ELzmaStatus status;
            SRes res;
            SizeT pos;

            if (lookahead > packLeft)
                lookahead = (size_t)packLeft;
            if (outLen > unpackLeft)
                outLen = (SizeT)unpackLeft;

            if (a->look.s.Look(&a->look.s, &inBuf, &lookahead) != SZ_OK) {
                failed = 1;
                break;
            }

            inProcessed = lookahead;
            res = islzma2 ? Lzma2Dec_DecodeToBuf(&lzma2, chunk, &outLen, (const Byte *)inBuf, &inProcessed,
                                                 LZMA_FINISH_ANY, &status)
                          : LzmaDec_DecodeToBuf(&lzma, chunk, &outLen, (const Byte *)inBuf, &inProcessed,
                                                LZMA_FINISH_ANY, &status);

            if (res != SZ_OK || (inProcessed == 0 && outLen == 0)) {
                failed = 1;
                break;
            }
            if (a->look.s.Skip(&a->look.s, inProcessed) != SZ_OK) {
                failed = 1;
                break;
            }

            packLeft -= inProcessed;
            unpackLeft -= outLen;

            for (pos = 0; pos < outLen && cur < db->db.NumFiles;) {
                const SizeT take = (UInt64)(outLen - pos) < curLeft ? outLen - pos : (SizeT)curLeft;

                if (fp && fwrite(chunk + pos, 1, take, fp) != take) {
                    sysLogPrintf(LOG_ERROR, "xblaarchive: a write failed extracting %s", path);
                    failed = 1;
                    break;
                }
                pos += take;
                curLeft -= take;

                while (cur < db->db.NumFiles && curLeft == 0) {
                    if (fp) {
                        fclose(fp);
                        fp = NULL;
                        written++;
                        wantedLeft--;
                    }
                    cur = archive7zNextInFolder(db, cur + 1, fi);
                    if (cur < db->db.NumFiles) {
                        curLeft = db->db.Files[cur].Size;
                        fp = archive7zOpenEntry(db, cur, path, destDir, filter, arg);
                    }
                }
            }
        }
    }

    if (fp)
        fclose(fp);
    if (islzma2) {   /* braces: the SDK's Free may be a statement macro */
        Lzma2Dec_Free(&lzma2, &a->alloc);
    } else {
        LzmaDec_Free(&lzma, &a->alloc);
    }
    free(chunk);

    return failed ? -1 : written;
}

static int archiveWriteFile(const char *destDir, const char *name, const Byte *data, size_t size)
{
    char path[1024];
    FILE *f;

    snprintf(path, sizeof(path), "%s/%s", destDir, name);
    archiveMakeDirs(path);
    f = fopen(path, "wb");
    if (!f) {
        sysLogPrintf(LOG_ERROR, "xblaarchive: could not write %s", path);
        return 0;
    }
    if (size)
        fwrite(data, 1, size, f);
    fclose(f);
    return 1;
}

int xblaArchiveExtractMatching(const char *path, const char *destDir, xblaarchivefilter filter, void *arg)
{
    struct archive7z a;
    UInt32 blockIndex = 0xffffffff;
    Byte *outBuffer = NULL;
    size_t outBufferSize = 0;
    int written = 0;
    UInt32 i, fi;
    char dir[1024];

    g_ArchiveProgressDone = 0;
    g_ArchiveProgressTotal = 0;

    if (!xblaArchiveIsSupported(path))
        return -1;
    /* destDir itself, and the directories above it */
    snprintf(dir, sizeof(dir), "%s/x", destDir);
    archiveMakeDirs(dir);
    archiveMkdir(destDir);

    if (!archive7zOpen(&a, path)) {
        sysLogPrintf(LOG_ERROR, "xblaarchive: could not read %s as a 7z", path);
        return -1;
    }

    for (i = 0; i < a.db.db.NumFiles; i++) {
        char name[ARCHIVE_MAXNAME];

        if (!a.db.db.Files[i].IsDir && archive7zName(&a.db, i, name) && filter(name, arg))
            g_ArchiveProgressTotal++;
    }

    for (fi = 0; fi < a.db.db.NumFolders; fi++) {
        int wanted = 0;
        int got;

        for (i = archive7zNextInFolder(&a.db, a.db.FolderStartFileIndex[fi], fi); i < a.db.db.NumFiles && !wanted;
             i = archive7zNextInFolder(&a.db, i + 1, fi)) {
            char name[ARCHIVE_MAXNAME];

            wanted = archive7zName(&a.db, i, name) && filter(name, arg);
        }
        if (!wanted)
            continue;

        got = archive7zStreamFolder(&a, fi, path, destDir, filter, arg);
        if (got >= 0) {
            written += got;
            continue;
        }
        if (got == -1) {
            sysLogPrintf(LOG_ERROR, "xblaarchive: block %u of %s would not decode", (unsigned)fi, path);
            written = -1;
            break;
        }

        /* Not a block this streams: the SDK's own way, a file at a time. */
        for (i = archive7zNextInFolder(&a.db, a.db.FolderStartFileIndex[fi], fi); i < a.db.db.NumFiles;
             i = archive7zNextInFolder(&a.db, i + 1, fi)) {
            char name[ARCHIVE_MAXNAME];
            size_t offset = 0;
            size_t outSize = 0;

            if (!archive7zName(&a.db, i, name) || !filter(name, arg) || !archiveNameIsSafe(name))
                continue;
            if (SzArEx_Extract(&a.db, &a.look.s, i, &blockIndex, &outBuffer, &outBufferSize, &offset, &outSize,
                               &a.alloc, &a.allocTemp) != SZ_OK) {
                sysLogPrintf(LOG_WARNING, "xblaarchive: could not extract %s from %s", name, path);
                continue;
            }
            written += archiveWriteFile(destDir, name, outBuffer + offset, outSize);
            g_ArchiveProgressDone++;
        }
    }

    IAlloc_Free(&a.alloc, outBuffer);
    archive7zClose(&a);
    return written;
}
