# GoldenEye 007 PC Port — v<version>

<p align="center">
  <img src="https://github.com/jkdansereau/goldeneye-pc-port/raw/v<version>/docs/img/shots/feature-splitscreen.jpg" width="340" alt="2-player split-screen multiplayer in the port">
  <img src="https://github.com/jkdansereau/goldeneye-pc-port/raw/v<version>/docs/img/shots/feature-options.jpg" width="340" alt="The PC options menu: custom crosshair colour sliders">
</p>

> [!NOTE]
> **Updating?** Your progress and settings carry over. Unpack the new version into a new folder and copy your ROM, `ge007.eep` and `ge007.ini` into its `data/` folder. Leave the old `pcmodels-*` and `pccg-*` folders behind; the new version makes its own.

> [!NOTE]
> The downloads aren't code-signed. On Windows, if SmartScreen appears, click **More info**, then **Run anyway**. On macOS, see [Getting started](#getting-started).

## Highlights

- **120 fps and beyond.** Pick 90, 120, 144, 165 or 240, or **Auto** to match your display (up to 240). The game still runs at its original speed; the extra frames are blended between its ticks, for the camera, the level, the sky, and the guards, doors and objects moving in it. A rework of f1zz1ec0ke's #137.
- **Original control style (#145, #149).** With *Control style* set to Original, your pad behaves as an N64 controller, and *Invert look* works in every original style.
- **macOS on Apple Silicon (experimental).** A new download for M1 and later Macs, based on danturn's #95. Tested on one M3 Mac so far; reports are welcome.
- **HD texture packs (opt-in).** `Video.TexturePack` now takes a pack name under `mods/<name>/textures/` (the legacy `data/texpacks/` path still works); off by default, so a fresh install looks exactly like v0.6.0.
- **Drop-in mod ROMs (experimental).** `--mod <name>` loads a prepared mod from `data/mods/<name>/` (prepared with `tools_pc/modprepare.py`). No flag = the vanilla baseline.
- **Fixes:** geometry vanishing up close (#150), the first launch opening on the wrong monitor (#151), the end-credits crash on Linux and macOS (#152) and a crash when a guard spawns with a hat (#153, #156).
- **Also:** an optional mission timer (#144), the file-select crest fixed (#146), and a fix for a Windows blue screen on exit.

## Downloads

| File | Platform |
|---|---|
| `goldeneye-pc-port-<version>-win64.zip` | Windows 10/11, 64-bit |
| `goldeneye-pc-port-<version>-linux-x86_64.tar.gz` | Linux x86-64 (glibc 2.31+), including Steam Deck |
| `goldeneye-pc-port-<version>-macos-arm64.tar.gz` | macOS 14+ on Apple Silicon (experimental) |

Each download is ready to run: it carries its runtime libraries, a README, the license texts and the one-time asset tool. **No ROM and no game assets are included; you need your own US GoldenEye 007 ROM.**

Platforms: **Windows x86-64** and **Linux x86-64 (including Steam Deck)**, plus an **experimental macOS Apple Silicon** download (not notarized; see [Getting started](#getting-started)). Region: **NTSC-U (US) only** — PAL and JP build and boot from source, but their release packages are not published yet. See [Known issues](#known-issues).

## What's new

### Frame rate

- **Auto, 90, 120, 144, 165 and 240** join 30 and 60 in the F10 *Frame rate cap* row. Auto is the default on fresh installs; an existing `ge007.ini` keeps its value.
- Above 60 the port draws extra frames between game ticks by blending the previous and current frame — the camera, the level and the sky, and each guard, door and object along its own motion. It only applies when the display is faster than 60 Hz; on a 60 Hz display nothing changes. It costs one game tick of extra latency, and the *Original N64* display mode keeps 60.
- A fast camera turn, or a large change in what is on screen, falls back to a full frame instead of a blend.
- The Steam Deck at 90 is good on most levels (see the known issues).

### Controls

- **Original control style as an N64 controller:** every press sends the real N64 button in levels, menus, the watch and the tank. Default layout: South = A, West = B, right trigger = Z, left trigger / RB = R, LB = L, right stick = C-buttons. Each button can be moved per player in `ge007.ini` (`Input.N64Pad.A = a`, ...), and `Input.N64StickFeel` picks the N64's linear stick range.
- *Invert look* now works in every original control style and stays in sync with the watch's *Look up/down* (#145).

### Content and mods

- **HD texture packs** (D615 lineage): `Video.TexturePack` names a pack under `mods/<name>/textures/` (legacy `data/texpacks/<name>/`). Packs are opt-in and inert when unset; oversized pack images are downscaled to the GPU's maximum rather than dropped (D625).
- **Drop-in mod ROMs** (experimental, mod-loader M1/C2): `--mod <name>` plays a prepared mod from `data/mods/<name>/`. `tools_pc/modprepare.py`, `modpatch.c` and the patch-table tools live under `tools_pc/`.
- **DexDrive / GameFAQs `.n64` Controller-Pak dumps** can be imported as GoldenEye saves (D627).
- **XBLA HD texture extraction** (experimental): the XBLA texture tooling and the `xbla` pack are in the tree; `Video.TexturePack = xbla` enables it. This is added content, not the N64 game — it stays experimental and off by default.

### Settings and diagnostics

- The old front-end **Velocity** pointer mode is removed; the retired ini keys are ignored quietly (D574).
- The Linux/macOS **update check** no longer fails on a response over 64 KB (D575).
- Every log line is also written to **`ge007.log`** next to the ini; the previous run is kept as `ge007.prev.log` (D576).
- F10 slider labels no longer end in ".." at HUD scale 150 (D577).
- The crosshair look (colour, size, style, alpha, health colour) is your preference and is no longer reset by the *Display mode* presets (D440).
- The sound-effect and text-bank pointer guards check the real address range, so they work at any address base (D573, #108 with italoarruda).

### macOS (Apple Silicon, experimental)

- On arm64 macOS the N64 address window sits at a high host base (set automatically by CMake). The 64-bit address fixes this needed (textures, input, animation and multiplayer crashes) are in the shared code and have no effect at base 0 on Windows and Linux.
- Build from source with Homebrew's GNU `gcc`; there is no download other than the experimental bundle. The x86_64 macOS code (Julio C. Rocha's #88) is in the tree but was never verified on Intel hardware.

## Fixed

- Geometry vanishing when you stand against a wall (#150).
- With a wider *Field of view*, objects in fog (such as the windows on Surface) no longer flicker or vanish while you turn, and models keep their detail out to the normal distance.
- The first launch opening on the wrong monitor (#151).
- A crash during the end credits on Linux and macOS (#152).
- A crash when a guard spawns wearing a hat (#153, #156).
- The file-select crest drawing on a dark square (#146).
- A Windows blue screen (0x119) when the game exits, seen on an NVIDIA GPU.
- The Cradle catwalk shadow flicker, and stale pixels beside the widescreen picture on front-end screens.
- Sound and text pointer checks that rejected valid pointers (#108, with italoarruda).
- The Linux/macOS update check failing on a large response.
- Importing an emulator save now confirms its backup was fully written before it replaces your save, and writes the converted save to a temporary file first, so a full disk can no longer leave you without a good copy.
- If the audio device can't be reopened (a headset unplugged, for instance), the game keeps trying every two seconds instead of staying silent until restart.
- F10 slider labels being cut off at HUD scale 150.

## Changed

- Windows: per-monitor DPI awareness, so fullscreen on a scaled 4K display is native resolution.
- F10 dropdowns stay inside the settings box.
- The crosshair look (colour, size, style) is no longer reset by the *Display mode* presets.
- The old front-end *Velocity* pointer mode is removed.

## Install and upgrade

1. Unpack the download.
2. Make a `data/` folder next to the executable and put your ROM in it as `ge007.ntsc-final.z64`.
3. Start the game. The first start takes a few extra seconds while it prepares the game files from your ROM. **F10** (controller: **Select**) opens the options menu.

The Windows bundle carries its runtime DLLs and the Linux bundle carries SDL2, so nothing needs to be installed first. The Linux bundle runs on glibc 2.31 or newer (Ubuntu 20.04+, Debian 11+, SteamOS). The macOS bundle carries SDL2 and the C++ runtime and needs an M1 or later Mac on macOS 14 or newer.

**Steam Deck:** do the steps on the Deck, then add the executable as a non-Steam game. The options overlay opens with **Select** and is fully controller-driven.

**macOS (experimental):** the app is not signed with a Developer ID or notarized, so Gatekeeper blocks a downloaded copy. After unpacking and before the first launch, run this once in Terminal, then start `./ge007.aarch64` from the folder:

```
xattr -dr com.apple.quarantine goldeneye-pc-port-<version>-macos-arm64
```

Or download it in Terminal, which skips that step:

```
curl -L https://github.com/jkdansereau/goldeneye-pc-port/releases/download/v<version>/goldeneye-pc-port-<version>-macos-arm64.tar.gz | tar xz
```

Without Terminal: after macOS blocks the first launch, open System Settings → Privacy & Security and click **Open Anyway** next to the `ge007.aarch64` message.

The [user guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/docs/user-guide.md) covers controls, settings, emulator saves and troubleshooting.

## Known issues

| Issue | Impact | Workaround |
|---|---|---|
| On the Steam Deck at 90 fps, firefights in the centre of Bunker 1 and 2 can drop several fps; Jungle can feel slightly less smooth | Performance, Deck only | Set the frame cap to 60 for those levels |
| Cradle's turret explosions may draw wrongly | Cosmetic; reported, not yet investigated | None |
| After alt-tabbing away, the picture can look hazy until it settles; fast repeated alt-tab is wonkier and takes longer | Cosmetic, Windows | It recovers on its own; alt-tab again or give it a couple of seconds |
| macOS (Apple Silicon) is experimental, tested on one Mac, and not notarized | Platform | Run `xattr -dr com.apple.quarantine <folder>` before the first launch; reports welcome |
| PAL and JP ROMs aren't supported in release packages | NTSC-U only | Use an NTSC-U ROM. Both regions convert, build and boot from source; packaging is still open |
| Changing aspect ratio inside a level can briefly glitch the gun/hand model, rarely | Cosmetic, one-off | Change the ratio from the front-end PC Options, or accept it |
| Saves from v0.4.0 and earlier can hold fake unlocks from `All unlocked` | Save data | Not repaired automatically. Since v0.5.0 the option never writes the save; keep a backup of `data/ge007.eep` from before you used it |
| The first frame of a level takes a little longer while its textures upload | Brief FPS-counter dip | None needed |
| Far objects almost fully in fog are now hidden as on the N64, except in widescreen where a faint distant building edge can still show (e.g. Surface's dish from the start area); 4:3 matches the N64 | Cosmetic | Higher Draw/LOD distance shows more |

Faithful original-game quirks are not port bugs. The full list, with workarounds, is the
[known-issues table](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/ROADMAP.md#known-issues).

## Fixes and changes, with finding labels

- **Frame interpolation above 60 fps** (D578, rework of #137). 120 fps with VSync on G-Sync/VRR: black frames and OLED flicker fixed (D583). Steam Deck 90 Hz pacing (D583).
- **#150 geometry disappearing when too close to a wall:** the near-plane clip now cuts at the camera plane (D579).
- **Cradle catwalk shadow flicker:** a D579 regression, fixed (D584).
- **Native-widescreen stale pixels** on front-end screens: the canvas sides are cleared (D579 follow-up).
- **#151** the first launch opens on the primary monitor (D581).
- **#152** Linux end-credits crash: a garbage text pointer is rejected (D582).
- **#153** hat-spawn crash: the object record type was read from the wrong byte on a little-endian machine (D580).
- **#146** the file-select emblem is decoded through the correct IA4 path (D644).
- **#145 / #149** original-style N64 pad mapping and look-axis sign (D643, D645).
- **#144** optional mission timer (D606).
- **#108** SFX / text-bank pointer guards (D573).
- Velocity removal, update-check fix, `ge007.log`, HUD-150 sliders, preset scope (D574-D577, D440).
- **HD texture packs:** pack loading, mip policy and the GL-max downscale (D615-D625); N64 LOD model parity (D954-D965).
- **Mod loader M1/C2:** cart-region extension, audio-band redirection, texture-cap and PERMANENT-bank growth (D409, D412, D573, D957).
- **macOS arm64:** one address-model header, the 64-bit pointer fixes and a display-locked tick (D586, D591, D594, D595, D599-D604, D607-D613).

## Verification

The three-platform reference-frame gate (Windows, Linux, Steam Deck, 21 levels)
runs on every release branch; see `tools_pc/verify.sh` and the golden captures
under `tools_pc/golden/`. Frame-rate paths were additionally checked by playing
on Windows at 120 Hz and on the Steam Deck at 90 fps; the macOS build with a
21-level sweep and live sessions.

## Tested on

Each download was tested from a fresh folder with only the ROM: a first launch, then all 21 solo levels, on Windows (120 fps), the Steam Deck (Desktop and Game Mode, 90 fps), macOS on Apple Silicon, and a Linux laptop with Intel HD 3000 graphics (60 fps).

## Thanks

f1zz1ec0ke (#137, the frame-interpolation design this release reworks), danturn (#95, macOS), Julio C. Rocha (#88, the first macOS groundwork), italoarruda (#108), dolent (#120-#123, already in v0.5.0), plus reporter credits on the issue numbers named above.

## Verify the download

```
sha256sum -c goldeneye-pc-port-<version>-win64.zip.sha256
sha256sum -c goldeneye-pc-port-<version>-linux-x86_64.tar.gz.sha256
shasum -a 256 -c goldeneye-pc-port-<version>-macos-arm64.tar.gz.sha256   # macOS
gh attestation verify <file> --repo jkdansereau/goldeneye-pc-port         # build provenance
```

---

Built on the [GoldenEye 007 decompilation](https://github.com/n64decomp/007) and modelled on the [Perfect Dark PC port](https://github.com/fgsfdsfgs/perfect_dark). A non-commercial fan project, not affiliated with any rights holder. Developed with AI coding agents directed by one maintainer; see [About the project](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/docs/about.md#how-it-was-made).
