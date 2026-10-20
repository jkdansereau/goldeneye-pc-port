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
| `GE_SHOTOUT`, `GE_SHOTSETTLE`, `GE_SHOTSTART` | Output dir (default `scratch/spot`, must exist), settle frames, start delay (30; `spotcheck.py` uses 400 to get past the mission title card). |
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

## Limits

- Cost: a run is 4-11 s; a 2-variant, 8-view sheet is ~25 s and ~0.5-1 MB.
- The mission title card shows for ~300 frames; keep `--start` >= 400.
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
