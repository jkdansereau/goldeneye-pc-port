#!/usr/bin/env python3
"""XBLA ("Bean") level geometry -> N64 PC bg sidecar rooms (offline data route).

  census  : collect every texnum referenced by the bg display lists of all
            levels in a pccg sidecar set (plus optional model texnums from a
            GE_TEXNUMDUMP log) and emit the free texture-table slots.
  analyze : assign every XBLA `new\\` triangle to an N64 room, print per-room counts.
  emit    : rebuild the level's bg sidecar seg inside a copy of pccg.bin with
            chosen rooms' geometry replaced by XBLA triangles (vertices, UVs
            rescaled to each XBLA texture's own size, DLs) and write the XBLA
            textures into the pack's per-level override dir
            (<pack>/textures/<stage>/).  The game's unmodified loader draws
            the result.

Slot design (unique texture slots): every XBLA texture ordinal gets its own
texnum from the free table range, so converted rooms reference texnums no
other level or model uses.  The pack serves those texnums only for this
level (per-level override dir), and a pack miss falls back to the (small)
vanilla table texture.  No game-code or port-layer change is needed.

All paths are arguments; nothing from the XBLA dump or the ROM is written
into the repo.  Needs numpy + PIL.  See docs/dev/XBLA-ROOMS.md.

CLI entry for the xbla_rooms package (one module per emit pass: seg =
load/parse, assign = room assign, n64_filter, mesh = mesh/uv split, census,
levels, emit, verify).  All subcommands and flags live here; the passes
themselves moved to the sibling xbla_rooms/ package unchanged.
"""
import argparse, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from xbla_rooms.census import cmd_census
from xbla_rooms.emit import cmd_analyze, cmd_emit
from xbla_rooms.levels import cmd_levels
from xbla_rooms.verify import cmd_verify


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    for n in ('analyze', 'emit'):
        p = sp.add_parser(n)
        p.add_argument('--pccg', required=True, help='data/pccg-<region> dir with pccg.bin + manifest.csv (read only)')
        p.add_argument('--dump', required=True, help='Bean/files directory')
        p.add_argument('--seg', default='bg/bg_dam_all_p.seg', help='manifest name of the level seg')
        p.add_argument('--level', default='dam', help='XBLA level dir name')
    c = sp.add_parser('census')
    c.add_argument('--pccg', required=True)
    c.add_argument('--imagelist', required=True)
    c.add_argument('--rom', required=True)
    c.add_argument('--texnumd', help='GE_TEXNUMDUMP log (model texnums)')
    c.add_argument('--keep', default='bg/bg_dam_all_p.seg', help='level seg allowed to keep using its texnums')
    c.add_argument('--out', required=True, help='free-slots csv')
    sp.choices['analyze'].add_argument('--out', required=True, help='assignment .npz')
    e = sp.choices['emit']
    e.add_argument('--assign', required=True); e.add_argument('--rooms', default='all', help='"all" or comma list')
    e.add_argument('--slots', required=True, help='free-slot csv from census')
    e.add_argument('--rom', required=True, help='ROM (slot dummy sizes)')
    e.add_argument('--imagelist', required=True)
    e.add_argument('--stage', type=int, default=33, help='level stage number (pack override dir)')
    e.add_argument('--out', required=True, help='output pccg dir (modified copy)')
    e.add_argument('--pack', required=True, help='texture pack dir (mods/<name>)')
    e.add_argument('--maxverts', type=int, default=9000)
    e.add_argument('--n64cover', type=float, default=30.0,
                   help='keep N64 tris with no XBLA surface within this distance (0 = replace whole rooms)')
    e.add_argument('--hide-backdrop-rooms', type=int, default=1, help='empty the kept N64 rooms that have no XBLA surface near them')
    e.add_argument('--n64gain', action='store_true', help='scale XBLA vertex colours to the N64 room mean (pre-Dab look)')
    e.add_argument('--n64keep-mode', dest='n64keep_mode', choices=('dab', 'cover'), default='dab',
                   help="dab: converted rooms keep no N64 triangle (Dab); cover: per-triangle hybrid keep")
    e.add_argument('--n64keep', type=float, default=0.5, help='keep when the covered sample fraction is below this')
    e.add_argument('--flipv', action='store_true'); e.add_argument('--flipimg', action='store_true')
    lv = sp.add_parser('levels'); lv.add_argument('--dump', required=True, help='Bean/files directory')
    vf = sp.add_parser('verify', help='gate: drops, room-set budget, independent seg decode')
    vf.add_argument('--pccg', required=True, help='emitted pccg dir (emit --out)')
    vf.add_argument('--seg', default='bg/bg_dam_all_p.seg')
    vf.add_argument('--log', help='emit stdout log (per-room stats lines)')
    vf.add_argument('--budget', type=float, default=4.4, help='MB; 4.4 = -ma275 x 16 (GE_BIGDRAM=1 GE_ROOMPOOL=16)')
    vf.add_argument('--top', type=int, default=12)
    a = ap.parse_args()
    {'analyze': cmd_analyze, 'emit': cmd_emit, 'census': cmd_census, 'levels': cmd_levels, 'verify': cmd_verify}[a.cmd](a)


if __name__ == '__main__':
    main()
