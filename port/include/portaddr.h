#ifndef PORT_PORTADDR_H
#define PORT_PORTADDR_H

/* Stage B step 1 (STAGEB-ABI-DESIGN, D441 follow-on): the ONE place that
 * names the N64-DRAM arena windows. port/src/dram.c maps an 8 MB backing
 * store at BOTH views; everything that converts or range-checks an arena
 * address uses these instead of a literal, so moving the arena later (the
 * high-arena test flavour, macOS/ARM port_addr) is a change in one header.
 * Compile-time constants: no codegen change from the old literals. */
/* Each define is #ifndef-guarded so a -D on the command line can override it
 * (the D441 high-arena test flavour: GE_HIGHARENA_BASE=0x90000000 adds
 * -DPORT_DRAM_V1_BASE=0x90000000 for C, CXX and ASM). Values unchanged. */
#ifndef PORT_DRAM_V1_BASE
#define PORT_DRAM_V1_BASE  0x70000000UL  /* s32-safe "virtual" view (game RAM symbols) */
#endif
#ifndef PORT_DRAM_K0_BASE
#define PORT_DRAM_K0_BASE  0x80000000UL  /* KSEG0 mirror of V1 (same pages) */
#endif
#ifndef PORT_DRAM_SIZE
#define PORT_DRAM_SIZE     0x00800000UL  /* 8 MB, like an 8-MB-RAM N64 */
#endif

/* D573 (#108, italoarruda): plausibility check for a host pointer read out of
 * game data (sndPlaySfx's ALSound*, langGet's text bank). True only inside the
 * DRAM arena views above or the mapped cart image (ROM + model/bg sidecars,
 * port/src/romdata.c). Replaces the old absolute [64 KiB, 16 GiB) literal,
 * which goes wrong as soon as the arena moves (macOS PORT_ADDR_BASE, the D441
 * above-4-GiB tier) and which also accepted any unmapped address in between.
 * The low 64 KiB (NULL-ish) is outside every window, so it is rejected. */
#ifndef __ASSEMBLER__
#ifdef __cplusplus
extern "C" {
#endif
int portAddrIsMapped(const void *p);
#ifdef __cplusplus
}
#endif
#endif

#endif /* PORT_PORTADDR_H */
