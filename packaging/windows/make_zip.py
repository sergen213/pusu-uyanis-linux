#!/usr/bin/env python3
"""Portable Windows tree and ZIP (also the in-game update payload, src/updater.cpp).

    make_zip.py BUILD_W64 SYSROOT OUT_DIR --version X.Y.Z [--enhanced-ui DIR]

Writes OUT_DIR/stage/Pusu-Windows-X.Y.Z-x64/ and OUT_DIR/Pusu-Windows-X.Y.Z-x64.zip. The tree holds
  bin\\      pusu-game.exe, pusu-installer.exe and every DLL they import (dll_closure.py), unmodified
  share\\    pusu\\ (activity-lock marker, setup art, optional Enhanced UI pack), licenses\\, doc\\pusu\\ (notices.py)
  README.txt
  .pusu-native-owned   runtime manifest (SHA-256 of every bin\\ and share\\ file): lets the game update the
                       portable folder in place.
ZIP entries are sorted with a fixed time stamp, so the same inputs give the same ZIP. Fails on anything that looks
like game data (a data\\ folder or original asset folders).
"""
import argparse
import hashlib
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIXED_TIME = (2026, 1, 1, 0, 0, 0)
GAME_DATA = {"data", "font", "galeri", "interface", "level", "material", "object", "particle", "script", "scshot",
             "sound", "textures"}


def stage_tree(build: Path, sysroot: Path, stage: Path, enhanced_ui: Path | None) -> None:
    if stage.exists():
        shutil.rmtree(stage)
    (stage / "bin").mkdir(parents=True)
    programs = [build / "bin/pusu-game.exe", build / "bin/pusu-installer.exe"]
    closure = subprocess.run(
        [sys.executable, "-B", str(HERE / "dll_closure.py"), "--search", str(sysroot / "pusu/bin"),
         "--search", str(sysroot / "ucrt64/bin"), *map(str, programs)],
        check=True, capture_output=True, text=True).stdout.splitlines()
    for path in [*programs, *map(Path, closure)]:
        shutil.copyfile(path, stage / "bin" / path.name)
    shutil.copytree(build / "share", stage / "share")
    for required in ("share/pusu/activity-lock-version", "share/pusu/installer.png", "share/pusu/pusu.png",
                     "share/licenses/JoltPhysics/LICENSE"):
        if not (stage / required).is_file():
            sys.exit(f"make_zip.py: missing {required} (build pusu-game, pusu-installer, pusu_activity_lock_marker)")
    if enhanced_ui:
        shutil.copytree(enhanced_ui, stage / "share/pusu/enhanced-ui")
    shutil.copyfile(HERE / "README.txt", stage / "README.txt")


def write_manifest(stage: Path) -> None:
    lines = []
    for path in sorted(p for p in stage.rglob("*") if p.is_file()):
        name = path.relative_to(stage).as_posix()
        if name.split("/")[0] in ("bin", "share"):
            lines.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}\t{name}\n")
    (stage / ".pusu-native-owned").write_text("PUSU-NATIVE-INSTALL-1\n" + "".join(lines))


def check_no_game_data(stage: Path) -> None:
    for path in stage.rglob("*"):
        relative = path.relative_to(stage)
        if path.is_dir() and relative.name.lower() in GAME_DATA and relative.parts[0] != "share":
            sys.exit(f"make_zip.py: game data folder in the package: {relative}")
        if path.suffix.lower() in (".pm", ".po", ".pl", ".pcs", ".pka", ".ogg", ".avi"):
            sys.exit(f"make_zip.py: original game asset in the package: {relative}")


def write_zip(stage: Path, out: Path) -> None:
    out.unlink(missing_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for path in sorted(p for p in stage.rglob("*") if p.is_file()):
            info = zipfile.ZipInfo(f"{stage.name}/{path.relative_to(stage).as_posix()}", FIXED_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, path.read_bytes())


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--enhanced-ui", type=Path)
    args = parser.parse_args()
    name = f"Pusu-Windows-{args.version}-x64"
    stage = args.out.resolve() / "stage" / name
    stage_tree(args.build.resolve(), args.sysroot.resolve(), stage, args.enhanced_ui)
    subprocess.run([sys.executable, "-B", str(HERE / "notices.py"), str(stage), str(args.sysroot)], check=True)
    check_no_game_data(stage)
    write_manifest(stage)
    out = args.out.resolve() / f"{name}.zip"
    write_zip(stage, out)
    print(f"{out}: {sum(1 for p in stage.rglob('*') if p.is_file())} files")


if __name__ == "__main__":
    main()
