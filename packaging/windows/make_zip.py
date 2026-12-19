#!/usr/bin/env python3
"""Portable Windows ZIP (also the in-game update payload, src/updater.cpp).

    make_zip.py BUILD_W64 OUT.zip [--top Pusu-Uyanis]

Layout inside the ZIP: one top folder holding bin\\ (pusu-game.exe, pusu-installer.exe and the
DLL closure from dll_closure.py), share\\pusu\\ (activity-lock marker, setup art) and
.pusu-native-owned, the runtime manifest (SHA-256 of every file) that lets the game update a
portable folder in place. Entries are stored sorted with a fixed time stamp, so the same inputs
give the same ZIP.
"""
import argparse
import hashlib
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SYSROOT = Path.home() / ".cache/pusu-w64"
FIXED_TIME = (2026, 1, 1, 0, 0, 0)


def runtime_files(build: Path) -> dict[str, Path]:
    programs = [build / "bin/pusu-game.exe", build / "bin/pusu-installer.exe"]
    closure = subprocess.run(
        [sys.executable, "-B", str(HERE / "dll_closure.py"), "--search", str(SYSROOT / "pusu/bin"),
         "--search", str(SYSROOT / "ucrt64/bin"), *map(str, programs)],
        check=True, capture_output=True, text=True).stdout.split()
    files = {f"bin/{p.name}": p for p in programs}
    files.update({f"bin/{Path(dll).name}": Path(dll) for dll in closure})
    share = build / "share"
    for path in sorted(share.rglob("*")):
        if path.is_file():
            files[path.relative_to(build).as_posix()] = path
    for required in ("share/pusu/activity-lock-version", "share/pusu/installer.png", "share/pusu/pusu.png"):
        if required not in files:
            sys.exit(f"make_zip.py: missing {required} (build the pusu_activity_lock_marker and pusu-installer targets)")
    return files


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--top", default="Pusu-Uyanis")
    args = parser.parse_args()
    files = runtime_files(args.build.resolve())
    manifest = "PUSU-NATIVE-INSTALL-1\n" + "".join(
        f"{hashlib.sha256(path.read_bytes()).hexdigest()}\t{name}\n" for name, path in sorted(files.items()))
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(args.out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        def add(name: str, data: bytes) -> None:
            info = zipfile.ZipInfo(f"{args.top}/{name}", FIXED_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, data)
        for name, path in sorted(files.items()):
            add(name, path.read_bytes())
        add(".pusu-native-owned", manifest.encode())
    print(f"{args.out}: {len(files)} files")


if __name__ == "__main__":
    main()
