---
title: Modding guide
description: Mods, texture packs, gameplay-config mods and the experimental Xbox 360 HD layer for the GoldenEye 007 PC port.
---

# Modding guide

Mod support is experimental, and the mod format may change between versions.
The project ships no game content; the ROM and any mod or pack files must be
supplied separately.

- [Installing a mod](#installing-a-mod)
- [Texture packs](#texture-packs)
- [Using the GoldenEye 007 HD pack](#using-the-goldeneye-007-hd-pack)
- [Gameplay-config mods](#gameplay-config-mods)
- [Making a mod](#making-a-mod)
- [The Xbox 360 HD layer](#the-xbox-360-hd-layer)
- [If a mod is refused](#if-a-mod-is-refused)

## Installing a mod

The port loads console GoldenEye mods: a patch (`.xdelta`, `.vcdiff`, `.bps`,
`.ips`), a modded `.z64`, or a `.zip`/`.7z` holding one of those or a prepared
mod folder. There are three ways to install one:

- **Drag it onto the game window** while it runs. A notice in the top-left
  corner shows progress. Small patches take a few seconds; drop several files
  and they import one after another.
- **Drag it onto `ge007.exe`** (or a shortcut to it). It imports while the
  game starts.
- **Copy it into `data/mods/`.** It imports at the next launch.

Then pick it under **F10 → Game → Mod**, or start with `--mod <name>`. Nothing
is selected for you. A mod that only replaces files applies at the next level
load; anything else applies at the next launch, and the row says `(restart)`.
One mod is active at a time.

**Tested campaign mods.** *Goldfinger 64* (v1.0) and *Tomorrow Never Dies 64*
(Expanded Edition, November 2024 patch) import from their published `.xdelta`
patches and play their own levels, characters and weapons. The port runs its own
copy of the game code with the mod's data, so a mod's changes to the game code
itself do not apply. In *Tomorrow Never Dies 64* this shows in the intro: Bond's
models in the gun-barrel and cast scenes are drawn too small. The levels are
unaffected. Both mods are community projects distributed by their authors; the port
includes none of their content.

<p align="center">
  <img src="img/shots/mod-dropin.gif" width="560" alt="Dragging the Goldfinger 64 patch onto the game window, selecting it under F10, and playing its first level after a restart"><br>
  <em>Drag-and-drop import: the patch is dropped on the window, selected under F10, and played after a restart.</em>
</p>

Import rules:

- The game never overwrites anything. If a mod with the same name exists,
  delete or rename the old one first.
- An archive is imported under the archive's name, and must hold exactly one
  mod. `.rar` is not supported; unpack it and drop the contents.
- Mod names must be plain ASCII.
- A failed import is logged in `data/mods/<name>/IMPORT.txt` and is not
  retried. Delete that folder to try again.
- If a mod fails to load, the game starts unmodded and clears `Game.Mod`.

A mod can also be prepared manually:
`python tools_pc/modprepare.py --name <name> --patch <patch>` (or `--rom <mod.z64>`).
This writes `data/mods/<name>/`; `--out` picks another folder.

## Texture packs

Replacement textures are PNGs named by texture number, in
`mods/<name>/textures/` next to the game's `data/` folder. Per-level
overrides go in a two-digit `<stage>/` sub-folder. Turn a pack on with:

```ini
[Video]
TexturePack = <name>
```

The *Original N64* display mode turns packs off. The older
`data/texpacks/<name>/` location still works.

If new scenery briefly freezes while HD textures load, create an empty
`preload.txt` inside the pack's `textures/` folder and restart. The port
decodes the PNGs before gameplay at their usual resolution. Startup takes
longer and uses more RAM: preloading is limited to one eighth of system RAM,
up to 4 GiB on 64-bit builds. Files that do not fit load on demand. Remove
`preload.txt` to restore on-demand loading.

To preload one mission at a time instead, generate a scenery list from your
ROM in the repository's `data/` folder. For example, for the US HD pack:

```sh
python3 tools_pc/texpack/level_census.py --preload-list build-pc/mods/gehd/textures/preload-levels.txt ntsc-final
```

Restart the game. `preload-levels.txt` takes precedence over `preload.txt`.
Each line lists a decimal stage number and texture number separated by a
space. At mission entry, the port keeps shared scenery, releases other
decoded images, and loads the listed scenery and any stage-specific
overrides. Unlisted textures, such as weapon icons or enemy models, still
load when first used.

Add `--equipment` to the command to preload installed weapon, gadget and
HUD icon replacements across missions. This adds shared entries (stage `-1`)
to the list; scenery is still selected one mission at a time.

For the community HD pack, add `--gehd` to include the pack's mission
folders, main-menu art and shared menu/HUD lettering (`shared-fonts`).
To include textures that the room and pack lists miss, pass
`--log <path-to-ge007.log>` when generating the list. This option can be
repeated for logs from different sessions; each observed numbered texture
is preloaded only for the stage that used it. Regenerate the personal
macOS app after updating its source pack.

To make your own, export the original textures from your ROM, edit or upscale
them, and drop the results into `mods/<name>/textures/`:

```sh
python tools_pc/texpack/tex_export.py --out <dir> --index
```

Keep the original transparency, and make sure upscaled textures still tile.
The [texture pack authoring guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/TEXPACK-AUTHORING.md) has the details.

## Using the GoldenEye 007 HD pack

The community GoldenEye 007 HD pack (by intermissionfb, fonts by GhostlyDark)
was made for emulators. This repository ships a table that maps it onto the
port's texture numbers, but not the pack itself.

1. Download the pack from its own page and unpack it.
2. Convert it (this only copies and renames files):

   ```sh
   python tools_pc/texpack/gehd_build.py --game <game folder> --packroot <pack folder>
   ```

   `<pack folder>` is the unpacked folder that contains `UI/`. This writes
   `mods/gehd/textures/`.
3. Set `Video.TexturePack = gehd` in `ge007.ini`.

Some palette-based textures are not matched yet. Coverage is highest in the
early missions (Dam, Facility, Runway, Surface).

## Gameplay-config mods

A `modconfig.txt` changes the game's own data with no ROM changes at all:
weapon magazines and fire rates, ammo limits, a damage multiplier, ammo
pickup amounts, or unlocking every weapon. It is applied at each level load.

Name weapons and ammo by their enum names, not numbers:

```
weapon ITEM_M16 { magSize 36 }
```

Numbers are easy to get wrong, because both lists start with an empty slot
(`ITEM_UNARMED` is 0, so the PP7 is 4; `AMMO_NONE` is 0, so 9mm is 1). The
import prints lines like `modconfig: weapon 13 = ITEM_M16` so you can check.

A commented example is in
[`tools_pc/mods-example/modconfig.txt`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/tools_pc/mods-example/modconfig.txt).
Import it with:

```sh
python tools_pc/modprepare.py --name <name> --config-only \
    --modconfig tools_pc/mods-example/modconfig.txt
```

A `modconfig.txt` can also travel with a ROM mod (`--patch` or `--rom` plus
`--modconfig`). The *Original N64* display mode switches off the damage,
pickup and unlock options; the weapon and ammo values still apply.

## Making a mod

```sh
python tools_pc/modprepare.py --name <name> --new-mod --out <mods folder>
```

This creates `<mods folder>/<name>/` with a `modconfig.txt` (every line
commented out, so it changes nothing yet), a `textures/` folder, and a README
explaining which parts you write and which an import fills in. The template
is [`tools_pc/mods-template/`](https://github.com/jkdansereau/goldeneye-pc-port/tree/main/tools_pc/mods-template).

## The Xbox 360 HD layer

With your own dump of the GoldenEye 007 Xbox 360 version, the port can read
its HD level and object data. This is experimental, off by default, and set
only in `ge007.ini`:

```ini
[Mod]
XblaHd = 1      ; HD levels and props
XblaChars = 0   ; HD characters (needs XblaHd)
XblaGuns = 1    ; HD first-person guns (needs XblaHd)
XblaDump =      ; your dump folder; empty = added-content/ next to the game
```

This is separate from texture packs, and expect it to change between versions.
No Xbox 360 content is included.

## If a mod is refused

Mod files are treated as untrusted. Every value and file is checked before it
reaches the game, and anything bad (a value out of range, a corrupt or
oversized file, a path that leaves the mod folder) is refused with one log
line naming the problem. It never crashes the game. A refused mod leaves the
game unmodded, or on the previous mod, and is not retried; fix it or import it
again.
