<p align="center">
  <img src="docs/img/icon/ge007-icon.png" width="112" alt="GoldenEye 007 PC Port">
</p>

<h1 align="center">GoldenEye 007 PC Port</h1>

<p align="center">
  A native port of the Nintendo 64 game for Windows, Linux, Steam Deck and macOS.
</p>

<p align="center">
  <a href="https://github.com/jkdansereau/goldeneye-pc-port/releases/latest"><b>Download</b></a> ·
  <a href="docs/user-guide.md">User guide</a> ·
  <a href="https://jkdansereau.github.io/goldeneye-pc-port/">Website</a> ·
  <a href="docs/ROADMAP.md#known-issues">Known issues</a>
</p>

The port is built from the [GoldenEye 007 decompilation](https://github.com/n64decomp/007)
and follows the architecture of the [Perfect Dark PC port](https://github.com/perfect-dark-pc-port/perfect_dark).
The game's own code is compiled for the host platform, with no emulation, and
behaves as it does on the cartridge. Widescreen, high frame rates, mouse aim
and modern controller support are added on top, and each can be switched back
to the original behavior.

> [!IMPORTANT]
> No ROM or game assets are included. You need your own copy of GoldenEye 007 to play.

<p align="center">
  <img src="docs/media/goldeneye-gh-preview.gif" width="480"
       alt="GoldenEye 007 running natively on PC: Dam and Facility in widescreen, the Runway intro dissolving from the Original N64 preset to max settings with the HD texture pack to the Xbox 360 HD layer, Xbox 360 HD gameplay, and two community campaign mods">
</p>

## Contents

- [Requirements](#requirements)
- [Quick start](#quick-start)
- [Controls](#controls)
- [Features](#features)
  - [High frame rates](#high-frame-rates-at-the-original-speed)
  - [Native widescreen](#native-widescreen-and-high-resolutions)
  - [The original look](#the-original-look-in-one-click)
  - [Modern controls](#modern-controls)
  - [The complete game](#the-complete-game)
  - [Restored multiplayer content](#restored-multiplayer-content)
- [Mods and texture packs](#mods-and-texture-packs)
  - [Xbox 360 HD layer](#xbox-360-hd-layer-experimental)
  - [Community campaign mods](#community-campaign-mods)
- [FAQ](#faq)
- [Known issues](#known-issues)
- [Status and roadmap](#status-and-roadmap)
- [Building from source](#building-from-source)
- [Credits](#credits)
- [Legal](#legal)
- [License](#license)

## Requirements

| | |
|---|---|
| **Windows** | Windows 10 or 11, 64-bit. Nothing to install. |
| **Linux / Steam Deck** | x86-64 with glibc 2.29 or newer (Ubuntu 20.04+, Debian 11+, Fedora 30+, SteamOS). SDL2 is bundled. |
| **macOS** (experimental) | Apple Silicon (M1 or later), macOS 14 or newer. |
| **Graphics** | OpenGL 3.0: Intel HD 3000 (2011) or better. |
| **ROM** | GoldenEye 007 in `.z64` form. The US version is supported; PAL and Japanese work but are experimental. |

## Quick start

1. Download the build for your system from
   [Releases](https://github.com/jkdansereau/goldeneye-pc-port/releases/latest)
   and extract it.
2. Make a `data/` folder next to the executable and put your ROM in it, named
   for its region:

   | Region | File name |
   |---|---|
   | US | `ge007.ntsc-final.z64` |
   | PAL | `ge007.pal-final.z64` |
   | Japanese | `ge007.jpn-final.z64` |

   To identify a ROM, see [checking your ROM](docs/user-guide.md#whats-a-rom).
3. Start the game. The first launch takes a few seconds longer while it reads
   your ROM.
   - **Windows:** if SmartScreen appears, click **More info**, then **Run anyway**.
     The download is not code-signed.
   - **Steam Deck:** add the executable as a non-Steam game.
   - **macOS:** run `xattr -dr com.apple.quarantine <folder>` once, then start
     `./ge007.aarch64`. [More detail](docs/user-guide.md#macos-apple-silicon-experimental).
4. Press **F10** (controller: **Select**) at any time for the options menu.

## Controls

| Action | Keyboard / mouse | Controller |
|---|---|---|
| Move / strafe | `W` `A` `S` `D` | Left stick |
| Aim / look | Mouse | Right stick |
| Fire | Left mouse | Right trigger |
| Aim mode | Right mouse / `Left Shift` | Left trigger / LB |
| Use | `E` | A |
| Reload | `R` | X |
| Crouch | `Left Ctrl` | Stick click |
| Change weapon | Mouse wheel / `Q` | Y |
| Gadgets | Watch menu | B |
| Start | `Enter` / `Tab` | Start |
| Options menu | `F10` | Select |

Everything can be rebound in the options menu. The Xbox release's control
styles are built in as presets, and the **Original** control style turns your
pad into an N64 controller. Gyro aim works on pads with a motion sensor
(DualSense, Switch Pro, Steam Deck); it is off by default. The
[user guide](docs/user-guide.md#controls) has the full details.

## Features

#### High frame rates at the original speed
Frame caps of 90, 120, 144, 165 and 240 fps, or **Auto** to match the display.
The game logic, physics and AI still run at the N64's tick rate; the extra
frames are interpolated between ticks.

#### Native widescreen and high resolutions
Any aspect ratio, including ultrawide, with an undistorted world and the HUD at
the screen edges. MSAA, anisotropic filtering, field of view and draw distance
are adjustable.

#### The original look in one click
The *Original N64* display mode switches every visual enhancement off at once:
the 4:3 frame, the N64's texture filtering and the original draw distances.

#### Modern controls
Raw mouse input, dual-analog controllers, gyro aim, rumble and full rebinding,
with per-player settings in split-screen. Aim with a centered crosshair or with
the original N64 aim model.

#### The complete game
All missions and difficulties, 007 mode, cheats, the end credits, and
split-screen multiplayer for up to four players. US, PAL and Japanese builds
ship in every download and are selected automatically from the ROM, and 1964
and Project64 save files load directly.

#### Restored multiplayer content
Off by default: the two cut multiplayer maps the cartridge still has setups for
(Statue Park and Cradle) and the extended character roster.

## Mods and texture packs

Mod support is new and experimental, and the format may change.

- **Mods:** drag a mod patch (`.xdelta`, `.bps`, `.ips`), a mod `.z64`, or a
  `.zip`/`.7z` holding one onto the game window. It imports in the background;
  then pick it under **F10 → Game → Mod**.
- **Texture packs:** put PNG replacements in `mods/<name>/textures/` and set
  `Video.TexturePack=<name>` in `ge007.ini`. The community
  [GoldenEye 007 HD pack](docs/modding.md#using-the-goldeneye-007-hd-pack)
  can be converted to this layout with a bundled script.
- **Gameplay tweaks:** a small `modconfig.txt` can change weapon magazines,
  fire rates, ammo and damage without touching the ROM.

[The modding guide](docs/modding.md) covers making mods and texture packs,
the experimental Xbox 360 HD layer, and what to do if a mod is refused, with
a clip of drag-and-drop import.

### Xbox 360 HD layer (experimental)

With a dump of the Xbox 360 release that you own, the port can draw that
release's HD levels, props, weapons and characters in place of the originals.
It is off by default and set in `ge007.ini`; the
[modding guide](docs/modding.md#the-xbox-360-hd-layer) has the settings.
No Xbox 360 content is included.

### Community campaign mods

*Goldfinger 64* and *Tomorrow Never Dies 64* import from their published
patches and play their own levels, characters and weapons. A mod's changes to
the game code itself are not applied. Both mods are distributed by their
authors; no mod content is included.

## FAQ

**Is this an emulator?**
No. The game's code is compiled for your PC, the same way the Perfect Dark PC
port works.

**How is this different from the GoldenEye XBLA recompilations?**
Those recompile the Xbox 360 remaster, which is a different version of the
game. This project ports the original N64 game from its source code.
[More on that](docs/about.md#how-this-differs-from-the-other-goldeneye-pc-projects).

**Does it play like the original?**
Yes. Levels, guards and weapons run on the game's own logic at its original
speed. The *Original N64* display mode and the *Original* control style give
you the N64 look and feel.

**Is there online play or bots?**
Not yet. Both are on the [roadmap](#status-and-roadmap) as optional extras.

**Where are saves stored?**
In `data/ge007.eep`, next to your ROM. Copy it and `ge007.ini` into a new
version's `data/` folder when you update.

**Was AI used to make this?**
Yes. The port was developed with AI coding agents under a single maintainer.
Before each release is published, its download files are tested on Windows,
macOS, a 2011 Linux laptop and a Steam Deck, including starting every mission
through the menus with real input and crash checks across all 21 level loads.
[How it was made](docs/about.md#how-it-was-made) has the full story.

**Where should bugs be reported?**
See [troubleshooting](docs/user-guide.md#troubleshooting), then
[open an issue](https://github.com/jkdansereau/goldeneye-pc-port/issues/new/choose)
with `ge007.crash.log`, your OS and your GPU. Do not attach ROM files.

## Known issues

- PAL and Japanese builds are experimental; the US build is the supported one.
- macOS is experimental and not notarized.
- On Windows, the one-time first-launch conversion fails if the game folder's
  path contains characters outside plain ASCII. Unpack into a plain-ASCII path.
- Split-screen with a keyboard and mouse plus a single controller stops at the
  multiplayer character select. Use two controllers for split-screen.
- Mods and texture packs are experimental, and the mod format may change.

The full list, with workarounds, is in the
[known-issues table](docs/ROADMAP.md#known-issues).

## Status and roadmap

**v0.7.0 is the current release.** The whole campaign, the end credits and
split-screen multiplayer are playable on Windows, Linux, Steam Deck and macOS
(experimental). v0.6.0 was built and tested but never published; everything in
it is part of v0.7.0. The [release history](docs/about.md#release-history) and
[testing details](docs/about.md#status-in-detail) are in About the project.

The project is pre-1.0. The goal for 1.0 is a complete, faithful port of the
US version on Windows, Linux, Steam Deck and Apple Silicon macOS, with every
modern option able to switch back to the original. Next up:

- Complete mapping of the community GoldenEye 007 HD pack onto the game's
  textures, including the palette-based ones not matched yet.
- Fixing every known issue, including the remaining third-person model offset
  in the game's own camera shots.
- Automated verification of the port's features, so each release is checked
  the same way.

After 1.0, as opt-in extras: PAL and Japanese builds moving from experimental
to supported through automated testing
([#85](https://github.com/jkdansereau/goldeneye-pc-port/issues/85)), automated
four-player split-screen checks, documented support for model packs, a
third-person camera, online play, bots and co-op. The full list is in
[`docs/ROADMAP.md`](docs/ROADMAP.md). Feature requests are welcome as issues.

## Building from source

You need CMake 3.16+, a C/C++ toolchain, SDL2, zlib, OpenGL and Python 3.
On Windows, build in the MSYS2 MINGW64 shell.

```sh
git clone https://github.com/jkdansereau/goldeneye-pc-port.git
cd goldeneye-pc-port
# extract assets from your ROM first (see docs/building.md), then:
./build-pc.sh ntsc-final
```

[`docs/building.md`](docs/building.md) has the full guide for Windows, Linux
and macOS. Contributions and forks are welcome; please read
[`CONTRIBUTING.md`](CONTRIBUTING.md) first.

### Further reading

- [User guide](docs/user-guide.md): settings, files, updating, troubleshooting
- [Modding guide](docs/modding.md)
- [About the project](docs/about.md): release history and how it was made
- [Internals](docs/internals.md) and [porting notes](docs/porting-notes.md): how the port works
- [Security](docs/security.md) and [fidelity](docs/fidelity.md)

## Credits

This port builds on the work of many other projects and people.

- **[GoldenEye 007 decompilation](https://github.com/n64decomp/007)**: Larry
  Ficken ("kholdfuzion") and contributors, building on zoinkity's GoldenEye
  documentation. This repository is a fork of it.
- **[Perfect Dark PC port](https://github.com/perfect-dark-pc-port/perfect_dark)**: Ryan
  Dwyer and contributors. The reference design for this port, and the source of
  its `fast3d` renderer, which descends from
  [libultraship](https://github.com/HarbourMasters) (Emill, MaikelChan) and
  [sm64-port](https://github.com/sm64-port/sm64-port).
- **[Perfect Dark decompilation](https://github.com/n64decomp/perfect_dark)**,
  which the PD port is built on.
- **Dab** ([perfect-dark-dabs-mod](https://github.com/DabDavis/perfect-dark-dabs-mod)):
  the XBLA HD rendering, the ROM patch decoder and the archive import.
- **Carnivorous**, author of the 1964 *Mouse Injector*, whose GoldenEye mouse
  aim the port's original aim mode is modeled on; and **Rice** and **schibo**
  of the 1964 team.
- **Contributors:** dolent (#120–#123), italoarruda (#106–#109), danturn
  (#95 macOS, #96, #97), Julio C. Rocha (#88), f1zz1ec0ke (#137 frame
  interpolation), JosephAHK (#133) and MST246 (#125), plus everyone who filed
  an issue.
- **f1zz1ec0ke**, for advice on agent tooling throughout development.
- Chris Lewis's
  [*Decompiling a Nintendo 64 Game in 84 Days*](https://blog.chrislewis.au/decompiling-a-nintendo-64-game-in-84-days/),
  which the development process is adapted from.

Also used: [SDL2](https://libsdl.org), [zlib](https://zlib.net),
[glad](https://github.com/Dav1dde/glad), [ENet](https://github.com/lsalzman/enet),
the [LZMA SDK](https://7-zip.org/sdk.html), and the decomp toolchain
([ido-static-recomp](https://github.com/decompals/ido-static-recomp),
[qemu-irix](https://github.com/n64decomp/qemu-irix), rabbitizer).
[`NOTICE`](NOTICE) lists every third-party component and its license.

## Legal

This is a non-commercial fan project. It is **not affiliated with, endorsed by
or sponsored by** Nintendo, Rare, Microsoft, MGM, Danjaq, EON Productions or any holder of
rights in GoldenEye or James Bond. "GoldenEye 007", "007", "James Bond" and
related marks belong to their owners and are used here only to name the game
this port runs. No official logos, box art or marketing material are used.

**The downloads contain no ROM and no game assets.** They hold the engine, its
runtime libraries (with their licenses) and a tool that reads your ROM on your
own machine the first time you play. The optional Xbox 360 HD layer reads a
copy of that release you own; no Xbox 360 or Microsoft content is included.

**The game does not access the network** unless you turn on *Check for updates*
(off by default). Then it makes one request per launch to GitHub to look for a
newer release, and never downloads, installs or uploads anything.

Please only use a ROM dumped from a cartridge you own, and never share or ask
for ROMs or extracted game files here. If you hold rights in the game and have
a concern, please open an issue and it will be addressed.

## License

The original work in this repository (the `port/` layer, the PC build system,
`tools_pc/` and the documentation) is released under the
[MIT License](LICENSE). Everything inherited from the decompilation is covered
by [`NOTICE`](NOTICE).

---

<sub>Latest release: v0.7.0 · 2026-11-28</sub>
