---
title: Security status
description: What a GoldenEye 007 PC port release contains and does on your machine — no network access unless the update check is enabled, no telemetry, no ROM or game assets.
date: '2026-10-05'
modified_time: '2026-11-26'
---

# Security status

This page describes what a release contains and what it does on your
machine. It reflects v0.7.0. The engineering record for each point is in the
[finding log](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/findings.md).

## Package contents

Each release archive contains only:

- the game executables (US, PAL and Japanese builds);
- runtime libraries: SDL2 and zlib, plus the MinGW runtime on Windows and
  SDL3 and the GCC C++ runtime on macOS;
- the asset conversion tool (`prepare-assets/`), which reads your ROM on
  first launch, with its Python source;
- a README and the license texts for everything above.

The packaging scripts (`tools_pc/bundle-win.sh`, `tools_pc/bundle-linux.sh`
and `scripts/package-macos.sh`) use an explicit file allowlist and fail if a
ROM image or an unexpected large file is present. **No ROM and no game assets
are distributed.**

All release files are built by CI from the tagged commit and carry a GitHub
build-provenance attestation:

```sh
gh attestation verify <file> --repo jkdansereau/goldeneye-pc-port
```

The binaries are not code-signed; see
[`SECURITY.md`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/.github/SECURITY.md)
for what that means in practice.

## Runtime behavior

- **No network access by default.** The only network code in a release is
  the optional update check (`Game.CheckUpdates`, off by default). When
  enabled, it makes one HTTPS request per launch to GitHub's releases API
  and never downloads, installs or uploads anything. On Windows it loads the
  system `winhttp.dll` from System32 only at that point; on Linux and macOS
  it runs the system `curl`. The netplay code in the repository is not
  compiled into release builds, and each release is checked for that before
  publishing.
- **No telemetry**, crash reporting or analytics.
- **No registry access and no elevated permissions.**
- **Files stay in the game folder.** Saves, settings, logs, generated assets
  and imported mods are written inside the folder the game runs from. A crash
  log, if one is written, goes to the folder the game was launched from.

## The asset conversion tool

The converter runs once, on first launch, when the generated asset folders
(`data/pcmodels-*`, `data/pccg-*`) are missing. It has no network access,
verifies the ROM against a fixed table of retail GoldenEye 007 hashes before
reading it, and writes only inside the game folder. Its Python source ships
next to the compiled tool.

## Mods

Mod files are treated as untrusted input. Patches, archives and mod folders
are validated before any data reaches the game: values are range-checked,
compressed streams are size-limited, and paths that would leave the mod
folder are rejected. A rejected mod is logged and the game continues
unmodified. Archives are unpacked only to locate the single mod they
contain; `.rar` is not read.

## Building from source

A source build uses only standard system packages (MSYS2 on Windows, the
distribution's packages on Linux, Homebrew on macOS). Nothing is downloaded
at configure time, there are no git submodules, and no prebuilt binaries are
committed. CI pins every third-party GitHub Action to a full commit SHA and
installs an exact PyInstaller version to freeze the converter, which is
in-repository, standard-library-only Python.

## Diagnostic switches

The engine reads a number of `GE_*` environment variables used for testing
and diagnostics. All are off unless set, and none changes behavior when
absent. The full list is in
[`docs/dev/GE-ENV-PROBES.md`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/GE-ENV-PROBES.md),
which CI keeps in sync with the source.
