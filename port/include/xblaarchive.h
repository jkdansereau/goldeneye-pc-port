/*
 * Reading the XBLA release straight from its .7z (E1). Ported from the archive module of perfect-dark-dabs-mod
 * (Dab, MIT: port/src/archive.c, the 7z half) onto the LZMA SDK 9.20 under port/src/external/lzma (Igor Pavlov,
 * public domain, kept as it came). Zip and RAR, which Dab's module also reads, are not needed here.
 */
#ifndef XBLAARCHIVE_H
#define XBLAARCHIVE_H

#ifdef __cplusplus
extern "C" {
#endif

/* Whether path ends in .7z (compared without case). */
int xblaArchiveIsSupported(const char *path);

/* Whether any entry of the .7z has `needle` in its name (without case, either path separator). 1 if one does, 0 if
 * none does or the archive cannot be read. Only the archive's directory is read, never the data, so this tells the
 * GoldenEye release from any other archive in the same folder without unpacking either. */
int xblaArchiveFindEntry(const char *path, const char *needle);

/* Answers whether an entry, by its name inside the archive, is wanted. */
typedef int (*xblaarchivefilter)(const char *name, void *arg);

/* Extracts the entries `filter` wants, and no others, under destDir (the archive's own directory structure kept; a
 * name that is absolute or climbs out of destDir is skipped). Returns the files written, or -1.
 *
 * A .7z block made by one LZMA or LZMA2 coder - how 7-Zip writes a solid archive - is decoded as a stream straight
 * into the files, so what is held at once is the decoder's dictionary and not the block: the release is one solid
 * block of 740MB, and the SDK's whole-block extract would allocate all of it to write out the part that is asked for.
 * Decoding stops after the last wanted file. A block of any other kind goes through the SDK a file at a time. */
int xblaArchiveExtractMatching(const char *path, const char *destDir, xblaarchivefilter filter, void *arg);

/* The files written so far of those that will be (both 0 before the listing is read). */
void xblaArchiveGetProgress(int *done, int *total);

/* Callback for xblaArchiveList: one non-directory entry's name (as archive7zName spells it) and its
 * uncompressed size, straight from the archive's own directory (no coder props checked, no CRC - this is
 * what the SDK's header claims, not a guarantee of what a stream will actually decode to; the folder's own
 * declared unpack size still bounds a solid-block decode, which is checked by the caller before extracting). */
typedef void (*xblaarchivelistfn)(const char *name, uint64_t size, void *arg);

/* Lists every non-directory entry of a .7z (D1049: so a caller can classify an archive's contents, or sum
 * sizes against a cap, without extracting). Returns the entry count, or -1 if the archive cannot be opened
 * as a .7z. Reads only the directory, same as xblaArchiveFindEntry. */
int xblaArchiveList(const char *path, xblaarchivelistfn fn, void *arg);

#ifdef __cplusplus
}
#endif

#endif
