# Release gate driver

`tools_pc/release_gate.sh` runs the automatable pre-release checks and prints one
PASS / FAIL / SKIPPED table. It wraps `verify.sh` (pixel gate) and `levelbench.sh`
(scripted run, clean-quit and crash-log detection); every run ends through
`GE_QUITFRAME`, nothing is hard-killed.

```sh
tools_pc/release_gate.sh --dry-run all       # print what would run
tools_pc/release_gate.sh win                 # sweep vs win goldens + fire smoke + exit path
tools_pc/release_gate.sh deck <host>         # 21 levels via deckrunner (shortcut must be up)
GE_MAC_DIR=<remote game dir> tools_pc/release_gate.sh mac <host>
```

Options: `--secs N` (per-level run length, default 30), `--out DIR`. Hosts and
paths come only from arguments or env (`GE_WIN_DIR`, `GE_DECK_HOST`,
`GE_MAC_HOST`, `GE_MAC_DIR`, `GE_MAC_EXE`, `GE_MAC_BUILD_CMD`,
`GE_GATE_SSH_OPTS`). The Deck pixel compare is reported SKIPPED (640x480
goldens vs 1280x800 dumps); Mac has no goldens, so it is crash-free only. The
fire smoke is `GE_INPUTSCRIPT` `MLB1`/`MLB0` (D597, the D595 regression).
Remote job, result and script files are deleted after the summaries are pulled.

## Player-realistic tier: menu-driven level sweep + chaos (D1227)

Run on the **shipped artifact** of each desktop platform, in parallel (the boxes are independent):
Windows on `<pc2>` (`pdrive.ps1`, in a `schtasks /IT` job), macOS (`pdrive_posix.py`,
Accessibility for `sshd-keygen-wrapper`), Linux on the X220 (`pdrive_posix.py`, logged-in X11
desktop; also the low-end check). See `tools_pc/playerdrive/README.md`.

1. `stage_unlocked.py <install> <scratch>` then `menu_levels.py > levels.txt`: every solo mission
   reached through the menus. PASS = 20 `WAITLOG ok` + 20 `EXIT rc=0`, no crash log, no `[ERROR]` in
   any `*_exit.ge007.log`.
2. `p1.txt`, `p7.txt`, `f12t.txt` (+ `m1.txt` window/focus chaos): no crash, every run `EXIT rc=0`.

## Human playtest pass (maintainer, by hand)

The table certifies **build identity, crash-freedom, clean exit, settings round-trip and pixel
reproducibility**. It certifies nothing about *feel*, and several known issues in this release line
are by-eye by nature. `release_gate.sh` prints this block as a `SKIPPED` row and writes the checklist
to `<out>/playtest.txt`: a gate table with no playtest record beside it is not a release decision.

**Before you start** — this is also why a by-eye pass can silently break a later gate run:

1. Record what you are testing: `./ge007.x86_64.exe --version` prints the build stamp. If it prints
   `build : unknown`, the artifact cannot say what it was built from (D1150) — rebuild before
   playtesting. Note the exe md5 beside the checklist.
2. Copy the save and the ini aside first, and restore them before any later gate run. For this port
   they are **`ge007.eep`** and **`ge007.ini`**, both next to the executable (`$S/ge007.eep`,
   `port/src/libultra.c`); there is no `ge007_0.sav` and no `game.ini`, and no `QuickSave` key (D1156).
   The pixel gates need the canonical save state (`tools_pc/golden/ge007.eep`) and the gate-pinned ini
   (region `FpsCap` pin, `Window 640x480`, `DeckPresetApplied=1` — `verify.sh` writes its own copy per
   run, D1155) (D1152, D1129), and the reset selftest counts the option tree (D1123): a playtest that
   leaves a key on reads later as a selftest WARN or a REGRESSION row.
3. Note the **panel refresh** before playing. The Windows goldens are reproducible at 120 Hz; if the
   panel has moved to 60 Hz, differences against the goldens are expected and are not defects
   (D1152, D1147).

<!-- PLAYTEST-BEGIN -->
- [ ] **Movement feel, all four primitives**: walk/run, jump, sidestep, mouse look, against the N64
      (and XBLA if handy). Test both mouse modes — raw (`Input.MouseRawInput = 1`), and the legacy GEPD model
      (`Input.AimLegacyGepd = 1`; live choice `Input.AimMode` 0 = N64 / 1 = centred; D1181)
      (D640/D641/D642/D505/D1116). Tell to watch: a turn rate wrong in *one* mode only means the rate
      is being scaled twice.
- [ ] **Aim in a centre firefight**: Bunker 1 and Bunker 2, at 120 fps (Windows) and 90 fps (Deck if
      available). The softness here is **known-open** (D583, D585, D614) — report *where* it softens,
      not that it softens.
- [ ] **Audio at level start**: the first second of three different levels. A short silence at level
      start is known (D204, D1128). Dropout **during** play would be new.
- [ ] **Alt-tab / focus return (Windows)**: the hazy picture and slow recovery on fast repeated alt-tab
      were fixed by D974 (maintainer-confirmed 2026-10-29). Haze, or recovery taking more than a moment,
      is a regression (D578, D95, D974).
- [ ] **Dropped frames in dense levels**: play a minute in `jungle` and `surface2`, then count
      `D583 SLOW frame` lines in `data/ge007.log` (always logged; no key needed, D1181) (D583, D1148). Some at 60 Hz is expected; a wall of them is new.
- [ ] **Dam grate/decal clipping**: at the sliding edge and through the tower window/doorway — it must
      look like the N64 original. There is **no `QoLGrateClip` row in this build**: the key landed and
      was pulled the same day as pixel-null (D1124), so do not go looking for the toggle. The
      tower-window/doorway artefact is the game's own portal-descent admission test and is faithful;
      it is open as a maintainer decision (D1125) — report it `KNOWN (D1125)`, never as a broken
      setting (D436, D437, D1124).
- [ ] **Every F10 value row does what its label says**: the rows `settings_cycle.sh` enumerates are the
      rows the build has — `D321` crosshair colour, `D241`, `D625` widescreen FOV, `D977`, `D1067`,
      `D1064`, `D1106`/`D1111` camera speed-up, `D1057` audio ducking, `D595`/`D597` mouse aim. The gate
      proves the values apply and restore; only a human can tell whether the change is visible and
      correct. A label in this list that is **not** in the cycle's row list is a stale checklist item,
      not a missing feature (D1156: `QoLGrateClip` was pulled, and the `D1120` wall/prop lighting row was
      never landed — it is deferred to 1.0).
- [ ] **Cradle at 16:9, 120 Hz**: fight Trevelyan and turn hard left/right while looking up. The gun
      and Trevelyan must not blink for a frame (D1199), and the top corners outside the 4:3 area must
      not show black notches (D1200). Do NOT open F10 first: its overlay repaints the window and hides
      the D1200 class. Launch through the kit (`-level_41`) *and* once from the menus: the two paths
      differ in `current_menu` (porting-notes D114).
- [ ] **Attract/demo pacing** (D634) and **ending credits** (D582, issue #152; normal missions end on the report screen, not credits. **Reach them by finishing Cradle** -- a direct `-level_54` boot plays only the Cuba cutscene and drops back to the title before frame 1200, because the credits are started by Cuba's stage script (`AI_CreditsRoll`), which a cold boot never reaches; `verify.sh` documents the same; found in the 2026-11-24 playtest): the attract
      loop paces like the N64, the credits roll without text glitches.
- [ ] **Deck, if available**: 90 fps Bunker 1/2 firefight (known soft), and joystick vs mouse aim
      (D1117).
<!-- PLAYTEST-END -->

**Report shape per item:** `PASS`, `KNOWN (<Dxx>)`, or `NEW` — and for `NEW`: the level, the exe md5,
the panel refresh, and every ini key you had set. `KNOWN` updates the existing ROADMAP row; `NEW` gets
a new row. The filled `<out>/playtest.txt` is the record that the pass happened.

## Cutting the artifacts on Windows: traps and the procedure that worked (2026-11-15)

Recorded from the v0.7.0 re-issue (line `ae3d6c62`). Each trap cost a rebuild or produced a false gate row.

**Builds (three regions, stamped):**
- `build-pc.sh`'s native PowerShell re-exec has no `git` on PATH and ignores `BUILD_DIR`. So every region
  builds into `build-pc/` (the bundler accepts that layout), and the stamp falls back to `unknown` (D1150).
  Stamp through the CMake cache, per region, then clear it:
  `cmake -S . -B build-pc -DROMID=<r>-final -DGE_BUILD_HASH=<line tip>`, `./build-pc.sh <r>-final`, and at the
  end `cmake -S . -B build-pc -U GE_BUILD_HASH`. Stamp the **rebuilt release-line tip**, not the `main` sha:
  run `artifact_gates.sh --tier identity,leak` from a clone checked out at that line tip.
- Rename leftover `build-pc-{pal,jpn}/` exes from an older cut before bundling, so de-duplication by name
  cannot pick a stale binary.
- `artifact_gates.sh --exe <path>` assumes NTSC; add `--region pal|jpn`.
- Linux: WSL **Ubuntu-24.04**, `gcc-14`, `RelWithDebInfo`, a fresh clone on WSL's own disk, one build dir per
  region (`build-linux`, `build-linux-pal`, `build-linux-jpn`), `-DGE_BUILD_HASH=<line tip>`, then
  `tools_pc/bundle-linux.sh 0.7.0-<tip>`. Check `strings <exe> | grep -oE 'GLIBC_2\.[0-9]+' | sort -V | tail -1`
  is 2.38 or lower (Deck, D1135). From Git Bash, call WSL as `MSYS_NO_PATHCONV=1 wsl.exe -d Ubuntu-24.04 -- bash
  /mnt/c/.../script.sh` with an LF script file; inline `bash -lc '...'` loses `$` expansions.
- The frozen converters only need re-freezing when `tools_pc/dist/prepare-assets/` or
  `tools_pc/build-convert-py38.sh` changed since the last freeze (D1146).

**Game-running gates on a second Windows box (`<pc2>`), not the maintainer's desktop:**
- The box needs its logged-on session attached to the console (`tscon 1 /dest:console`) to get a real display
  mode, the panel at 120 Hz (the Windows goldens' regime, D1152), and every game run started from an
  interactive scheduled task (`schtasks /Create ... /IT`, then `/Run`): an ssh-started process has no desktop.
- No MSYS2 is needed: a portable Git for Windows (bash + coreutils) plus a plain CPython is enough
  (the gate's Python helpers are stdlib-only). Stage a `git archive` of the tip, the repo's `data/` (three ROMs
  + sidecars), `build-pc/`, `build-pc-pal/`, `build-pc-jpn/` with the five runtime DLLs next to each exe, and
  `build-pc/data/` with the NTSC ROM, sidecars and `tools_pc/golden/ge007.eep`.
- `release_gate.sh win` runs `verify.sh` without `--no-build`, so on a box with no CMake the sweep row reads
  `BUILD FAILED`; run `verify.sh sweep --platform win -j 1 --require-refresh 120 --no-build` on its own.
- A GPU other than the golden-capture one can move pixels: before calling a REGRESSION row real, rerun that
  level with the **previous line's exe on the same box**. Same difference on both = the box, not the release.
- Read which frames fail before blaming the GPU. A rasterizer difference shows on every captured frame of a
  level; a row that fails on its **last** frame only is more likely simulation or pacing drift on a slower box
  (D966 class). The 2026-11-15 sweep on `<pc2>` flagged runway (frame 900), frigate (1400), streets (1000) and
  depot (1400), each on that one frame; streets' coarse score already swung 1.88-6.48 between paired runs on
  the golden box (2026-10-24). Unconfirmed reading, not a verdict: the previous-exe rerun above still decides.
  If the previous exe is clean on the same box, look at tick pacing (D1213, D1218) before render code.
  **Result (2026-11-16, bundle exe `72c3def4` vs the `8b64e3fb` line exe, same box, 120 Hz, `-j 1`):** runway and
  depot PASS on every run (4 + 4); frigate and streets land on the same few discrete states with either exe
  (frigate 0.991875; streets 2.066875 / 6.47625) and each exe picks different ones run to run. The new exe failed
  2 of 12 frigate+streets reruns (frigate 13.1% at frame 1000 once, streets 1.26% at frame 1400 once), the old exe
  0 of 12: too few runs to tell apart, no rerun reproduced a row, and the alternate frames are simulation states, not
  raster differences. Not a regression by the rerun rule; watch the rate at the next gate. Logs:
  `scratch/out/relgate2/res/` (gitignored).
- Run the pixel reruns and one soak on the **exes that are in the bundle**. A rebuild after a comment-only
  change is a new binary; the 2026-11-15 gate ran on the build before the last hygiene commit.
- Clean-machine smoke of the zip: unpack into an empty folder, put only the ROM in `data/`, PATH limited to
  the system dirs (no MinGW), launch a level with `GE_QUITFRAME`; the first launch must generate
  `pccg-*`/`pcmodels-*` itself.
- Never commit that box's hostname or account name (rule 1): it is `<pc2>` in tracked text.

## Tag convention, and what CI itself gates (v0.7.0, 2026-11-26)

**Tag grammar (CI enforces it; `ci.yml` `release` job).** A pushed tag must equal `v$(GE007_VERSION)` from
`CMakeLists.txt` or the release job fails. A plain `vMAJOR.MINOR.PATCH` creates a **draft full release**; a
suffixed tag (`v0.8.0-rc1`, `-beta2`) creates a **draft pre-release** -- that is the convention for anything
meant to be tried and replaced, and it is what keeps `releases/latest` (the README download button and the
`Game.CheckUpdates` endpoint, which ignores pre-releases) pointing at a real release (D1228). Publishing is
always a maintainer act on GitHub; CI never publishes.

**What CI gates on the binaries it publishes** (added pre-cut, D1229): the Linux job fails any published exe
whose `PT_TLS` exceeds 16 KiB (the D1225 no-sound class); the macOS job builds all three regions on a tag and
then fails unless the tarball contains exactly `ge007.aarch64`, `ge007.pal.aarch64`, `ge007.jpn.aarch64`;
`bundle-win.sh` verifies the engine's PE import closure and refuses a bundle with a ROM or oversized blob.

**What CI cannot gate:** every tier that *launches* the game (`artifact_gates.sh` selftest / wrong-region /
soak, the menu sweep, chaos, the pixel sweep) needs a ROM, and no ROM may exist in a CI artifact job. Those
tiers are what the four-box wave on the downloaded CI assets is for -- the published files have never been
executed anywhere until that wave runs them.

**Where the gates must run:** `artifact_gates.sh` compares each exe's embedded stamp against the HEAD of the
checkout it is run from, so gating a line-tip artifact from a `main` checkout fails the identity tier by
construction (D83 item 4). Run them from a worktree at the line tip, with `git` resolvable in that shell and
the `data/` ROMs + `pccg-*` / `pcmodels-*` sidecars staged in that worktree.
