# LLM spot-check harness (D1031)

Lets an agent look at a spot in a level by itself: put the camera where a
thing is, shoot it from several angles, compare env-switch variants, and read
the result as one image. For "does X draw wrong, and which switch is it?"
questions that otherwise wait on a person at the screen. Works for any level
and any fork that keeps the `GE_*` env hooks.

## Pieces

| Piece | What |
|---|---|
| `GE_PROPDUMP=<file>` | One JSON line per obj / door / chr / weapon prop: `i`, `type`, `model` (the `PitemZ` / `c_item_entries` file name), `pos`, `radius`, `flags`, `rooms`. Written `GE_SHOTSTART` frames after the level is up. Read-only. |
| `GE_SHOTLIST=<file>` | Lines `name x,y,z,lx,ly,lz[,room]`. The game visits each view, holds it `GE_SHOTSETTLE` frames (8), writes `<GE_SHOTOUT>/<name>.png`, quits with `video: quit requested` after the last. |
| `GE_SHOTOUT`, `GE_SHOTSETTLE`, `GE_SHOTSTART` | Output dir (default `scratch/spot`, must exist), settle frames, start delay (30). |
| `GE_SHOTGAME=1` (D1044) | `GE_SHOTSTART` counts from the first frame of gameplay (`g_CameraMode == CAMERAMODE_FP`), logged as `gameplay began at tick N`; `GE_SHOTGAMEMAX` is the give-up tick. |
| `GE_SHOTINFO`, `GE_SHOTSCOUT=1` (D1044) | Per-view JSON line (floor under the eye, its room, ON SCREEN flag of the view's prop, final eye); scout mode skips eyes with no floor tile / floating > 600 above it. View line fields 8, 9: `prop`, `snap` (eye height above the floor). |
| `GE_SHOTHIDE=<prop>`, `GE_SHOTHUD=<n>` (D1044) | Hide a chr (`CHRFLAG_HIDDEN`) for a background-only pass; take a plain gameplay shot `hud.png`. |
| `tools_pc/spotcheck.py` | The wrapper: dump pass, target -> orbit views, one run per variant, contact sheet + `views.json`. |

Code: `port/src/spotcheck.c`; hooks: `portSpotTick` in `camview.c`'s tick,
`videoShotTo` in `video.c`'s capture path. Nothing in `src/game`. All inert
with the variables unset.

## Recipe

```sh
# system Python (not the mingw64 PATH); game needs a GL window, never SDL_VIDEODRIVER=dummy
python tools_pc/spotcheck.py --level 34 --target 'gasplant_clear_door' --n 2 --angles 4 --dist 1.2,2.5 \
    --variant plain: --variant noglass:GE_XBNOGLASSFADE=1
# -> scratch/spot/<name>/sheet.png  (rows = views, columns = variants, "diff % px" vs the first column)
#    scratch/spot/<name>/views.json (every camera as GE_CAMVIEW="...", reproducible by hand)
```

`--level` is the `-level_NN` stage id (Facility 34, Bunker 1 09, Dam 33; table in
`verify.sh`). `--target` is a case-insensitive regex on the dump's `model`;
`--at x,y,z [--room R] [--radius r]` takes a raw point. `--pick/--n` choose
instances, `--dist` is in target radii (>= 10 = world units), `--elev`, `--lift`
set the eye. `--keep-dump F` reuses a dump. Failure is loud: rc != 0, a timeout
or a missing `video: quit requested` aborts.

Read the sheet as an image; a cell whose `diff` is 0.00% is a switch that does
nothing there. Look at the diff column first, then the cells.

## Auto-pick, intro skip, `--edge`, `--hud` (D1044)

- **Eyes are scouted, not assumed.** For a `--target`/`--at`, a scout run shoots many candidate eyes (16 angles x
  distances x two heights: standing, `snap` 160 above the floor tile under the eye, and the raised orbit eye); the game
  rejects eyes with no floor tile (outdoors over nothing) and reports whether the target prop was ON SCREEN; the wrapper
  drops blank / one-colour frames, and chr targets that did not draw, ranks floor-in-the-target's-room first and keeps
  `--angles` per distance spread around it (up to 3 rounds; "only k of n" if short). `views.json` records the final
  eyes, floor room and score. `--orbit` is the old blind orbit.
- **No `--start` needed.** The attract and the intro camera are skipped by input: `GE_INPUTSCRIPT="1:ZHOLD;120:ZREL"`
  (fire held from the first controller read, then released; `--skip-reads` changes the 120). Shots begin
  `--start` (60) frames after the first frame the player has the first-person camera
  (`g_CameraMode == CAMERAMODE_FP`; the player struct's own `cameramode` is only 0 / 1 and is not this). Dam begins
  gameplay at tick ~390-650 with the skip, 1127 without. `--keep-intro` leaves the intro in (checking intro behaviour);
  `--start-abs N` is the old fixed frame count. `LEVEL_WAIT` in `spotcheck.py` is only the give-up tick if detection never
  fires (Dam 2000 with `--keep-intro`).
- **`--edge`.** `--level 34 --target ColiveguardZ --pick 9 --edge --ini Video.FovScale=150`: from the best eye the camera
  yaws 30..100 deg (`--edge-range`, `--edge-step 1`) both ways, once normally and once with the chr hidden; the pixel
  difference in the outer 18% of the frame is the target. Output: per side the last step with target pixels, whether it
  slid out (last sliver < 1.7% of the frame width) or popped, the game's ON SCREEN flag's last step, and strips
  `edge_<p|m>_<side>.png` (shown / mask rows). Chr targets only. `--ini K=V` sets ge007.ini keys for the runs and
  restores the file. `--reuse` re-analyses the shots already on disk.
- **`--hud`.** `--level 33 --hud [--fire]`: a plain gameplay screenshot per variant (the player's own camera) and
  `hud_sheet.png` (full frame, bottom-left and bottom-right crops: the ammo counter). `--fire` holds fire from the
  start. Variants work as in the view sheets.

## Limits

- Cost: a run is 4-11 s; a 2-variant, 8-view sheet is ~25 s and ~0.5-1 MB.
- Capture flake: ~3 in 14 runs came out all black before the wrapper retried (it samples every pass and reruns it up to 2x);
  cause unknown, never single shots.
- No line-of-sight test: for an object or door target a view behind a thin wall is caught only by the blank / one-colour check.
- An eye outside the target's rooms relies on `stanFindTileBelowPos` with the
  target's first room as a hint: an eye behind a wall shows the wall, and a room
  not drawn from that eye is not in the shot.
- Wall-clock timing: animated things (guards, doors) differ a little between
  variants; props are static.
- Screenshots are game content: output stays under gitignored `scratch/`.

## For a fork

Keep `camview.c` (D1004) and `spotcheck.c`, the `videoShotTo` branch in
`video.c`, and the one `portCamViewTick` call in the level render. Env
variants are whatever switches your fork has: `name:ENV=VAL ENV2=VAL`.
