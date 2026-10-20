/*
 * PC-port replacement for src/game/decompress.c + src/game/zlib.c, which are
 * EXCLUDED from the build (see CMakeLists.txt and docs/internals.md §F D32).
 *
 * GE's RZ files are: a 2-byte header (0x11 0x72) followed by a raw deflate
 * stream that ends with an end-of-block marker. The original decompressdata()
 * skipped the 2-byte header and ran a hand-rolled gzip-1.2.4 inflate whose
 * Huffman tables were built contiguously into a caller-supplied fixed buffer of
 * `struct huft`. That struct is 8 bytes on MIPS (the union holds a 32-bit
 * pointer) but 16 bytes on x86-64 (the union holds a 64-bit pointer), so on a
 * 64-bit host the tables overflow load_resource's `u8 buffer[0x2100]` and clobber
 * the caller's return address -> SIGSEGV in langInit()'s first file load.
 *
 * Backing decompressdata() with real zlib removes the fixed-buffer assumption
 * entirely: zlib allocates and manages its own table memory. This mirrors the
 * Perfect Dark port, which swaps its assembly rzip for a real-zlib-backed
 * rzip_c.c. The only externally-referenced symbols from the two excluded files
 * are decompressdata() and rzipGetSomething(); both are defined here.
 */

#include <ultra64.h>
#include "realzlib.h"   // host zlib by absolute path (CMake-generated)
#include "system.h"     // D1045: sysLogPrintf

struct huft;            // opaque; only used as a pointer parameter

/* Input position just past the last consumed compressed byte, set by the most
 * recent decompressdata(). image.c uses it to locate the next texture section. */
static u8 *s_rz_nextin = NULL;

/* D1045: the last cart DMA, when it read one of a mod's own files (libultra.c
 * reports every read; rommodServesCartAddr decides). The game's file loader
 * DMAs a compressed file to the END of its buffer and inflates it in place
 * towards the start (ob.c load_resource), so the output of that file may not
 * run past the end of the compressed copy, which is the buffer's end. Vanilla
 * files never set this, so their decompression is unchanged.
 * Thread-local: osPiStartDma is serviced inline on the calling thread, and
 * the audio thread DMAs too (audi.c); a shared note would let an audio read
 * between a file's DMA and its inflate clear the bound. The file DMA and its
 * decompressdata() always run on the same (game) thread. */
static _Thread_local u8 *s_modDmaDst = NULL;
static _Thread_local u32 s_modDmaSize = 0;

void rzNoteDma(void *dst, u32 size, int isModFile)
{
    s_modDmaDst = isModFile ? (u8 *)dst : NULL;
    s_modDmaSize = isModFile ? size : 0;
}

u32 decompressdata(u8 *src, u8 *dst, struct huft *huffman_table)
{
    (void)huffman_table;   // real zlib allocates its own tables; arg ignored

    z_stream strm = {0};
    /* D1045: the in-place bound for a mod file (see s_modDmaDst). */
    u32 limit = 0;
    if (s_modDmaDst && src == s_modDmaDst && dst <= src && s_modDmaSize >= 2)
        limit = (u32)((src + ((s_modDmaSize + 7) & ~7u)) - dst);
    const u32 modInLen = limit ? s_modDmaSize - 2 : 0;
    s_modDmaDst = NULL;

    /* Raw deflate: windowBits=-15 tells zlib to expect no zlib/gzip wrapper. */
    if (inflateInit2(&strm, -15) != Z_OK) {
        return 0;
    }

    /* Skip the 2-byte RZ header; the deflate stream starts at src+2. The
     * compressed size is not in the header, so bound avail_in generously —
     * inflate stops at the end-of-block marker regardless, and src points into
     * mapped DRAM (the mempool), so a short over-read is harmless and never
     * reached for valid data. A mod file's compressed size is known (its DMA
     * size), so it gets exactly that (D1045). */
    strm.next_in  = src + 2;
    strm.avail_in = limit ? modInLen : 0x400000;   /* 4 MiB ceiling, far above any single RZ file */

    u32 produced = 0;
    int ret;
    do {
        u32 room = 0x400000;   /* caller sized dst for the full output (as on N64) */
        if (limit && limit - produced < room)
            room = limit - produced;
        if (limit && room == 0) {
            sysLogPrintf(LOG_ERROR, "rzdecomp: a mod file inflates past its 0x%X-byte buffer; "
                         "output stopped (D1045)", limit);
            break;
        }
        strm.next_out  = dst + produced;
        strm.avail_out = room;
        ret = inflate(&strm, Z_FINISH);
        produced = strm.total_out;
        /* With Z_FINISH a full output buffer is Z_BUF_ERROR; only the bounded
         * mod path refills it (the vanilla loop is unchanged). */
    } while (ret == Z_OK ||
             (limit && ret == Z_BUF_ERROR && strm.avail_out == 0 && strm.avail_in));

    if (limit && ret != Z_STREAM_END && produced < limit)
        sysLogPrintf(LOG_ERROR, "rzdecomp: a mod file's compressed stream is corrupt or "
                     "truncated (zlib %d after 0x%X bytes; D1045)", ret, produced);

    s_rz_nextin = strm.next_in;   /* just past the compressed data */
    inflateEnd(&strm);
    return produced;
}

/* D1045: rommod's load-time check of a mod's RZ file. 1 when buf[0..len)
 * holds the 0x11 0x72 header and a raw deflate stream that ends inside the
 * buffer and inflates to at most maxOut bytes; *outSize = that size. */
int rzCheckStream(const u8 *buf, u32 len, u32 maxOut, u32 *outSize, const char **why)
{
    static u8 scratch[0x10000];
    z_stream strm = {0};
    int ret;

    *why = "";
    if (len < 3 || buf[0] != 0x11 || buf[1] != 0x72) {
        *why = "has no RZ header";
        return 0;
    }
    if (inflateInit2(&strm, -15) != Z_OK) {
        *why = "could not be checked (zlib init)";
        return 0;
    }
    strm.next_in = (Bytef *)(buf + 2);
    strm.avail_in = len - 2;
    do {
        strm.next_out = scratch;
        strm.avail_out = sizeof(scratch);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (strm.total_out > maxOut) {
            *why = "inflates past the size limit";
            inflateEnd(&strm);
            return 0;
        }
    } while (ret == Z_OK && (strm.avail_in || strm.avail_out == 0));
    *outSize = (u32)strm.total_out;
    inflateEnd(&strm);
    if (ret == Z_STREAM_END)
        return 1;
    *why = ret == Z_DATA_ERROR ? "is corrupt" : "ends early (truncated)";
    return 0;
}

/* D1050: like rzCheckStream, but keeps the decompressed bytes (written to
 * `out`, a caller-supplied buffer of outCap bytes) instead of discarding
 * them into a throwaway scratch buffer. Used by port/src/modvalidate.c,
 * which needs the actual content of a mod's (or the vanilla) language
 * bank, not just whether it inflates and how big it is. Same semantics and
 * *why strings as rzCheckStream otherwise; an output that would run past
 * outCap fails the same way a stream past maxOut does there. */
int rzInflateToBuffer(const u8 *buf, u32 len, u8 *out, u32 outCap,
                       u32 *outSize, const char **why)
{
    z_stream strm = {0};
    int ret;

    *why = "";
    if (len < 3 || buf[0] != 0x11 || buf[1] != 0x72) {
        *why = "has no RZ header";
        return 0;
    }
    if (inflateInit2(&strm, -15) != Z_OK) {
        *why = "could not be checked (zlib init)";
        return 0;
    }
    strm.next_in = (Bytef *)(buf + 2);
    strm.avail_in = len - 2;
    strm.next_out = out;
    strm.avail_out = outCap;
    do {
        ret = inflate(&strm, Z_NO_FLUSH);
        if (strm.total_out > outCap) {
            *why = "inflates past the size limit";
            inflateEnd(&strm);
            return 0;
        }
    } while (ret == Z_OK && strm.avail_in && strm.avail_out);
    *outSize = (u32)strm.total_out;
    inflateEnd(&strm);
    if (ret == Z_STREAM_END)
        return 1;
    if (ret == Z_BUF_ERROR && strm.avail_out == 0) {
        *why = "inflates past the size limit";
        return 0;
    }
    *why = ret == Z_DATA_ERROR ? "is corrupt" : "ends early (truncated)";
    return 0;
}

u8 *rzipGetSomething(void)
{
    /* D588: return the live cursor at full pointer width (see the header
     * guard). The pre-#95 (s32)(uintptr_t) truncation fed the #95
     * portN64ToHost() re-base in texSetBitstring and mis-mapped on
     * native pointers in the D131 image-relative range. */
    return s_rz_nextin;
}
