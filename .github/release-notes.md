# GoldenEye 007 PC Port — v<version>

<p align="center">
  <img src="https://github.com/jkdansereau/goldeneye-pc-port/raw/v<version>/docs/img/shots/feature-splitscreen.jpg" width="340" alt="2-player split-screen multiplayer in the port">
  <img src="https://github.com/jkdansereau/goldeneye-pc-port/raw/v<version>/docs/img/shots/feature-options.jpg" width="340" alt="The PC options menu: custom crosshair colour sliders">
</p>

**v<version> also contains everything from v0.6.0**, which was built and tested in October but never published. If you are coming from v0.5.0, the frame-rate work above 60, the Apple Silicon download and the original-controls work are part of this release too.

> [!NOTE]
> **Updating?** Your progress and settings carry over. Unpack the new version into a new folder and copy your ROM, `ge007.eep` and `ge007.ini` into its `data/` folder. Leave the old `pcmodels-*` and `pccg-*` folders behind; the new version makes its own.

> [!NOTE]
> The downloads aren't code-signed. On Windows, if SmartScreen appears, click **More info**, then **Run anyway**. On macOS, see [Getting started](#getting-started).

## Highlights

- **120 fps and beyond, at original speed.** 90, 120, 144, 165 or 240, or **Auto** to match your display (up to 240). The game still simulates at the N64's tick rate; the extra frames are blended between ticks — the camera, the level, the sky, and each guard, door and object along its own motion. A rework of f1zz1ec0ke's #137.
- **A long smoothness pass on that path.** From the maintainer's playtest: the pace no longer drops its display lock on a single late frame (D1197), and the aim sight and the first-person gun now move between game ticks like the rest of the picture instead of jumping every second frame (D1216, D1217). On a fixed-refresh 120 Hz panel in exclusive fullscreen the game holds 120 presents a second (it had fallen to 59; D1218).
- **All three regions ship in every download.** Each package carries the US, PAL and Japanese builds, and the engine starts the one that matches the ROM you actually put in `data/`. The US version is the supported one; **PAL and Japanese are included and experimental**.
- **Sound on Linux.** On PulseAudio/ALSA systems (Fedora-class distros, Ubuntu) the v0.7.0 line ran silent — no audio device opened. Fixed; the artifact gate now fails any Linux build whose thread-local data is big enough to re-introduce it, and CI runs that check on the binaries it publishes.
- **Drop-in mods.** A mod patch, a mod `.z64`, or a `.zip`/`.7z` holding one of them can be dragged onto the running game or onto the executable and is imported in the background. `mods/<name>/` is read at boot; the options menu has a *Mod* row.
- **HD texture packs (opt-in).** `Video.TexturePack = <name>` loads PNG replacements from `mods/<name>/textures/`. Off by default, so a fresh install looks exactly like the previous release.
- **The XBLA HD layer, off by default.** The port can read HD level, character and weapon data from your own copy of the Xbox 360 release. It ships disabled and is ini-only (`Mod.XblaHd`); treat it as experimental.
- **macOS on Apple Silicon (experimental), now on equal footing with the other builds.** The download ships all three region exes, and the macOS build passed the same artifact gates as Windows and Linux.
- **Fewer crashes on the rough edges:** a missing or wrong ROM now says what is wrong instead of closing the window without a word, F12 on the menus after leaving a level no longer crashes, and a rare no-frame hang at launch is fixed.

**Not in this release, so you can stop looking for it:** online co-op (no network code is compiled into any v<version> download). Split-screen is in, and 2-4 players work on every multiplayer map; what has not been verified since that work landed is a **four-pad** session with four real controllers on each platform, and that stays a 1.0 item.

## Downloads

| File | Platform |
|---|---|
| `goldeneye-pc-port-<version>-win64.zip` | Windows 10/11, 64-bit. US, PAL and JP ROMs. |
| `goldeneye-pc-port-<version>-linux-x86_64.tar.gz` | Linux x86-64 (glibc 2.29+), including Steam Deck. US, PAL and JP ROMs. |
| `goldeneye-pc-port-<version>-macos-arm64.tar.gz` | macOS 14+ on Apple Silicon (experimental). US, PAL and JP ROMs. |

Each download is ready to run: it carries its runtime libraries, a README, the license texts and the one-time asset tool. **No ROM and no game assets are included; you need your own GoldenEye 007 ROM.**

These files are built by CI from this tag (Windows, Linux in a pinned Steam Runtime container, macOS on a Mac runner), each with a GitHub build-provenance attestation — see [Verify the download](#verify-the-download). They were then run on the four machines in [What was tested](#what-was-tested-before-publishing) before this page was published.

## Getting started

1. Unpack the download. On Windows, don't run the exe from inside the zip.
2. Make a `data/` folder next to the executable and put your ROM in it, named for its region: `ge007.ntsc-final.z64` (US), `ge007.pal-final.z64` (PAL) or `ge007.jpn-final.z64` (Japanese). The [user guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/docs/user-guide.md#whats-a-rom) lists the filenames and SHA-1s and how to check yours.
3. Start the game. The first start takes a few extra seconds while it prepares the game files from your ROM. **F10** (controller: **Select**) opens the options menu.

**Steam Deck:** do the steps on the Deck, then add the executable as a non-Steam game. It applies its own display preset on the first run (fullscreen 1280x800) and remembers that it did, and the options overlay is fully controller-driven.

**macOS (experimental):** the app is not signed with a Developer ID or notarized, so Gatekeeper blocks a downloaded copy. After unpacking and before the first launch, run this once in Terminal, then start `./ge007.aarch64` from the folder:

```
xattr -dr com.apple.quarantine goldeneye-pc-port-<version>-macos-arm64
```

Or download it in Terminal, which skips that step:

```
curl -L https://github.com/jkdansereau/goldeneye-pc-port/releases/download/v<version>/goldeneye-pc-port-<version>-macos-arm64.tar.gz | tar xz
```

Without Terminal: after macOS blocks the first launch, open System Settings → Privacy & Security and click **Open Anyway** next to the `ge007.aarch64` message.

## What's new

### Frame rate and smoothness

- **Auto, 30, 60, 90, 120, 144, 165 and 240** in the F10 *Frame rate cap* row. Auto is the default on fresh installs; an existing `ge007.ini` keeps its value. Above 60 the port draws extra frames between game ticks by blending the previous and current frame; it only engages when the display is faster than 60 Hz, costs one game tick of latency, and the *Original N64* preset keeps 60.
- **120 Hz and above, from the maintainer's playtest:** the pacing now locks to the display and no longer flaps after a single late frame; the crosshair and the first-person gun blend between ticks like everything else (they had been jumping every second frame, most visibly when auto-aim pulled them onto a guard); the gun, Trevelyan and the watch no longer blink for a frame; black notches in the top corners of a 16:9 picture on fast turns are gone.
- **Exclusive fullscreen with VSync on a fixed-refresh 120/144 Hz panel** could fall to about 60 fps (every second frame dropped). The game now detects that and recovers within a few seconds; G-Sync/FreeSync displays are never affected.
- Booting straight into exclusive fullscreen no longer switches the monitor to the window size, and the first-compile hitch at Surface 2's load is gone (more shaders are compiled at startup).
- Closing the window from inside a level shuts the renderer down cleanly.

### Regions

- Every download ships `ge007` (US), `ge007.pal` and `ge007.jpn`. Insert a PAL or Japanese ROM and the engine hands off to the matching build, so a PAL ROM can no longer be run by the US build by accident. A ROM that is misnamed, byte-swapped, truncated or from another region is rejected with a message that names the file it expects.
- The US version is the supported one. **PAL and Japanese are included and experimental:** they have passed the artifact gates on all four platforms, per-level crash sweeps on Windows, and the region golden-frame checks, but not the full menu-by-menu playtest the US build gets. PAL runs the game at the console's 50 Hz simulation rate.

### Content: mods, texture packs, HD layer

- **Drop-in import:** drag a patch (`.xdelta`, `.vcdiff`, `.bps`, `.ips`), a mod `.z64`, a `.zip`/`.7z` holding one of those, or a prepared mod folder onto the running game or onto the executable. It is copied into `data/mods/` and imported in the background; a notice in the top-left corner shows progress and outcome. Nothing is overwritten and a refused mod leaves the game running unmodded.
- **Preparing a mod yourself:** `tools_pc/modprepare.py` (in a source checkout; the bundled converter in a download) makes a mod folder from a patch or a full mod ROM, or starts a new one from a commented template.
- **Gameplay-config mods (`modconfig.txt`):** a mod can retune the game's own tables — magazines, fire rates, ammo limits, a damage multiplier, pickup amounts, all-weapons-unlocked — with no ROM bytes and no patch.
- **HD texture packs:** `Video.TexturePack = <name>` selects `mods/<name>/textures/` (the legacy `data/texpacks/<name>/` still works). Pack images larger than your GPU allows are downscaled instead of dropped. Oversized replacements and badly named files are refused rather than crashing the renderer. The *Original N64* preset turns packs off.
- **Community HD pack matching:** the fingerprint-named files of the community GoldenEye 007 HD pack are now matched to the port's texture numbers for the non-CI and font sets (the CI palette keys are still open); `tools_pc/texpack/gehd_build.py --fill` layers your own upscale under a community pack. No pack ships with this repository.
- **XBLA HD layer (experimental, ini-only, off by default):** `Mod.XblaHd`, `Mod.XblaChars`, `Mod.XblaGuns` and `Mod.XblaDump` read level, prop, character and weapon data from your own copy of the Xbox 360 release. The loader does not even look for a dump while it is off. Expect gaps and expect the format work to change.

### Options and gameplay toggles

- New opt-in rows, all **off by default** and all forced off by the *Original N64* preset: *Raise explosion limit* (the original game's 6-explosion pool silently drops turret and grenade explosions in a heavy firefight), *Sort see-through walls* (railings, grates and panes draw far to near), *No knockback (Bond)* and *No hitstun (Bond)* (match 007 Plus's Damage Knockback / Damage Hitstun), *No damage sound* (mutes only Bond's hit sound), *Endless death camera* (loops the death replay like 007 Plus), and *Bodies stay* — which no longer blocks doors or breaks scripted bodies on Cradle.
- Convenience rows moved next to the gameplay toggles: *Skip intro*, *Mod*, *All unlocked*, *Mission timer*. The mission timer now matches the mission report (it had been counting the intro).
- The enemy knockback / flinching rows are hidden from F10 (their ini keys still work); the multiplayer cut-content rows are folded into one *MP cut content* setting.
- Crosshair colour, size, opacity and health-based colour, widescreen FOV, camera speed-up and audio ducking are all now rows in the menu.

### Controls

- **Original control style as an N64 controller:** with *Control style* = Original, your pad behaves as an N64 controller in levels, menus, the watch and the tank, and *Invert look* works in every original style. Rebindable per player in the ini.
- **Gyro aim:** a pad with a motion sensor (DualSense, Switch Pro, the Steam Deck's own gyro) can turn the view. Off by default; sensitivity, deadzone and calibration are in Options → Controller, and the rows only appear when a pad with a gyro is connected.

### Saves and logging

- DexDrive / Controller-Pak `.n64` dumps can be imported as GoldenEye saves.
- Importing an emulator save now confirms its backup was fully written before it replaces your save, and writes the converted save to a temporary file first, so a full disk can no longer leave you without a good copy.
- Every log line is also written to `data/ge007.log` (the previous run is kept as `ge007.prev.log`), so a report can carry the session, not just a crash log.

## Fixed

- **No sound on Linux** with SDL's PulseAudio or ALSA drivers: a 64 KiB thread-local buffer was larger than SDL's audio-thread stack, so the audio thread never started. The game ran silent on Fedora-class distros; the Deck hid it by using its own driver. (D1225)
- **A false "hang" report**: the frame watchdog could log an error and dump a full thread report while the game was still rendering normally. The game had not hung; the dump was wrong, and a player would have attached it to a bug report. (D1226)
- A missing, misnamed, byte-swapped, wrong-region or truncated ROM no longer makes the window vanish without a word: a message box says what is wrong and, where it can, names the exact file to use. (D1222)
- Pressing F12 (screenshot) on the menus after leaving a level could crash the game. (D1221)
- A rare hang at launch where the window stayed black and never reached the title: a race in the port's timer code erased a re-armed one-shot timer. (D1223)
- If the audio device can't be reopened (a headset unplugged, for instance), the game keeps trying every two seconds instead of staying silent until restart.
- Geometry vanishing when you stand against a wall (#150), the first launch opening on the wrong monitor (#151), the end-credits crash on Linux and macOS (#152), a crash when a guard spawns wearing a hat (#153, #156), the file-select crest (#146), the Cradle catwalk shadow flicker, stale pixels beside the widescreen picture on front-end screens, and a Windows blue screen (0x119) on exit.
- On Apple Silicon Macs, three selftest and soak checks failed on log noise rather than on anything broken: missing legacy-OpenGL entry points the port never calls were logged as errors. They are now notes. (D1224)
- Bounds checks on mod patch files and mod texture bands, a texture-copy fix for texture packs, and a refresh-rate re-query when a resolution change keeps the same Hz.

## Changed

- Windows: per-monitor DPI awareness, so fullscreen on a scaled 4K display is native resolution.
- The Linux bundle is built in a pinned Steam Runtime "sniper" container, so it needs glibc 2.29 or newer (measured on the shipped builds) instead of the 2.38 the earlier Linux builds needed. SDL2 ships in the folder; zlib and OpenGL come from your system.
- F10 dropdowns stay inside the settings box; slider labels fit at HUD scale 150; the crosshair look is no longer reset by the *Display mode* presets.
- The old front-end *Velocity* pointer mode is removed; retired ini keys are ignored quietly.

## Known issues

| Issue | Impact | Workaround |
|---|---|---|
| PAL and Japanese ROMs ship in every package but are **experimental** | Region coverage | The US (NTSC-U) ROM is the supported one. PAL runs at the console's 50 Hz simulation rate |
| macOS (Apple Silicon) is experimental, tested on one Mac, and not notarized | Platform | Run `xattr -dr com.apple.quarantine <folder>` before the first launch; reports welcome |
| On the Steam Deck at 90 fps, firefights in the centre of Bunker 1 and 2 can drop several fps; Jungle can feel slightly less smooth | Performance, Deck only | Set the frame cap to 60 for those levels |
| After alt-tabbing away on Windows, the picture can look hazy until it settles; fast repeated alt-tab is wonkier and takes longer | Cosmetic, Windows | It recovers on its own; alt-tab again or give it a couple of seconds |
| The first second of a level can be quiet for a moment, and a few sound blocks are dropped at level start | Cosmetic, audio | It settles once the level is running; no fix has been applied yet (D1128) |
| Cradle's turret explosions may draw wrongly | Cosmetic | Opt-in *Raise explosion limit* (D1201) |
| Above 60 fps, a very fast turn or a room change can show one or two unblended frames, a few times a minute | Cosmetic, high frame rates | None needed; a 60 Hz display never takes this path |
| Changing aspect ratio inside a level can briefly glitch the gun/hand model, rarely | Cosmetic, one-off | Change the ratio from the front-end PC Options, or accept it |
| Launching straight into a level with the developer argument `-level_NN` leaves later menus and attract demos with too little texture memory (garbage icons, rainbow water) | Cosmetic, developer/test launches only | Quit and relaunch without `-level_` (D1220) |
| Saves from v0.4.0 and earlier can hold fake unlocks from `All unlocked` | Save data | Not repaired automatically. Since v0.5.0 the option never writes the save; keep a backup of `data/ge007.eep` from before you used it |
| The first frame of a level takes a little longer while its textures upload | Brief FPS-counter dip | None needed |
| Far objects almost fully in fog are now hidden as on the N64, except in widescreen where a faint distant building edge can still show (e.g. Surface's dish from the start area); 4:3 matches the N64 | Cosmetic | Higher Draw/LOD distance shows more |
| No Intel Mac or ARM Linux builds | Platform | Apple Silicon only; ARM Linux is on the roadmap |

The Dam guard-tower window/doorway artefact is the game's own portal-descent behaviour, reproduced faithfully — it is an open decision, not a setting (D1125). The full list, with root causes, is the [known-issues table](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/ROADMAP.md#known-issues).

## What was tested before publishing

Each of the three files above was run from a fresh folder with only the ROM in `data/`, on four machines: a Windows 10 PC (120 Hz panel, NVIDIA GPU), an Apple Silicon MacBook (M3, macOS 15), an older Linux laptop (Fedora, Intel HD 3000 graphics — deliberately low-end) and a Steam Deck (SteamOS, Game Mode).

- **All three region builds in each package** were checked for identity (the stamp each exe reports), for the absence of any network or co-op code, for their options selftests, for rejecting a ROM of the wrong region, and for a 60–90 second soak: **15/15 on Windows, 15/15 on macOS, 15/15 on the Linux laptop** (3 regions x 5 checks).
- **Every mission through the front end, with real OS input:** all 20 solo missions were started through the menus — no level launch commands, the mouse pointer and keyboard only — on Windows, macOS and the Linux laptop: **20/20 reached, 20/20 exited cleanly**, no crash logs, no error lines.
- **Crash-free run through all 21 level loads** (the 20 missions plus the credits stage) on macOS and on the Steam Deck, with exact frame counts and an orderly exit: **21/21 PASS**.
- **Chaos passes:** a scripted new-player run (menus, briefing, first level), a random-input "masher", screenshots taken across level transitions, and on macOS app-switching, minimize/restore, native fullscreen in and out, window resize and Cmd+Q — **no crashes, every exit code 0**.
- **First-launch asset conversion** from the shipped archives themselves (ROM only, no pre-extracted files): **PASS on all four**, including sound on Linux.
- **Pixel comparison against recorded reference frames:** the Windows build reproduces the committed reference captures (21-level sweep in its pinned pacing regime, plus the PAL and Japanese Dam frames against their own sets). On the Deck the gate runs its **structural** tier — every level renders as a real, correctly framed frame of the right size and content — and the Deck's per-pixel tier was not gated for this release: the Deck reference frames are from 2026-10-06 and the game state, not the render, drifts between runs on that hardware. Re-cutting the Deck reference frames is a post-release item. The macOS per-pixel tier is opt-in for the same reason (its 60 Hz panel does not give the pinned regime the Windows goldens were captured at).
- A **human playtest pass by the maintainer on this code**: 120 Hz pacing feel on a 120 Hz panel, Cradle (the railing spot, Trevelyan, the watch, bodies staying), alt-tab behaviour, audio at level start, the explosion limits, the F10 option rows and the end credits — that pass is what surfaced D1220-D1223. The by-eye checklist in `docs/dev/RELEASE-GATE.md` is re-walked on the published files before this page goes up; the four-pad split-screen row on it is still open (see above).
- PII scrub and legal/copyright review reports run clean on this tree before it was published.

## Thanks

f1zz1ec0ke (#137, the frame-interpolation design this release reworks, plus consultation throughout), danturn (#95 macOS, #96, #97), Julio C. Rocha (#88, the first macOS groundwork), italoarruda (#106, #107, #108, #109), dolent (#120-#123), JosephAHK (#133), MST246 (#125), Dab (the Perfect Dark mod whose layout several port-layer routines follow), and everyone who filed an issue.

## Verify the download

Each archive is published with its own `.sha256` sidecar:

```
sha256sum -c goldeneye-pc-port-<version>-win64.zip.sha256
sha256sum -c goldeneye-pc-port-<version>-linux-x86_64.tar.gz.sha256
shasum -a 256 -c goldeneye-pc-port-<version>-macos-arm64.tar.gz.sha256   # macOS
```

Build provenance (which workflow and which commit produced the file) is attached by CI:

```
gh attestation verify goldeneye-pc-port-<version>-win64.zip --repo jkdansereau/goldeneye-pc-port
```

## License and rights

MIT for this port's own code; the inherited decompilation is covered by [`NOTICE`](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/NOTICE). The downloads contain no ROM and no game assets — you supply your own. Nintendo, Rare, MGM, Danjaq and EON Productions hold the rights to GoldenEye 007 and its characters, along with any other rights holder in GoldenEye or James Bond; the names are used here only to say which game this port runs. Vendored third-party components and their licenses are listed in `NOTICE` and travel in each download under `licenses/`.

---

Built on the [GoldenEye 007 decompilation](https://github.com/n64decomp/007) and modelled on the [Perfect Dark PC port](https://github.com/fgsfdsfgs/perfect_dark). A non-commercial fan project, not affiliated with any rights holder. Developed with AI coding agents directed by one maintainer; see [About the project](https://github.com/jkdansereau/goldeneye-pc-port/blob/v<version>/docs/about.md#how-it-was-made).
