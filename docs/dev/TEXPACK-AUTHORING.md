# Texture pack authoring

Author, export, edit, and install a PNG texture pack for the PC port. The
loader is `port/src/texpack.c`; the pack is selected with
`Video.TexturePack=<name>` in `data/ge007.ini`.

## Workflow

1. **Export the vanilla set** (one PNG per texture, named by texture number;
   ~5 s, no game run):

       python tools_pc/texpack/tex_export.py --out <your-pack-dir>
           [--region ntsc-final] [--texnums 100-200,287] [--index]

   Files are `NNNN.png` (4-digit zero-padded decimal texnum). `--index` also
   writes `index.csv` (`texnum, format, size, width, height`) as a reference
   sheet. Two texnums (2084, 2698 in U) are ROM-stub entries with no pixel
   data; the tool skips and reports them — not errors.

2. **Edit / upscale** the PNGs in place (any editor; keep the filenames).
   See the two hard rules below before upscaling or "cleaning up" art.

3. **Drop them in the pack folder**:

       mods/<name>/textures/<texnum>.png          replaces that texture
                                                   everywhere
       mods/<name>/textures/<stage>/<texnum>.png  per-level override: wins
                                                   over the flat file in that
                                                   level only (stage = the
                                                   level's stage number, e.g.
                                                   33 = Dam)

   Any PNG size is accepted; the filename is the texture number in decimal —
   zero padding is optional (`0287.png` == `287.png`). Ship only the files
   you changed: every file in the pack is decoded and uploaded in place of
   the original, so an unedited copy costs load time for no visible gain.

4. **Select the pack**: set `Video.TexturePack=<name>` in `data/ge007.ini`
   and launch.

## Rules a replacement image must follow

- **Keep the original's alpha channel.** If your image is fully opaque but
  the original texture has transparent texels (CI with a transparent palette
  entry in use, or RGBA with partial alpha), the loader **keeps the original
  texture** instead of your image. For I/IA originals an opaque replacement
  is allowed and gets alpha from its luminance. In short: export, edit the
  RGB, leave the alpha alone.
- **Upscales must wrap.** Game textures tile (repeat). If you upscale or
  extend an image, pad with the opposite edge *before* upscaling, then crop
  back — otherwise floors and walls show a visible seam at the tile edge.

## Performance

PNGs over 2048 px on a side are halved at load time
(`GE_TEXPACK_MAXDIM`, default 2048, `0` disables). To make loading faster
you can pre-apply the same cap to the files:

    python tools_pc/texpack/pack_cap.py <packdir> [--maxdim 2048]

## Textures without a texture number (the font)

The menu/HUD font is not in the texture table, so a `<texnum>.png` cannot
name it. Put such art under `mods/<name>/textures/fp/` (any sub-folders)
with the emulator-style name `GOLDENEYE#<crc>#<fmt>#<siz>[#<pal>]_<sfx>.png`:
the loader fingerprints each texture that has no number as it is loaded
(RiceCRC32 over the loaded texels, the key Rice/GLideN64/RT64 packs use) and
uses the file with that key. `gehd_build.py` copies the community pack's
`UI/Letters` there by default (`--fp`). Paletted (CI) textures are not
fingerprint-keyed yet.

## What cannot be replaced this way

Art that has neither a texture number nor a matching fingerprint file.
Find a texture's number with `python tools_pc/texheader.py <texnum>`, or
export the set and match visually against `index.csv`.

## AI upscale (experimental)

`tools_pc/texpack/upscale.py` runs a tex_export.py set through any
spandrel-loadable model (ESRGAN/RGT/DAT/...), following both rules above:
it tile-pads with the opposite edges before upscaling and crops after, and
keeps the original alpha (RGB is bleeded under transparent texels first;
alpha is upscaled separately, and binary-alpha originals are thresholded back
to 0/255). Needs a CUDA PyTorch (cu128 wheels for RTX 50xx / sm_120), spandrel,
pillow, numpy, in a venv outside the repo (e.g. `<repos>/ge-upscale/.venv`).
Model weights are never committed; record each model's source and licence
(many OpenModelDB models are non-commercial).

    python tools_pc/texpack/upscale.py --in <vanilla-dir> --out <pack-dir>
        --model <rgb-model.safetensors> [--alpha-model <alpha-model.pth>]
        [--texnums 100-200] [--fp16] [--tile 128] [--scale-out-max 2048]

Output is `<texnum>.png` plus a `pack.json` (models and licences used). Copy
`<pack-dir>` to `mods/<name>/textures/` and set `Video.TexturePack=<name>`.
Judge results in game: AI models can invent detail on tiny 32x32 art, HUD
elements and faces.

### Filling the gaps under the community pack (D1204)

`gehd_build.py --fill <upscale.py output>` adds the upscaled originals as a fill
layer: every texture number the community join has no flat image for gets the
upscaled one, and community art always wins (a fill file never replaces it, with
`--force` or without). `--fill-nearest <list> --fill-vanilla <tex_export dir>`
takes the listed numbers as a 4x nearest-neighbour copy instead, for 2D art (the
HUD) that should keep its pixels; `GE_TEXRECT_CENSUS=1` logs the numbers drawn as
2D rectangles in a run. The result is one `mods/gehd/textures/` folder; build it
in your own game dir only (third-party art and model output, never in the repo).
