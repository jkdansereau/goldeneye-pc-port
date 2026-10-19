Replacement textures go here, as PNGs named by texture number — for example
0123.png. Per-level overrides go in a two-digit <stage>/ sub-folder.

Export the originals from your own ROM:

    python tools_pc/texpack/tex_export.py --out <dir> --index

The authoring rules (keep the original transparency; upscales must tile) are
in docs/dev/TEXPACK-AUTHORING.md. Select the pack with
Video.TexturePack=<modname> in ge007.ini; the Original N64 preset turns packs
off. This folder needs no import step — delete it if your mod ships no
textures.
