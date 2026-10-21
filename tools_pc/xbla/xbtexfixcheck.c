/*
 * Host check for port/src/xblatexfix.c: reads raw RGBA8 pictures from
 * xbtexfixcheck.py (stdin: "w h" then w*h*4 bytes, repeated), runs
 * xbtfBleedCutout then xbtfKeyStencil (Dab's order: gebean.c:4299 at decode,
 * :4754 at bind) and writes per picture "<bled?> <keyed>" + the bytes back.
 *
 * Build (from the repo root, MSYS2 mingw64 gcc on PATH):
 *   gcc -O1 -Iport/include -o xbtexfixcheck tools_pc/xbla/xbtexfixcheck.c port/src/xblatexfix.c
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <io.h>
#include "xblatexfix.h"

int main(void)
{
    int w, h;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    while (scanf("%d %d", &w, &h) == 2) {
        size_t n = (size_t)w * h * 4;
        uint8_t *px = malloc(n);
        int keyed;
        getchar();
        if (!px || fread(px, 1, n, stdin) != n)
            return 1;
        xbtfBleedCutout(px, (uint32_t)w, (uint32_t)h);
        keyed = xbtfKeyStencil(px, w, h);
        printf("%d\n", keyed);
        fwrite(px, 1, n, stdout);
        free(px);
    }
    return 0;
}
