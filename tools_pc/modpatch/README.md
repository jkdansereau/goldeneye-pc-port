# modpatch — ROM patch decoder CLI (mod-loader plan, C2)

Standalone tool: apply a console-mod ROM patch (xdelta/VCDIFF, BPS, or IPS)
to a base N64 ROM and write the patched ROM. See
`docs/dev/notes/MOD-LOADER-PLAN.md` §2 (C2) for context.

- `rompatch.c` / `rompatch.h` — **MIT, Copyright (c) 2022 Ryan Dwyer**, from
  the Perfect Dark PC port fork (perfect-dark-dabs-mod). Copied verbatim
  except the include-resolution note; the `<PR/ultratypes.h>` include
  resolves through the local shim in `PR/` (this tool must not drag the
  port's include tree in).
- `modpatch.c` — CLI front end.
- `build.sh` — MSYS2 MINGW64 build (needs zlib on the mingw path).

## Usage

```
modpatch.exe <base.rom> <patch.(xdelta|vcdiff|bps|ips)> <out.rom>
```

Exit 0 on success (prints format + output size), 1 with the decoder's
reason on failure. The decoder verifies per-window adler32 (VCDIFF); a
mismatched base ROM fails loudly rather than producing a corrupt ROM.

## Verified (2026-09-27, against the stock NTSC ROM)

| patch | output size | check |
|---|---|---|
| Random Eye v1.1 | 12,582,912 B (in-place) | 1172 data segment inflates (248,832 B), matches D328 |
| Goldfinger 64 v1.0 | 25,165,824 B (expanded) | 1172 data segment inflates (247,120 B), matches D328 |

Owed: none — byte-identity vs the reference `xdelta3` binary (installed in
WSL Ubuntu 24.04, `apt install xdelta3`) passed on both patches
2026-09-27:

| patch | xdelta3 md5 | modpatch md5 |
|---|---|---|
| Random Eye v1.1 | `fa16ae7b…272683` | identical (`cmp`) |
| Goldfinger 64 v1.0 | `a56b15fa…a3c1` | identical (`cmp`) |
