#!/usr/bin/env python3
"""Licences, third-party notices and the source companion of the Windows release.

    notices.py STAGE SYSROOT [--sources OUT.tar --project-archive PUSU-SOURCE.tar.gz]

STAGE is the portable tree (bin\\, share\\). Every DLL in STAGE/bin must come from a pinned MSYS2 package
(packaging/windows/deps.lock) or from our own builds in SYSROOT/pusu (SDL2, SDL2_image, SDL2_mixer, FFmpeg);
anything else fails. For each component the package's own licence files are copied to
STAGE/share/licenses/<component>/, and STAGE/share/doc/pusu/THIRD-PARTY-NOTICES.txt lists DLL, component,
version, licence and where its source is. Statically linked code: Jolt Physics (share/licenses/JoltPhysics from
the build), AMD FidelityFX FSR 3.1 (third_party/fidelityfx/LICENSE.txt), GCC runtime and winpthreads.

--sources writes the source companion tar: the project source (git archive of the release commit), the MSYS2
source packages of every copyleft (LGPL/GPL) library that is shipped (pinned "msys2src" lines), the upstream
archives of our own builds (FFmpeg, SDL2, SDL2_image, SDL2_mixer) and Jolt, plus the build recipes
(sysroot.sh with the FFmpeg configuration, deps.lock, CMake toolchain) and SOURCES.txt mapping DLL -> source.
"""
import argparse
import io
import re
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
LOCK = HERE / "deps.lock"
FIXED_MTIME = 1767225600  # 2026-01-01 UTC: reproducible tar members

# Our own builds (sysroot.sh): DLL prefix -> (component, version, licence, archive, licence files in the archive)
OWN = {
    "SDL2.dll": ("SDL2", "2.32.10", "Zlib", "SDL2-2.32.10.tar.gz", "SDL2"),
    "SDL2_image.dll": ("SDL2_image", "2.8.2", "Zlib", "libsdl2-image_2.8.2+dfsg.orig.tar.gz", "SDL2_image"),
    "SDL2_mixer.dll": ("SDL2_mixer", "2.8.0", "Zlib", "libsdl2-mixer_2.8.0+dfsg.orig.tar.gz", "SDL2_mixer"),
}
FFMPEG = ("FFmpeg", "6.1.7", "LGPL-2.1-or-later", "ffmpeg-6.1.7.tar.xz")
FFMPEG_DLLS = re.compile(r"(avcodec|avformat|avutil|swresample|swscale)-\d+\.dll", re.I)
COPYLEFT = re.compile(r"\b(L?GPL)", re.I)
# Packages whose MSYS2 licence field also covers programs we do not ship: the licence of the DLL itself.
LIBRARY_LICENCE = {
    "mingw-w64-glew": "BSD-3-Clause AND MIT (the GPL part covers only the glewinfo tools)",
    "mingw-w64-lz4": "BSD-2-Clause (liblz4; the GPL part covers only the lz4 program)",
    "mingw-w64-xz": "0BSD (liblzma; the LGPL/GPL parts cover only the xz tools)",
    "mingw-w64-zstd": "BSD-3-Clause (dual BSD OR GPL-2.0, BSD elected)",
}


def run(*command: str) -> str:
    return subprocess.run(command, check=True, capture_output=True, text=True).stdout


def lock_lines(kind: str) -> list[tuple[str, str, str]]:
    out = []
    for line in LOCK.read_text().splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[0] == kind:
            out.append((parts[1], parts[2], parts[3]))
    return out


def msys2_packages(cache: Path) -> list[dict]:
    packages = []
    for sha, name, url in lock_lines("msys2"):
        archive = cache / name
        info = run("bsdtar", "-xOf", str(archive), ".PKGINFO")
        field = lambda key: [m.group(1) for m in re.finditer(rf"^{key} = (.*)$", info, re.M)]
        files = run("bsdtar", "-tf", str(archive)).splitlines()
        packages.append({
            "name": field("pkgname")[0], "base": field("pkgbase")[0], "version": field("pkgver")[0],
            "licenses": field("license"), "archive": name, "sha256": sha,
            "dlls": {Path(f).name.lower() for f in files if re.fullmatch(r"ucrt64/bin/[^/]+\.dll", f)},
            "license_files": [f for f in files if f.startswith("ucrt64/share/licenses/") and not f.endswith("/")],
        })
    return packages


def copy_licence(source: Path, target: Path) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)


def archive_member(archive: Path, pattern: str) -> list[tuple[str, bytes]]:
    """Licence files from an upstream source archive (top-level COPYING*/LICENSE* only)."""
    found = []
    with tarfile.open(archive) as tar:
        for member in tar.getmembers():
            parts = member.name.split("/")
            if member.isfile() and len(parts) == 2 and re.fullmatch(pattern, parts[1]):
                found.append((parts[1], tar.extractfile(member).read()))
    return found


def upstream_licences(source_package: Path) -> list[tuple[str, bytes]]:
    """Top-level COPYING*/LICENSE* of the upstream archive inside an MSYS2 source package."""
    names = run("bsdtar", "-tf", str(source_package)).splitlines()
    inner = [n for n in names if re.search(r"\.(tar\.(gz|xz|bz2|zst)|tgz)$", n)]
    texts = []
    for archive in inner:
        data = subprocess.run(["bsdtar", "-xOf", str(source_package), archive], check=True, capture_output=True).stdout
        with tarfile.open(fileobj=io.BytesIO(data)) as tar:
            for member in tar.getmembers():
                parts = member.name.split("/")
                if member.isfile() and len(parts) == 2 and re.fullmatch(r"(COPYING|LICENSE|LICENCE)[^/]*", parts[1], re.I):
                    texts.append((parts[1], tar.extractfile(member).read()))
    return texts


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("stage", type=Path)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--sources", type=Path)
    parser.add_argument("--project-archive", type=Path)
    parser.add_argument("--jolt-archive", type=Path)
    args = parser.parse_args()
    stage, sysroot = args.stage.resolve(), args.sysroot.resolve()
    cache = sysroot / "cache"
    licences = stage / "share/licenses"
    doc = stage / "share/doc/pusu"
    doc.mkdir(parents=True, exist_ok=True)
    packages = msys2_packages(cache)
    rows, copyleft_bases, problems = [], set(), []

    for dll in sorted(p.name for p in (stage / "bin").glob("*.dll")):
        key = dll.lower()
        if dll in OWN:
            component, version, licence, archive, licence_dir = OWN[dll]
            for item in sorted((sysroot / "pusu/share/licenses" / licence_dir).glob("*")):
                copy_licence(item, licences / component / item.name)
            rows.append((dll, component, version, licence, f"upstream archive {archive} (in the source companion)"))
            continue
        if FFMPEG_DLLS.fullmatch(dll):
            component, version, licence, archive = FFMPEG
            for name, data in archive_member(cache / archive, r"(COPYING\.LGPLv2\.1|LICENSE\.md|CREDITS)"):
                (licences / component).mkdir(parents=True, exist_ok=True)
                (licences / component / name).write_bytes(data)
            rows.append((dll, component, version, licence,
                         f"upstream archive {archive} + configure line in sysroot.sh (in the source companion)"))
            continue
        owners = [p for p in packages if key in p["dlls"]]
        if len(owners) != 1:
            problems.append(f"{dll}: {'no' if not owners else 'several'} pinned package(s) provide it")
            continue
        package = owners[0]
        licence = LIBRARY_LICENCE.get(package["base"]) or \
            " AND ".join(l.removeprefix("spdx:") for l in package["licenses"]) or "see licence files"
        component = package["name"].removeprefix("mingw-w64-ucrt-x86_64-")
        if not package["license_files"]:
            # No share/licenses in the binary package: the licence files of the upstream archive inside the
            # pinned MSYS2 source package.
            source = cache / f"{package['base']}-{package['version']}.src.tar.zst"
            texts = upstream_licences(source) if source.is_file() else []
            if not texts:
                problems.append(f"{dll}: package {package['name']} ships no licence files and no pinned source has them")
            for name, data in texts:
                (licences / component).mkdir(parents=True, exist_ok=True)
                (licences / component / name).write_bytes(data)
        for member in package["license_files"]:
            data = subprocess.run(["bsdtar", "-xOf", str(cache / package["archive"]), member],
                                  check=True, capture_output=True).stdout
            relative = Path(member).relative_to("ucrt64/share/licenses")
            target = licences / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        copyleft = package["base"] not in LIBRARY_LICENCE and bool(COPYLEFT.search(licence)) and "GCC-exception" not in licence
        source = (f"MSYS2 source package {package['base']}-{package['version']}.src.tar.zst"
                  + (" (in the source companion)" if copyleft else " (https://repo.msys2.org/mingw/sources/)"))
        if copyleft:
            copyleft_bases.add(f"{package['base']}-{package['version']}")
        rows.append((dll, component, package["version"], licence, source))

    # Statically linked or header-only code.
    statics = [
        ("(static) game code", "Pusu: Uyanış native", "", "source-available, see LICENSE.txt", "project source archive"),
        ("(static) JoltPhysics", "Jolt Physics", "5.3.0", "MIT", "share/licenses/JoltPhysics/SOURCE.txt"),
        ("(static) FidelityFX", "AMD FidelityFX SDK (FSR 3.1.6)", "3.1.6", "MIT", "third_party/fidelityfx in the project source"),
    ]
    if not (licences / "JoltPhysics/LICENSE").is_file():
        problems.append("JoltPhysics licence missing from share/licenses (copied from the build)")
    copy_licence(ROOT / "third_party/fidelityfx/LICENSE.txt", licences / "FidelityFX/LICENSE.txt")
    copy_licence(ROOT / "LICENSE", doc / "LICENSE.txt")
    copy_licence(ROOT / "packaging/art/NOTICE.txt", doc / "ART-NOTICE.txt")
    rows = statics + rows

    missing = sorted(b for b in copyleft_bases if f"{b}.src.tar.zst" not in {n for _, n, _ in lock_lines("msys2src")})
    if missing:
        problems.append("copyleft libraries without a pinned msys2src source package: " + ", ".join(missing))
    if problems:
        sys.exit("notices.py:\n  " + "\n  ".join(problems))

    width = [max(len(row[i]) for row in rows) for i in range(4)]
    text = ["Pusu: Uyanış for Windows - third-party components",
            "",
            "Every library below is shipped unmodified as built by its packager (MSYS2 UCRT64) or by",
            "packaging/windows/sysroot.sh. Licence texts: share/licenses/<component>/. LGPL libraries are",
            "dynamically linked DLLs you may replace; their complete corresponding sources are in",
            "Pusu-Windows-<version>-sources.tar (same release). The GCC runtime DLLs are under the GCC Runtime",
            "Library Exception. Original game artwork in share/pusu: see ART-NOTICE.txt. No game data is included.",
            ""]
    for row in rows:
        text.append("  ".join(row[i].ljust(width[i]) for i in range(4)) + "  " + row[4])
    (doc / "THIRD-PARTY-NOTICES.txt").write_text("\n".join(text) + "\n", encoding="utf-8")
    print(f"notices: {len(rows)} components, {len(copyleft_bases)} copyleft packages")

    if args.sources:
        if not args.project_archive:
            sys.exit("--sources needs --project-archive")
        members = [("pusu-source/" + args.project_archive.name, args.project_archive)]
        for _, name, _ in lock_lines("msys2src"):
            members.append((f"msys2-sources/{name}", cache / name))
        for _, name, _ in lock_lines("source"):
            members.append((f"upstream/{name}", cache / name))
        for extra in ("deps.lock", "sysroot.sh", "make_zip.py", "notices.py", "setup.nsi", "release.sh", "Containerfile"):
            members.append((f"recipe/{extra}", HERE / extra))
        members.append(("recipe/mingw-w64.cmake", ROOT / "cmake/mingw-w64.cmake"))
        readme = ["Source companion of Pusu: Uyanış for Windows", "",
                  "pusu-source/       the project source of this release (git archive of the release commit)",
                  "msys2-sources/     MSYS2 source packages (upstream archive + patches + PKGBUILD) of the LGPL DLLs",
                  "upstream/          upstream archives of FFmpeg, SDL2, SDL2_image, SDL2_mixer (built by recipe/sysroot.sh) and Jolt",
                  "recipe/            how the release was built: deps.lock pins every input by SHA-256", "",
                  "DLL -> source:"]
        readme += [f"  {row[0]}: {row[4]}" for row in rows]
        args.sources.parent.mkdir(parents=True, exist_ok=True)
        with tarfile.open(args.sources, "w", format=tarfile.PAX_FORMAT) as tar:
            def add_bytes(name: str, data: bytes) -> None:
                info = tarfile.TarInfo(name)
                info.size, info.mtime, info.mode = len(data), FIXED_MTIME, 0o644
                tar.addfile(info, io.BytesIO(data))
            add_bytes("SOURCES.txt", ("\n".join(readme) + "\n").encode())
            for name, path in sorted(members):
                add_bytes(name, Path(path).read_bytes())
            if args.jolt_archive:
                add_bytes(f"upstream/{args.jolt_archive.name}", args.jolt_archive.read_bytes())
        print(f"sources: {args.sources}")


if __name__ == "__main__":
    main()
