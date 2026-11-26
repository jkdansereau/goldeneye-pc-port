---
title: Fidelity status
description: How closely the GoldenEye 007 PC port follows the original N64 game — unchanged decompiled logic, region builds that mirror the N64 Makefile, and the narrow, documented exceptions.
date: '2026-10-05'
modified_time: '2026-11-26'
---

# Fidelity status

This page describes how closely the port follows the original Nintendo 64
game's logic. The engineering record for each point is in the
[finding log](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/findings.md).

## The rule

The decompiled game logic in `src/` is the reference and is not changed.
Hardware dependencies (graphics, audio, input, timers, storage) are replaced
in the separate `port/` layer instead. Every exception inside `src/` is gated
behind `#ifdef PORT` and documented, and falls into one of these categories:

- **64-bit layout corrections.** The original code assumes 32-bit pointers.
  Where a struct or serialized record would be misread on a 64-bit host, the
  field is stored or read at its original width. These changes preserve
  behavior exactly.
- **Timing corrections.** On the N64 the game drew a frame every two or
  three ticks; the port draws every tick. A small number of per-frame
  routines that ran too fast as a result (for example sniper zoom and turret
  fire) are corrected to match N64 behavior.
- **Capacity increases** for mod support, such as table sizes, where vanilla
  behavior is provably identical without a mod.
- **Optional features** such as *All unlocked*, *Skip intro* and the
  gameplay settings added in v0.7.0. All are off by default, and the
  *Original N64* preset forces them off.

## What was checked

- **Region builds.** The compiler macro sets for the US, PAL and Japanese
  builds match the original N64 Makefile exactly (re-checked 2026-11-26).
- **Library classification.** Which original libultra files are compiled and
  which are replaced by PC shims matches the project's ground-truth manifest,
  with no gaps or duplicates (last re-checked 2026-10-05).
- **Random number generator.** `port/src/random.c` is a direct port of the
  N64 assembly routine.
- **Game-logic audit.** The full audit of `src/` changes was performed on
  2026-09-15. Later changes are each tied to a finding-log entry.

## A corrected claim

Before v0.3.0, the random number generator was described as a bit-exact port
of the N64 routine, but a shift helper did not match the MIPS64 instruction
semantics it was meant to reproduce. The discrepancy was confirmed by tracing
the original assembly against the C code, logged as finding D284, and fixed
before v0.3.0. Because random output changed from the first draw, saves made
with earlier builds no longer validated; v0.3.0 migrated them automatically.
It is recorded here so the earlier claim does not stand uncorrected.
