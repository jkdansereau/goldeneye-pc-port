---
title: About the project
description: Release history, development process, architecture, and how the GoldenEye 007 PC port differs from the other GoldenEye PC projects.
---

# About the project

- [Release history](#release-history)
- [Status in detail](#status-in-detail)
- [How it was made](#how-it-was-made)
- [How it works](#how-it-works)
- [How this differs from the other GoldenEye PC projects](#how-this-differs-from-the-other-goldeneye-pc-projects)

## Release history

Full notes for each version are on the
[Releases page](https://github.com/jkdansereau/goldeneye-pc-port/releases).

| Date | Version | Summary |
|---|---|---|
| 2026-11-28 | **v0.7.0** | All three regions in every download; drop-in mods and HD texture packs; smoother 120 Hz+ presentation; controller response curves and gyro aim; Linux audio fix; clear errors for a missing or incorrect ROM. |
| 2026-10-14 | v0.6.0 | Frame rates up to 240 fps with interpolation (a rework of f1zz1ec0ke's #137); experimental macOS on Apple Silicon (based on danturn's #95 and Julio C. Rocha's #88); original control styles as an N64 controller (#145, #149); mission timer (#144); fixes #146 and #150–#153. Built and tested but not published; included in v0.7.0. |
| 2026-10-07 | v0.5.0 | Split-screen multiplayer for up to 4 players; a unified options menu; N64-accurate fog, fire rates, zoom and water; lighter defaults for low-end GPUs; emulator save import. |
| 2026-09-28 | v0.4.0 | Native widescreen, mouse and controller aim, key rebinding, crosshair options, rumble, a rebuilt options overlay, and a broad fidelity pass. |
| 2026-09-20 | v0.3.0 | The complete campaign playable at 60 fps on Windows, Linux and Steam Deck. |
| 2026-09-04 to 09-16 | v0.1.0 – v0.2.2 | Alpha and beta releases: build chain, software RSP, first rendered frames, front end, per-level stabilization. |

## Status in detail

All 20 solo missions and the end credits load, render and run without
crashing on the US build. The PAL and Japanese builds pass the same automated
checks but have not had a full manual playtest, so they are marked
experimental.

Each release is tested from its own download files, unpacked into a fresh
folder with only the ROM, on Windows, an Apple Silicon Mac, a 2011 Linux
laptop and a Steam Deck. Testing covers every mission started through the
menus with real input, crash checks on all 21 level loads, stress runs, and
image comparison against reference frames. The full campaign was last played
end to end, at Agent difficulty on Windows, Linux and the Steam Deck, for
v0.4.0. Split-screen has been played with two players on every multiplayer
map and with four on Temple.

Open issues and workarounds are in the
[known-issues table](ROADMAP.md#known-issues).

> Since v0.5.0, *All unlocked* changes nothing in your save: it unlocks
> levels and cheats in memory only. v0.4.0 and earlier could write those
> unlocks into the save, and such saves are not repaired. If you used it on an
> older build, keep a backup of `data/ge007.eep`.

[Security](security.md) covers what a release installs and sends (nothing,
unless the update check is enabled), and [Fidelity](fidelity.md) covers how
closely the port follows the original game's logic.

## How it was made

The port was developed by AI coding agents directed by a single maintainer,
with contributions from the people credited in the README and release notes.

- **Groundwork** (build chain, boot, software RSP integration, asset pipeline,
  first frames) was done by a locally hosted open-weight model, Qwen 3.8 27B,
  running on one RTX 5090 through the [pi](https://github.com/earendil-works/pi)
  agent harness.
- **Claude Code** (Anthropic's Sonnet and Opus models) joined for the
  collaborative phase: the 21-level stabilization sweep, the 64-bit ABI
  findings, input, the front end and the release process. The agents handed
  work to each other through shared written notes.
- **Every bug is root-caused and logged** in a findings log; the index has more than 800
  entries. Changes are verified by comparing captured frames from all 21 solo
  levels against reference images, by crash sweeps on every platform, and by
  manual play. There is no unit-test suite.

By v0.5.0 the project was 51 days old (16 August to 6 October 2026), with
1,537 commits and 419 logged findings.

Further reading:
[development write-up](dev/agentic-development.md) (timeline, handoff
process, what worked and what did not),
[development process](dev-process.md), and
[`CITATION.cff`](../CITATION.cff) for citing the project.

### Models and tools

| Model | Configuration | Role |
|---|---|---|
| Qwen 3.8 27B ([Unsloth GGUF](https://huggingface.co/unsloth/Qwen3.8-27B-GGUF)) | `UD-Q4_K_XL`, one RTX 5090 | Primary local model for most of development |
| Qwen 3.8 27B via [NInfer](https://github.com/natpate/ninfer-windows) | NVFP4 with speculative decoding | Fast local model, final weeks |
| Qwen 3.8 Flash-Next via [Strata](https://github.com/Niko1221/Strata) | 125B MoE, 1-bit quantization | Local model for large-context work |
| Qwen 3.8 27B ([ISTA-DASLab GGUF](https://huggingface.co/ISTA-DASLab/Qwen3.8-27B-GSQ-RCO-GGUF)) | `IQ3_S` | Briefly evaluated |
| Claude Sonnet and Opus (5, then 5.5) | Hosted | Orchestration, hard debugging, release work |
| GPT-6 via [OpenRouter](https://openrouter.ai) | Hosted | Briefly evaluated |

Harnesses: [pi](https://github.com/earendil-works/pi) for the local models,
[Claude Code](https://github.com/anthropics/claude-code), and
[claude-code-delegate-local](https://github.com/fegone/claude-code-delegate-local)
as the bridge between them.

## How it works

The game code in `src/` comes from the decompilation, and its control flow is
kept unchanged. Everything that would touch N64 hardware is redirected into
`port/`:

- **A software RSP** (`port/fast3d/`, adapted from the Perfect Dark port)
  interprets the display list the game builds each frame and renders it with
  OpenGL, bypassing the RDP. It runs on its own render thread, as the RSP was
  a separate chip.
- **libultra OS shims** (`port/src/libultra.c`) run the game's threads as host
  threads, so the game's own scheduler works unchanged.
- **SDL2, OpenGL and filesystem backends** handle video, audio, input and
  storage.

Changes inside `src/` are gated behind `#ifdef PORT` and documented. They fall
into a few narrow categories:

- mechanical 32-to-64-bit pointer and struct-layout fixes;
- a small number of approved timing fixes where per-frame N64 code ran too
  fast at 60 fps (for example sniper zoom and turret fire);
- opt-in features such as *All unlocked*, off by default;
- diagnostic probes controlled by environment variables, off by default.

Unlike the Perfect Dark port, GoldenEye's N64 asset formats are converted in a
separate step rather than at load time. A download runs that step on first
launch; a source build can also use the Python converters in `tools_pc/`.
Details: [internals](internals.md) and [porting notes](porting-notes.md).

```
CMakeLists.txt      PC build (parallel to the decomp's Makefile, which is untouched)
build-pc.sh         configure and build helper
src/  include/      the decompilation (game + libultra); port edits are #ifdef PORT
port/
  fast3d/           software RSP -> OpenGL
  src/              port layer (main, OS shims, video, audio, input, fs, ...)
  include/          port-facing headers
tools/  Makefile    the N64 build and asset extraction (from the decomp; unmodified)
tools_pc/           PC-port tools and analysis scripts
docs/               documentation
```

## How this differs from the other GoldenEye PC projects

This project ports the original 1997 Nintendo 64 game from its reconstructed
source code, in the same lineage as the Perfect Dark PC port. Several other
GoldenEye PC projects statically recompile the Xbox 360 remaster instead,
which is a separate version of the game with its own codebase. The two
approaches share no code.

| | This project | XBLA recompilation projects |
|---|---|---|
| **Source game** | Nintendo 64 (1997) | Xbox 360 remaster |
| **Method** | Decompilation-based source port, compiled for the host | Static recompilation of the Xbox 360 executable |
| **Lineage** | [GoldenEye 007 decompilation](https://github.com/n64decomp/007) and the [Perfect Dark PC port](https://github.com/perfect-dark-pc-port/perfect_dark) | Xbox 360 static recompilation |
