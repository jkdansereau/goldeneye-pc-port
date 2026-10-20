/*
 * Host memory for runtime-built GBI data (XBLA HD props): stand-in tiles,
 * vertices, display lists. Their addresses go into GBI words, and fast3d's
 * seg_addr() passes a pointer through untouched only at or above 4 GiB --
 * below that it is read as an N64 address. The port reserves only parts of
 * the low 4 GiB (DRAM, cart, stacks), so plain malloc() can land below it
 * (a stand-in at 0x71482268 crashed the importer). One bump arena, mapped
 * at a fixed high hint, never freed (built once per model, kept across
 * levels like Dab's beanBuilt).
 */
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define ARENA_SIZE ((size_t)256 << 20)

static uint8_t *s_base;
static size_t s_used;

static uint8_t *arenaMap(void)
{
    /* hints from 64 GiB up; the first free one wins */
    uintptr_t hint;
    for (hint = (uintptr_t)64 << 30; hint < ((uintptr_t)1 << 46); hint += (uintptr_t)64 << 30) {
#if defined(_WIN32)
        void *p = VirtualAlloc((LPVOID)hint, ARENA_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p)
            return (uint8_t *)p;
#else
        void *p = mmap((void *)hint, ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            if ((uintptr_t)p >= ((uintptr_t)1 << 32))
                return (uint8_t *)p;
            munmap(p, ARENA_SIZE);
        }
#endif
    }
    return NULL;
}

/* Zeroed, 16-byte aligned, >= 4 GiB; NULL when the arena is full/unmapped. */
void *xblaArenaAlloc(size_t n)
{
    void *p;
    if (!s_base && !(s_base = arenaMap()))
        return NULL;
    n = (n + 15) & ~(size_t)15;
    if (n > ARENA_SIZE - s_used)
        return NULL;
    p = s_base + s_used;
    s_used += n;
    return p;   /* fresh pages are zero; never reused */
}
