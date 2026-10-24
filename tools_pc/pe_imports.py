#!/usr/bin/env python3
"""List the DLLs a PE (Windows exe/dll) imports — stdlib only, no binutils.

Used by tools_pc/bundle-win.sh to verify that every DLL the shipped engine
imports is either a Windows system DLL or physically present in the bundle.
(An ldd-based check misses a DLL that resolves next to the build output rather
than under the MinGW prefix — that is how a Windows bundle once shipped without
SDL2.dll.)

Usage: pe_imports.py <file.exe> [more.exe ...]   -> one DLL name per line
Exit: 0 ok, 2 not a PE / parse error.
"""
import struct
import sys


def imported_dlls(path):
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:2] != b"MZ":
        raise ValueError("not a PE file (no MZ header)")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\0\0":
        raise ValueError("not a PE file (no PE signature)")
    nsec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    # Data directories start at optional-header offset 112 (PE32+) / 96 (PE32).
    dd_off = opt_off + (112 if magic in (0x10B, 0x20B) else 96)
    imp_rva, _size = struct.unpack_from("<II", data, dd_off + 8)
    if not imp_rva:
        return []
    secs = []
    sec_off = opt_off + struct.unpack_from("<H", data, pe_off + 20)[0]
    for i in range(nsec):
        o = sec_off + i * 40
        vsize = struct.unpack_from("<I", data, o + 8)[0]
        vaddr = struct.unpack_from("<I", data, o + 12)[0]
        raw = struct.unpack_from("<I", data, o + 20)[0]
        secs.append((vaddr, raw, vsize))

    def to_off(rva):
        for vaddr, raw, vsize in secs:
            if vaddr <= rva < vaddr + max(vsize, 1):
                return raw + (rva - vaddr)
        return None

    names = []
    ent = to_off(imp_rva)
    while ent is not None:
        name_rva = struct.unpack_from("<I", data, ent + 12)[0]
        if not name_rva:
            break
        p = to_off(name_rva)
        buf = bytearray()
        while p is not None and data[p] != 0:
            buf.append(data[p])
            p += 1
        if buf:
            names.append(buf.decode("ascii", "replace"))
        ent += 20
    return names


def emit(line):
    # Windows python translates newline bytes to CRLF on a pipe; the shell
    # compares these names against filenames, so force plain LF output.
    sys.stdout.buffer.write(line.encode("ascii", "replace") + bytes([10]))


def main(argv):
    if len(argv) < 2:
        print("usage: pe_imports.py <file.exe> [more.exe ...]", file=sys.stderr)
        return 2
    try:
        for path in argv[1:]:
            for name in imported_dlls(path):
                emit(name)
    except (ValueError, struct.error, OSError) as exc:
        print("pe_imports: %s" % exc, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
