#!/usr/bin/env python3
"""Build a private Finder app from a local ROM, prepared sidecars and converted HD pack."""
import argparse
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
NAME = "GoldenEye 007"


def run(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


def copy_xbla(files, resources):
    for subdir in ("new", "original"):
        shutil.copytree(files / subdir, resources / "xbla/files" / subdir,
                        ignore=shutil.ignore_patterns(".DS_Store", "._*"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-pc")
    parser.add_argument("--region", choices=("ntsc-final", "pal-final", "jpn-final"), default="ntsc-final")
    parser.add_argument("--data-dir", type=Path, help="prepared data folder (default: build-dir/data)")
    parser.add_argument("--textures", type=Path, help="converted HD textures (default: build-dir/mods/gehd/textures)")
    parser.add_argument("--xbla-dump", type=Path, help="optionally include an extracted personal XBLA dump (root or files folder)")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("this script runs on macOS only")
    build = args.build_dir.resolve()
    data = args.data_dir or build / "data"
    textures = args.textures or build / "mods/gehd/textures"
    region = args.region
    xbla = None
    if args.xbla_dump is not None:
        root = args.xbla_dump.resolve()
        xbla = root if root.name == "files" else root / "files"
        for subdir in ("new", "original"):
            tree = xbla / subdir
            if not tree.is_dir() or tree.is_symlink() or not any(p.is_file() for p in tree.rglob("*")):
                parser.error(f"missing XBLA asset tree: {tree}")
            if any(p.is_symlink() for p in tree.rglob("*")):
                parser.error(f"expected extracted files, not symbolic links, in {tree}")
    files = [Path(f"ge007.{region}.z64")]
    for kind in ("pcmodels", "pccg"):
        files.extend(Path(f"{kind}-{region}") / f for f in ("manifest.csv", f"{kind}.bin"))
    for path in files:
        if not (data / path).is_file():
            parser.error(f"missing {data / path}; prepare the region's assets first (docs/building.md)")
    if not any(p.stem.isdecimal() for p in textures.glob("*.png")):
        parser.error(f"no numbered HD textures under {textures}; convert the pack first (docs/modding.md)")

    run("bash", ROOT / "build-pc.sh", region, cwd=ROOT, env=dict(os.environ, BUILD_DIR=str(build)))
    arch = os.uname().machine
    tag = {"ntsc-final": "", "pal-final": ".pal", "jpn-final": ".jpn"}[region]
    exe = build / f"ge007{tag}.{'aarch64' if arch == 'arm64' else arch}"
    output = build / f"{NAME}.app"
    bundle_id = f"io.github.jkdansereau.ge007.personal.{region}"
    if output.exists():
        with (output / "Contents/Info.plist").open("rb") as f:
            if plistlib.load(f).get("CFBundleIdentifier") != bundle_id:
                parser.error(f"move the existing {output} aside first")

    with tempfile.TemporaryDirectory(dir=build) as temp:
        app = Path(temp) / output.name
        mac = app / "Contents/MacOS"
        res = app / "Contents/Resources"
        mac.mkdir(parents=True)
        res.mkdir()
        shutil.copy2(exe, mac / "ge007")
        run("xcrun", "clang", "-arch", arch, "-fobjc-arc", "-framework", "Cocoa",
            ROOT / "scripts/macos-app/launcher.m", ROOT / "scripts/macos-app/settings.m", "-o", mac / "Launcher")
        with (app / "Contents/Info.plist").open("wb") as f:
            plistlib.dump(dict(CFBundleName=NAME, CFBundleDisplayName=NAME, CFBundleExecutable="Launcher",
                               CFBundleIdentifier=bundle_id, CFBundlePackageType="APPL", CFBundleVersion="1",
                               CFBundleIconFile="ge007.icns", NSHighResolutionCapable=True,
                               LSApplicationCategoryType="public.app-category.games", GameRegion=region), f)
        run("sips", "-s", "format", "icns", ROOT / "docs/img/icon/ge007-icon.png", "--out", res / "ge007.icns")

        # SDL2-compat opens SDL3 dynamically, so otool alone cannot discover it.
        extra = ""
        deps = subprocess.check_output(["otool", "-L", exe], text=True)
        sdl_name = next(line.strip().split(" (compatibility")[0] for line in deps.splitlines()[1:]
                        if "/libSDL2" in line)
        sdl2 = Path(sdl_name)
        if not sdl2.is_absolute():
            prefix = subprocess.check_output(["brew", "--prefix", "sdl2"], text=True).strip()
            sdl2 = Path(prefix) / "lib" / sdl2.name
        sdl_dir = sdl2.parent
        if b"libSDL3" in sdl2.read_bytes():
            sdl3 = Path(subprocess.check_output(["brew", "--prefix", "sdl3"], text=True).strip())
            extra = app / "Contents/Frameworks/libSDL3.dylib"
            extra.parent.mkdir()
            shutil.copy2(sdl3 / "lib/libSDL3.0.dylib", extra)
        gcc = Path(subprocess.check_output(["brew", "--prefix", "gcc"], text=True).strip())
        run("cmake", f"-DAPP={app}", f"-DEXTRA_LIBRARY={extra}", f"-DLIBRARY_DIRS={sdl_dir};{gcc}/lib/gcc/current",
            "-P", ROOT / "scripts/macos-app/fixup.cmake")
        for path in files:
            dest = res / "data" / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(data / path, dest)
        if xbla:
            copy_xbla(xbla, res)
        pack = res / "mods/gehd/textures"
        for path in textures.rglob("*"):
            if path.is_file() and (path.suffix.lower() == ".png" or
                                   path.name in ("preload.txt", "preload-levels.txt")):
                dest = pack / path.relative_to(textures)
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, dest)
        licenses = res / "licenses"
        licenses.mkdir()
        for path in ("LICENSE", "NOTICE", "port/fast3d/LICENSE.txt", "port/src/LICENSE.dab.txt",
                     "tools_pc/dist/SDL2-LICENSE.txt", "tools_pc/dist/GPL-3.0.txt",
                     "tools_pc/dist/GCC-RUNTIME-EXCEPTION.txt"):
            shutil.copyfile(ROOT / path, licenses / Path(path).name)
        run("codesign", "--force", "--deep", "--sign", "-", app)
        run("codesign", "--verify", "--deep", "--strict", app)
        if output.exists():
            output.rename(Path(temp) / "previous.app")
        app.rename(output)
    print(f"Personal app (do not distribute): {output}")


if __name__ == "__main__":
    main()
