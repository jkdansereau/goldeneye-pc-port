/* Minimal PR/ultratypes shim for the standalone modpatch CLI (C2 of the
 * mod-loader plan, docs/dev/notes/MOD-LOADER-PLAN.md).
 *
 * rompatch.c (ported from the Perfect Dark PC port fork, MIT) includes
 * <PR/ultratypes.h>; the port build resolves that through its own libultra
 * shim, but a standalone tools_pc tool must not drag the port include tree
 * in. Only the integer typedefs rompatch.c actually uses are provided.
 * Never include this in the port itself.
 */
#ifndef _IN_MODPATCH_ULTRATYPES_SHIM_H
#define _IN_MODPATCH_ULTRATYPES_SHIM_H

#include <stdint.h>

typedef int8_t    s8;
typedef uint8_t   u8;
typedef int16_t   s16;
typedef uint16_t  u16;
typedef int32_t   s32;
typedef uint32_t  u32;
typedef int64_t   s64;
typedef uint64_t  u64;
typedef float     f32;
typedef double    f64;

#endif
