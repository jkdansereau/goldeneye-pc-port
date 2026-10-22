/*
 * Standalone driver for the netent delta-snapshot core (co-op netent lane).
 *
 * Build (host toolchain; -D_LANGUAGE_C=1 matches the game's port defines --
 * see CMakeLists.txt add_definitions; the repo's PR/ultratypes.h gates its
 * u8/u16/u32 typedefs on it):
 *
 *   gcc -std=gnu99 -O2 -Wall -Wextra -Werror -fno-strict-aliasing \
 *       -DPORT=1 -D_LANGUAGE_C=1 -DAVOID_UB=1 \
 *       -Iinclude -Iport/include \
 *       tools_pc/netent_test.c port/src/net/netent.c -o scratch/netent_test.exe
 *   ./scratch/netent_test.exe [seed] [nsnaps]
 *
 * NOTE: no <stdlib.h> -- the repo's include/stdlib.h stub shadows the host
 * libc header and its strtol/strtoul declarations are inside a #if 0 (fine
 * for the N64 build, unusable on host). argv is parsed by hand instead.
 * <stdio.h> falls through to the host header (the repo has no include/stdio.h).
 *
 * Runs netEntSelfTest and prints "NETENTTEST PASS ..." or "NETENTTEST FAIL
 * <reason>". Exit 0 on PASS, 1 on FAIL.
 */
#include <PR/ultratypes.h>
#include <stdio.h>
/* The self-test (netEntSelfTest + its capture ring) is compiled into netent.c
 * only when NETENT_SELFTEST is defined on the command line (see
 * scratch/compile_netent.ps1, which passes -DNETENT_SELFTEST=1 to BOTH TUs).
 * The game build does not define it, so the large self-test buffer never links
 * into the game. */
#ifndef NETENT_SELFTEST
#error "netent_test.c must be built with -DNETENT_SELFTEST=1 (the netent self-test driver)"
#endif
#include "net/netent.h"

/* decimal parse of a CLI arg; 0 on any non-digit (so a bad arg is 0, not UB) */
static u32 parse_u32(const char *s) {
    if (!s) return 0;
    u32 v = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10u + (u32)(*p - '0');
    }
    return v;
}

int main(int argc, char **argv) {
    u32 seed   = 1;
    int nsnaps = 5000;
    if (argc > 1) seed   = parse_u32(argv[1]);
    if (argc > 2) {
        u32 n = parse_u32(argv[2]);
        if (n != 0) nsnaps = (int)n; /* keep the default (5000) if the arg is 0/bad */
    }

    int applied = 0, full = 0;
    u32 bytes   = 0;
    int rc = netEntSelfTest(seed, nsnaps, &applied, &full, &bytes);

    if (rc == 0) {
        printf("NETENTTEST PASS n=%d full=%d bytes=%u\n", applied, full, (unsigned)bytes);
        return 0;
    } else {
        printf("NETENTTEST FAIL %s\n", netEntTestGetErr());
        return 1;
    }
}
