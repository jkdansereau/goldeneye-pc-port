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

       data/texpacks/<name>/<texnum>.png          replaces that texture
                                                   everywhere
       data/texpacks/<name>/<stage>/<texnum>.png  per-level override: wins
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

## What cannot be replaced this way

Replacement is keyed on the game's texture table. Anything the game does not
load through it is untouched by packs:

- the menu / HUD **font glyphs** (the on-screen text);
- other art drawn directly from data in the program rather than by texture
  number.

To find a texture's number, use `python tools_pc/texheader.py <texnum>`
(one-liner) or export the set and match visually against `index.csv`.
