<p align="center">
  <img src="docs/img/icon/ge007-icon.png" width="112" alt="GoldenEye 007 PC Port">
</p>

<h1 align="center">GoldenEye 007 PC Port</h1>

<p align="center">
  The 1997 Nintendo 64 classic, running natively on modern PCs: widescreen,
  high frame rates and modern controls on Windows, Linux, Steam Deck and macOS
  (Apple Silicon).
</p>

The GoldenEye 007 PC Port is a native port built from the game's own
reconstructed source code (the [GoldenEye 007 decompilation](https://github.com/n64decomp/007)),
in the same family as the [Perfect Dark PC port](https://github.com/fgsfdsfgs/perfect_dark).
It is not an emulator: the game is compiled for your PC and runs from your own
ROM, with native widescreen, 120 fps and beyond (up to 240 on fast displays),
mouse and keyboard or a modern controller, split-screen for up to 4 players,
an in-game options menu, and drop-in mod and texture-pack support.

### [Download the latest release](https://github.com/jkdansereau/goldeneye-pc-port/releases/latest)

**This repository and its downloads contain no ROM data and none of the
original game assets. You need your own GoldenEye 007 ROM to play: the US
(NTSC-U) version is the supported one, and every v0.7.0 download also carries
the PAL and Japanese builds (included, experimental).**

<p align="center">
  <img src="docs/media/goldeneye-gh-preview.gif" width="64%"
       alt="GoldenEye 007 running natively on PC: the Facility, the Dam sniper rifle and split-screen multiplayer">
  <br><em>Recorded in the port: the Facility intro, the Archives, the Dam
  sniper rifle, Silo, a 2-player match and the Dam ending.</em>
</p>

## Table of contents

- [Requirements](#requirements)
- [Quick start](#quick-start)
- [Controls](#controls)
- [What this port offers](#what-this-port-offers)
- [Modding](#modding)
- [FAQ](#faq)
- [Status](#status)
- [Roadmap](#roadmap)
- [Building from source](#building-from-source)
- [Documentation](#documentation)
- [Contributing and forking](#contributing-and-forking)
- [Credits](#credits)
- [Legal](#legal)

## Requirements

- **Windows:** Windows 10 or 11, 64-bit. Nothing to install: the download
  carries its own runtime libraries and the one-time asset tool.
- **Linux and Steam Deck:** 64-bit x86 Linux with glibc 2.29 or newer (measured
  on the shipped builds; Ubuntu 20.04+, Debian 11+, Fedora 30+, SteamOS). SDL2
  is bundled in the download; zlib and OpenGL come from your system.
- **macOS (experimental):** an Apple Silicon Mac (M1 or later) on macOS 14 or
  newer. Intel Macs and ARM Linux are not built.
- **Graphics:** a GPU that supports OpenGL 3.0: Intel HD 3000 graphics (2011)
  or better.
- **Input:** keyboard and mouse, or an Xbox, PlayStation, Switch or other
  SDL-supported controller; split-screen needs one controller per extra player.
- **ROM:** your own GoldenEye 007 ROM in `.z64` form. `data/` accepts
  `ge007.ntsc-final.z64` (US), `ge007.pal-final.z64` (PAL) and
  `ge007.jpn-final.z64` (Japanese); the US version is the supported one.

## Quick start

1. Download the build for your system from
   [Releases](https://github.com/jkdansereau/goldeneye-pc-port/releases/latest)
   and extract it. On Windows, don't run the exe from inside the zip.
2. Make a `data/` folder next to the executable and put your ROM in it under
   its region's name: `ge007.ntsc-final.z64` (US), `ge007.pal-final.z64` (PAL)
   or `ge007.jpn-final.z64` (Japanese; [check your ROM](docs/user-guide.md#whats-a-rom)).
   Each download carries all three region builds and starts the one that
   matches the ROM you inserted.
3. Launch the game. The first start takes a few extra seconds while it
   prepares the game files from your ROM.
   - **Windows:** if SmartScreen appears (the exe isn't code-signed), click
     **More info**, then **Run anyway**.
   - **Steam Deck:** add the executable as a non-Steam game. It starts in
     native 1280x800 fullscreen.
   - **macOS:** run `xattr -dr com.apple.quarantine <folder>` once in
     Terminal, then start `./ge007.aarch64`
     (see the [macOS setup details](docs/user-guide.md#macos-apple-silicon-experimental)).
4. Play. **F10** (controller: **Select**) opens the options menu.

## Controls

| Action              | Keyboard / mouse         | Controller    |
|---------------------|--------------------------|---------------|
| Move / strafe       | `W` `A` `S` `D`           | Left stick (or D-pad) |
| Move / turn         | Arrow keys               | -             |
| Aim / look          | Mouse                    | Right stick   |
| Fire                | Left mouse               | Right trigger |
| Aim mode            | Right mouse / `LShift`   | Left trigger / LB |
| Use / interact      | `E`                       | A             |
| Reload              | `R`                       | X             |
| Crouch (toggles)    | `LCtrl`                   | Left or right stick click |
| Cycle owned gadgets | Watch inventory          | B             |
| Next weapon         | Mouse wheel down / `Q`   | Y             |
| Previous weapon     | Mouse wheel up           | -             |
| Start               | `Enter` / `Tab`          | Start         |
| Options menu        | `F10`                    | Select        |

**Gyro aim.** A pad with a motion sensor (DualSense, Switch Pro, the Steam
Deck's built-in gyro) can turn the view and move the crosshair. It is off by
default and the Original N64 display mode forces it off. Turn it on under
Options > Controller > Gyro aim (Always, While aiming or Toggle). Sensitivity,
deadzone and Calibrate are in the same list. The rows appear only when a pad
with a gyro is connected.

Everything is rebindable in the options menu. Rare's Xbox control styles are
presets, and the **Original** control style turns your pad into an N64
controller. The [user guide](docs/user-guide.md#controls) covers control
styles, rebinding and split-screen.

## What this port offers

- **120 fps and up, at original speed.** The game counts time in 60 Hz
  ticks. On the N64 it drew a frame only every 2 or 3 ticks (20 to 30 fps).
  Here it draws every tick, so you get 60 fps while the game, physics and AI
  run at the N64's speed. A few spots that behaved differently with one tick
  per frame are fixed to match the N64. On a faster display (90 to 240 fps, or
  Auto), the extra frames are blended between ticks, so 120 fps and beyond
  look smooth, at the cost of one tick of latency. A 60 Hz display shows 60.
- **Two aim styles.** *Aim style* (F10 → *Mouse*) applies to every aim input,
  the mouse and the sticks alike. **Centered** keeps the crosshair in the
  middle and turns the camera directly, like a modern shooter. **Original**
  keeps the N64's crosshair, which moves a little before the camera follows;
  *Aim range* sets how far it travels. The game's own *Auto-aim*, *Aim control*
  and *Look ahead* options are still there, as on the N64.
- **Mouse and keyboard.** Raw input, separate horizontal and vertical
  sensitivity, smoothing, invert look and an optional crosshair pointer in the
  menus. The aim curve and separate turn and aim-mode speeds are in
  `ge007.ini`. Every action can be rebound under *Key Bindings*.
- **Modern controller support.** A dual-stick layout with separate left and
  right stick deadzones, horizontal and vertical look sensitivity, look
  smoothing, southpaw, a trigger threshold, invert look and Rumble Pak
  vibration. Xbox, PlayStation and Nintendo pads show their own button names.
  In split-screen each player has their own pad settings and bindings.
- **Control styles.** *Control style* decides how your pad maps to the game.
  **Extended** (the default) is the port's own layout, with presets for the
  Xbox release's styles (1.1 Jinx, 1.2 Christmas, 1.3 Frost, 1.4 Elektra) or
  your own custom bindings. **Original** makes the pad a virtual N64
  controller: you pick the game's own styles (1.1 Honey to 2.4 Goodhead, per
  player) and every press reaches the game as the real N64 button. The
  [user guide](docs/user-guide.md#controls) has the details.
- **Single-player, multiplayer and cheats.** Every mission and difficulty,
  007 mode, the cheats and split-screen for up to 4 players. Your emulator
  saves (1964, Project64) load directly.
- **Faithful to the N64 game.** It is the game's own reconstructed source
  code, compiled natively: not an emulator and not a remake. Levels, guards and
  weapons behave the way they do on the cartridge. The few changes to the game
  code either keep N64 behavior where a PC would otherwise differ (frame rate,
  widescreen, compiler) or are opt-in extras. The **Original N64** display
  preset turns every visual improvement off at once.
- **Drop-in content (experimental).** Mods and texture packs are loaded from
  `mods/` and `data/mods/` beside your ROM: see [Modding](#modding).
- **Display options:** native widescreen and ultrawide at any aspect ratio,
  high resolutions, MSAA, adjustable FOV and draw distance, and HUD scaling.
- **Windows, Linux, Steam Deck and (experimental) macOS** from one download
  page, with an options menu on F10 or the pad's Select button, and a build for
  each region in every download.

Bots and online play are on the [Roadmap](#roadmap). PAL and Japanese ROMs ship
in every v0.7.0 download and are **included, experimental**: they pass the
release gates but have not had the full playtest the US version gets.

HD texture packs are opt-in: point `Video.TexturePack` at a mod name and the
renderer substitutes that mod's `<texnum>.png` files at texture import. The
*Original N64* preset turns packs off. How to use them: [Modding](#modding).

The [user guide](docs/user-guide.md#feature-list) has the full feature list.

## Modding

Mod support is experimental and the format is expected to change; it is shipped
in v0.7.0 but is not what the release gates are deepest on. Nothing here ships
game content: you supply your own ROM and any mod or pack files.

### Texture packs

Replacement textures load from `mods/<name>/textures/` beside the game's
`data/` folder (the older `data/texpacks/<name>/` still works). Select one
with `Video.TexturePack=<name>` in `ge007.ini`. Files are PNGs named by
texture number; per-level overrides go in a two-digit `<stage>/` sub-folder.
The *Original N64* preset turns the pack off.

To make your own, export the original textures from your ROM with
`python tools_pc/texpack/tex_export.py --out <dir> --index`, edit or upscale
them, and drop the results into `mods/<name>/textures/`. The authoring guide,
including the rules a replacement must follow (keep the original
transparency; upscales must tile), is
[`docs/dev/TEXPACK-AUTHORING.md`](docs/dev/TEXPACK-AUTHORING.md).

### Using the GoldenEye 007 HD pack

The community GoldenEye 007 HD pack (intermissionfb; fonts by GhostlyDark)
was made for emulators and is keyed by emulator texture hashes. This repo
ships only a join table that maps it onto the port's texture numbers; the
pack art itself is not included, so you download it yourself:

1. Download the pack from its own page and unpack it anywhere.
2. Build the mod from it (it only copies and renames files):
   `python tools_pc/texpack/gehd_build.py --game <game folder> --packroot <pack folder>`,
   where `<pack folder>` is the unpacked folder holding `UI/`. This writes
   `mods/gehd/textures/` beside the game's `data/`.
3. Set `Video.TexturePack=gehd` in `ge007.ini`.

### The XBLA HD layer (experimental, ini-only)

If you own the GoldenEye 007 HD (Xbox 360) release, the port can read level and
object data from your own copy of it. As of v0.7.0 this is **off by default** and
has **no options-overlay row** — the keys are ini-only, and the loader short-circuits
before it even searches for a dump unless you turn one of them on:

```ini
[Mod]
XblaHd = 1        ; HD level + props (default 0 since v0.7.0)
XblaChars = 0     ; HD characters (needs XblaHd)
XblaGuns = 1      ; HD first-person guns; follows the HD layer, so it is inert while XblaHd is 0
XblaDump =        ; your dump folder; empty = added-content/ beside the game
```

This is an **actively developed experimental route**: expect gaps and expect it to
change between versions, and reports are welcome. It is not the texture-pack route
above — `Video.TexturePack` selects a mod / texture pack, while the HD layer reads
level and object data. Neither route ships any content: this repository includes no
XBLA assets, and the HD release's own files have their own rights holders.

### Starting a mod

```
python tools_pc/modprepare.py --name <name> --new-mod --out <mods folder>
```

writes `<mods folder>/<name>/` with a commented `modconfig.txt` (every line
switched off, so it changes nothing until you edit it), a `textures/` folder
and a README explaining which parts you author and which an import writes
(`files/`, `segs/`, `.import/`). The template itself is
[`tools_pc/mods-template/`](tools_pc/mods-template/).

### Prepared ROM mods (experimental)

The port can load a console GoldenEye mod, given as a patch (xdelta, BPS or IPS) or
a full `.z64`, once it has been prepared against your own ROM:
`python tools_pc/modprepare.py --name <name> --patch <mod patch>` (or
`--rom <mod .z64>`). This writes `data/mods/<name>/mod.json` plus the mod ROM
(`modrom.z64`, and `modside.bin` when needed); `--out` changes the folder.

Pick it in the options menu (**F10** or Select, *GAME* section, *Mod*) or
start with `--mod <name>`; the menu choice is saved as `Game.Mod` and applies
on the next launch. One mod is active at a time. If a mod fails to load, the
game starts unmodded and clears `Game.Mod`.

### Dropping a mod in (experimental)

You don't need to run `modprepare.py` yourself. Any of these works:

- **Drag the file onto the game window while it runs.** That can be a patch
  (`.xdelta`, `.vcdiff`, `.bps`, `.ips`), a mod `.z64`, a `.zip` or `.7z`
  holding exactly one of those (or a prepared mod folder, at the top of the
  archive or one folder inside it), or a prepared mod folder (one holding
  `.import/mod.json`) directly. A folder holding exactly one patch also
  works. The game keeps running. A notice in the top-left corner shows
  the progress and the outcome. The file is copied into the mods folder and
  imported in the background with the bundled converter. That takes a few
  seconds for a small patch and longer for a big one. Drop several files and
  they are imported one after another.
- **Drag the file onto `ge007.exe`, or onto a shortcut to it.** It is copied
  in and imported while the game starts.
- **Copy it into `data/mods/` yourself.** It is imported at the next launch.

When the import is done, pick the mod in **F10**, *GAME*, *Mod*. Nothing is
selected for you. A mod that only replaces files applies at the next stage
load. Every other mod applies at the next launch, and the row says
`(restart)`.

The game never overwrites anything. A drop whose mod name already exists in
the mods folder is refused: delete or rename the old one first. A `.zip` or
`.7z` is unpacked to find the one mod inside it and imported under the
archive's own name (not the inner file's); if it holds none, or more than
one, the drop is refused and the log names what was found. `.rar` is not
read — unpack it by hand and drop the patch or the mod folder. A
failed import is recorded in `data/mods/<name>/IMPORT.txt` and is not retried.
Delete that folder to try again. If the converter (`prepare-assets/` beside
the exe) or your base ROM is missing, nothing is recorded and the import is
retried at the next launch. Mod names must be plain ASCII. Dropping a mod
also imports anything else in the mods folder that is still waiting for an
import.

### Gameplay-config mods (`modconfig.txt`, experimental)

A mod can carry a small `modconfig.txt` that tunes the game's own data —
weapon magazines and fire rates, ammo limits, a global damage multiplier,
ammo-pickup amounts, or an "all weapons unlocked" flag — with **no ROM
bytes**: no patch, no textures, no models. It's a pure data-and-hook layer
applied into the game's tables at level load, over the vanilla base. The
weapon/ammo data tweaks are plain table writes; the damage / pickup / unlock
hooks are the Rule-2 layer and are forced off by the **Original N64** preset
(the data tweaks still apply, since they are vanilla-safe).

A worked example (a tasteful M16 / rifle-ammo / damage retune, with the full
Dab-grammar in comments) is
[`tools_pc/mods-example/modconfig.txt`](tools_pc/mods-example/modconfig.txt).
Import it with:

```
python tools_pc/modprepare.py --name <name> --config-only \
    --modconfig tools_pc/mods-example/modconfig.txt
```

then pick it with `--mod <name>` (or F10 *Mod*). A `modconfig.txt` can also
ride alongside a console ROM mod (`--rom` / `--patch` + `--modconfig`), so a
single file can carry both the ROM patch and the gameplay tweaks.

Weapons and ammo types are named by their id, and both enums have a zero slot
you almost never want (`ITEM_UNARMED` is 0, so the PP7 is 4; `AMMO_NONE` is 0,
so 9mm is 1 and rifle ammo is 3) — a wrong id is applied to some *other*
weapon and the mod then looks as if it does nothing in game. Write the enum
name instead of the number (`weapon ITEM_M16 { magSize 36 }`), and check the
`modconfig: weapon 13 = ITEM_M16` lines the import prints.

### If a mod is refused

A mod file is untrusted input: the import and load path checks every number
in its manifest and the shape of every file it carries before any of it
reaches the game. A bad value, a corrupt or oversized compressed stream, a
truncated file, a path that tries to escape the mod folder, or a text bank
missing its terminator is refused with one line in the log naming the field
or file and why — never a crash or a hang. `.rar` archives are refused
outright (unpack them by hand first); a `.zip`/`.7z` with no mod inside it,
or with more than one patch/`.z64`/mod folder, is refused with a list of what
was found. A refused mod leaves the game running unmodded (or on the
previous mod, for a live swap) and is not retried; fix the mod or re-import
it to try again.

## FAQ

**Is this an emulator?**
No. The game's code is compiled natively for your PC, the same way the
Perfect Dark PC port works. Graphics go through OpenGL, and the N64 hardware
is replaced by a small port layer.

**Do I need the game?**
Yes. You need a ROM of GoldenEye 007, dumped from a cartridge you own, in
big-endian `.z64` form. The US (NTSC-U) version is the supported one; PAL and
Japanese ROMs run on the builds shipped in every v0.7.0 download and are marked
experimental.

**Does it play like the original?**
Yes. Levels, guards and weapons run on the game's own logic at its original
speed. The **Original N64** display preset and the **Original** control style
give you the N64 look and controls whenever you want them.

**Does it run on the Steam Deck?**
Yes. The Linux download is the Deck build: add it as a non-Steam game and it
starts in native 1280x800 fullscreen at up to 90 fps, with the options menu
fully usable on the controller.

**Does it support ultrawide and high refresh rates?**
Yes. Native widescreen works at any aspect ratio, including ultrawide, and the
frame rate goes up to 240 fps on fast displays (Auto matches your monitor).

**Is there online play, bots or mod support?**
Mods and texture packs are in v0.7.0 and experimental: a drop-in patch or mod
ROM, a `mods/<name>/` folder, or a gameplay-config mod with no ROM bytes (see
[Modding](#modding)). LAN play and bots are on the [roadmap](#roadmap) as
opt-in extras.

**Can I use HD textures?**
Yes, as an opt-in: `Video.TexturePack = <name>` loads `mods/<name>/textures/`,
and the community GoldenEye 007 HD pack can be built into that layout with
`tools_pc/texpack/gehd_build.py` from your own copy of the pack. Matching the
pack's CI palette keys is still open, and no pack content ships here.
How to use them: [Modding](#modding).

**How is this different from the XBLA recompilation projects?**
Those projects statically recompile the unreleased Xbox 360 remaster, a
separate version of the game. This project ports the original N64 game from
its source code. See [About the project](docs/about.md#how-this-differs-from-the-other-goldeneye-pc-projects).

**Can I keep my saves?**
Yes. Your progress is a plain file, `data/ge007.eep`. Saves from 1964 or
Project64 load directly (see [using an emulator save](docs/user-guide.md#using-an-emulator-save)),
and updating keeps your save and settings (see [updating](docs/user-guide.md#updating)).

**Was AI used to build it?**
Yes. The port was developed with AI coding agents directed by one maintainer.
Before a release is published, its own download files are run on Windows,
macOS, a low-end Linux laptop and a Steam Deck: per-build identity and
no-network checks, every mission reached through the menus with real OS input,
crash-free sweeps through all 21 level loads, scripted chaos (a new player, a
random-input masher, screenshots across level transitions, alt-tab and window
churn), and captured frames compared against recorded reference frames.
[How it was made](docs/about.md#how-it-was-made) has the full story.

**Something went wrong.**
See [Troubleshooting](docs/user-guide.md#troubleshooting), or
[open an issue](https://github.com/jkdansereau/goldeneye-pc-port/issues/new/choose)
with `ge007.crash.log`, your OS and GPU. Never attach the ROM.

## Status

**v0.7.0 is the current release.** The whole campaign, the end credits and
split-screen multiplayer are playable on Windows, Linux, Steam Deck and
macOS (Apple Silicon, experimental). v0.6.0 was built and gated
(2026-10-13/14) but never published; everything in it is in v0.7.0.
The project is pre-1.0, so expect new features and the occasional change
between versions. Known issues and workarounds are in the
[known-issues table](docs/ROADMAP.md#known-issues);
[About the project](docs/about.md#status-in-detail) has the testing details and
the [release history](docs/about.md#release-history).

## Roadmap

The goal is a **feature-complete, faithful** port: every mode and region the
N64 cartridge ships, with modern options on top that can always be switched
back to the original look and feel. Next up:

- **The 1.0 sign-off:** a full campaign playthrough and a 4-player split-screen
  session on every platform that ships.
- **PAL and Japanese playtest depth**
  ([#85](https://github.com/jkdansereau/goldeneye-pc-port/issues/85)): both
  regions now ship in every download; what is left is the by-eye pass per region
  (menus, audio, saves, the 50 Hz feel) that would let them be called supported
  rather than experimental.
- **Re-cut the Deck reference frames** the pixel gate compares against, so the
  Deck can be gated the way Windows is (v0.7.0 accepted the drift; the re-cut is
  post-release work).
- **Reproducible simulation timing off the 120 Hz regime** — the same class as
  the Deck item, and what currently keeps the macOS pixel tier opt-in.
- **A notarized macOS build**, Intel Macs and ARM Linux.
- **HD texture packs** — matching the community pack's CI palette keys, and
  model packs.

After 1.0, opt-in extras that are always off by default: LAN play, bots,
co-op and enhanced visuals. The full tracker is
[`docs/ROADMAP.md`](docs/ROADMAP.md). If something matters to you, open an
issue; it helps prioritize.

## Building from source

You need CMake 3.16+, a C/C++ toolchain, SDL2, zlib, OpenGL and Python 3, plus
a one-time asset extraction from your ROM. On Windows, build in the MSYS2
MINGW64 shell; on macOS, use Homebrew's GNU `gcc`.

```sh
git clone https://github.com/jkdansereau/goldeneye-pc-port.git
cd goldeneye-pc-port
# extract assets from your ROM first (see docs/building.md), then:
./build-pc.sh ntsc-final
```

[`docs/building.md`](docs/building.md) has the full walkthrough for Windows,
Linux and macOS.

## Documentation

The docs are also published as a site:
<https://jkdansereau.github.io/goldeneye-pc-port/>.

| Doc | What's in it |
|---|---|
| [User guide](docs/user-guide.md) | Controls, settings and files, ROM check, macOS setup, updating, emulator saves, troubleshooting. |
| [About the project](docs/about.md) | Release history, testing status, how it was made, how it works. |
| [Roadmap](docs/ROADMAP.md) | Open work and the known-issues table. |
| [Building](docs/building.md) | Full build and asset-extraction guide. |
| [Internals](docs/internals.md) | Architecture and the software RSP. |
| [Porting notes](docs/porting-notes.md) | The recurring N64-to-PC bug classes, with fixes. |
| [Security](docs/security.md) and [Fidelity](docs/fidelity.md) | What a release installs, and how closely it tracks the original game's logic. |
| [`docs/dev/`](docs/dev/) | The engineering record: the finding log and development process. |

## Contributing and forking

Issues and pull requests are welcome, and so are forks: the port layer, build
system and `tools_pc/` are MIT-licensed and exist to be extended. Read
[`CONTRIBUTING.md`](CONTRIBUTING.md) first: it has the ground rules that keep
the port faithful, what to check before a pull request, and what a fork is
asked to keep.

## Credits

This port is a thin layer on a large amount of other people's work.

**Prior work it is built on**

- The [GoldenEye 007 decompilation](https://github.com/n64decomp/007), years of
  effort by Larry Ficken ("kholdfuzion") and the project's contributors; plus
  zoinkity's GoldenEye documentation, which the decomp started from. This port
  is a fork of that repository.
- The [Perfect Dark PC port](https://github.com/fgsfdsfgs/perfect_dark)
  (Ryan Dwyer and contributors), the reference architecture for this port and
  the source of the `fast3d` software RSP.
- The [Perfect Dark decompilation](https://github.com/n64decomp/perfect_dark),
  the sibling decomp the PD port is built on.
- **Carnivorous**: author of the *Mouse Injector* input plugin for 1964 (the
  "GEPD Edition" bundle). Its mouse-aim behaviour for GoldenEye/Perfect Dark is
  what the in-game GEPD-style aim mode is modelled on; the implementation here
  is an independent reimplementation of that behaviour, not derived code.
  Thanks also to **Rice** and **schibo** of the 1964 team for the emulator it
  shipped with.

**Vendored / adapted code**

- `port/fast3d/`: the software RSP, adapted from the PD port. It originates
  with the [Ship of Harkinian](https://github.com/HarbourMasters) /
  libultraship fast3d (© Emill, MaikelChan; MIT, see `port/fast3d/LICENSE.txt`),
  which itself descends from
  [sm64-port](https://github.com/sm64-port/sm64-port)'s fast3d and audio mixer.
- `port/fast3d/glad/`: OpenGL loader generated by
  [glad](https://github.com/Dav1dde/glad) (David Herberth, MIT).
- The decompilation toolchain: [`ido-static-recomp`](https://github.com/decompals/ido-static-recomp)
  (Emill / decompals), [`qemu-irix`](https://github.com/n64decomp/qemu-irix) and
  `rabbitizer` (n64decomp).
- [SDL2](https://libsdl.org) and [zlib](https://zlib.net).
- **Dab** ([perfect-dark-dabs-mod](https://github.com/DabDavis/perfect-dark-dabs-mod),
  Ryan Dwyer, MIT): the XBLA HD draw passes (`port/src/xbla*`), the ROM patch
  decoder (`port/src/rompatch.c`) and the archive-import reference
  (`port/src/xblaarchive.c`). Each ported function names its upstream file and
  line; the upstream license text ships as `port/src/LICENSE.dab.txt`. Named in
  `NOTICE`.
- [ENet v1.3.17](https://github.com/lsalzman/enet) (Lee Salzman), vendored
  unmodified for the co-op netplay layer (`port/external/enet/`; not built into
  the shipped faithful binary).
- [LZMA SDK 9.20](https://7-zip.org/sdk.html) (Igor Pavlov, public domain), the
  7z/LZMA2 reader behind the XBLA release import (`port/src/external/lzma/`).

**Methodology**

- Chris Lewis, [*"Decompiling a Nintendo 64 Game in 84 Days"*](https://blog.chrislewis.au/decompiling-a-nintendo-64-game-in-84-days/),
  a write-up of the Snowboard Kids decompilation. The agent workflow in
  [`docs/dev-process.md`](docs/dev-process.md) is adapted from it.

**Contributors**

- **dolent** (#120, #121, #122, #123), **italoarruda** (#106, #107, #108, #109),
  **danturn** (#95 macOS, #96 aim-mode reticule, #97 independent confirmation of
  the third-person body-model sizing bug), **Julio C. Rocha** (#88 macOS Intel
  groundwork), **f1zz1ec0ke** (#137 frame interpolation), **JosephAHK** (#133),
  and **MST246** (the #125 investigation), plus everyone who filed issues.

**Consultation**

- **f1zz1ec0ke** ([GitHub](https://github.com/f1zz1ec0ke)): advice on model
  tuning, agent harnesses and agent strategy throughout the port's development
  (and the author of the #137 frame-interpolation design noted above).

The models and tools used to develop the port are listed in
[About the project](docs/about.md#tools-and-models-used-to-develop-the-port).

## Legal

This is a non-commercial fan preservation/research project, in the same
category as the many other N64 decompilation and native-port repositories on
GitHub. It is **not affiliated with, endorsed by, or sponsored by** Nintendo,
Rare, MGM, Danjaq, EON Productions, or any rights holder in GoldenEye or James
Bond. "GoldenEye 007", "007", "James Bond" and related marks belong to their
respective owners; they are used here only to say which game this port runs.
No official logos, box art, or marketing assets are used. Platform vendors are
named in this README only to say where the port runs; no endorsement by them is
claimed or implied.

The optional **XBLA HD layer** (off in the shipped presets) is a
re-implementation of the asset format used by the Xbox 360-era GoldenEye
release, learned by reading that format. It reads an XBLA GoldenEye build **you
legally own**; this repository and the downloads carry no Xbox 360 content, no
HD textures and no Microsoft assets.

### What the download contains

- **The engine:** the `port/` layer plus the compiled decompilation.
- **Runtime libraries:** SDL2 (and SDL3 on macOS) and zlib under the zlib
  license, the MinGW runtime on Windows, and the GCC C++ runtime on macOS
  (GPL-3.0 with the GCC Runtime Library Exception); their licenses travel in
  the download.
- **The one-time asset tool**, which reads your ROM on your machine.

It contains **no ROM and no game assets of any kind**. Any build, yours or a
release, is useless without a ROM you supply.

### What happens on your computer

Textures, audio, models, level data and in-game text are extracted from a ROM
*you already own*, on *your* machine, the first time you start the game. The
port has no network access unless you turn on the *Check for updates* option
(`Game.CheckUpdates`, off by default). When it is on, the game makes one HTTPS
request per launch to GitHub's releases API to look for a newer release. GitHub
sees the request and your IP address, as with any web request. The game never
downloads or installs anything and never uploads anything.

### This repository

The repository is a fork of the public
[GoldenEye 007 decompilation](https://github.com/n64decomp/007) and inherits
its contents (see [`NOTICE`](NOTICE) for what that includes). The few
port-specific edits inside the decompiled code are marked `#ifdef PORT`.

### Your part

- Only use a ROM that you dumped from a cartridge you own.
- Never ask for, link to or share ROMs or extracted game files in issues,
  discussions or pull requests.

If you are a rights holder with a concern, open an issue and it will be
addressed.

## License

The original work in this repository, the port layer (`port/`), the PC build
system, `tools_pc/`, and the documentation, is released under the MIT License;
see [`LICENSE`](LICENSE). Everything inherited from the upstream decompilation
is covered by [`NOTICE`](NOTICE), not by that license.

---

*Latest release: v0.7.0 · 2026-11-26 · <a href="https://github.com/jkdansereau/goldeneye-pc-port/releases">Releases</a>*
