/*
 * D1046: mod drag-and-drop and import without a restart. See
 * port/include/moddrop.h.
 *
 * A drop is copied into the first writable mods root ($S/mods, $E/mods,
 * ./mods: the roots rommodImportPending() and rommodListRefresh() scan) under
 * a dot-name (`.moddrop-tmp-<name>`, which both scans skip) and renamed into
 * place once complete, so neither scan ever sees half a copy. A patch or
 * .z64 is then imported by rommodImportPending(), the boot-scan code itself,
 * on this file's one worker thread; that call touches only files, its own
 * locals, the per-thread sysResolvePath() buffer and the logger (D1046 has
 * the audit). Drops queue; there is never more than one import at a time.
 *
 * Paths are UTF-8 inside this file (SDL drops are UTF-8; on Windows the
 * ANSI argv and sysResolvePath() results are converted, and the file calls
 * use the wide API). The mod name itself must be printable ASCII, because
 * the rommod scans open it through the ANSI CRT.
 */

#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#include <SDL.h>

#include "platform.h"
#include "system.h"
#include "rommod.h"
#include "rompatch.h"   /* rompatchIsPatchName: the boot scan's own patch test */
#include "modarchive.h" /* D1049: .zip/.7z mod import */
#include "moddrop.h"

#if defined(PLATFORM_WINDOWS)
  #include <windows.h>
#else
  #include <dirent.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

#define MD_PATH   1400
#define MD_NAME   64     /* rommodListRefresh() keeps names < 64 chars */
#define MD_QUEUE  8
#define MD_DEPTH  16     /* folder copy recursion cap */

static const char *const kRoots[3] = { "$S/mods", "$E/mods", "./mods" };

/* ------------------------------------------------------------------------ */
/* Platform file helpers (UTF-8 paths).                                     */
/* ------------------------------------------------------------------------ */

enum { MD_NONE = 0, MD_ISFILE = 1, MD_ISDIR = 2, MD_ISLINK = 3 };

#if defined(PLATFORM_WINDOWS)
static WCHAR *mdW(const char *u8)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, NULL, 0);
    if (n <= 0)
        return NULL;
    WCHAR *w = (WCHAR *)SDL_malloc((size_t)n * sizeof(WCHAR));
    if (w)
        MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n);
    return w;
}

static void mdAcpToU8(const char *in, char *out, size_t n)
{
    WCHAR w[MD_PATH];
    if (!MultiByteToWideChar(CP_ACP, 0, in, -1, w, MD_PATH) ||
            !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL))
        snprintf(out, n, "%s", in);
}

static int mdStat(const char *p)
{
    WCHAR *w = mdW(p);
    DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    SDL_free(w);
    if (a == INVALID_FILE_ATTRIBUTES)
        return MD_NONE;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT)
        return MD_ISLINK;   /* junction/symlink: never followed */
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? MD_ISDIR : MD_ISFILE;
}

static int mdMkdir(const char *p)
{
    WCHAR *w = mdW(p);
    int ok = w && CreateDirectoryW(w, NULL);
    SDL_free(w);
    return ok;
}

static int mdRename(const char *a, const char *b)
{
    WCHAR *wa = mdW(a), *wb = mdW(b);
    int ok = wa && wb && MoveFileW(wa, wb);   /* fails if b exists */
    SDL_free(wa);
    SDL_free(wb);
    return ok;
}

static int mdCopyFile(const char *a, const char *b)
{
    WCHAR *wa = mdW(a), *wb = mdW(b);
    int ok = wa && wb && CopyFileW(wa, wb, TRUE);   /* TRUE: never overwrite */
    SDL_free(wa);
    SDL_free(wb);
    return ok;
}

static int mdUnlink(const char *p)
{
    WCHAR *w = mdW(p);
    int ok = w && DeleteFileW(w);
    SDL_free(w);
    return ok;
}

static int mdRmdir(const char *p)
{
    WCHAR *w = mdW(p);
    int ok = w && RemoveDirectoryW(w);
    SDL_free(w);
    return ok;
}

static FILE *mdFopen(const char *p, const char *mode)
{
    WCHAR *w = mdW(p), wm[8];
    MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 8);
    FILE *f = w ? _wfopen(w, wm) : NULL;
    SDL_free(w);
    return f;
}

typedef int (*mdEntryFn)(void *ctx, const char *dir, const char *name);

/* Calls fn for every entry except . and ..; stops (returns 0) when fn does. */
static int mdForEach(const char *dir, mdEntryFn fn, void *ctx)
{
    char pat[MD_PATH];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    WCHAR *w = mdW(pat);
    if (!w)
        return 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    SDL_free(w);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    int ok = 1;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
            continue;
        char name[MD_PATH];
        if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name,
                                 sizeof(name), NULL, NULL))
            continue;
        if (!fn(ctx, dir, name)) {
            ok = 0;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}
#else
static void mdAcpToU8(const char *in, char *out, size_t n)
{
    snprintf(out, n, "%s", in);
}

static int mdStat(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0)
        return MD_NONE;
    if (S_ISLNK(st.st_mode))
        return MD_ISLINK;
    return S_ISDIR(st.st_mode) ? MD_ISDIR : S_ISREG(st.st_mode) ? MD_ISFILE : MD_ISLINK;
}

static int mdMkdir(const char *p) { return mkdir(p, 0777) == 0; }
static int mdUnlink(const char *p) { return unlink(p) == 0; }
static int mdRmdir(const char *p) { return rmdir(p) == 0; }
static FILE *mdFopen(const char *p, const char *mode) { return fopen(p, mode); }

static int mdRename(const char *a, const char *b)
{
    if (mdStat(b) != MD_NONE)
        return 0;   /* rename() would replace b; never overwrite */
    return rename(a, b) == 0;
}

static int mdCopyFile(const char *a, const char *b)
{
    if (mdStat(b) != MD_NONE)
        return 0;
    FILE *in = fopen(a, "rb");
    if (!in)
        return 0;
    FILE *out = fopen(b, "wb");
    if (!out) {
        fclose(in);
        return 0;
    }
    /* D1225: heap, never _Thread_local. On Linux glibc carves static TLS out of
     * every new thread's stack, so a 64 KiB TLS buffer made pthread_create fail
     * for any thread with a small explicit stack -- SDL2's 64 KiB audio thread
     * ("Couldn't create audio thread": no sound on the pulseaudio/alsa drivers). */
    enum { MD_COPY_BUF = 1 << 16 };
    /* SDL_malloc: port/shim/stdlib.h routes C TUs to the N64 libc stub, which
     * declares no malloc/free (macOS GCC then fails the build, D1225 follow-up). */
    char *buf = SDL_malloc(MD_COPY_BUF);
    if (!buf) {
        fclose(in);
        fclose(out);
        return 0;
    }
    size_t n;
    int ok = 1;
    while ((n = fread(buf, 1, MD_COPY_BUF, in)) > 0)
        if (fwrite(buf, 1, n, out) != n) {
            ok = 0;
            break;
        }
    SDL_free(buf);
    if (ferror(in))
        ok = 0;
    fclose(in);
    if (fclose(out) != 0)
        ok = 0;
    return ok;
}

typedef int (*mdEntryFn)(void *ctx, const char *dir, const char *name);

static int mdForEach(const char *dir, mdEntryFn fn, void *ctx)
{
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    struct dirent *de;
    int ok = 1;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (!fn(ctx, dir, de->d_name)) {
            ok = 0;
            break;
        }
    }
    closedir(d);
    return ok;
}
#endif

/* 0 when dir/name does not fit: the caller skips or refuses, never uses a
 * truncated path. */
static int mdJoin(char *out, size_t n, const char *dir, const char *name)
{
    return snprintf(out, n, "%s/%s", dir, name) < (int)n;
}

/* --- recursive copy / remove (folders) ---------------------------------- */

struct mdTreeCtx {
    const char *dst;
    int depth;
    int files;
    char err[160];
};

static int mdCopyTree(const char *src, const char *dst, int depth, struct mdTreeCtx *top);

static int mdCopyEntry(void *vctx, const char *dir, const char *name)
{
    struct mdTreeCtx *c = (struct mdTreeCtx *)vctx;
    char s[MD_PATH], d[MD_PATH];
    if (!mdJoin(s, sizeof(s), dir, name) || !mdJoin(d, sizeof(d), c->dst, name)) {
        snprintf(c->err, sizeof(c->err), "a path in the folder is too long");
        return 0;
    }
    switch (mdStat(s)) {
    case MD_ISDIR:
        return mdCopyTree(s, d, c->depth + 1, c);
    case MD_ISFILE:
        if (!mdCopyFile(s, d)) {
            snprintf(c->err, sizeof(c->err), "cannot copy %s", name);
            return 0;
        }
        c->files++;
        return 1;
    default:
        sysLogPrintf(LOG_WARNING, "moddrop: skipped '%s' (a link or special file)", s);
        return 1;
    }
}

static int mdCopyTree(const char *src, const char *dst, int depth, struct mdTreeCtx *top)
{
    if (depth > MD_DEPTH) {
        snprintf(top->err, sizeof(top->err), "the folder is nested deeper than %d levels", MD_DEPTH);
        return 0;
    }
    if (!mdMkdir(dst)) {
        snprintf(top->err, sizeof(top->err), "cannot create a folder in the mods root");
        return 0;
    }
    struct mdTreeCtx c = *top;
    c.dst = dst;
    c.depth = depth;
    int ok = mdForEach(src, mdCopyEntry, &c);
    top->files = c.files;
    if (!ok && !top->err[0])
        snprintf(top->err, sizeof(top->err), "%s", c.err[0] ? c.err : "cannot read the dropped folder");
    return ok;
}

static int mdRemoveEntry(void *vctx, const char *dir, const char *name)
{
    (void)vctx;
    char p[MD_PATH];
    if (!mdJoin(p, sizeof(p), dir, name))
        return 1;
    int k = mdStat(p);
    if (k == MD_ISDIR) {
        mdForEach(p, mdRemoveEntry, NULL);
        mdRmdir(p);
    } else if (k == MD_ISLINK) {
        if (!mdUnlink(p))
            mdRmdir(p);   /* a junction is removed as a directory, unfollowed */
    } else {
        mdUnlink(p);
    }
    return 1;
}

/* Only ever called on our own <root>/.moddrop-tmp-<name>. */
static void mdRemoveTree(const char *p)
{
    int k = mdStat(p);
    if (k == MD_ISDIR) {
        mdForEach(p, mdRemoveEntry, NULL);
        mdRmdir(p);
    } else if (k != MD_NONE) {
        mdUnlink(p);
    }
}

/* ------------------------------------------------------------------------ */
/* Notice (drawn by the F10 overlay's closed-panel path).                   */
/* ------------------------------------------------------------------------ */

static SDL_SpinLock s_nLock;
static char   s_nText[96];
static int    s_nHoldMs;     /* 0 = sticky (import running) */
static Uint32 s_nUntil;      /* set on the first display, so boot notices last */
static Uint32 s_nStart;      /* sticky notices show the elapsed seconds */

static void mdNotice(int holdMs, const char *fmt, ...)
{
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    SDL_AtomicLock(&s_nLock);
    snprintf(s_nText, sizeof(s_nText), "%s", buf);
    s_nHoldMs = holdMs;
    s_nUntil = 0;
    s_nStart = SDL_GetTicks();
    SDL_AtomicUnlock(&s_nLock);
}

int moddropNoticeText(char *out, int n)
{
    if (n <= 0)
        return 0;
    SDL_AtomicLock(&s_nLock);
    if (!s_nText[0]) {
        SDL_AtomicUnlock(&s_nLock);
        return 0;
    }
    Uint32 now = SDL_GetTicks();
    if (s_nHoldMs > 0) {
        if (!s_nUntil)
            s_nUntil = now + (Uint32)s_nHoldMs;
        if ((Sint32)(now - s_nUntil) >= 0) {
            s_nText[0] = 0;
            SDL_AtomicUnlock(&s_nLock);
            return 0;
        }
        snprintf(out, (size_t)n, "%s", s_nText);
    } else {
        snprintf(out, (size_t)n, "%s (%u S)", s_nText, (unsigned)((now - s_nStart) / 1000));
    }
    SDL_AtomicUnlock(&s_nLock);
    for (char *p = out; *p; p++)   /* Bank Gothic is caps-only */
        if (*p >= 'a' && *p <= 'z')
            *p = (char)(*p - 'a' + 'A');
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Classification + copy into the mods root.                                */
/* ------------------------------------------------------------------------ */

static int mdHasExt(const char *fn, const char *ext)
{
    size_t a = strlen(fn), b = strlen(ext);
    return a > b && SDL_strcasecmp(fn + a - b, ext) == 0;
}

/* What the boot scan imports: rommodImportPending()'s own two tests. */
static int mdIsImportable(const char *fn)
{
    return rompatchIsPatchName(fn) != 0 || mdHasExt(fn, ".z64");
}

static const char *mdBaseName(const char *p)
{
    const char *b = p;
    for (const char *s = p; *s; s++)
        if ((*s == '/' || *s == '\\') && s[1])
            b = s + 1;
    return b;
}

/* The mod name: the file name minus its last extension (the boot scan's
 * stem rule), or the folder name. */
static void mdStem(const char *fn, int isFile, char *out, size_t n)
{
    const char *dot = isFile ? strrchr(fn, '.') : NULL;
    size_t len = dot && dot != fn ? (size_t)(dot - fn) : strlen(fn);
    if (len >= n)
        len = n - 1;
    memcpy(out, fn, len);
    out[len] = 0;
}

struct mdFindCtx {
    char found[MD_PATH];
    int n;
};

static int mdFindImportable(void *vctx, const char *dir, const char *name)
{
    struct mdFindCtx *c = (struct mdFindCtx *)vctx;
    char p[MD_PATH];
    if (!mdJoin(p, sizeof(p), dir, name))
        return 1;
    if (name[0] != '.' && mdIsImportable(name) && mdStat(p) == MD_ISFILE) {
        if (!c->n)
            snprintf(c->found, sizeof(c->found), "%s", p);
        c->n++;
    }
    return 1;
}

enum { MDK_FILE = 1, MDK_FOLDER = 2 };

struct mdJob {
    char src[MD_PATH];    /* what gets copied */
    char name[MD_PATH];   /* its name in the mods root */
    char stem[MD_NAME];   /* the mod name */
    char root[MD_PATH];   /* the mods root it went to (UTF-8) */
    int rootIdx;          /* ... as kRoots[rootIdx] */
    int kind;
    char archTmp[MD_PATH]; /* D1049: an archive's extraction staging folder, removed once src is
                            * copied out of it (empty when this drop was not an archive) */
};

/* D1049: mdIsImportable() as a modarchiveiscandidatefn, for picking the one patch/.z64 out of an
 * extracted archive the same way mdFindImportable() already does for a dropped folder. */
static int mdIsImportableCand(const char *name, void *arg)
{
    (void)arg;
    return mdIsImportable(name);
}

/* D1049: `archiveSrc` is a .zip/.7z; extracts it under `root`'s staging folder and picks the one
 * patch/.z64/mod-folder inside (top level or one folder in). On success, `*kindOut`/`*srcOut` name the
 * candidate (inside the staging folder, which the caller must remove once done with it - left in
 * `tmpOut`), and `dispName` gets the name the mod takes in the mods root: the ARCHIVE's own stem, plus
 * the candidate's own extension for a file (so rommodImportFile()'s stem computation, run later on that
 * name, lands back on the archive's stem - never the inner file's own name). 0 = refused (why says why;
 * the staging folder is removed before returning). */
static int mdClassifyArchive(const char *archiveSrc, const char *root, int *kindOut, char *srcOut,
                             size_t srcOutN, char *dispName, size_t dispNameN, char *tmpOut, size_t tmpOutN,
                             char *why, size_t wn, const char **brief)
{
    char stage[MD_PATH], cand[MD_PATH], archStem[MD_NAME], reason[220];
    const char *archFn = mdBaseName(archiveSrc);
    int kind;

    mdStem(archFn, 1, archStem, sizeof(archStem));
    if (snprintf(stage, sizeof(stage), "%s/.moddrop-arch-tmp", root) >= (int)sizeof(stage)) {
        snprintf(why, wn, "the mods folder path is too long");
        return 0;
    }
    mdRemoveTree(stage);   /* our own leftover from an interrupted extraction */

    if (modArchiveExtract(archiveSrc, stage, reason, sizeof(reason)) < 0) {
        snprintf(why, wn, "%s", reason);
        *brief = "Archive refused";
        mdRemoveTree(stage);
        return 0;
    }
    kind = modArchiveFindCandidate(stage, mdIsImportableCand, NULL, cand, sizeof(cand), why, wn);
    if (!kind) {
        *brief = "Ambiguous archive";
        mdRemoveTree(stage);
        return 0;
    }

    snprintf(srcOut, srcOutN, "%s", cand);
    snprintf(tmpOut, tmpOutN, "%s", stage);
    if (kind == MODARCHIVE_FOUND_FOLDER) {
        snprintf(dispName, dispNameN, "%s", archStem);
    } else {
        const char *base = mdBaseName(cand);
        const char *dot = strrchr(base, '.');
        snprintf(dispName, dispNameN, "%s%s", archStem, dot ? dot : "");
    }
    *kindOut = kind == MODARCHIVE_FOUND_FOLDER ? MDK_FOLDER : MDK_FILE;
    return 1;
}

/* 1 = a mod to copy (job filled), 0 = refused (why says so). `root` is the mods root the job will go to
 * (D1049: an archive is extracted into a staging folder there before anything else is known about it). */
static int mdClassify(const char *in, const char *root, struct mdJob *j, char *why, size_t wn,
                      const char **brief)
{
    *brief = "Not a mod";
    char src[MD_PATH];
    char dispName[MD_PATH];
    int haveDispName = 0;
    snprintf(src, sizeof(src), "%s", in);
    for (size_t l = strlen(src); l > 1 && (src[l - 1] == '/' || src[l - 1] == '\\'); l--)
        src[l - 1] = 0;

    int st = mdStat(src);
    if (st == MD_NONE) {
        snprintf(why, wn, "it does not exist");
        return 0;
    }
    if (st == MD_ISDIR) {
        char mj[MD_PATH];
        snprintf(mj, sizeof(mj), "%s/.import/mod.json", src);
        if (mdStat(mj) == MD_ISFILE) {
            j->kind = MDK_FOLDER;
        } else {
            /* A downloaded folder holding one patch: take the patch. */
            struct mdFindCtx c;
            c.n = 0;
            c.found[0] = 0;
            mdForEach(src, mdFindImportable, &c);
            if (c.n > 1) {
                snprintf(why, wn, "the folder holds %d patches or ROMs; drop the one you want", c.n);
                return 0;
            }
            if (!c.n) {
                snprintf(why, wn, "not a mod folder (no .import/mod.json, and no patch or .z64 inside)");
                return 0;
            }
            snprintf(src, sizeof(src), "%s", c.found);
            j->kind = MDK_FILE;
        }
    } else if (st == MD_ISFILE) {
        const char *fn = mdBaseName(src);
        if (mdHasExt(fn, ".rar")) {
            snprintf(why, wn, "RAR archives are not read; unpack it and drop the patch or the mod folder");
            *brief = "Unpack it first";
            return 0;
        }
        if (modArchiveIsSupported(fn)) {
            int kind;
            if (!mdClassifyArchive(src, root, &kind, j->src, sizeof(j->src), dispName, sizeof(dispName),
                                   j->archTmp, sizeof(j->archTmp), why, wn, brief))
                return 0;
            j->kind = kind;
            haveDispName = 1;
            snprintf(src, sizeof(src), "%s", j->src);   /* so the generic checks below see the real file */
        } else if (!mdIsImportable(fn)) {
            snprintf(why, wn, "not a mod (expected a .xdelta/.vcdiff/.bps/.ips patch, a .z64 ROM, a mod "
                     "folder, or a .zip/.7z holding one of those)");
            return 0;
        } else {
            j->kind = MDK_FILE;
        }
    } else {
        snprintf(why, wn, "links and special files are not copied");
        return 0;
    }

    const char *fn = haveDispName ? dispName : mdBaseName(src);
    *brief = "Rename it first";
    if (fn[0] == '.') {
        snprintf(why, wn, "a name starting with '.' is hidden from the mod list");
        return 0;
    }
    for (const char *p = fn; *p; p++)
        if ((unsigned char)*p < 0x20 || (unsigned char)*p >= 0x7f) {
            snprintf(why, wn, "rename it to plain ASCII letters first");
            if (j->archTmp[0])
                mdRemoveTree(j->archTmp);
            return 0;
        }
    mdStem(fn, j->kind == MDK_FILE, j->stem, sizeof(j->stem));
    if (strlen(j->kind == MDK_FILE ? j->stem : fn) >= MD_NAME - 1 || !j->stem[0]) {
        snprintf(why, wn, "the mod name must be 1-%d characters", MD_NAME - 2);
        if (j->archTmp[0])
            mdRemoveTree(j->archTmp);
        return 0;
    }
    snprintf(j->src, sizeof(j->src), "%s", src);
    snprintf(j->name, sizeof(j->name), "%s", fn);
    return 1;
}

static void mdRootPath(int i, char *out, size_t n)
{
    mdAcpToU8(sysResolvePath(kRoots[i]), out, n);
}

/* The first mods root that exists (or can be made) and takes a file. */
static int mdPickRoot(char *out, size_t n, int *idx)
{
    for (int i = 0; i < 3; i++) {
        char r[MD_PATH], probe[MD_PATH];
        mdRootPath(i, r, sizeof(r));
        if (mdStat(r) == MD_NONE)
            mdMkdir(r);
        if (mdStat(r) != MD_ISDIR)
            continue;
        if (!mdJoin(probe, sizeof(probe), r, ".moddrop-probe"))
            continue;
        FILE *f = mdFopen(probe, "wb");
        if (!f)
            continue;
        fclose(f);
        mdUnlink(probe);
        snprintf(out, n, "%s", r);
        *idx = i;
        return 1;
    }
    return 0;
}

struct mdClashCtx {
    const char *stem;
    char hit[MD_PATH];
};

/* An entry clashes when its mod name (folder name, or an importable file's
 * stem) equals ours, case-insensitively: both would import to one folder. */
static int mdClashEntry(void *vctx, const char *dir, const char *name)
{
    struct mdClashCtx *c = (struct mdClashCtx *)vctx;
    char p[MD_PATH], stem[MD_NAME];
    if (!mdJoin(p, sizeof(p), dir, name))
        return 1;
    int isFile = mdIsImportable(name) && mdStat(p) == MD_ISFILE;
    mdStem(name, isFile, stem, sizeof(stem));
    if (!SDL_strcasecmp(stem, c->stem)) {
        snprintf(c->hit, sizeof(c->hit), "%s", p);
        return 0;
    }
    return 1;
}

static int mdClash(const char *stem, char *hit, size_t n)
{
    for (int i = 0; i < 3; i++) {
        char r[MD_PATH];
        mdRootPath(i, r, sizeof(r));
        struct mdClashCtx c;
        c.stem = stem;
        c.hit[0] = 0;
        if (mdStat(r) == MD_ISDIR && !mdForEach(r, mdClashEntry, &c) && c.hit[0]) {
            snprintf(hit, n, "%s", c.hit);
            return 1;
        }
    }
    return 0;
}

/* 1 = copied into j->root (j filled), 0 = refused (logged + noticed). */
static int mdIntake(const char *in, struct mdJob *j)
{
    char why[200] = "", hit[MD_PATH];
    const char *shown = mdBaseName(in), *brief = "";
    /* The root is picked before classifying (not after, as it used to be): an archive (D1049) needs a
     * writable root to stage its extraction in before anything about its contents is known. */
    if (!mdPickRoot(j->root, sizeof(j->root), &j->rootIdx)) {
        sysLogPrintf(LOG_ERROR, "moddrop: '%s' refused: no mods folder is writable "
                     "(tried $S/mods, $E/mods, ./mods)", in);
        mdNotice(8000, "No writable mods folder");
        return 0;
    }
    if (!mdClassify(in, j->root, j, why, sizeof(why), &brief)) {
        sysLogPrintf(LOG_WARNING, "moddrop: '%s' refused: %s", in, why);
        mdNotice(8000, "%s: %.40s", brief, shown);
        return 0;
    }
    if (mdClash(j->stem, hit, sizeof(hit))) {
        sysLogPrintf(LOG_WARNING, "moddrop: '%s' refused: a mod named '%s' already exists "
                     "(%s); nothing was overwritten (delete or rename it first)", in, j->stem, hit);
        mdNotice(8000, "Mod '%.32s' already exists", j->stem);
        if (j->archTmp[0])
            mdRemoveTree(j->archTmp);
        return 0;
    }
    char tmp[MD_PATH], dst[MD_PATH];
    if (snprintf(tmp, sizeof(tmp), "%s/.moddrop-tmp-%s", j->root, j->name) >= (int)sizeof(tmp) ||
            !mdJoin(dst, sizeof(dst), j->root, j->name)) {
        sysLogPrintf(LOG_ERROR, "moddrop: '%s' refused: the mods folder path is too long", in);
        mdNotice(8000, "Mod path too long");
        if (j->archTmp[0])
            mdRemoveTree(j->archTmp);
        return 0;
    }
    mdRemoveTree(tmp);   /* our own leftover from an interrupted copy */
    int ok;
    struct mdTreeCtx c;
    memset(&c, 0, sizeof(c));
    if (j->kind == MDK_FOLDER) {
        ok = mdCopyTree(j->src, tmp, 0, &c);
    } else {
        ok = mdCopyFile(j->src, tmp);
        c.files = ok;
        if (!ok)
            snprintf(c.err, sizeof(c.err), "cannot copy the file");
    }
    if (ok && !mdRename(tmp, dst)) {
        ok = 0;
        snprintf(c.err, sizeof(c.err), "cannot rename the copy into place");
    }
    if (j->archTmp[0])
        mdRemoveTree(j->archTmp);   /* the archive's extraction staging folder: done with it either way */
    if (!ok) {
        mdRemoveTree(tmp);
        sysLogPrintf(LOG_ERROR, "moddrop: '%s' not added: %s", in, c.err);
        mdNotice(8000, "Mod '%.32s' not added: copy failed", j->stem);
        return 0;
    }
    sysLogPrintf(LOG_INFO, "moddrop: copied '%s' to %s (%s, %d file%s)", j->src, dst,
                 j->kind == MDK_FOLDER ? "prepared mod folder" : "patch/ROM to import",
                 c.files, c.files == 1 ? "" : "s");
    return 1;
}

/* Reads <root>/<stem>/IMPORT.txt after the scan: 1 imported, 0 failed with
 * an error line (in err), -1 nothing stamped (no converter / no base ROM:
 * the boot scan retries it next launch). */
static int mdImportResult(const struct mdJob *j, char *err, size_t n)
{
    char p[MD_PATH];
    if (snprintf(p, sizeof(p), "%s/%s/IMPORT.txt", j->root, j->stem) >= (int)sizeof(p))
        return -1;
    FILE *f = mdFopen(p, "rb");
    if (!f)
        return -1;
    char line[512];
    int failed = 0;
    err[0] = 0;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "error:", 6)) {
            const char *e = line + 6;
            while (*e == ' ')
                e++;
            snprintf(err, n, "%s", e);
            for (size_t l = strlen(err); l && (err[l - 1] == '\n' || err[l - 1] == '\r'); l--)
                err[l - 1] = 0;
            failed = 1;
        }
    }
    fclose(f);
    if (failed)
        return 0;
    if (snprintf(p, sizeof(p), "%s/%s/.import/mod.json", j->root, j->stem) >= (int)sizeof(p) ||
            mdStat(p) != MD_ISFILE) {
        snprintf(err, n, "the import wrote no .import/mod.json");
        return 0;
    }
    return 1;
}

static void mdReport(const struct mdJob *j)
{
    if (j->kind == MDK_FOLDER) {
        sysLogPrintf(LOG_INFO, "moddrop: mod '%s' added; pick it in F10 > Game > Mod", j->stem);
        mdNotice(8000, "Mod '%.32s' added: pick it in F10", j->stem);
        return;
    }
    char err[512];
    int r = mdImportResult(j, err, sizeof(err));
    if (r > 0) {
        sysLogPrintf(LOG_INFO, "moddrop: mod '%s' imported; pick it in F10 > Game > Mod", j->stem);
        mdNotice(8000, "Mod '%.32s' imported: pick it in F10", j->stem);
    } else if (r == 0) {
        sysLogPrintf(LOG_ERROR, "moddrop: mod '%s' import failed: %s (see %s/%s/IMPORT.txt; "
                     "delete that folder to retry)", j->stem, err, j->root, j->stem);
        mdNotice(10000, "Mod '%.32s' import failed", j->stem);
    } else {
        sysLogPrintf(LOG_ERROR, "moddrop: mod '%s' not imported: the converter or the base ROM "
                     "is missing (see the rommod/romconvert lines above); the file stays in "
                     "the mods folder and is retried at the next launch", j->stem);
        mdNotice(10000, "Mod '%.32s' not imported: no converter", j->stem);
    }
}

/* ------------------------------------------------------------------------ */
/* Worker thread + queue.                                                   */
/* ------------------------------------------------------------------------ */

static SDL_mutex  *s_mx;
static SDL_cond   *s_cv;
static SDL_Thread *s_thr;
static char       *s_q[MD_QUEUE];
static int         s_qHead, s_qN, s_busy;   /* under s_mx */
static SDL_atomic_t s_jobsStarted, s_jobsDone;
static char        s_jobName[16][96];       /* by job number % 16, under s_mx */
static int         s_jobN;                  /* jobs taken, under s_mx */

static int mdWorker(void *unused)
{
    (void)unused;
    for (;;) {
        SDL_LockMutex(s_mx);
        while (!s_qN)
            SDL_CondWait(s_cv, s_mx);
        char *p = s_q[s_qHead];
        s_qHead = (s_qHead + 1) % MD_QUEUE;
        s_qN--;
        s_busy = 1;
        s_jobN++;
        snprintf(s_jobName[s_jobN % 16], sizeof(s_jobName[0]), "%s", mdBaseName(p));
        SDL_UnlockMutex(s_mx);
        SDL_AtomicIncRef(&s_jobsStarted);

        sysLogPrintf(LOG_INFO, "moddrop: worker (thread %lu) takes '%s'",
                     (unsigned long)SDL_ThreadID(), p);
        mdNotice(0, "Adding mod %.40s", mdBaseName(p));
        struct mdJob j;
        memset(&j, 0, sizeof(j));
        if (mdIntake(p, &j)) {
            if (j.kind == MDK_FILE) {
                mdNotice(0, "Importing mod '%.32s'", j.stem);
                sysLogPrintf(LOG_INFO, "moddrop: importing '%s' on the worker thread (%lu) "
                             "via the boot-scan path", j.stem, (unsigned long)SDL_ThreadID());
                /* Just this file, and no console window over the game.
                 * rommod opens paths through the ANSI CRT: hand it the
                 * root as sysResolvePath() spells it. */
                char native[MD_PATH];
                snprintf(native, sizeof(native), "%s", sysResolvePath(kRoots[j.rootIdx]));
                int r = rommodImportFile(native, j.name, 1);
                sysLogPrintf(LOG_INFO, "moddrop: rommodImportFile('%s') = %d", j.name, r);
            }
            mdReport(&j);
        }
        SDL_free(p);

        SDL_LockMutex(s_mx);
        s_busy = 0;
        SDL_UnlockMutex(s_mx);
        SDL_AtomicIncRef(&s_jobsDone);
    }
    return 0;
}

/* SDL_DROPTEXT: a dragged path or file:// URI (one line; no %-decoding). */
/* Idempotent; main thread only. D1046: the first SDL_CreateThread in a
 * running game held the render worker ~80 ms (one-time; later drops: none),
 * so moddropPumpTick() starts the idle worker before the first frame. */
static int mdStartWorker(void)
{
    if (s_thr)
        return 1;
    if (!s_mx)
        s_mx = SDL_CreateMutex();
    if (!s_cv)
        s_cv = SDL_CreateCond();
    if (!s_mx || !s_cv) {
        sysLogPrintf(LOG_ERROR, "moddrop: cannot create the queue: %s", SDL_GetError());
        return 0;
    }
    s_thr = SDL_CreateThread(mdWorker, "ge007-moddrop", NULL);
    if (!s_thr) {
        sysLogPrintf(LOG_ERROR, "moddrop: cannot start the import thread: %s", SDL_GetError());
        return 0;
    }
    SDL_DetachThread(s_thr);   /* lives for the process; never joined */
    return 1;
}

void moddropHandleDropText(const char *text)
{
    if (!text)
        return;
    char p[MD_PATH];
    if (!SDL_strncasecmp(text, "file://", 7))
        text += 7;
    snprintf(p, sizeof(p), "%s", text);
    for (char *c = p; *c; c++)
        if (*c == '\n' || *c == '\r') {
            *c = 0;
            break;
        }
#if defined(PLATFORM_WINDOWS)
    if (p[0] == '/' && p[1] && p[2] == ':')   /* file:///C:/... */
        memmove(p, p + 1, strlen(p));
#endif
    moddropHandleDrop(p);
}

void moddropHandleDrop(const char *path)
{
    if (!path || !path[0])
        return;
    if (!mdStartWorker())
        return;
    SDL_LockMutex(s_mx);
    if (s_qN >= MD_QUEUE) {
        SDL_UnlockMutex(s_mx);
        sysLogPrintf(LOG_WARNING, "moddrop: '%s' refused: %d drops are already waiting",
                     path, MD_QUEUE);
        mdNotice(6000, "Too many drops waiting");
        return;
    }
    int ahead = s_qN + s_busy;
    char *copy = SDL_strdup(path);
    if (!copy) {
        SDL_UnlockMutex(s_mx);
        return;
    }
    s_q[(s_qHead + s_qN) % MD_QUEUE] = copy;
    s_qN++;
    SDL_CondSignal(s_cv);
    SDL_UnlockMutex(s_mx);
    if (ahead)
        sysLogPrintf(LOG_INFO, "moddrop: drop received on the main thread (%lu): '%s' "
                     "(queued behind %d)", (unsigned long)SDL_ThreadID(), path, ahead);
    else
        sysLogPrintf(LOG_INFO, "moddrop: drop received on the main thread (%lu): '%s'",
                     (unsigned long)SDL_ThreadID(), path);
}

/* ------------------------------------------------------------------------ */
/* Main-loop tick: GE_MODDROP + what the main loop did during an import.    */
/* ------------------------------------------------------------------------ */

#define MD_ENV_MAX 8
#define MD_GAPS    128

void moddropPumpTick(unsigned int frame)
{
    static int parsed = 0, envN = 0;
    static char envPath[MD_ENV_MAX][MD_PATH];
    static unsigned envFrame[MD_ENV_MAX];
    static int envFired[MD_ENV_MAX];

    if (!parsed) {   /* D49: read once */
        parsed = 1;
        const char *e = SDL_getenv("GE_MODDROP");
        if (e && e[0]) {
            char buf[MD_ENV_MAX * MD_PATH];
            snprintf(buf, sizeof(buf), "%s", e);
            for (char *tok = buf; tok && *tok && envN < MD_ENV_MAX;) {
                char *bar = strchr(tok, '|');
                if (bar)
                    *bar = 0;
                char *at = strrchr(tok, '@');
                unsigned fr = 60;
                if (at && at[1] >= '0' && at[1] <= '9') {
                    fr = (unsigned)SDL_atoi(at + 1);
                    *at = 0;
                }
                if (tok[0] && strlen(tok) < MD_PATH) {
                    memcpy(envPath[envN], tok, strlen(tok) + 1);
                    envFrame[envN] = fr;
                    envFired[envN] = 0;
                    envN++;
                }
                tok = bar ? bar + 1 : NULL;
            }
            sysLogPrintf(LOG_INFO, "moddrop: GE_MODDROP armed (%d drop%s)", envN, envN == 1 ? "" : "s");
        }
        /* Drops are on by default in SDL2; say so explicitly (no event
         * arrives unless something is dropped). */
        SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
        SDL_EventState(SDL_DROPTEXT, SDL_ENABLE);
        mdStartWorker();   /* idle until a drop; see mdStartWorker() */
    }
    for (int i = 0; i < envN; i++) {
        if (envFired[i] || frame < envFrame[i])
            continue;
        envFired[i] = 1;
        SDL_Event ev;
        SDL_zero(ev);
        ev.type = SDL_DROPFILE;
        ev.drop.file = SDL_strdup(envPath[i]);   /* the pump SDL_free()s it */
        ev.drop.timestamp = SDL_GetTicks();
        if (ev.drop.file && SDL_PushEvent(&ev) == 1)
            sysLogPrintf(LOG_INFO, "moddrop: GE_MODDROP pushed a drop of '%s' at frame %u",
                         envPath[i], frame);
        else
            SDL_free(ev.drop.file);
    }

    /* Frame gaps seen from the pump: the D1046 "the game keeps running"
     * evidence, logged only around imports. */
    static unsigned lastFrame = 0;
    static Uint64 lastT = 0, gaps[MD_GAPS];
    static unsigned gapI = 0;
    static int seenStarted = 0, seenDone = 0;
    static unsigned jobFrame0 = 0;
    static Uint64 jobT0 = 0, jobMax = 0;
    const Uint64 now = SDL_GetPerformanceCounter();
    const double toMs = 1000.0 / (double)SDL_GetPerformanceFrequency();
    if (!lastT) {
        lastT = now;
        lastFrame = frame;
    }
    if (frame != lastFrame) {
        Uint64 g = now - lastT;
        gaps[gapI++ % MD_GAPS] = g;
        if (seenStarted != seenDone && g > jobMax)
            jobMax = g;
        lastT = now;
        lastFrame = frame;
    }
    int started = SDL_AtomicGet(&s_jobsStarted), done = SDL_AtomicGet(&s_jobsDone);
    /* One start and one finish per tick, in job order (a fast refusal can
     * start and finish between two ticks; it is then logged a tick late). */
    if (seenStarted < started && seenStarted == seenDone) {
        Uint64 before = 0;
        unsigned n = gapI < MD_GAPS ? gapI : MD_GAPS;
        for (unsigned k = 0; k < n; k++)
            if (gaps[k] > before)
                before = gaps[k];
        seenStarted++;
        jobFrame0 = frame;
        jobT0 = now;
        jobMax = 0;
        sysLogPrintf(LOG_INFO, "moddrop: main loop: job %d started at frame %u (longest frame "
                     "gap over the previous %u frames: %.1f ms)", seenStarted, frame, n, before * toMs);
    }
    if (seenDone < done && seenDone < seenStarted) {
        seenDone++;
        char name[96];
        SDL_LockMutex(s_mx);
        snprintf(name, sizeof(name), "%s", s_jobName[seenDone % 16]);
        SDL_UnlockMutex(s_mx);
        sysLogPrintf(LOG_INFO, "moddrop: main loop: job %d ('%s') done at frame %u; the game "
                     "ran %u frames in %.0f ms meanwhile, longest frame gap %.1f ms",
                     seenDone, name, frame, frame - jobFrame0, (now - jobT0) * toMs, jobMax * toMs);
    }
}

/* ------------------------------------------------------------------------ */
/* Boot: a drop on the exe or a shortcut.                                    */
/* ------------------------------------------------------------------------ */

static struct mdJob s_boot[MD_ENV_MAX];
static int s_bootN;

void moddropBootArgs(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!a || !a[0])
            continue;
        if (a[0] == '-') {
            if (!strcmp(a, "--mod"))
                i++;   /* its value is a mod name, not a path */
            continue;
        }
        char p[MD_PATH];
        mdAcpToU8(a, p, sizeof(p));
        if (mdStat(p) == MD_NONE) {
            sysLogPrintf(LOG_WARNING, "moddrop: argument '%s' is not a file or folder; ignored", a);
            continue;
        }
        if (s_bootN >= MD_ENV_MAX) {
            sysLogPrintf(LOG_WARNING, "moddrop: argument '%s' ignored (at most %d per launch)",
                         a, MD_ENV_MAX);
            continue;
        }
        sysLogPrintf(LOG_INFO, "moddrop: path argument '%s' (a drop on the exe): adding it "
                     "before the boot import", a);
        struct mdJob *j = &s_boot[s_bootN];
        memset(j, 0, sizeof(*j));
        if (mdIntake(p, j))
            s_bootN++;
    }
}

void moddropBootReport(void)
{
    for (int i = 0; i < s_bootN; i++)
        mdReport(&s_boot[i]);
    s_bootN = 0;
}
