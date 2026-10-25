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

## Human playtest pass (maintainer, by hand)

The table certifies **build identity, crash-freedom, clean exit, settings round-trip and pixel
reproducibility**. It certifies nothing about *feel*, and several known issues in this release line
are by-eye by nature. `release_gate.sh` prints this block as a `SKIPPED` row and writes the checklist
to `<out>/playtest.txt`: a gate table with no playtest record beside it is not a release decision.

**Before you start** — this is also why a by-eye pass can silently break a later gate run:

1. Record what you are testing: `./ge007.x86_64.exe --version` prints the build stamp. If it prints
   `build : unknown`, the artifact cannot say what it was built from (D1150) — rebuild before
   playtesting. Note the exe md5 beside the checklist.
2. Copy `ge007_0.sav` and `game.ini` aside first, and restore them before any later gate run. The
   pixel gates need the canonical ini (region `FpsCap` pin, `QuickSave=1`) and the canonical save
   state (D1152, D1129), and the reset selftest counts the option tree (D1123): a playtest that
   leaves a QoL key on reads later as a selftest WARN or a REGRESSION row.
3. Note the **panel refresh** before playing. The Windows goldens are reproducible at 120 Hz; if the
   panel has moved to 60 Hz, differences against the goldens are expected and are not defects
   (D1152, D1147).

<!-- PLAYTEST-BEGIN -->
- [ ] **Movement feel, all four primitives**: walk/run, jump, sidestep, mouse look, against the N64
      (and XBLA if handy). Test both mouse modes — raw, and with `MouseLegacyRateScale=1`
      (D640/D641/D642/D505/D1116). Tell to watch: a turn rate wrong in *one* mode only means the rate
      is being scaled twice.
- [ ] **Aim in a centre firefight**: Bunker 1 and Bunker 2, at 120 fps (Windows) and 90 fps (Deck if
      available). The softness here is **known-open** (D583, D585, D614) — report *where* it softens,
      not that it softens.
- [ ] **Audio at level start**: the first second of three different levels. A short silence at level
      start is known (D204, D1128). Dropout **during** play would be new.
- [ ] **Alt-tab / focus return (Windows)**: hazy picture and slow recovery on fast repeated alt-tab are
      known (D578, D95). Confirm it still recovers fully within a few seconds.
- [ ] **Dropped frames in dense levels**: `FrameStat=1` for a minute in `jungle` and `surface2`; note
      `SLOW` frames (D583, D1148). Some at 60 Hz is expected; a wall of them is new.
- [ ] **Dam grate/decal clipping**: at the sliding edge and through the tower window/doorway, with
      `QoLGrateClip` both off (must look like the N64 original) and on (must look better, no new seam)
      (D436, D437).
- [ ] **Every F10 value row does what its label says**: `D321` crosshair, `D241`, `D625` widescreen FOV,
      `D977`, `D1067`, `D1064`, `D1106`/`D1111` camera speed-up, `D1057` audio ducking, `D595`/`D597`
      mouse aim, `QoLGrateClip`, `D1120` prop lighting. The gate proves the values apply and restore;
      only a human can tell whether the change is visible and correct.
- [ ] **Attract/demo pacing** (D634) and **mission-end credits** (D582, D1118, issue #152): the attract
      loop paces like the N64, the credits roll without text glitches.
- [ ] **Boss and mini-game fights** (D630, D554): play at least one of each.
- [ ] **Deck, if available**: 90 fps Bunker 1/2 firefight (known soft), and joystick vs mouse aim
      (D1117).
<!-- PLAYTEST-END -->

**Report shape per item:** `PASS`, `KNOWN (<Dxx>)`, or `NEW` — and for `NEW`: the level, the exe md5,
the panel refresh, and every ini key you had set. `KNOWN` updates the existing ROADMAP row; `NEW` gets
a new row. The filled `<out>/playtest.txt` is the record that the pass happened.
