---
title: User guide
description: Controls, settings, files, ROM check, updating, emulator saves, macOS setup and troubleshooting for the GoldenEye 007 PC port.
---

# User guide

Everything beyond the [Quick start](../README.md#quick-start): the full
controls, every setting and file, and fixes for common problems.

- [Controls](#controls)
- [Feature list](#feature-list)
- [Settings and files](#settings-and-files)
- [What's a ROM?](#whats-a-rom)
- [macOS (Apple Silicon, experimental)](#macos-apple-silicon-experimental)
- [Updating](#updating) · [Using an emulator save](#using-an-emulator-save) · [Uninstalling](#uninstalling)
- [Troubleshooting](#troubleshooting)


## Controls

| Action              | Keyboard / mouse         | Controller    |
|---------------------|--------------------------|---------------|
| Move / strafe       | `W` `A` `S` `D`           | Left stick (or D-pad) |
| Move / turn         | Arrow keys               | —             |
| Aim / look          | Mouse                    | Right stick   |
| Fire                | Left mouse               | Right trigger |
| Aim mode            | Right mouse / `LShift`   | Left trigger / LB |
| Use / interact      | `E`                       | A             |
| Reload              | `R`                       | X             |
| Crouch (toggles)    | `LCtrl`                   | Left or right stick click |
| Cycle owned gadgets | Watch inventory          | B             |
| Next weapon         | Mouse wheel down / `Q`   | Y             |
| Previous weapon     | Mouse wheel up           | —             |
| Start               | `Enter` / `Tab`          | Start         |
| Options overlay     | `F10`                    | Select        |

The keyboard defaults follow the GEPD layout. The controller layout matches the
button roles of Rare's Xbox style 1.1 (Jinx). The other Xbox styles (1.2
Christmas, 1.3 Frost and 1.4 Elektra, which swap the stick roles) are under
*Controller*: pick a player first, then *Layout presets*. PlayStation and
Nintendo controllers show their own button names in the menus.

**Control style** (*Controller → Control style*) decides what happens to the
game's own controller style, the 1.1 to 1.4 selector on the watch.

- **Extended** (the default) uses the port's layout. The watch's selector has
  no effect.
- **Original** leaves the style to the game. Pick 1.1, 1.2, 1.3 or 1.4 on the
  watch (or in the multiplayer setup) and the pad behaves as it does on the
  N64. The Controller page then lists the game's own styles (1.1 Honey to 2.4
  Goodhead, saved in the Bond file like the watch's) instead of the layout
  presets, which only apply in Extended.

In Original, buttons are passed through as the N64's buttons, so 1.3 and 1.4
move fire and aim the way the console does. The 2.x dual-controller styles work
too, but the game reads their second stick from the next controller slot, which
the port does not map yet. A second pad assigned to that slot should provide it
(untested), so with one pad pick a 1.x style. Saves made with earlier builds
may hold style 1.2, because the port used to write its forced style back into
the save. When you switch to Original, pick your style on the watch once.

In the Original control style your pad acts as a virtual N64 controller in
every context (levels, menus, the watch and the tank). Each press sends the
real N64 button and the game decides what it means, so *B* uses a door or
reloads, as on the console. The default layout is below. You can remap it per
player in the ini (`Input.N64Pad.<Button>`, and `Input.N64Pad2` to
`Input.N64Pad4` for players 2 to 4, up to two pad buttons each).
`Input.N64StickFeel` picks the stick range: 1 is a linear +/-80 range with a
small dead center, 0 uses the Extended deadzone.

| Pad | N64 | Pad | N64 |
|---|---|---|---|
| South (A) | A | Right stick | C buttons |
| West (X) | B | Left stick | Analog stick |
| Right trigger | Z | D-pad | D-pad |
| Left trigger / RB | R | Start | Start |
| LB | L | Back | PC options overlay |

**Rebinding.** *Key Bindings* in the options overlay rebinds the keyboard and
mouse (one list: movement, then actions). Controller buttons are rebound per
controller under *Controller*: pick a player first, set *Layout presets* to
*Custom*, select an action and press a pad button. Tap B or Esc to cancel, hold
B to bind B itself, hold Back to clear, and Y clears the selected slot. Each
action takes up to two buttons. Menus always keep A/X to accept and B/Y to
cancel, so you cannot lock yourself out. There is no warning yet when two
actions share a button. The Xbox 360 version's "left stick aims the crosshair" and
"D-pad copies the left stick" behaviors are not reproduced: the right stick aims
and the D-pad strafes, as on the N64.

**Split-screen:** pick Multiplayer from the main menu. With one controller,
keyboard/mouse is player 1 and the controller is player 2; with two or more
controllers, the controllers take players 1–4 (`Input.MPMode` in `ge007.ini`
changes this). A controller unplugged mid-match keeps its player when
plugged back in. In v0.7.0, keyboard/mouse plus a single controller cannot
get past the multiplayer character select, because player 2 cannot confirm
a character there; use two controllers for split-screen until this is fixed.

**Solo multiplayer:** turn on **F10 → Game → Multiplayer bots**, close the
overlay, then select an agent file and choose **Multiplayer**. Use the normal
setup screens to choose the level, scenario, weapons and match length. The
match defaults to you and three bots; change **Players** to use fewer bots.
If you open **Characters**, confirm your own character and the bots will
confirm theirs. Select **Start** in Multiplayer to begin.

Only Player 1's view and first-person sound effects are presented. World
sounds and match music still play. The option is saved and applies to the
base game only, not campaign mods or online play. Turn it off for ordinary
split-screen. The `--bots` command-line option still starts a preset match.

**Options overlay with a controller** (also how it works on the Deck):
**Select** opens it. The D-pad or left stick moves between rows, and
left/right adjusts the selected value. **A** opens a page or toggles a row,
**B** goes back one page (and closes from the top), and **Start** (or Select
again) closes. With a keyboard, use `F10`, the arrow keys, Enter and Backspace.


## Feature list

- **Split-screen multiplayer for up to 4 players**, with the N64's own setup
  flow and per-player HUD.
- **Native widescreen** at any aspect ratio: the world is undistorted, the HUD
  sits at the screen edges, and 4:3 menus are pillarboxed. FOV and draw/LOD
  distance are adjustable, and AI behavior stays as on the N64 whatever you
  set them to.
- **The original look in one click:** the *Display mode* row (F10 → *Video*) switches
  between *Modern* and *Original N64* (it reads *Custom* once you edit a setting it covers),
  and *Aspect ratio → Original* shows the exact 4:3 frame.
- **A steady 60 fps**, with VSync and a frame cap (30 or 60), including on
  low-end GPUs.
- **120 fps and up:** 90, 120, 144, 165 or 240 fps, or **Auto** to match
  your display (up to 240). Extra frames are blended between game ticks (the game still runs at
  its original rate), at the cost of one tick of latency. It has no effect on
  a 60 Hz display, and the *Original N64* preset keeps 60. See
  [framerate and pacing](framerate-and-pacing.md).
- **Every region in every download:** each package carries the US, PAL and
  Japanese builds, and the game starts the one matching the ROM in `data/`. The
  US version is the supported one; **PAL and Japanese are included and
  experimental** (they pass the release gates, but not the by-eye playtest the
  US build gets). PAL runs the game at the console's 50 Hz simulation rate.
- **Mods and texture packs (experimental):** a mod patch, a mod ROM or a
  prepared mod folder can be dropped onto the running game or onto the
  executable; `Video.TexturePack` selects a folder of replacement textures; a
  `modconfig.txt` mod can retune weapons and ammo with no ROM bytes. See the
  [modding guide](modding.md).
- **Gyro aim:** a controller with a motion sensor (DualSense, Switch Pro, the
  Steam Deck's own gyro) can turn the view. Off by default; *Gyro aim* offers
  *Always*, *While aiming* and *Toggle* (with a chosen toggle button), plus
  sensitivity, deadzone, invert and *Calibrate gyro (hold still 2 s)*. These
  rows appear only while a seated pad reports a gyro.
- **macOS (Apple Silicon), experimental:** a `macos-arm64` download, not
  notarized (one Terminal command to unblock it, see [macOS](#macos-apple-silicon-experimental)),
  or build from source. Test reports are welcome.
- **Graphics options:** resolution, borderless or exclusive fullscreen,
  a Center window action while windowed, MSAA (up to 16×), anisotropic
  filtering, and nearest, bilinear, trilinear or the N64's own 3-point
  texture filter.
- **Mouse aim** in your choice of style (the N64's, or centered FPS-style) with
  per-device sensitivity, smoothing and Y-inversion.
- **Modern controller support:** dual-stick layout, deadzones, sensitivity,
  southpaw, trigger thresholds, rumble-pak vibration, and PlayStation/Nintendo
  button names.
- **Rebindable controls** for keyboard, mouse and each controller.
- **HUD and crosshair options:** HUD scale (also scales the in-game options
  menu), an optional always-on crosshair, a custom RGB crosshair color
  with adjustable opacity and a health-based color, and a no-hit-flash option.
- **Full audio:** in-level music and sound effects, with music, FX and master
  volume and a choice of output device.
- **An in-game options overlay** (F10 / pad Select) for all of the above,
  saved automatically; the game's crosshair is the mouse pointer, and
  each page has a *Reset to defaults* row.
- **Faithful N64 progression by default.** Opt-in extras: *Skip intro* and
  *All unlocked* (every level, 007 mode and the full cheat menu, without
  touching your save), an on-screen *Mission timer*, and *Check for updates* (off
  by default; one request to GitHub per launch when on, see [Security](security.md)).
  A group of opt-in rows fixes limits and artefacts of the original game itself
  (see [Settings and files](#settings-and-files)).
- **Saves in a plain file** next to the game, so backing up is a file copy;
  1964 and Project64 saves load directly ([details](#using-an-emulator-save)).

## Settings and files

**Options overlay:** press **F10** (pad: **Select**) in game or in the menus;
on the file-select screen the *PC Options* entry opens it too.
Changes are saved automatically. Most settings live in `ge007.ini`; the
ones that come from the game's own watch menu (auto-aim, aim
control, sight, look ahead, ammo on screen, screen size, screen ratio, music
and FX volume) are part of your save, as on the N64. Screen size (Full / Wide /
Cinema) and screen ratio (Normal / 16:9) combine with the PC **Aspect ratio**
setting: Aspect ratio owns the window shape, while the watch's two options
only change what the game renders inside it.

**Where files live:** everything stays inside the game's own folder. The port
never writes to `%APPDATA%`, the registry or any system location.

| File | What it is |
|---|---|
| `data/ge007.<region>-final.z64` | Your ROM (you put it there): `ntsc`, `pal` or `jpn`. |
| `data/ge007.eep` | Your game progress (the N64 save). |
| `data/ge007.ini` | Settings, written on first start. |
| `data/pcmodels-<region>/`, `data/pccg-<region>/` | Asset files generated from your ROM on first start. Safe to delete: they are made again on the next start. |
| `data/ge007.shaders` | A list of the graphics shaders the game used, compiled at startup to avoid stutter. Safe to delete. |
| `data/ge007.log`, `data/ge007.prev.log` | This run's log and the previous one. Attach the tail to a bug report. |
| `data/mods/<name>/`, `mods/<name>/` | Only if you use mods or texture packs; a mod you drop in is imported here. |
| `tools/eep_convert.py` | Ships in the download folder: converts a port save back to emulator form. |
| `ge007.crash.log` | Written in the folder you launched from if the game crashes. |

**Removing ROM-derived content:** the only files on your machine that come
from the game are the ROM you put there and the two generated asset folders
(`data/pcmodels-<region>/`, `data/pccg-<region>/`). Delete those and every
ROM-derived file is gone; your save (`ge007.eep`) and settings (`ge007.ini`)
are separate files, yours to keep or delete.

**`ge007.ini`** uses `[Section]` headers and `Key = value` lines. A few
common keys and their defaults:

```ini
[Video]
Fullscreen = 0
VSync = 1
FpsCap = -1
MSAA = 2
TextureFilter = 1
NativeWidescreen = 1
FovScale = 100
DrawDistance = 200

[Audio]
MasterVolume = 100
```

`Fullscreen` 1 is borderless fullscreen; `FpsCap` -1 is Auto (match the display,
up to 240), 0 is uncapped, otherwise a fps cap (30, 60, or 90 to 240 for frame
interpolation on a faster display; an existing ini keeps its value); `TextureFilter` is 0 nearest,
1 bilinear, 2 the N64 3-point filter, 3 trilinear; `FovScale` and `DrawDistance` are
percentages of the original (the options overlay shows the field of view in
degrees). On Atom/Celeron-class GPUs the first launch writes lighter values
for draw distance, LOD distance and `MSAA`. Edit the file with the game
closed: it is rewritten on a clean exit, and comments are dropped.

**Opt-in changes to the original game** live under `[Game]` and are **off by
default** (the *Original N64* preset turns every one of them off). The options
overlay (F10) shows them as rows in the **GAME** section; the ini is the same
setting, and some opt-in keys have no row at all:

```ini
[Game]
NoDamageSound = 0
NoBondKnockback = 0
NoBondHitstun = 0
BodiesStay = 0
EndlessDeathCam = 0
CutContent = 0
QoLExplosionLimit = 0
QoLXluSort = 0
```

| Row (F10) | What it does |
|---|---|
| No damage sound | Mutes Bond's hit sound effect (guards still cry out). |
| No knockback (Bond) / No hitstun (Bond) | Match 007 Plus's *Damage Knockback* / *Damage Hitstun* off. |
| Bodies stay | Dead bodies remain in the level. |
| Endless death camera | Loops the death replay like 007 Plus. |
| MP cut content | Adds the two cut multiplayer maps the cartridge already has setups for (Statue Park and Cradle), the extended multiplayer roster, and a paged stage select. The other six cut maps are not in the build. |
| Raise explosion limit | The original game has a pool of 6 simultaneous explosions; in a heavy firefight your own bullet impacts fill it and the game silently skips turret and grenade explosions. This raises it. Applies from the next level you load. |
| Sort see-through walls | Draws railings, grates and panes far to near, so a farther one no longer shows on top of a nearer one (Cradle's catwalks show it most). |

The `QoL*` rows fix limits and artefacts of the original game itself (1964 and
real hardware show them too). The enemy knockback / flinching rows
(`Game.NoKnockback`, `Game.NoHitstun`) are hidden from the menu; their ini keys
still work, and a row appears only while its key is on.


**Experimental, switched on in the ini:** the XBLA HD layer
(`[Mod] XblaHd`, `XblaChars`, `XblaGuns`, `XblaDump`) is **off by default** since v0.7.0 —
no preset turns it on, and the loader does not even search for a dump while it is off.
It is turned on only in `ge007.ini`; once it is on, its three rows (*XBLA HD textures*,
*XBLA HD characters*, *XBLA HD guns*) appear in the options menu so it can be switched off
again there. It is actively developed, needs your own copy of the HD release, and is a
different route from `Video.TexturePack` (which selects a mod / texture pack). See
[The Xbox 360 HD layer](modding.md#the-xbox-360-hd-layer) in the modding guide.

**Launch options:** `-fresh` wipes the save and settings before starting (a
clean-slate run). `--version` prints the build id. `--mod <name>` starts with
the prepared mod `data/mods/<name>/` instead of the vanilla game. The developer
argument `-level_NN` boots straight into a level; it is known to leave later
menus and attract demos with too little texture memory, so do not use it
for play.

## What's a ROM?

A ROM is a copy of the game cartridge's data, made with a cartridge dumper
from a cartridge you own. This project cannot provide or link one. The port
needs the big-endian `.z64` format, and every download carries a build for each
of the three regions:

| Region | ROM filename (in `data/`) | SHA-1 | Supported |
|--------|---------------------------|-------|-----------|
| NTSC-U (US) | `ge007.ntsc-final.z64` | `abe01e4aeb033b6c0836819f549c791b26cfde83` | yes |
| PAL (EU)    | `ge007.pal-final.z64`  | `167c3c433dec1f1eb921736f7d53fac8cb45ee31` | yes, experimental |
| NTSC-J (JP) | `ge007.jpn-final.z64`  | `2a5dade32f7fad6c73c659d2026994632c1b3174` | yes, experimental |

Every v0.7.0 download carries a build for all three regions and starts the one
that matches the ROM in `data/` — a US build handed a PAL cart hands off to the
PAL build in the same folder. "Experimental" means the region gates pass (asset
conversion, boot, options selftests, per-level crash sweeps, golden frames) but
the region has not had the by-eye campaign pass the US version has. PAL
simulates at the console's 50 Hz rate.

To check which file you have, compute its SHA-1: on Windows,
`certutil -hashfile ge007.ntsc-final.z64 SHA1`; on Linux,
`sha1sum ge007.ntsc-final.z64`; on macOS, `shasum ge007.ntsc-final.z64`.

## macOS (Apple Silicon, experimental)

**Download:** `goldeneye-pc-port-<version>-macos-arm64.tar.gz` from the release
page, for Apple Silicon (M1 or later), macOS 15 or newer. It bundles SDL2 and the
C++ runtime, so Homebrew is not needed, and it carries all three region builds
(`ge007.aarch64`, `ge007.pal.aarch64`, `ge007.jpn.aarch64`). The build is experimental and **not
signed with an Apple Developer ID or notarized**, so Gatekeeper blocks it when
it comes from a download. Unpack it, then run this once in Terminal before the
first launch:

```sh
xattr -dr com.apple.quarantine goldeneye-pc-port-<version>-macos-arm64
```

**Or skip the quarantine step** by downloading in Terminal instead of a browser
(`curl` does not mark the file, so Gatekeeper never checks it):

```sh
curl -L https://github.com/jkdansereau/goldeneye-pc-port/releases/download/v<version>/goldeneye-pc-port-<version>-macos-arm64.tar.gz | tar xz
```

**Without Terminal:** after macOS blocks the first launch, open System Settings →
Privacy & Security, scroll down to the message about `ge007.aarch64` and click
**Open Anyway** (macOS 15 removed the old right-click → Open bypass).

Then set up `data/` with your ROM as in the package README and run
`./ge007.aarch64` from that folder in Terminal. If you launch it before
clearing the quarantine flag, it can hang before a window appears (most likely
Gatekeeper), and clearing the flag afterwards does not fix that copy. In that
case, extract the archive again, clear the flag and then launch. The package
has been tested on one M3 Mac only; reports (Mac model, macOS version, what
happened) are welcome.

## Updating

Extract the new release into a new folder, then copy your ROM, `ge007.eep`
and `ge007.ini` from the old `data/` folder into the new one. Do not copy the
generated `pcmodels-*` and `pccg-*` folders: the new version makes its own on first start, and
stale ones from an older version can cause glitches.

## Using an emulator save

Saves from N64 emulators (1964, Project64, …) load directly: with the game
closed, just copy your `.eep` to `data/ge007.eep`. On first launch the game
detects the emulator byte order and converts it in place, keeping a backup of
the original file next to it as `ge007.eep.emulator.bak` (never overwriting an
existing one). Any slot that is corrupt in both formats is left alone and gets
reset by the game, exactly as before. An existing port save is untouched.

To take a save back into an emulator, use the small converter that ships in
the release folder as `tools/eep_convert.py`
(`tools_pc/eep_convert.py` in a source checkout; plain Python 3, no
dependencies):

```sh
python tools/eep_convert.py pc-to-n64 data/ge007.eep back-to-emulator.eep  # port -> emulator
python tools/eep_convert.py verify some-file.eep    # which format is this?
```

`verify` checks every save checksum and, without `--as n64|pc`, tells you
which convention the file uses.

## Uninstalling

Delete the folder. The port writes nothing anywhere else, so that removes the
game, your save and your settings; back up `data/ge007.eep` first if you
want to keep your progress.

## Troubleshooting

- **The game says the ROM is missing or wrong:** a message box names the file
  it expects. Check the ROM is in `data/`, named for its region as in
  [What's a ROM?](#whats-a-rom), in `.z64` byte order, and that its SHA-1
  matches.
- **Windows: the game crashes at the title on the first launch:** the game
  folder's path probably contains characters outside plain ASCII (an accented
  folder name, some non-Latin account names), and the one-time asset
  conversion cannot start there. Move the folder to a plain-ASCII path.
- **Windows shows a SmartScreen warning:** the exe is not code-signed. Click
  **More info**, then **Run anyway**.
- **Black screen or no window:** update your graphics driver; the port needs
  OpenGL 3.0.
- **No sound on Linux:** the port opens
  its audio device through SDL2 and logs which driver it chose in
  `data/ge007.log`; `SDL_AUDIODRIVER=pulseaudio` / `alsa` / `pipewire` picks one
  for a run. When reporting the problem, include your distribution and audio driver.
- **Wrong resolution on the Steam Deck:** F10 → *Video → Resolution*.
- **Save location:** `data/ge007.eep`. Copy it somewhere safe while the
  game is not running to back it up.
- **The game crashes:** open an
  [issue](https://github.com/jkdansereau/goldeneye-pc-port/issues/new/choose)
  and attach `ge007.crash.log` (in the folder you launched from), the output of
  `--version`, your OS, your GPU and your ROM's SHA-1. **Never attach the ROM
  itself.**
