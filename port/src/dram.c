/*
 * dram.c — a slice of N64 "DRAM" in host memory, mapped twice.
 *
 * GE's game code mixes two address conventions that cannot both hold on an
 * x64 host with a single mapping:
 *
 *   1. Pointers that pass through s32 (e.g. mempCheckMemflagTokens(s32, s32)
 *      in src/memp.c). Any address with bit 31 set sign-extends to an
 *      invalid 0xffffffffXXXXXXXX pointer when stored back into a u8*.
 *      => the game's working RAM must live BELOW 0x80000000.
 *
 *   2. "Physical" addresses that the game ORs with 0x80000000 to make them
 *      dereferenceable (e.g. `texnum = *((u16 *)(temp.word | 0x80000000))`
 *      in src/game/bg.c, where temp.word is a GBI w1 value produced by
 *      OS_K0_TO_PHYSICAL). => a KSEG0 view at 0x80000000 must exist and
 *      mirror the working RAM.
 *
 * The port therefore maps ONE 8 MB section at two addresses:
 *
 *   V1 @ 0x70000000  "virtual" view — s32-safe; ALL game RAM symbols live
 *                     here (cfb_16, _bssSegmentEnd/mempool start, tlbBlock/
 *                     mempool end). Mempool pointers etc. are 0x70xxxxxx:
 *                     positive as s32, safe through every 32-bit path.
 *   V2 @ 0x80000000  KSEG0 view — byte-identical mirror of V1 (same section
 *                     backing), for code that rebuilds pointers with
 *                     `offset | 0x80000000`.
 *
 * The port-side header shims (port/shim/PR/R4300.h, port/shim/PR/os.h) make
 * the conversion macros consistent with this layout:
 *   PHYS_TO_K0(x)         = x                          (identity)
 *   OS_K0_TO_PHYSICAL(x)  = (u32)((char*)x - V1_BASE)  (small offset)
 * so GBI w1 words carry small offsets that fast3d's seg_addr() resolves by
 * adding 0x80000000 (landing in V2, same data), and osVirtualToPhysical(x)
 * stays the identity (V1 addresses are already live host pointers < 4 GB).
 *
 * Layout (NTSC US .stacks sits at 0x803AB400, MAPPING_TABLE_COUNT=93 pages,
 * so the N64 tlb block is 0x803AB400 - 93*0x2000 = 0x802F4400 — kept as the
 * mempool end for fidelity):
 *
 *   +0x000000  cfb_16            (2 x 320x240x2 = 0x4B000, from src/cfb.c)
 *   +0x050000  _bssSegmentEnd    -> mempool start (boss.c:217)
 *   ...            game heap (mempools / dyn / audio buffers)
 *   +0x2F4400  tlb block         -> mempool end (tlbmanageGetTlbAllocatedBlock)
 *   ...            free
 *   +0x700000  dyn vertex pool (D500, 2 x 384 KB)
 *   +0x800000  end of the console-faithful layout
 *   +0xF00000  GE_BIGDRAM: heap end + dyn vertex pool instead (portBigDram)
 *   +0xFFFD30  animations_frame_buffer (0x2D0, D59; dram_syms.S absolute sym)
 *  +0x1000000  end of region (16 MB mapped; pages commit on first touch)
 */

/* D982: memfd_create() is a GNU extension: <sys/mman.h> declares it only
 * under _GNU_SOURCE, which must come before the first system header (the old
 * define sat after platform.h, which already pulls system headers in). Kept
 * file-local, because a global -D_GNU_SOURCE breaks libultra.c (cpu_set_t). */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "platform.h"
#include "system.h"
#include "portaddr.h"
#include "xbla.h"
#include <stdlib.h>

#if defined(PLATFORM_WINDOWS)
#include <windows.h>
#else
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define DRAM_V1_BASE   PORT_DRAM_V1_BASE /* s32-safe "virtual" view (portaddr.h) */
#define DRAM_K0_BASE   PORT_DRAM_K0_BASE /* KSEG0 mirror view (portaddr.h) */
#define DRAM_SIZE      PORT_DRAM_SIZE    /* 8 MB (portaddr.h) */

int portBigDram(void)
{
    static int big = -1;
    if (big < 0) {
        /* GE_BIGDRAM overrides ("0" off); else the XBLA HD setting decides
         * (xblaHdOn: Mod.XblaHd and a dump; configLoad + xblaInit run first). */
        const char *e = getenv("GE_BIGDRAM");
        big = (e && *e) ? (*e != '0') : xblaHdOn();
        if (big) sysLogPrintf(LOG_INFO, "dram: big layout (%s) - heap end + vtx pool at +0x%lx (stage bank +8 MB)",
                              (e && *e) ? "GE_BIGDRAM" : "XBLA HD", (unsigned long)PORT_DRAM_BIG_TOP);
    }
    return big;
}

void *dramReserve(void)
{
#if defined(PLATFORM_WINDOWS)
    /* One anonymous section, two views at fixed addresses. */
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = FALSE;

    HANDLE hSec = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE,
                                     (DWORD)((unsigned long long)DRAM_SIZE >> 32),
                                     (DWORD)(DRAM_SIZE & 0xFFFFFFFF), NULL);
    if (!hSec) {
        sysFatalError("dram: CreateFileMapping failed (%lu)", GetLastError());
    }

    void *v1 = MapViewOfFileEx(hSec, FILE_MAP_ALL_ACCESS, 0, 0, DRAM_SIZE,
                               (void *)DRAM_V1_BASE);
    if (v1 != (void *)DRAM_V1_BASE) {
        sysFatalError("dram: could not map DRAM at %p (err %lu)",
                      (void *)DRAM_V1_BASE, GetLastError());
    }

    void *v2 = MapViewOfFileEx(hSec, FILE_MAP_ALL_ACCESS, 0, 0, DRAM_SIZE,
                               (void *)DRAM_K0_BASE);
    if (v2 != (void *)DRAM_K0_BASE) {
        sysFatalError("dram: could not map KSEG0 mirror at %p (err %lu)",
                      (void *)DRAM_K0_BASE, GetLastError());
    }

    /* Sanity: the views must alias the same backing store. */
    ((volatile char *)v1)[0] = 0x5A;
    if (((volatile char *)v2)[0] != 0x5A) {
        sysFatalError("dram: V1/V2 views do not share a backing store");
    }
    ((volatile char *)v1)[0] = 0;

    CloseHandle(hSec);
    return v1;
#else
    /* One shared file descriptor + two MAP_SHARED mmaps = one backing store,
     * two views. Linux can keep it fully anonymous with memfd; Darwin uses a
     * POSIX shared-memory object and unlinks its name immediately. */
#if defined(PLATFORM_MACOS)
    char shmName[64];
    snprintf(shmName, sizeof(shmName), "/ge007_dram_%ld", (long)getpid());
    int fd = shm_open(shmName, O_RDWR | O_CREAT, 0600);
    if (fd >= 0)
        shm_unlink(shmName);
#else
    int fd = memfd_create("ge007_dram", 0);
#endif
    if (fd < 0) {
        sysFatalError("dram: could not create shared backing store");
    }
    if (ftruncate(fd, DRAM_SIZE) != 0) {
        sysFatalError("dram: ftruncate failed");
    }

    void *v1 = mmap((void *)DRAM_V1_BASE, DRAM_SIZE, PROT_READ | PROT_WRITE,
                    MAP_SHARED | MAP_FIXED, fd, 0);
    if (v1 == MAP_FAILED || v1 != (void *)DRAM_V1_BASE) {
        sysFatalError("dram: could not map DRAM at %p", (void *)DRAM_V1_BASE);
    }

    void *v2 = mmap((void *)DRAM_K0_BASE, DRAM_SIZE, PROT_READ | PROT_WRITE,
                    MAP_SHARED | MAP_FIXED, fd, 0);
    if (v2 == MAP_FAILED || v2 != (void *)DRAM_K0_BASE) {
        sysFatalError("dram: could not map KSEG0 mirror at %p",
                      (void *)DRAM_K0_BASE);
    }

    ((volatile char *)v1)[0] = 0x5A;
    if (((volatile char *)v2)[0] != 0x5A) {
        sysFatalError("dram: V1/V2 views do not share a backing store");
    }
    ((volatile char *)v1)[0] = 0;

    close(fd);
    return v1;
#endif
}
