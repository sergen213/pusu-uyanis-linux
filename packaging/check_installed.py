"""Compare a fresh installation to an extracted AppImage and a separate import."""
import argparse
import json
from pathlib import Path
import stat

from build_appimage import digest, has_activity_marker


def inventory(root):
    if root.is_symlink() or not root.is_dir():
        raise ValueError(f"Expected a directory at {root}")
    files = {}
    pending = [root]
    while pending:
        for path in pending.pop().iterdir():
            mode = path.lstat().st_mode
            if stat.S_ISDIR(mode):
                pending.append(path)
            elif stat.S_ISREG(mode):
                files[path.relative_to(root).as_posix()] = digest(path)
            else:
                raise ValueError(f"Unexpected file type at {path}")
    return files


def compare(label, expected, observed):
    if expected != observed:
        changed = sorted(k for k in expected.keys() | observed.keys() if expected.get(k) != observed.get(k))
        raise ValueError(f"{label} differs at {len(changed)} paths, first is {changed[0]}")


def owned_inventory(root):
    actual = inventory(root)
    if not actual.pop(".pusu-native-owned", None):
        raise ValueError(f"Missing ownership manifest in {root}")
    lines = (root / ".pusu-native-owned").read_text(encoding="utf-8").splitlines()
    if not lines or lines[0] != "PUSU-NATIVE-INSTALL-1":
        raise ValueError("Unknown ownership manifest")
    owned = {}
    for line in lines[1:]:
        checksum, name = line.split("\t", 1)
        if name in owned:
            raise ValueError(f"Duplicate ownership entry for {name}")
        owned[name] = checksum
    compare("Ownership manifest", actual, owned)
    return actual


def check(appdir, data, installed):
    reference = inventory(appdir / "usr")
    if not reference.pop("bin/pusu-installer", None):
        raise ValueError("Missing AppImage installer")
    assets = owned_inventory(data)
    if not assets or not any(name.startswith("lib/") for name in reference):
        raise ValueError("Empty import or missing bundled libraries")
    if any(name.startswith("data/") for name in reference):
        raise ValueError("Unexpected data directory inside AppImage")
    reference.update(("data/" + name, value) for name, value in assets.items())
    actual = owned_inventory(installed)
    compare("Installed content", reference, actual)
    if "bin/pusu-launcher" in reference or (installed / "bin/pusu-launcher").exists():
        raise ValueError("The settings launcher was removed; settings are in the game's menus")
    for name in ("bin/pusu-game",):
        if name not in reference or not (installed / name).stat().st_mode & 0o111:
            raise ValueError(f"Missing or non-executable installed {name}")
    if not has_activity_marker(installed / "bin/pusu-game"):
        raise ValueError("Missing game activity marker")
    manifest = json.loads((installed / "share/pusu/manifest.json").read_bytes())
    return dict(policy=manifest["distribution_policy"], assets=len(assets),
                runtime=len(actual)-len(assets), owned=len(actual))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("appdir", type=Path, help="Extracted squashfs-root")
    parser.add_argument("data", type=Path, help="Independent --extract-only output from the same media")
    parser.add_argument("installed", type=Path, help="New installation before any user additions")
    args = parser.parse_args()
    print(json.dumps(check(args.appdir, args.data, args.installed)))
