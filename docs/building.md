---
title: Building
description: Full build and asset-extraction guide for the GoldenEye 007 PC port on Windows, Linux, and macOS.
---

## Building the PC port

Building a Mac Finder app? Skip to the [macOS app TL;DR](#macos-app-tldr).

Stages:

1. **Extract assets from your ROM** (§2): a one-time step using the
   decompilation's own toolchain to pull levels, models, textures, fonts and
   music into `assets/`. *(Only needed to regenerate the committed data files;
   a plain `git clone` already has what the PC build compiles.)*
2. **Build the port** (§3): a CMake build compiling the game sources plus the
   `port/` layer into a native executable. Needs no ROM.
3. **Generate the PC asset sidecars** (§4): three pure-Python converters turn
   ROM model / stage data into the PC-layout `data/pcmodels-*` / `data/pccg-*`
   files the port loads at runtime. **Required to run.**

You need a GoldenEye 007 N64 ROM you legally own (`.z64`, big-endian). See the
[ROM table in the user guide](user-guide.md#whats-a-rom)
for accepted versions and hashes.

---

## 1. Dependencies

### Port build

> **The Windows (MSYS2 MINGW64) path is the primary one.** Linux is compiled
> by CI and ships in the release bundle. **macOS on Apple Silicon is
> experimental as of v0.6.0**: the release has a `macos-arm64` download
> (`scripts/package-macos.sh` makes it on a Mac; CI runs it) that is not
> notarized, so clear the quarantine flag once before the first launch with
> `xattr -dr com.apple.quarantine <folder>`. This guide covers building it from
> source. On an arm64 Mac the build moves the N64 address window to a
> high host base (`PORT_ADDR_BASE`, set automatically); Windows and Linux builds
> are unaffected. The x86_64 macOS path (Julio C. Rocha, #88) is still in the
> tree but was never verified on Intel hardware.
>
> A download's minimum macOS version is the highest `minos` among the
> libraries it bundles; `package-macos.sh` measures it and writes it into the
> download's README. CI builds on macOS 15, so releases say "macOS 15 or
> newer". A local build on a newer macOS reports that version instead.

| Need | Windows (MSYS2 MINGW64) | Debian/Ubuntu | macOS (Homebrew) |
|------|------------------------|---------------|------------------|
| toolchain | `mingw-w64-x86_64-toolchain` | `build-essential` | Xcode CLT + Homebrew `gcc` |
| CMake | `mingw-w64-x86_64-cmake` | `cmake` | `cmake` |
| SDL2 | `mingw-w64-x86_64-SDL2` | `libsdl2-dev` | `sdl2` |
| zlib | `mingw-w64-x86_64-zlib` | `zlib1g-dev` | `zlib` |
| OpenGL | (in the toolchain) | `libgl1-mesa-dev` | (system) |
| Python 3 | `mingw-w64-x86_64-python` | `python3` | `python3` |

On macOS, install the build dependencies with:

```sh
brew install cmake gcc sdl2 zlib python3
```

The project requires real GNU GCC for the decomp's Plan 9 struct extensions.
Apple's `/usr/bin/gcc` is Clang and is not compatible. CMake automatically
selects Homebrew's versioned `gcc-N`/`g++-N` executables.

### Asset extraction (decompilation toolchain)

The extraction scripts need `binutils-mips-linux-gnu` (or an equivalent MIPS
binutils), `make`, `git`, and `python3`. They build a small host-compiled
`tools/extractor` and slice blobs straight out of the ROM; **no IDO / IRIX
toolchain is involved in extraction or in the PC build.** (The IDO toolchain is
only needed to build the N64 ROM itself, and its proprietary SGI binaries are
not distributed here; see [`SetupGuide.md`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/SetupGuide.md) "Recompile IDO".)
On Windows this is easiest under WSL or a Linux VM. Full details and
alternatives (Docker) are in `SetupGuide.md`.

---

## 2. Extract assets

Put your **US** ROM at the repository root as `baserom.u.z64` (this name is
required by the extraction scripts; it is git-ignored and never committed),
then:

```sh
./scripts/extract_baserom.u.sh
```

For PAL or JP, additionally place `baserom.e.z64` / `baserom.j.z64` at the root
and run:

```sh
./scripts/extract_baserom.u.sh && ./scripts/extract_diff.e.sh   # PAL
./scripts/extract_baserom.u.sh && ./scripts/extract_diff.j.sh   # JP
```

(US extraction is a prerequisite for the others.)

This populates `assets/` with the generated `.bin` blobs the build needs. See
[`SetupGuide.md`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/SetupGuide.md) for the in-depth build/asset pipeline.

---

## 3. Build

```sh
./build-pc.sh ntsc-final        # or: pal-final / jpn-final
```

which is equivalent to:

```sh
cmake -S . -B build-pc -DROMID=ntsc-final
cmake --build build-pc -j
```

**Build stamp (D1150).** `./ge007*.exe --version` prints `build : <git sha> (larkspur)`, and that sha comes
from `git rev-parse --short HEAD` at configure time. A box with no `git` on PATH — or a tree exported without
`.git` — used to fall back to `unknown` silently and still produce a loadable artifact that could not say what
it was built from. It now says so twice: `build-pc.sh` prints `==> Provenance: --version will read <sha> (git)`
before configuring 300 targets, and CMake warns when it falls back to `unknown`. If you deliberately build a
release artifact without git, pass the provenance in — `GE_BUILD_HASH=<sha> ./build-pc.sh ntsc-final`, or
`cmake -S . -B build-pc -DROMID=ntsc-final -DGE_BUILD_HASH=<sha>`. An unstamped artifact is still caught
downstream: the release artifact gate's identity tier rejects `stamp = unknown` by design (D1153).

**Online co-op build (optional, separate build dir):**
`GE_ONLINE=1 BUILD_DIR=build-pc-online ./build-pc.sh ntsc-final` -- the
faithful `build-pc/` exe contains no netplay code. Proof the online exe is
the one you built: it contains the string `2P session live` (the CMake cache
may say `GE_ONLINE=OFF`; the environment variable drives it). CI uploads the
same exe as `ge007-online.x86_64.exe` in the `goldeneye-pc-port-win64-online-exe`
artifact (non-tag builds; drop it next to the win64 bundle's DLLs).

On Windows, `build-pc.sh` also locates the MSYS2 MinGW64 toolchain itself
(so it works from Git Bash or a non-login shell too, even with another
`cmake` earlier on PATH) and, if native child processes would get an
unwritable `TMP`, re-runs the configure+build under PowerShell with a
writable one. If MSYS2 is not installed at `C:\msys64`, set
`GE_MSYS2_ROOT` (e.g. `GE_MSYS2_ROOT='C:\tools\msys64'` for a custom
install location). Re-exec logs:
`build-pc/ge007-native-reexec-*.log`.

### Windows build environment — recurring failure modes (full fix history)


1. **`Cannot create temporary file in C:\Windows\: Permission denied`** at the
   link step. The PE toolchain (ninja → cmd → gcc/ld) needs a writable
   TMP/TEMP; the msys→native env conversion drops it in non-login shells
   (agent harnesses; the `C:/msys64` tree here was built for a relocated MSYS2
   root — `<msys>` in the placeholder legend — so its path conversion is
   unreliable). `build-pc.sh` now **self-heals**: it
   probes a native child's TMP (via a file — piped `cmd.exe` stdout is
   unreliable under msys console emulation) and, if broken, re-runs
   cmake+build under PowerShell with `TMP`/`TEMP` set natively (the
   native→native boundary passes env through intact; only msys→native is
   broken). If you run cmake/ninja *by hand* from a broken shell: run them
   from cmd/PowerShell with `C:\msys64\mingw64\bin` on PATH.
   **Guard revision (2026-09-28):** the re-exec writes a self-contained
   `.ps1` to a temp file and runs `powershell -File` with plain path/word
   args only (the msys→native argv conversion mangles `$`-bearing
   `-Command` strings; a file write is conversion-free). Inside: PATH is
   built explicitly (never trust the inherited value); TMP is chosen from
   writable candidates (`%LocalAppData%\Temp` first —
   `[System.IO.Path]::GetTempPath()` honours the inherited *broken* TMP,
   observed as `C:\Windows\`); every native step self-logs to
   `build-pc/ge007-native-reexec-{diag,cmake,build}.log`; a null
   `$LASTEXITCODE` ("did not execute") is a distinct failure (exit 2/3) —
   in PS 5.1 a piped native command errors out non-terminating and never
   sets it, so an unguarded `if ($LASTEXITCODE -ne 0)` passes vacuously.
   In `.ps1`, `-DROMID=$Var` is a literal (bare tokens don't expand) — it
   must be `"-DROMID=$Var"`. Launch powershell plainly — `env -i` before it
   breaks the nested cmake launch (verified 2026-09-28).
   **FIXED 2026-09-30 (`fix/build-pc-tmp-reexec`):** the heredoc `.ps1`
   was byte-identical to a hand-extracted copy — not line endings. Three
   real bugs: (a) the TMP probe's inline `cmd //c "... \"path\" ..."` never
   ran (msys re-escapes embedded quotes as `\"`, which cmd rejects), so
   *every* build took the re-exec, and it only tested that TMP existed;
   (b) the `.ps1`'s toolchain dirs were derived from `command -v cmake`,
   which in Git Bash/agent shells is a pip cmake (no MSYS2 toolchain) —
   the hand-run worked because it passed explicit `C:\msys64\...` paths;
   (c) `/tmp` + `cygpath` disagree when Git Bash and MSYS2 `usr/bin` are
   both on PATH, so the `.ps1` could be written to one `/tmp` and
   powershell pointed at the other (it then exits 0 having done nothing).
   Now: the MSYS2 `mingw64/bin` is located and validated (override:
   `GE_MSYS2_ROOT`) and prepended to PATH; the probe is a `.cmd` file that
   tests TMP *writability*; all native-facing files live in the build dir
   with paths from bash's own `pwd -W`. Verified from an agent Git Bash
   shell: fresh + incremental builds, both on the direct path and with a
   forced unwritable TMP (`TMP=C:\Windows\`) through the re-exec.
   **FIXED 2026-09-30 (`fix/build-pc-reexec-noop`): the re-exec exited rc=2
   with the diag log ending `cmake ran LASTEXITCODE=[]`.** From a shell with
   MSYS2 `usr/bin` first on PATH, powershell inherits a stripped ~13-var env
   with `PATHEXT=.CPL` and no ComSpec/TMP/TEMP, so `& cmake.exe` silently
   launches nothing. The `.ps1` now restores PATHEXT and ComSpec. In that
   shell the re-exec itself is legitimately needed (no TMP), so the probe
   is correct. Verified: MSYS2-PATH shell, forced `TMP=C:\Windows\`, and a
   no-change incremental run all exit 0 with a fresh exe.
   **FIXED 2026-10-04 (`fix/build-arch-tag`, D515):** a FRESH build dir
   configured through the re-exec cached `CMAKE_HOST_SYSTEM_PROCESSOR ""` /
   `CMAKE_SYSTEM_PROCESSOR ""` (the stripped env also drops
   `PROCESSOR_ARCHITECTURE`, which CMake reads for the host processor — same
   class as PATHEXT/ComSpec), so `cmake/TargetArch.cmake` produced an empty
   arch tag: `Target arch:  (64bit=FALSE)`, binary named `ge007..exe`
   (a correct 64-bit build; only the name was wrong — found during T7, D513).
   The `.ps1` now restores `PROCESSOR_ARCHITECTURE` from the machine
   environment (fallback `AMD64`; `SystemRoot`/`windir` likewise) and logs
   the four vars to the diag log; `cmake/TargetArch.cmake` falls back to
   `${CMAKE_C_COMPILER} -dumpmachine` when `CMAKE_SYSTEM_PROCESSOR` is empty
   and FATAL_ERRORs instead of emitting an untagged binary. Existing build
   dirs are unaffected (value already cached); a dir configured before the
   fix picks up x86_64 on its next in-place reconfigure.
   **Stale-binary tell (2026-09-28):** when the re-exec guard fails, `build-pc.sh`
   can still print `==> Building` / `[1/1] Linking` / `==> Done.` while the exe is
   NOT rebuilt (cmake never ran). Never trust that output. After any build,
   check the exe mtime (`ls -la build-pc/ge007*.exe`) and, for a new env probe,
   `grep -c <GE_PROBE_NAME> build-pc/ge007*.exe` must be >= 1. The output name
   is `ge007..exe` or `ge007.x86_64.exe` depending on the build path; a stale
   sibling of the other name can sit beside the fresh one, so run the newest.
2. **`cannot open output file ge007.x86_64.exe: Permission denied`.** A
   **running** `ge007.x86_64.exe` locks the output file (Windows rule; you
   can't relink over a live PE). Check with `Get-Process | Where-Object {
   $_.ProcessName -like '*ge007*' }` and close the game before rebuilding.
   An agent must not kill the user's game process to make a link succeed.
3. **`cc1.exe: ... libmpfr-6.dll: cannot open shared object file`.** The
   calling PATH lacks `C:\msys64\mingw64\bin` (the gcc driver finds cc1 via
   its own directory, but the child needs the mingw DLL dir on PATH). In an
   msys shell: `export PATH="/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH"`
   before building.


The ROM-asset symbol files for all three regions are committed
(`port/src/romassets_{u,e,j}.s`). Regenerate one only if its extraction inputs
change:

```sh
python3 scripts/gen_romassets.py e     # PAL   -> port/src/romassets_e.s
python3 scripts/gen_romassets.py j     # JP    -> port/src/romassets_j.s
```

The executable lands at `build-pc/ge007.x86_64` (`.exe` on Windows). PAL/JP
builds are named `ge007.pal.x86_64` / `ge007.jpn.x86_64`.

---

## 4. Generate the PC asset sidecars (required to run)

The port does **not** read model geometry, stage bg/stan data, or per-level
setup data from the raw ROM at runtime; it reads them from PC-layout *sidecar*
files under `data/`, produced offline by three converters. **Without them the
game shows the intro logos and then crashes** in
`modelPromoteNodeOffsetsToPointers` (finding D179) or on the first level load
(missing stage setup).

Put your ROM in `data/` first (same file the game runs from):

```sh
mkdir -p data
cp /path/to/your/rom.z64 data/ge007.ntsc-final.z64     # or pal-final / jpn-final
```

Then run all three emit passes for that region, **in this order** (d88 appends
to d69's output):

```sh
python3 tools_pc/d43_emit.py ntsc-final          # -> data/pcmodels-ntsc-final/{pcmodels.bin,manifest.csv}  (~1.3 MB)
python3 tools_pc/d69_emit.py ntsc-final          # -> data/pccg-ntsc-final/{pccg.bin,manifest.csv}          (bg + stan)
python3 tools_pc/d88_emit.py ntsc-final --regen  #    appends the 21 solo Usetup*Z + 13 multiplayer Ump_setup*Z stage-setup files -> ~3.6 MB
```

**PAL / JP note:** both regions convert, build and boot from source (finding
D258, fixed 2026-10-02; D487/D488 fixed the PAL frame height and TV type).
Run the three emit passes with `pal-final` or `jpn-final`, and build into a
separate directory, for example `BUILD_DIR=build-pal ./build-pc.sh pal-final`.
Release downloads carry all three regions; the game starts the build that
matches the ROM in `data/`.

These are **pure-stdlib Python 3** (no MIPS toolchain, independent of the
step-2 asset extraction) and read only the ROM plus files already committed to
the repo (`scripts/filelist.u.csv`, `assets/obseg/file_resource_table.inc.c`,
`assets/**/ModelFileHeader.inc.c`, the bg/stan `.inc.c`). Output is a
deterministic function of the ROM. Re-run after any change to `d43_emit.py` /
`d69_emit.py` / `d88_emit.py` or the model/bg converters (`d43_*`, `d69_*`,
`d88_propdefs.py`).

> The release bundle ships the same converter frozen as
> `prepare-assets/ge007-convert`; the game spawns it on first launch when the
> sidecars are missing, so end users never run it by hand. See the bundled
> `README.md`.

> `data/pcmodels-*/` and `data/pccg-*/` are gitignored ROM-derived game data;
> never commit or redistribute them.

---

## 5. Run

```sh
./build-pc/ge007.x86_64          # run from the repo root
```

The ROM in `data/` (from step 4) and the sidecars are both required at
runtime. `ge007.ini` is written under `data/` on first launch.

### macOS app TL;DR

Run these commands from the repository root in a native Terminal on the
target Mac. The builder makes an Intel app on Intel or an Apple Silicon app
on Apple Silicon; it does not make a universal app. Install the
[macOS build dependencies](#1-dependencies) first.

1. **N64 ROM:** Place your own US `.z64` ROM at `data/ge007.ntsc-final.z64`.
   Generate the two required asset folders next to it:

   ```sh
   python3 tools_pc/d43_emit.py ntsc-final
   python3 tools_pc/d69_emit.py ntsc-final
   python3 tools_pc/d88_emit.py ntsc-final --regen
   ```

2. **HD textures (required by the app builder):** Put the converted numbered
   PNGs in `build-pc/mods/gehd/textures/`. To convert the unpacked community
   pack yourself, point `--packroot` at the folder containing `UI/`. The
   converter requires Pillow:

   ```sh
   python3 -m venv build-pc/.venv-gehd
   build-pc/.venv-gehd/bin/python -m pip install Pillow
   build-pc/.venv-gehd/bin/python tools_pc/texpack/gehd_build.py --game build-pc --packroot "/path/to/HD pack"
   ```

3. **Xbox 360 (XBLA) dump (optional):** Keep your extracted dump anywhere.
   Pass the folder containing `files/new/` and `files/original/`, not the
   Xbox package itself.
4. **Compile and open:** The script compiles, packages, and signs the app.
   Remove `--xbla-dump "/path/to/XBLA dump"` to build without XBLA assets.

   ```sh
   python3 scripts/build-macos-app.py --data-dir data --xbla-dump "/path/to/XBLA dump"
   open "build-pc/GoldenEye 007.app"
   ```

### Personal macOS app settings

Leave `Mod.XblaDump` blank to use the bundled copy after moving the app; a
valid external dump path takes precedence. New configurations enable HD
characters and levels when the dump is bundled. Existing settings and saves
are kept.

The Finder launcher opens at the main menu by default. To bypass the opening
logos and choose a saved agent, set **Start at** to **Agent selection (skip
opening)**. This sets the game's `Game.SkipIntro` option. **Textures** reads
`Video.TexturePack`; a new personal configuration starts with the bundled
HD pack. Applying the **Original N64** preset switches to original textures.
Presets apply once, so they do not overwrite later edits on every launch.

Choose **All settings...** to search the region's `ge007.ini` by section
or option name. Double-click a value, edit it and choose **Apply**, then
**Play** to save. Cancelling the launcher discards pending edits. Search
`xbla` for the experimental Xbox 360 options: character replacements
require `Mod.XblaHd = 1`, `Mod.XblaChars = 1` and a compatible personal
dump (see [Modding](modding.md#the-xbox-360-hd-layer)).

**Other arguments** accepts one command-line argument per line, including paths
with spaces; do not add shell quotes. **Game help** displays the bundled
engine's options and version. Launch-only mission, difficulty and arguments
are remembered in the INI's `[Launcher]` section. Erasing progress requires
confirmation and is never remembered.
Passing explicit arguments (for example, `open "build-pc/GoldenEye 007.app"
--args -level_09`) skips the panel without changing its saved choices.

The app can be moved to Applications and opened from Finder without the
checkout. It contains the supplied game assets and is **for personal use
only; do not redistribute it**. The regular build and release packages are
unchanged. For a different asset location or ROM region, see
`python3 scripts/build-macos-app.py --help`.

The app keeps settings and saves outside the bundle, under
`~/Library/Application Support/GoldenEye 007/<region>/data/`. To continue a
command-line save, quit the game and copy `ge007.eep` from the original
`data/` folder to that location. Rebuilding the app does not replace saves.

### Useful flags / env

| | |
|---|---|
| `-level_NN` | boot straight into a solo level (e.g. `-level_09` = Bunker 1) |
| `GE_PCDUMP="first-last:step"` | dump rendered frames as PPM (debugging) |

More diagnostic switches are cataloged in
[`dev/GE-ENV-PROBES.md`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/GE-ENV-PROBES.md).
