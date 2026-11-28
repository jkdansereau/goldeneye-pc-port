# GoldenEye 007 PC Port — v<version>

<p align="center">
  <img src="https://github.com/jkdansereau/goldeneye-pc-port/raw/v<version>/docs/media/goldeneye-gh-preview.gif" width="480" alt="GoldenEye 007 running natively on PC: Dam and Facility in widescreen, the Runway intro in the Original N64 preset, at max settings with the HD texture pack and with the Xbox 360 HD layer, Xbox 360 HD gameplay, and two community campaign mods">
</p>

This release includes everything from v0.6.0, which was built and tested but never published. Users upgrading from v0.5.0 therefore also get high-frame-rate support, the Apple Silicon build and the original control styles.

> [!NOTE]
> **Upgrading:** unpack the new version into a new folder and copy your ROM, `ge007.eep` and `ge007.ini` into its `data/` folder. Progress and settings carry over. Do not copy the old `pcmodels-*` and `pccg-*` folders; they are regenerated.

> [!NOTE]
> The downloads are not code-signed. On Windows, if SmartScreen appears, select **More info**, then **Run anyway**. For macOS, see [Getting started](#getting-started).

## Highlights

- **High frame rates at original speed.** Frame cap options of 90, 120, 144, 165 and 240, plus **Auto** to match the display. The simulation still runs at the N64's tick rate; additional frames are interpolated between ticks.
- **Smoother 120 Hz+ presentation.** Frame pacing stays locked to the display after a single late frame, and the crosshair and first-person weapon are now interpolated like the rest of the scene. Exclusive fullscreen on a fixed-refresh 120 Hz panel holds 120 fps (previously it could fall to 59).
- **All three regions in every download.** Each package contains the US, PAL and Japanese builds and starts the one matching the ROM in `data/`. The US version is supported; **PAL and Japanese are experimental**.
- **Audio on Linux.** Builds using SDL's PulseAudio or ALSA drivers could run without sound. This is fixed, and the release checks now block any build that would reintroduce it.
- **Drop-in mods.** A mod patch, modded `.z64`, or `.zip`/`.7z` containing one can be dragged onto the game window or executable and is imported in the background.
- **HD texture packs (opt-in).** `Video.TexturePack = <name>` loads PNG replacements from `mods/<name>/textures/`. Off by default.
- **Gyro aim.** Supported on controllers with a motion sensor (DualSense, Switch Pro, Steam Deck). Off by default.
- **macOS on Apple Silicon (experimental)** now ships all three region builds and passes the same build checks as Windows and Linux.
- **Clear ROM errors.** A missing or incorrect ROM now produces a message naming the expected file, instead of the window closing silently.

**Not included:** online play. No network play code is compiled into any v<version> download. Split-screen for two to four players works on every multiplayer map; a session with four physical controllers has not yet been tested on every platform.

## Downloads

| File | Platform |
|---|---|
| `goldeneye-pc-port-<version>-win64.zip` | Windows 10/11, 64-bit |
| `goldeneye-pc-port-<version>-linux-x86_64.tar.gz` | Linux x86-64 (glibc 2.29+), including Steam Deck |
| `goldeneye-pc-port-<version>-macos-arm64.tar.gz` | macOS 15+ on Apple Silicon (experimental) |

Each package contains the US, PAL and Japanese builds, runtime libraries, a README, license texts and the asset conversion tool. **No ROM or game assets are included.** All files are built by CI from this tag with a build-provenance attestation (see [Verifying the download](#verifying-the-download)).

## Getting started

1. Unpack the download. On Windows, do not run the executable from inside the zip.
2. Create a `data/` folder next to the executable and place your ROM in it, named for its region: `ge007.ntsc-final.z64` (US), `ge007.pal-final.z64` (PAL) or `ge007.jpn-final.z64` (Japanese). The [user guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/docs/user-guide.md#whats-a-rom) lists the expected SHA-1 hashes.
3. Start the game. The first launch takes a few extra seconds while assets are converted from the ROM. **F10** (controller: **Select**) opens the options menu.

**Steam Deck:** add the executable as a non-Steam game. The first run applies a 1280x800 fullscreen preset, and the options menu is fully controller-driven.

**macOS:** the build is not notarized, so Gatekeeper blocks it by default. Before the first launch, run the following once in Terminal, then start `./ge007.aarch64`:

```
xattr -dr com.apple.quarantine goldeneye-pc-port-<version>-macos-arm64
```

Alternatively, after the first launch is blocked, open **System Settings → Privacy & Security** and select **Open Anyway**.

## What's new

### Frame rate

- Frame cap options: **Auto**, 30, 60, 90, 120, 144, 165 and 240. Auto is the default on new installs; existing `ge007.ini` files keep their value. Interpolation engages only on displays faster than 60 Hz and adds one game tick of latency. The *Original N64* preset keeps 60 fps.
- Fixed at 120 Hz and above: the gun, Trevelyan and the watch blinking for one frame, and black notches in the top corners of a 16:9 image during fast turns.
- Exclusive fullscreen with VSync on a fixed-refresh 120/144 Hz panel could drop to about 60 fps. The game now detects this and recovers within a few seconds. Variable-refresh (G-Sync/FreeSync) displays are not affected.
- Starting in exclusive fullscreen no longer changes the monitor to the window size, and the shader compilation stutter on loading Surface 2 is removed.

### Regions

- Each download ships `ge007` (US), `ge007.pal` and `ge007.jpn`. The engine starts the build matching the inserted ROM. Misnamed, byte-swapped, truncated or wrong-region ROMs are rejected with a message naming the expected file.
- PAL and Japanese builds have passed the build checks on Windows, Linux and macOS, but not the full playtest the US build receives. PAL runs at the console's 50 Hz simulation rate.

### Mods and texture packs

- **Drop-in import** of patches (`.xdelta`, `.vcdiff`, `.bps`, `.ips`), modded `.z64` files, archives and prepared mod folders. Existing files are never overwritten, and a rejected mod leaves the game unmodded.
- **Tested with community campaign mods:** *Goldfinger 64* and *Tomorrow Never Dies 64* import from their published patches and play their own levels, characters and weapons (both are distributed by their authors; no mod content is included). A mod's changes to the game code itself are not applied; in *Tomorrow Never Dies 64* this makes Bond's models in the intro too small.
- **Gameplay-config mods** (`modconfig.txt`) adjust magazines, fire rates, ammo limits, damage, pickup amounts and weapon unlocks without modifying the ROM.
- **Texture packs** load from `mods/<name>/textures/`. Oversized images are downscaled, invalid files are rejected, and the *Original N64* preset disables packs.
- The community GoldenEye 007 HD pack can be converted with `tools_pc/texpack/gehd_build.py`. Palette-based textures are not matched yet. No pack content is included.
- **Xbox 360 HD layer** (experimental, off by default, `ini` only): reads level, character and weapon data from your own dump of the Xbox 360 version.

<p align="center">
  <img src="https://github.com/jkdansereau/goldeneye-pc-port/raw/v<version>/docs/img/shots/compare-runway.jpg" width="700" alt="The Runway intro in four modes: the Original N64 preset, the PC port default, the GoldenEye 007 HD texture pack and the Xbox 360 HD layer">
</p>

See the [modding guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/docs/modding.md) for details.

### Options

- New optional settings, all off by default and disabled by the *Original N64* preset: *Raise explosion limit*, *Sort see-through walls*, *No knockback (Bond)*, *No hitstun (Bond)*, *No damage sound*, *Endless death camera* and *Bodies stay*.
- **Restored multiplayer content** (*MP cut content*, off by default): the two cut maps the cartridge still has setups for, Statue Park and Cradle, on a second stage-select page, plus the extended character roster.
- *Skip intro*, *Mod*, *All unlocked* and *Mission timer* are grouped with the gameplay settings. The mission timer now matches the mission report.
- Crosshair color, size and opacity, widescreen FOV, camera speed-up and audio ducking are now available in the menu.

### Controls

- **Original control style:** the controller behaves as an N64 controller in levels, menus, the watch and the tank, with *Invert look* in every original style.
- **Gyro aim:** sensitivity, deadzone and calibration are under **Options → Controller**, shown when a gyro-equipped controller is connected.

### Saves and logs

- DexDrive and Controller Pak `.n64` dumps can be imported as saves.
- Emulator save import verifies the backup and writes to a temporary file first, so a full disk cannot corrupt the existing save.
- All log output is written to `data/ge007.log`, with the previous session kept as `ge007.prev.log`.

## Fixed

- No audio on Linux with SDL's PulseAudio or ALSA drivers.
- A false "hang" error and thread dump in the log while the game was running normally.
- A crash when pressing F12 (screenshot) on the menus after leaving a level.
- A rare hang at launch with a black window.
- Audio not resuming after the output device was removed and reconnected.
- Geometry disappearing when standing against a wall (#150), the first launch opening on the wrong monitor (#151), an end-credits crash on Linux and macOS (#152), a crash when a guard spawns wearing a hat (#153, #156), the file-select crest (#146), the Cradle catwalk shadow flicker, stale pixels beside the widescreen image on front-end screens, and a Windows stop error (0x119) on exit.
- Spurious OpenGL errors in the macOS log.
- Missing bounds checks when loading mod patches and texture pack files.

## Changed

- Windows: per-monitor DPI awareness, so fullscreen on a scaled 4K display uses native resolution.
- Linux: built in the Steam Runtime "sniper" container, lowering the requirement from glibc 2.38 to 2.29. SDL2 is bundled; zlib and OpenGL come from the system.
- Options menu layout fixes at large HUD scales. *Display mode* presets no longer reset the crosshair style.
- The front-end *Velocity* pointer mode is removed. Retired `ini` keys are ignored.

## Known issues

| Issue | Workaround |
|---|---|
| PAL and Japanese builds are experimental | Use a US ROM |
| macOS is experimental, tested on one Mac, and not notarized | See [Getting started](#getting-started); reports welcome |
| Steam Deck at 90 fps: frame drops in Bunker 1 and 2 firefights; Jungle slightly less smooth | Set the frame cap to 60 for those levels |
| Steam Deck at 90 Hz: occasional missed-refresh hitches on every level, felt as judder | Set the frame cap to 60 |
| Depot: part of one mid-level building can blink in and out | None yet |
| Surface 1: visible glitches along the treeline | None yet |
| Windows: the image can look hazy briefly after alt-tabbing | Recovers on its own after a few seconds |
| Windows: the game folder is in a path containing characters outside plain ASCII (an accented folder name, some non-Latin account names). The one-time first-launch asset conversion fails there, and the game closes at the title instead of reporting it | Unpack into a folder whose full path uses plain ASCII characters; a folder whose assets are already converted is unaffected |
| Split-screen with a keyboard and mouse plus a single controller stops at the multiplayer character select: player 2 cannot confirm a character | Use two controllers for split-screen |
| A brief audio gap at the start of a level | Settles once the level is running |
| Cradle's turret explosions may render incorrectly | Enable *Raise explosion limit* |
| Above 60 fps, one or two non-interpolated frames during very fast turns or room changes | None needed |
| Changing aspect ratio inside a level can briefly glitch the weapon model | Change it from the front-end options |
| Saves from v0.4.0 and earlier may contain unlocks from *All unlocked* | Not repaired automatically; keep a backup of `data/ge007.eep` |
| In widescreen, a faint distant building edge can show through fog | Cosmetic; 4:3 matches the N64 |

The full list is in the [known-issues table](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/ROADMAP.md#known-issues).

## Testing

The packages on this page were tested before publishing, each unpacked into a
fresh folder with only the ROM added.

| Platform | Results |
|---|---|
| Windows 10 | Build checks for all three regions (version stamp, no network code, options self-test, wrong-region rejection, soak). All 20 missions started through the menus with real keyboard and mouse input: 20/20 reached and exited cleanly. Stress runs (new-player session, random input, screenshots across level transitions) without crashes. |
| Linux (2011 laptop, Fedora, Intel HD 3000) | Clean first launch and asset conversion for each region, with audio. Build checks 15/15. All 20 missions through the menus: 20/20. Stress runs without crashes. |
| macOS (Apple Silicon M3) | All three region builds present. Build checks 15/15. |
| Steam Deck | All 21 level loads (20 missions plus the credits) without crashes, and a clean exit. |

The Linux package is built in the Steam Runtime "sniper" container and
requires nothing newer than glibc 2.29. Image comparison against reference
frames on the Steam Deck showed run-to-run variation on three levels; new Deck
reference frames are planned.

## Credits

f1zz1ec0ke (#137 frame interpolation, and consultation throughout), danturn (#95 macOS, #96, #97), Julio C. Rocha (#88 macOS groundwork), italoarruda (#106–#109), dolent (#120–#123), JosephAHK (#133), MST246 (#125), Dab (the Perfect Dark mod several port-layer routines follow), and everyone who filed an issue.

## Verifying the download

Each archive has a `.sha256` file:

```
sha256sum -c goldeneye-pc-port-<version>-win64.zip.sha256
sha256sum -c goldeneye-pc-port-<version>-linux-x86_64.tar.gz.sha256
shasum -a 256 -c goldeneye-pc-port-<version>-macos-arm64.tar.gz.sha256   # macOS
```

To verify which workflow and commit produced a file:

```
gh attestation verify goldeneye-pc-port-<version>-win64.zip --repo jkdansereau/goldeneye-pc-port
```

## License

The port's original code is MIT-licensed; the inherited decompilation is covered by [`NOTICE`](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/NOTICE). Third-party licenses are included in each download under `licenses/`. The downloads contain no ROM or game assets.

GoldenEye 007 and its characters belong to Nintendo, Rare, MGM, Danjaq, EON Productions and other rights holders in GoldenEye and James Bond. This is a non-commercial fan project, not affiliated with any of them. It was developed with AI coding agents under a single maintainer; see [About the project](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/docs/about.md#how-it-was-made).
