/*
 * D1049: one archive front end for mods - .zip (a hardened streaming reader over zlib, written for this
 * port) and .7z (xblaarchive.c, the LZMA-SDK reader already vendored for the XBLA release). .rar is not
 * read here (maintainer decision 2026-10-18, D1046): RARLAB's unrar licence is the maintainer's call, so a
 * .rar is still refused with "unpack it".
 *
 * Mod data is untrusted input (D1045): every entry is bounded against MOD_ARCHIVE_MAX_ENTRY and
 * MOD_ARCHIVE_MAX_TOTAL by its ACTUAL decoded byte count, never a header's claim, an unsafe name (absolute,
 * .., a drive letter, a symlink/junction entry) is skipped rather than written, and a CRC or stream error
 * stops the whole extraction. See port/src/modarchive.c for the caps' derivation.
 */
#ifndef MODARCHIVE_H
#define MODARCHIVE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* .zip or .7z by extension, without case. .rar and anything else: 0. */
int modArchiveIsSupported(const char *path);

/* Hard caps (D1049). MAX_ENTRY/MAX_TOTAL headroom: the largest corpus file seen is tnd64.zip's ~46 MB
 * unpacked over 24 entries (one file up to ~6.1 MB); MAX_ENTRY matches rommod.c's own mod-file size bound
 * (D1045 item 1, <= 32 MiB) so an archived file is never held to a looser rule than a loose one. */
#define MOD_ARCHIVE_MAX_ENTRIES 512
#define MOD_ARCHIVE_MAX_ENTRY   (32u << 20)
#define MOD_ARCHIVE_MAX_TOTAL   (128u << 20)

/* Extracts every entry of the archive at `path` under `destDir` (created if missing), honouring the caps
 * above against the bytes actually produced. Returns the number of files written, or -1 on: a corrupt or
 * unreadable directory, zip64 (refused outright, never approximated), a multi-disk zip, an entry over
 * MOD_ARCHIVE_MAX_ENTRY, more than MOD_ARCHIVE_MAX_ENTRIES entries, the running total over
 * MOD_ARCHIVE_MAX_TOTAL, a CRC mismatch (zip) or any stream error. `destDir` may hold a partial extraction
 * after a -1; the caller deletes it (never reused). `reason` (may be NULL) gets a one-line, printable
 * explanation of a -1 if given a buffer of `reasonN` bytes. An unsafe or unsupported-method entry is
 * skipped (logged) rather than failing the whole archive. */
int modArchiveExtract(const char *path, const char *destDir, char *reason, size_t reasonN);

/* What a scan of an already-extracted tree (modArchiveExtract's destDir) found trying to pick the ONE mod
 * inside an archive (D1049 "what counts as a mod inside an archive"): a patch/.z64 (the caller supplies
 * `isCandidate`, since rommod.c and moddrop.c each already have their own file test) or a folder carrying
 * .import/mod.json, at the top of the tree or one folder inside it. */
enum { MODARCHIVE_FOUND_FILE = 1, MODARCHIVE_FOUND_FOLDER = 2 };

typedef int (*modarchiveiscandidatefn)(const char *name, void *arg);

/* Returns MODARCHIVE_FOUND_FILE/_FOLDER with `out` set to the candidate's path (under `root`) on exactly
 * one candidate; 0 with `why` naming what was found (0 or 2+) otherwise. */
int modArchiveFindCandidate(const char *root, modarchiveiscandidatefn isCandidate, void *arg, char *out,
                             size_t outN, char *why, size_t whyN);

#ifdef __cplusplus
}
#endif

#endif
