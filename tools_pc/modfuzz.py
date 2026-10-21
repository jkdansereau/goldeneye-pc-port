#!/usr/bin/env python3
"""modfuzz.py - mutate a prepared mod and check that the runtime refuses bad
data instead of crashing (D1045).

A prepared mod is a folder with .import/mod.json (+ files/, segs/,
.import/modside.bin), as written by tools_pc/modprepare.py or the in-game
import. This tool writes one mutated copy of it per mutation class, each with a
one-line description, and can drive one headless game run per copy.

  python tools_pc/modfuzz.py <mod-dir> --out scratch/fuzz/<name>
  python tools_pc/modfuzz.py <mod-dir> --out scratch/fuzz/<name> --run \\
      --root <repo> [--exe build-pc/ge007.x86_64.exe] [--level 09]
  python tools_pc/modfuzz.py --list

--run copies each mutant into <root>/mods/, selects it through the ini
(Game.Mod, which falls back to the unmodded game when the mod is refused; the
--mod flag exits instead), runs the level to GE_QUITFRAME and tabulates rc, the
rommod refusal line, a clean quit, and crash/hang. The ini and mods/ are put
back afterwards. Results go to <out>/results.md (+ one log per run).

Mutations are deterministic for a given --seed. Classes that need a section
the mod lacks inject a small one (e.g. headlists into a files-only mod), so
every parser path is reached from any input mod.

Run it with the system Python (no mingw PATH); the game child gets the mingw
bin dir prepended itself (--mingw).
"""

import argparse
import json
import os
import random
import re
import shutil
import subprocess
import sys
import time

MUTANT_PREFIX = "fz_"


# ---------------------------------------------------------------- helpers --

def load_manifest(d):
    with open(os.path.join(d, ".import", "mod.json"), "r", encoding="utf-8") as f:
        return json.load(f)


def save_manifest(d, m):
    # The runtime parser's strtod rejects the NaN/Infinity tokens Python
    # writes, so a non-finite value is written as 1e999, which strtod turns
    # into infinity: the value then reaches the field checks. The literal
    # token has its own class (nan-literal).
    text = json.dumps(m, indent=1, allow_nan=True)
    text = re.sub(r'(?<![\w"])-?(NaN|Infinity)(?![\w"])', "1e999", text)
    with open(os.path.join(d, ".import", "mod.json"), "w", encoding="utf-8", newline="\n") as f:
        f.write(text + "\n")


def m_nan_literal(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    r["size"] = float("nan")
    save_manifest_text(d, json.dumps(m, indent=1, allow_nan=True) + "\n")
    return "files[0].size written as the literal token NaN"


def save_manifest_text(d, text):
    with open(os.path.join(d, ".import", "mod.json"), "wb") as f:
        f.write(text if isinstance(text, bytes) else text.encode("utf-8"))


def first_file_row(m):
    rows = m.get("files") or []
    return rows[0] if rows else None


def row_path(d, row):
    return os.path.join(d, *row["file"].split("/"))


def need_files(m):
    return first_file_row(m) is not None


# --------------------------------------------------------------- mutations --
# Each mutation: fn(dir, manifest, rng) -> description (str), or None when it
# does not apply. It edits the copy in place; returning a manifest is done by
# save_manifest / save_manifest_text inside the fn.

def m_trunc_file(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    p = row_path(d, r)
    data = open(p, "rb").read()
    open(p, "wb").write(data[: len(data) // 2])
    return "files/%s cut to half; manifest size unchanged (%d)" % (os.path.basename(p), r["size"])


def m_trunc_stream(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    p = row_path(d, r)
    data = open(p, "rb").read()
    open(p, "wb").write(data[: len(data) // 2])
    r["size"] = len(data) // 2
    save_manifest(d, m)
    return "files/%s and its manifest size cut to half (compressed stream ends early)" % os.path.basename(p)


def m_corrupt_stream(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    p = row_path(d, r)
    data = bytearray(open(p, "rb").read())
    if len(data) < 32:
        return None
    mid = len(data) // 3
    for i in range(mid, min(len(data) - 4, mid + 64)):
        data[i] = rng.randrange(256)
    open(p, "wb").write(bytes(data))
    return "64 random bytes in the middle of files/%s's deflate stream" % os.path.basename(p)


def m_garbage_file(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    p = row_path(d, r)
    n = os.path.getsize(p)
    data = bytes([0x11, 0x72]) + bytes(rng.randrange(256) for _ in range(max(0, n - 2)))
    open(p, "wb").write(data[:n])
    return "files/%s replaced by an RZ header + random bytes (same size)" % os.path.basename(p)


def _row_field(field, value, what):
    def fn(d, m, rng):
        r = first_file_row(m)
        if not r:
            return None
        old = r.get(field)
        r[field] = value(r) if callable(value) else value
        save_manifest(d, m)
        return "files[0].%s %s -> %r (%s)" % (field, old, r[field], what)
    return fn


def m_path_escape(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    # A real file outside the mod root with its true size, so only a path
    # check can refuse it (the size check alone would pass).
    target = os.path.join(d, "..", "escape-target.bin")
    open(target, "wb").write(b"\x11\x72" + b"\0" * 62)
    r["file"] = "../escape-target.bin"
    r["size"] = 64
    save_manifest(d, m)
    return "files[0].file -> '../escape-target.bin' (outside the mod root, size matches)"


def m_dup_rows(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    m["files"].append(dict(r))
    save_manifest(d, m)
    return "files[0] duplicated (same table_index twice)"


def m_empty_files(d, m, rng):
    if "files" not in m:
        return None
    m["files"] = []
    save_manifest(d, m)
    return "files: [] (rom_size kept)"


def m_deep_json(d, m, rng):
    text = json.dumps(m, indent=1, allow_nan=True)
    depth = 10000
    pad = '"pad": ' + "[" * depth + "]" * depth + ",\n"
    text = text.replace("{", "{" + pad, 1)
    save_manifest_text(d, text)
    return "10000-deep nested array under a new key"


def m_nul_json(d, m, rng):
    text = json.dumps(m, indent=1, allow_nan=True).encode("utf-8")
    cut = text.rfind(b"}")
    text = text[:cut] + b"}\0" + b"garbage after a NUL"
    save_manifest_text(d, text)
    return "NUL byte + trailing garbage after the closing brace"


def m_base_nan(d, m, rng):
    m["base_rom_size"] = float("nan")
    save_manifest(d, m)
    return "base_rom_size -> inf (1e999)"


def m_side_overflow(d, m, rng):
    rows = m.get("sidecars")
    if rows:
        rows[0]["offset"] = 0xFFFFFFF0
        rows[0]["size"] = 0x20
        save_manifest(d, m)
        return "sidecars[0] offset 0xFFFFFFF0 + size 0x20 (u32 wrap)"
    m["sidecars"] = [{"counter": 5, "table_index": 5, "offset": 0xFFFFFFF0, "size": 0x20}]
    save_manifest(d, m)
    return "injected sidecar row offset 0xFFFFFFF0 + size 0x20 (u32 wrap; no modside.bin)"


def m_side_past(d, m, rng):
    rows = m.get("sidecars")
    sp = os.path.join(d, ".import", "modside.bin")
    if not rows or not os.path.exists(sp):
        return None
    big = max(rows, key=lambda r: r["offset"] + r["size"])
    big["size"] += 0x100000
    save_manifest(d, m)
    return "last sidecar row grown 1 MiB past modside.bin (%d bytes)" % os.path.getsize(sp)


def m_side_ns(d, m, rng):
    rows = [r for r in (m.get("sidecars") or []) if "ns" in r]
    if not rows:
        return None
    rows[0]["ns"] = 30000
    rows[0]["nt"] = 30000
    save_manifest(d, m)
    return "sidecars[0] ns/nt -> 30000 (root node past the file)"


def m_side_corrupt(d, m, rng):
    rows = m.get("sidecars")
    sp = os.path.join(d, ".import", "modside.bin")
    if not rows or not os.path.exists(sp):
        return None
    data = bytearray(open(sp, "rb").read())
    r = rows[len(rows) // 2]
    start = r["offset"] + r["size"] // 3
    for i in range(start, min(r["offset"] + r["size"] - 2, start + 64)):
        data[i] = rng.randrange(256)
    open(sp, "wb").write(bytes(data))
    return "64 random bytes inside sidecar row %d (table_index %d)" % (rows.index(r), r["table_index"])


def m_tex_sum(d, m, rng):
    t = m.get("textures")
    if not t or not t.get("words"):
        return None
    t["words"][0] = (t["words"][0] & 0xFF000000) | 0x7FFFFF
    save_manifest(d, m)
    return "textures.words[0] size -> 0x7FFFFF (table runs past the band)"


def m_tex_band_huge(d, m, rng):
    t = m.get("textures")
    if not t:
        m["textures"] = {"band_off": 0, "band_size": 1e12, "words": [0x10]}
        save_manifest(d, m)
        return "injected textures section with band_size 1e12"
    t["band_size"] = 1e12
    save_manifest(d, m)
    return "textures.band_size -> 1e12"


def m_tex_count(d, m, rng):
    m["textures"] = dict(m.get("textures") or {"band_off": 0, "band_size": 0})
    m["textures"]["words"] = [0x10] * 9000
    save_manifest(d, m)
    return "textures.words -> 9000 entries (capacity 8192)"


def m_fog_lie(d, m, rng):
    f = m.get("fog")
    rows = (f or {}).get("rows") or [[1] + [0] * 25]
    rows = [list(rows[i % len(rows)]) for i in range(400)]
    for i, r in enumerate(rows):
        r[0] = i + 1
    m["fog"] = {"vanilla_rows": 9999, "rows": rows}
    save_manifest(d, m)
    return "fog: 400 rows (no Id-0 end row) with vanilla_rows claimed 9999"


def m_fog_nan(d, m, rng):
    f = m.get("fog")
    rows = (f or {}).get("rows") or [[1] + [0] * 25, [0] * 26]
    rows[0][2] = float("nan")
    rows[0][10] = 1e30
    m["fog"] = {"vanilla_rows": (f or {}).get("vanilla_rows", 2), "rows": rows}
    save_manifest(d, m)
    return "fog.rows[0] FarFog inf (1e999), Sky.Red 1e30"


def m_head_empty(d, m, rng):
    h = dict(m.get("headlists") or {"bodies": [0], "male_heads": [0], "female_heads": [0]})
    h["male_heads"] = []
    m["headlists"] = h
    save_manifest(d, m)
    return "headlists.male_heads: [] (game divides by the count)"


def m_head_oob(d, m, rng):
    h = dict(m.get("headlists") or {"bodies": [0], "male_heads": [0], "female_heads": [0]})
    h["bodies"] = [9999]
    m["headlists"] = h
    save_manifest(d, m)
    return "headlists.bodies: [9999] (past the guard list)"


def m_head_neg(d, m, rng):
    h = dict(m.get("headlists") or {"bodies": [0], "male_heads": [0], "female_heads": [0]})
    h["female_heads"] = [-7, 1]
    m["headlists"] = h
    save_manifest(d, m)
    return "headlists.female_heads: [-7, 1]"


def m_model_ns(d, m, rng):
    for key in ("chrs", "props"):
        t = m.get(key)
        if t and t.get("rows"):
            t["rows"][0]["ns"] = 1e6
            t["rows"][0]["nm"] = -4
            save_manifest(d, m)
            return "%s.rows[0] ns 1e6, nm -4" % key
    return None


def m_model_nan(d, m, rng):
    for key in ("props", "chrs"):
        t = m.get(key)
        if t and t.get("rows"):
            t["rows"][0]["scale"] = float("nan")
            t["rows"][0]["sk"] = -1
            save_manifest(d, m)
            return "%s.rows[0] scale inf (1e999), sk -1" % key
    return None


def m_modcfg_ammo(d, m, rng):
    c = dict(m.get("modconfig") or {})
    c["weapons"] = [{"item": 13, "ammoType": 9999, "magSize": 1e9}]
    m["modconfig"] = c
    save_manifest(d, m)
    return "modconfig weapon 13: ammoType 9999 (indexes ammo_related[30]), magSize 1e9"


def m_modcfg_nan(d, m, rng):
    c = dict(m.get("modconfig") or {})
    c["weapons"] = [{"item": 13, "inaccuracy": float("nan")}]
    c["ammos"] = [{"type": 3, "max": -1}]
    c["damage"] = {"global": float("inf")}
    m["modconfig"] = c
    save_manifest(d, m)
    return "modconfig: inaccuracy inf (1e999), ammo max -1, damage inf"


def m_limits_nan(d, m, rng):
    m["limits"] = {"props": float("nan"), "cast_buf": -5}
    save_manifest(d, m)
    return "limits.props inf (1e999), cast_buf -5"


def m_level_nan(d, m, rng):
    m["levels"] = {"rows": [{"level": 9, "bg": "bg/bg_ame_all_p.seg",
                             "stan": "Tbg_ame_all_p_stanZ", "scale": float("nan"),
                             "vis": 1e30, "unk": 0}]}
    save_manifest(d, m)
    return "levels row for level 9: scale inf (1e999), vis 1e30"


def m_redirect(d, m, rng):
    m["audio"] = {"redirects": [{"van_off": 0xFFFFFFFF, "mod_off": -1, "size": 1e30}]}
    save_manifest(d, m)
    return "audio.redirects with 0xFFFFFFFF / -1 / 1e30"


def m_string_types(d, m, rng):
    r = first_file_row(m)
    if not r:
        return None
    r["size"] = "1011"
    r["table_index"] = [640]
    save_manifest(d, m)
    return "files[0].size a string, table_index an array"


def _put_row(d, m, name, ti, data):
    """Serve `data` as file-table row `ti` (replace the mod's row for that
    slot, or add one). Used to reach a file the test level really loads."""
    rows = m.setdefault("files", [])
    rows[:] = [r for r in rows if r["table_index"] != ti]
    rel = "files/" + name
    os.makedirs(os.path.join(d, "files"), exist_ok=True)
    open(os.path.join(d, *rel.split("/")), "wb").write(data)
    rows.append({"counter": ti, "file": rel, "size": len(data), "table_index": ti})
    save_manifest(d, m)


# The stage text bank of -level_09 (Bunker 1) on ntsc-final: loaded in place
# into the whole remaining STAGE bank (language.c langLoadToAddr).
STAGE_BANK = ("LsevE", 706)


def m_rz_bomb(d, m, rng):
    import zlib
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    body = c.compress(b"\0" * (30 << 20)) + c.flush()
    _put_row(d, m, STAGE_BANK[0], STAGE_BANK[1], b"\x11\x72" + body)
    return ("%s (row %d) = a valid RZ stream of 30 MiB of zeros (%d bytes): passes the load-time "
            "check; the in-place inflate bound must stop it" % (STAGE_BANK[0], STAGE_BANK[1], len(body) + 2))


def m_rz_at_cap(d, m, rng):
    import zlib
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    body = c.compress(b"\0" * ((1 << 20) - 4096)) + c.flush()
    _put_row(d, m, STAGE_BANK[0], STAGE_BANK[1], b"\x11\x72" + body)
    return ("%s (row %d) = a valid RZ stream just under the 1 MiB inflate cap: accepted; the "
            "level must still load and quit cleanly" % STAGE_BANK)


def m_nonrz_garbage(d, m, rng):
    data = bytes([0x55]) + bytes(rng.randrange(256) for _ in range(4095))
    _put_row(d, m, STAGE_BANK[0], STAGE_BANK[1], data)
    return ("%s (row %d) = 4 KiB of random bytes with no RZ header (skips the load-time "
            "stream check; the game inflates it anyway)" % STAGE_BANK)


def _build_text_bank(strings):
    """A big-endian GE language-bank blob: [u32 BE offsets x N][text], the
    format romdataFixupLangBank()/modvalidateTextBank() parse (D50/D1050).
    `strings`: list of str or None (None = an unloaded slot, offset 0)."""
    n = len(strings)
    pos = n * 4
    offsets = []
    texts = []
    for s in strings:
        if s is None:
            offsets.append(0)
            continue
        offsets.append(pos)
        b = s.encode("ascii") + b"\0"
        texts.append(b)
        pos += len(b)
    table = b"".join(o.to_bytes(4, "big") for o in offsets)
    return table + b"".join(texts)


def _rz_compress(blob):
    import zlib
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    return b"\x11\x72" + c.compress(blob) + c.flush()


# D1050: text-bank content fuzz classes. All four build a short (well under
# any real level's LsevE) bank, so modvalidateTextBank()'s "fewer slots than
# vanilla" check is the expected refusal path for every one of them; what
# differs is how each gets there, exercising a different part of the parse.
def m_bank_offset_past(d, m, rng):
    blob = bytearray(_build_text_bank(["hello", "world", "aa", "bb", "cc", None]))
    bad = len(blob) + 0x1000
    blob[20:24] = bad.to_bytes(4, "big")  # slot 5's offset: past the blob end
    data = _rz_compress(bytes(blob))
    _put_row(d, m, STAGE_BANK[0], STAGE_BANK[1], data)
    return ("%s (row %d): slot 5's offset (0x%x) points past the bank's %d "
            "bytes" % (STAGE_BANK[0], STAGE_BANK[1], bad, len(blob)))


def m_bank_no_nul(d, m, rng):
    blob = bytearray(_build_text_bank(["hello", "world", "aa", "bb", "cc"]))
    assert blob[-1:] == b"\0"
    blob = blob[:-1]  # drop the last string's terminating NUL
    data = _rz_compress(bytes(blob))
    _put_row(d, m, STAGE_BANK[0], STAGE_BANK[1], data)
    return "%s (row %d): the last string's NUL is missing" % STAGE_BANK


def m_bank_short_table(d, m, rng):
    blob = _build_text_bank(["only one slot"])
    data = _rz_compress(blob)
    _put_row(d, m, STAGE_BANK[0], STAGE_BANK[1], data)
    return "%s (row %d): bank has 1 slot (vanilla has far more)" % STAGE_BANK


def m_bank_offset_into_table(d, m, rng):
    blob = bytearray(_build_text_bank(["hello", "world", "aa", "bb", "cc"]))
    blob[16:20] = (4).to_bytes(4, "big")  # slot 4's offset: back into the table itself
    data = _rz_compress(bytes(blob))
    _put_row(d, m, STAGE_BANK[0], STAGE_BANK[1], data)
    return "%s (row %d): slot 4's offset (0x4) points back into the table" % STAGE_BANK


# D1052 follow-up: stage-setup-file content fuzz classes (the
# modvalidateSetupFile() validator, port/src/modvalidate.c). All four serve
# a hostile Bunker 1 setup file -- the -level_09 stage's own setup, so the
# row the game would actually load is the hostile one -- as a files row.
# ntsc-final table slot 632 (the same region assumption as STAGE_BANK). A
# valid setup file's blob is a 0x50-byte, 10-field PC-layout header (8-byte
# slots, low 4 bytes a little-endian byte offset, tools_pc/d88_emit.py's
# documented format) followed by the lists every field points at.
SETUP_ROW = ("UsetupsevbunkerZ", 632)


def m_setup_empty(d, m, rng):
    _put_row(d, m, SETUP_ROW[0], SETUP_ROW[1], b"")
    return ("%s (row %d) = a 0-byte setup file: no header at all" % SETUP_ROW)


def m_setup_trunc_header(d, m, rng):
    blob = b"\x00" * 0x20  # half of the 0x50-byte header
    _put_row(d, m, SETUP_ROW[0], SETUP_ROW[1], _rz_compress(blob))
    return ("%s (row %d) = 0x20 decompressed bytes: the 0x50-byte 10-field "
            "header cut in half" % SETUP_ROW)


def m_setup_field_past(d, m, rng):
    total = 0x90  # 0x50 header + 0x40 of payload
    bad = total + 0x4000
    blob = bytearray(b"\x00" * total)
    blob[0:4] = bad.to_bytes(4, "little")  # field 0 (pathwaypoints)
    _put_row(d, m, SETUP_ROW[0], SETUP_ROW[1], _rz_compress(bytes(blob)))
    return ("%s (row %d): header field 0 (pathwaypoints) offset 0x%x points "
            "0x4000 past the blob's %d bytes" % (SETUP_ROW[0], SETUP_ROW[1], bad, total))


def m_setup_field_eof(d, m, rng):
    blob = bytearray(b"\x00" * 0x50)  # exactly the header, nothing after it
    blob[0:4] = (0x50).to_bytes(4, "little")  # field 0: the first byte past the end
    _put_row(d, m, SETUP_ROW[0], SETUP_ROW[1], _rz_compress(bytes(blob)))
    return ("%s (row %d): header field 0 (pathwaypoints) offset 0x50 == the "
            "blob's size: one byte past the end" % SETUP_ROW)


def m_brief_big(d, m, rng):
    import zlib
    rows = [r for r in (m.get("files") or []) if "/Ubrief" in r["file"]]
    if not rows:
        return None
    r = rows[0]
    c = zlib.compressobj(0, zlib.DEFLATED, -15)
    body = b"\x11\x72" + c.compress(bytes(rng.randrange(256) for _ in range(0x600))) + c.flush()
    open(row_path(d, r), "wb").write(body)
    r["size"] = len(body)
    save_manifest(d, m)
    return "%s = a valid 0x%X-byte RZ file (the briefing buffer is 0x200)" % (r["file"], len(body))


def m_model_overbuf(d, m, rng):
    """D1047 R1: a model-class sidecar's declared size, once rounded by (rom_size+7)&-8, over a
    fixed load buffer (objecthandler_2.c's cast/bondview buffers, 0x23000/0x25000 PC constants).
    Likely NOT reachable from a headless -level_09 run: load_resource()'s only two call sites are
    the briefing buffer (already refused port-side under 0x200 bytes before this guard, D1045 item
    7) and the cast/bondview screens, which a headless run never opens (D1030 noted the same gap:
    "no run reaches the cast screen headless"). Kept for a harness that can navigate those screens.
    """
    rows = [r for r in (m.get("sidecars") or []) if "ns" in r]
    if not rows:
        return None
    r = max(rows, key=lambda r: r["size"])
    r["size"] = 0x30000
    save_manifest(d, m)
    return ("sidecars[%d] size -> 0x30000 (over the 0x23000/0x25000 cast/bondview buffers; "
            "R1's call sites are not reached from -level_09 headless, see D1049)" % rows.index(r))


def m_bg_table_overrun(d, m, rng):
    """D1047 R2: shrinks every non-model sidecar's declared size so resource_lookup_data_array[].rom_size
    ends up smaller than offsets the level's own bg room table (left untouched -- that table is
    decompressed content the port does not parse at request time, D1045 limits) still reads. One of
    these rows is the active level's bg segment; obLoadBGFileBytesAtOffset() should then log and skip
    instead of hanging.
    """
    rows = [r for r in (m.get("sidecars") or []) if "ns" not in r]
    if not rows:
        return None
    for r in rows:
        r["size"] = max(16, r["size"] // 20)
    save_manifest(d, m)
    return "%d non-model sidecar sizes cut to 5%% (the level's bg room table should then read past one)" % len(rows)


MUTATIONS = [
    ("trunc-file", m_trunc_file),
    ("trunc-stream", m_trunc_stream),
    ("corrupt-stream", m_corrupt_stream),
    ("garbage-file", m_garbage_file),
    ("grow-size", _row_field("size", lambda r: r["size"] + 4096, "file unchanged")),
    ("neg-size", _row_field("size", -16, "negative")),
    ("inf-size", _row_field("size", float("nan"), "inf (1e999)")),
    ("huge-size", _row_field("size", 1e30, "huge")),
    ("frac-index", _row_field("table_index", lambda r: r["table_index"] + 0.5, "fractional")),
    ("index-past", _row_field("table_index", 100000, "past the file table")),
    ("index-zero", _row_field("table_index", 0, "the null row")),
    ("index-neg", _row_field("table_index", -5, "negative")),
    ("string-types", m_string_types),
    ("path-escape", m_path_escape),
    ("dup-rows", m_dup_rows),
    ("empty-files", m_empty_files),
    ("deep-json", m_deep_json),
    ("nul-json", m_nul_json),
    ("base-nan", m_base_nan),
    ("side-overflow", m_side_overflow),
    ("side-past", m_side_past),
    ("side-ns", m_side_ns),
    ("side-corrupt", m_side_corrupt),
    ("tex-sum", m_tex_sum),
    ("tex-band-huge", m_tex_band_huge),
    ("tex-count", m_tex_count),
    ("fog-lie", m_fog_lie),
    ("fog-nan", m_fog_nan),
    ("head-empty", m_head_empty),
    ("head-oob", m_head_oob),
    ("head-neg", m_head_neg),
    ("model-ns", m_model_ns),
    ("model-nan", m_model_nan),
    ("modcfg-ammo", m_modcfg_ammo),
    ("modcfg-nan", m_modcfg_nan),
    ("limits-nan", m_limits_nan),
    ("level-nan", m_level_nan),
    ("redirect", m_redirect),
    ("nan-literal", m_nan_literal),
    ("rz-bomb", m_rz_bomb),
    ("rz-at-cap", m_rz_at_cap),
    ("nonrz-garbage", m_nonrz_garbage),
    ("brief-big", m_brief_big),
    ("model-overbuf", m_model_overbuf),
    ("bg-overrun", m_bg_table_overrun),
    ("bank-offset-past", m_bank_offset_past),
    ("bank-no-nul", m_bank_no_nul),
    ("bank-short-table", m_bank_short_table),
    ("bank-offset-into-table", m_bank_offset_into_table),
    ("setup-empty", m_setup_empty),
    ("setup-trunc-header", m_setup_trunc_header),
    ("setup-field-past", m_setup_field_past),
    ("setup-field-eof", m_setup_field_eof),
]


def make_mutants(src, out, seed, only):
    base = os.path.basename(os.path.normpath(src))
    made = []
    os.makedirs(out, exist_ok=True)
    for idx, (name, fn) in enumerate(MUTATIONS):
        if only and name not in only:
            continue
        rng = random.Random("%s:%d:%s" % (seed, idx, name))
        mname = "%s%s-%02d-%s" % (MUTANT_PREFIX, base, idx, name)
        dst = os.path.join(out, mname)
        if os.path.exists(dst):
            shutil.rmtree(dst)
        shutil.copytree(src, dst)
        m = load_manifest(dst)
        desc = fn(dst, m, rng)
        if desc is None:
            shutil.rmtree(dst)
            continue
        with open(os.path.join(dst, "FUZZ.txt"), "w", encoding="utf-8", newline="\n") as f:
            f.write("%s: %s\n" % (name, desc))
        made.append((mname, name, desc))
    with open(os.path.join(out, "mutants.txt"), "w", encoding="utf-8", newline="\n") as f:
        for mname, name, desc in made:
            f.write("%s\t%s\t%s\n" % (mname, name, desc))
    return made


# ------------------------------------------------------------------- runs --

def set_ini_mod(ini, value):
    text = open(ini, "r", encoding="utf-8").read()
    lines = text.split("\n")
    sec = None
    done = False
    for i, ln in enumerate(lines):
        s = ln.strip()
        if s.startswith("[") and s.endswith("]"):
            sec = s[1:-1]
            continue
        if sec == "Game" and re.match(r"^Mod\s*=", s):
            lines[i] = "Mod = %s" % value
            done = True
            break
    if not done:
        sys.exit("modfuzz: no Game.Mod key in %s" % ini)
    open(ini, "w", encoding="utf-8", newline="").write("\n".join(lines))


def classify(rc, log, timed_out):
    quit_ok = "video: quit requested (GE_QUITFRAME)" in log
    refusal = ""
    for ln in log.splitlines():
        if "rommod:" in ln and ("ERROR" in ln or "error" in ln.split("rommod:")[0].lower()):
            refusal = ln.split("rommod:", 1)[1].strip()
            break
    fell_back = "starting the unmodded game" in log
    applied = "rommod: table patched" in log or "config-only mod" in log
    crashed = (not timed_out) and (rc != 0 or "FATAL" in log)
    if timed_out:
        verdict = "HANG"
    elif crashed:
        verdict = "CRASH"
    elif not quit_ok:
        verdict = "NO-QUIT"
    elif fell_back:
        verdict = "refused"
    elif applied:
        verdict = "accepted"
    else:
        verdict = "ok"
    return verdict, quit_ok, refusal


def run_one(args, mname, logdir):
    root = os.path.abspath(args.root)
    exe = os.path.abspath(os.path.join(root, args.exe)) if not os.path.isabs(args.exe) else args.exe
    log_path = os.path.join(root, "data", "ge007.log")
    env = dict(os.environ)
    env["PATH"] = args.mingw + os.pathsep + env.get("PATH", "")
    env["SDL_AUDIODRIVER"] = "dummy"
    env.pop("SDL_VIDEODRIVER", None)
    env["GE_QUITFRAME"] = str(args.quit_frame)
    env["GE_INPUTSCRIPT"] = args.input_script
    if os.path.exists(log_path):
        os.remove(log_path)
    t0 = time.time()
    timed_out = False
    rc = None
    try:
        p = subprocess.run([exe, "-level_%s" % args.level], cwd=root, env=env,
                           timeout=args.timeout, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT)
        rc = p.returncode
        out = p.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as e:
        timed_out = True
        out = (e.stdout or b"").decode("utf-8", "replace")
        # The harness timeout already killed the child; make sure nothing lingers.
        subprocess.run(["taskkill", "/F", "/IM", os.path.basename(exe)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    dt = time.time() - t0
    log = open(log_path, "rb").read().decode("utf-8", "replace") if os.path.exists(log_path) else out
    with open(os.path.join(logdir, "run-%s.log" % mname.strip("()")), "w", encoding="utf-8", newline="\n") as f:
        f.write(log)
    verdict, quit_ok, refusal = classify(rc if rc is not None else -1, log, timed_out)
    return rc, dt, verdict, quit_ok, refusal


def run_all(args, mutants, out):
    root = os.path.abspath(args.root)
    ini = os.path.join(root, "data", "ge007.ini")
    mods = os.path.join(root, "mods")
    os.makedirs(mods, exist_ok=True)
    ini_backup = open(ini, "rb").read()
    rows = []
    try:
        for mname, cls, desc in mutants:
            dst = os.path.join(mods, mname)
            if mname.startswith(MUTANT_PREFIX) and os.path.exists(dst):
                shutil.rmtree(dst)
            if mname == "(none)":
                set_ini_mod(ini, "")
            else:
                src = os.path.join(out, mname) if os.path.isdir(os.path.join(out, mname)) else None
                if src:
                    shutil.copytree(src, dst)
                    esc = os.path.join(out, "escape-target.bin")
                    if os.path.exists(esc):
                        shutil.copy(esc, os.path.join(mods, "escape-target.bin"))
                set_ini_mod(ini, mname)
            rc, dt, verdict, quit_ok, refusal = run_one(args, mname, out)
            print("%-44s %-9s rc=%-4s %5.1fs  %s" % (mname, verdict, rc, dt, refusal[:110]), flush=True)
            rows.append((mname, cls, desc, rc, verdict, quit_ok, refusal))
            if os.path.isdir(dst) and mname.startswith(MUTANT_PREFIX):
                shutil.rmtree(dst)
            esc = os.path.join(mods, "escape-target.bin")
            if os.path.exists(esc):
                os.remove(esc)
    finally:
        open(ini, "wb").write(ini_backup)
    with open(os.path.join(out, "results.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write("| mutant | class | mutation | rc | verdict | clean quit | rommod refusal |\n")
        f.write("|---|---|---|---|---|---|---|\n")
        for mname, cls, desc, rc, verdict, quit_ok, refusal in rows:
            f.write("| %s | %s | %s | %s | %s | %s | %s |\n" % (
                mname, cls, desc.replace("|", "/"), rc, verdict, "yes" if quit_ok else "no",
                refusal.replace("|", "/")[:160]))
    bad = [r for r in rows if r[4] in ("CRASH", "HANG", "NO-QUIT")]
    print("modfuzz: %d runs, %d crash/hang/no-quit; table in %s" % (
        len(rows), len(bad), os.path.join(out, "results.md")))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mod", nargs="?", help="prepared mod folder (has .import/mod.json)")
    ap.add_argument("--out", help="output dir for the mutants (under scratch/)")
    ap.add_argument("--seed", default="1045")
    ap.add_argument("--only", default="", help="comma-separated mutation classes")
    ap.add_argument("--list", action="store_true", help="list the mutation classes")
    ap.add_argument("--run", action="store_true", help="one headless run per mutant")
    ap.add_argument("--root", default=".", help="repo/worktree root holding data/ and mods/")
    ap.add_argument("--exe", default=os.path.join("build-pc", "ge007.x86_64.exe"))
    ap.add_argument("--level", default="09")
    ap.add_argument("--quit-frame", type=int, default=300)
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument("--input-script", default="1:ZHOLD;60:ZREL",
                    help="GE_INPUTSCRIPT (default: fire early to skip the level intro)")
    ap.add_argument("--mingw",
                    default=os.path.join(os.environ.get("GE_MSYS2_ROOT", r"C:\msys64"), "mingw64", "bin"),
                    help="dir prepended to the game's PATH (default: $GE_MSYS2_ROOT/mingw64/bin, "
                         "as build-pc.sh; MSYS2's standard root when unset)")
    ap.add_argument("--reuse", action="store_true", help="run the mutants already in --out")
    ap.add_argument("--plain", default="",
                    help="comma-separated installed mods to run unmutated ('(none)' = vanilla); "
                         "the baseline for an A/B of the rommod log lines")
    args = ap.parse_args()

    if args.list:
        for name, _ in MUTATIONS:
            print(name)
        return 0
    if args.plain:
        if not args.out:
            ap.error("--plain needs --out")
        os.makedirs(args.out, exist_ok=True)
        return run_all(args, [(n, "plain", "unmutated") for n in args.plain.split(",")], args.out)
    if not args.mod or not args.out:
        ap.error("a mod folder and --out are required")
    only = set(x for x in args.only.split(",") if x)
    if args.reuse:
        mutants = [tuple(ln.rstrip("\n").split("\t")) for ln in
                   open(os.path.join(args.out, "mutants.txt"), encoding="utf-8")]
    else:
        mutants = make_mutants(args.mod, args.out, args.seed, only)
        print("modfuzz: %d mutants in %s" % (len(mutants), args.out))
    if args.run:
        return run_all(args, mutants, args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
