/*
 * XBLA picture fixes shared by every picture path: Dab's cut-out bleed and
 * lettering key.  Faithful copy of perfect-dark-dabs-mod's port/src/gebean.c
 * (MIT, Dab) beanBleedCutout() :4068 and beanKeyStencil() :4553, constants
 * his.  Oracle: tools_pc/xbla/xbtexfixcheck.py (against xbla_rooms/texfix.py).
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "xblatexfix.h"

/* The N64 include/stdlib.h shadows the host one here (see pngread.c). */
extern void *malloc(size_t size);
extern void *calloc(size_t n, size_t size);
extern void free(void *ptr);

#define STENCIL_DARK 48   /* a texel darker than this (mean of r, g, b) is background */

/* == gebean.c:4068 beanBleedCutout */
void xbtfBleedCutout(uint8_t *rgba, uint32_t w, uint32_t h)
{
    const uint32_t n = w * h;
    uint32_t *queue;
    uint8_t *filled;
    uint32_t head = 0, tail = 0, i;
    int32_t clear = 0;

    for (i = 0; i < n; i++) {
        const uint8_t a = rgba[i * 4 + 3];
        if (a != 0 && a != 0xff)
            return;
        clear |= a == 0;
    }
    /* his `clear == n` test is on a 0/1 flag; an all-clear picture just
     * queues nothing below, so the result is the same */
    if (!clear || clear == (int32_t)n)
        return;

    queue = (uint32_t *)malloc(n * sizeof(*queue));
    filled = (uint8_t *)malloc(n);
    if (!queue || !filled) {
        free(queue);
        free(filled);
        return;
    }
    for (i = 0; i < n; i++) {
        filled[i] = rgba[i * 4 + 3] != 0;
        if (filled[i])
            queue[tail++] = i;
    }

    /* outward from the solid texels, a ring at a time; the picture repeats */
    while (head < tail) {
        const uint32_t j0 = queue[head++];
        const uint32_t x = j0 % w, y = j0 / w;
        const uint32_t nb[4] = {
            y * w + (x + 1) % w, y * w + (x + w - 1) % w,
            ((y + 1) % h) * w + x, ((y + h - 1) % h) * w + x,
        };
        int k;
        for (k = 0; k < 4; k++) {
            const uint32_t j = nb[k];
            if (!filled[j]) {
                filled[j] = 1;
                rgba[j * 4 + 0] = rgba[j0 * 4 + 0];
                rgba[j * 4 + 1] = rgba[j0 * 4 + 1];
                rgba[j * 4 + 2] = rgba[j0 * 4 + 2];
                queue[tail++] = j;
            }
        }
    }
    free(queue);
    free(filled);
}

/* == gebean.c:4553 beanKeyStencil */
int xbtfKeyStencil(uint8_t *rgba, int32_t w, int32_t h)
{
    const int32_t n = w * h;
    int32_t dark = 0, mid = 0, bright = 0, edge = 0, edgedark = 0;
    uint32_t satsum = 0;
    int32_t grey, sign, rows, cols, i, pass;
    uint8_t *clear;

    if (!rgba || w < 8 || h < 8)
        return 0;

    for (i = 0; i < n; i++) {
        const uint8_t *p = rgba + i * 4;
        const int32_t lum = (p[0] + p[1] + p[2]) / 3;
        const int32_t hi = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
        const int32_t lo = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
        const int32_t x = i % w, y = i / w;

        if (p[3] < 0xf0)
            return 0;
        if (lum < STENCIL_DARK) {
            dark++;
        } else if (lum < 120) {
            mid++;
        } else {
            bright++;
            satsum += hi - lo;
        }
        if (x == 0 || y == 0 || x == w - 1 || y == h - 1) {
            edge++;
            edgedark += lum < STENCIL_DARK;
        }
    }

    if (dark * 4 < n || dark * 100 > n * 95 || bright * 20 < n)
        return 0;

    /* stripes and checks: few different rows, or few different columns, of
     * black and not black */
    rows = cols = 0;
    for (pass = 0; pass < 2; pass++) {
        const int32_t len = pass ? h : w;   /* along a column : along a row */
        const int32_t num = pass ? w : h;
        int32_t distinct = 0, a, b;

        for (a = 0; a < num && distinct <= 4; a++) {
            int32_t same = 0;
            for (b = 0; b < a && !same; b++) {
                int32_t k;
                for (k = 0; k < len; k++) {
                    const uint8_t *pa = rgba + (pass ? k * w + a : a * w + k) * 4;
                    const uint8_t *pb = rgba + (pass ? k * w + b : b * w + k) * 4;
                    if (((pa[0] + pa[1] + pa[2]) / 3 < STENCIL_DARK) != ((pb[0] + pb[1] + pb[2]) / 3 < STENCIL_DARK))
                        break;
                }
                same = k == len;
            }
            distinct += !same;
        }
        if (pass)
            cols = distinct;
        else
            rows = distinct;
    }
    if (rows <= 4 || cols <= 4)
        return 0;

    grey = satsum / (uint32_t)bright < 24 && mid * 10 < n && edgedark * 10 >= edge * 3;
    sign = !grey && satsum / (uint32_t)bright >= 40 && edgedark * 10 >= edge * 9;
    if (!grey && !sign)
        return 0;

    clear = (uint8_t *)calloc(n, 1);
    if (!clear)
        return 0;

    if (grey) {
        for (i = 0; i < n; i++) {
            const uint8_t *p = rgba + i * 4;
            clear[i] = (p[0] + p[1] + p[2]) / 3 < STENCIL_DARK;
        }
    } else {
        /* flood the black in from the edge */
        int32_t *stack = (int32_t *)malloc(sizeof(int32_t) * n);
        int32_t sp = 0;

        if (!stack) {
            free(clear);
            return 0;
        }
        for (i = 0; i < n; i++) {
            const int32_t x = i % w, y = i / w;
            const uint8_t *p = rgba + i * 4;
            if ((x == 0 || y == 0 || x == w - 1 || y == h - 1) && (p[0] + p[1] + p[2]) / 3 < STENCIL_DARK) {
                clear[i] = 1;
                stack[sp++] = i;
            }
        }
        while (sp > 0) {
            const int32_t j = stack[--sp];
            const int32_t x = j % w, y = j / w;
            const int32_t next[4] = { x > 0 ? j - 1 : -1, x < w - 1 ? j + 1 : -1, y > 0 ? j - w : -1, y < h - 1 ? j + w : -1 };
            int32_t k;
            for (k = 0; k < 4; k++) {
                if (next[k] >= 0 && !clear[next[k]]) {
                    const uint8_t *p = rgba + next[k] * 4;
                    if ((p[0] + p[1] + p[2]) / 3 < STENCIL_DARK) {
                        clear[next[k]] = 1;
                        stack[sp++] = next[k];
                    }
                }
            }
        }
        free(stack);
    }

    for (i = 0; i < n; i++) {
        if (clear[i]) {
            uint8_t *p = rgba + i * 4;
            p[3] = (uint8_t)((p[0] + p[1] + p[2]) / 3 * 255 / STENCIL_DARK);
        }
    }
    free(clear);
    return 1;
}
