#!/usr/bin/env python3
"""In-game update against a local test release (docs/IN_GAME_SETTINGS.md §6, §10).

A loopback HTTP server stands in for GitHub: /releases/latest returns the release
metadata (tag, size, SHA256) and /download/TAG/ASSET the release image. The image is a
self-extracting test archive that, like an AppImage, understands --appimage-extract and
unpacks squashfs-root/usr/{bin,lib,share}. The game is pointed at the server with
PUSU_UPDATE_TEST_SERVER (loopback only); every other check is the real one.

  update_flow.py headless CHECK_UPDATE_CLIENT
      Check and download through the game's update client, no window: success, an up-to-date
      game, a bad checksum, no network, an interrupted download and a full disk (a 1 MiB
      /tmp in a user namespace). Failures must leave no download behind.
  update_flow.py gpu --old-bin DIR --new-bin DIR --legacy-bin DIR --iso ISO --work DIR
      End to end with the real game in a display (run inside .work/gui.sh with Xwayland):
      installed old game -> YENİ SÜRÜM -> download -> KUR VE AÇ -> restarts into the new
      game at the main menu; a bad checksum shown on the page; an installer-side failure
      (installation in use) that restarts the old game with the reason; and a 0.2.1
      installation updated once by running the new installer, whose menu entry then
      starts the new game.
"""
import argparse
import fcntl
import hashlib
import http.server
import io
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
from pathlib import Path

ASSET = "Pusu-Uyanis-Linux-x86_64.AppImage"
GPU_LOG = Path("/mnt/1st4TB/Projects/openunderworld-work/pusu-gpu-runs.log")


def make_release(image, usr_files, padding=0):
    """usr_files: {relative path under usr: source path or bytes}."""
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w:gz", compresslevel=1) as archive:
        for name, source in sorted(usr_files.items()):
            path = "squashfs-root/usr/" + name
            if isinstance(source, (bytes, bytearray)):
                info = tarfile.TarInfo(path)
                info.size = len(source)
                info.mode = 0o755
                archive.addfile(info, io.BytesIO(source))
            else:
                archive.add(source, path)
        if padding:
            info = tarfile.TarInfo("squashfs-root/usr/share/padding")
            info.size = padding
            archive.addfile(info, io.BytesIO(os.urandom(padding)))
    template = ("#!/bin/sh\n# Test release image: understands --appimage-extract only.\n"
                "[ \"$1\" = --appimage-extract ] || exit 2\n"
                "tail -c +{:012d} \"$0\" | tar -xzf - || exit 1\nexit 0\n")
    header = template.format(0).encode()
    header = template.format(len(header) + 1).encode()
    image.write_bytes(header + buffer.getvalue())
    image.chmod(0o755)


class Server:
    """mode: ok | badsum | cut"""

    def __init__(self, image, tag, mode="ok"):
        data = image.read_bytes()
        digest = hashlib.sha256(data if mode != "badsum" else data + b"x").hexdigest()
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                if self.path == "/releases/latest":
                    body = json.dumps({"tag_name": tag, "draft": False, "prerelease": False, "assets": [{
                        "name": ASSET, "size": len(data), "state": "uploaded", "digest": "sha256:" + digest,
                        "browser_download_url": f"{outer.base}/download/{tag}/{ASSET}"}]}).encode()
                elif self.path == f"/download/{tag}/{ASSET}":
                    body = data
                else:
                    self.send_error(404)
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                if mode == "cut" and body is data:
                    self.wfile.write(body[:len(body) // 2])
                    self.wfile.flush()
                    self.close_connection = True
                    self.connection.shutdown(socket.SHUT_RDWR)
                    return
                self.wfile.write(body)

        self.http = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.base = f"http://127.0.0.1:{self.http.server_address[1]}"
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    def close(self):
        self.http.shutdown()
        self.http.server_close()


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def leftovers():
    return set(Path(tempfile.gettempdir()).glob("pusu-update-*"))


def headless(driver):
    work = Path(tempfile.mkdtemp(prefix="pusu-update-flow-"))
    failures = []
    try:
        executable = Path("/bin/true").read_bytes()
        files = {"bin/pusu-game": executable, "bin/pusu-installer": executable,
                 "lib/libnothing.so": b"", "share/pusu/note": b"test release\n"}
        image = work / ASSET
        make_release(image, files)
        big = work / "big" / ASSET
        big.parent.mkdir()
        make_release(big, files, padding=4 << 20)

        def run(name, image, tag, mode, expect, namespace=False, server=True):
            served = Server(image, tag, mode) if server else None
            base = served.base if served else f"http://127.0.0.1:{free_port()}"
            before = leftovers()
            command = [str(driver)]
            if namespace:
                # A 1 MiB /tmp of its own: the 4 MiB download cannot fit.
                command = ["unshare", "-rm", "sh", "-c", "mount -t tmpfs -o size=1m tmpfs /tmp && exec \"$0\"", str(driver)]
            try:
                result = subprocess.run(command, env=dict(os.environ, PUSU_UPDATE_TEST_SERVER=base),
                                        capture_output=True, text=True, timeout=120)
            finally:
                if served:
                    served.close()
            output = result.stdout + result.stderr
            ok = result.returncode == 0 and all(re.search(pattern, result.stdout) for pattern in expect)
            ok = ok and leftovers() == before
            print(f"{'ok  ' if ok else 'FAIL'} {name}: {result.stdout.strip().splitlines()[-1] if result.stdout.strip() else output.strip()}")
            if not ok:
                print(output)
                failures.append(name)

        run("success", image, "v99.0.0-linux", "ok",
            [r"checked newer=1 latest=v99.0.0-linux", r"result ready ", r"installer=1"])
        run("up to date", image, "v0.0.1-linux", "ok", [r"checked newer=0", r"result checked Oyununuz güncel"])
        run("bad checksum", image, "v99.0.0-linux", "badsum", [r"result failed .*bozuk ya da değiştirilmiş"])
        run("no network", image, "v99.0.0-linux", "ok", [r"result failed Sunucuya bağlanılamadı"], server=False)
        run("interrupted download", image, "v99.0.0-linux", "cut", [r"result failed İndirme yarıda kesildi"])
        if subprocess.run(["unshare", "-rm", "true"], capture_output=True).returncode == 0:
            run("disk full", big, "v99.0.0-linux", "ok", [r"result failed Diskte yeterli boş yer yok"], namespace=True)
        else:
            print("skip disk full: no user namespaces")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if failures:
        sys.exit("Update flow failures: " + ", ".join(failures))


# --- GPU end to end -----------------------------------------------------------------

def gpu_log(state, what):
    with GPU_LOG.open("a") as log:
        log.write(f"{time.strftime('%Y-%m-%dT%H:%M:%S%z')} InGameSettings {state} update-flow {what} 1280x720 opengl\n")
        log.flush()
        os.fsync(log.fileno())


def environment(home):
    return dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(home / "config"), XDG_DATA_HOME=str(home / "data"),
                XDG_CACHE_HOME=str(home / "cache"), SDL_AUDIODRIVER="dummy", SDL_VIDEODRIVER="x11")


SETTINGS = "renderer=opengl\nwidth=1280\nheight=720\nfullscreen=0\nvsync=1\ngamepad=0\nmsaa=0\nanisotropy=1\n"


def install(installer, iso, base):
    """One owned installation in BASE/root, with its own XDG home BASE/home."""
    game = Path(installer).parent / "pusu-game"
    if (base / "root/.pusu-native-owned").exists() and digest(base / "root/bin/pusu-game") == digest(game):
        return
    shutil.rmtree(base, ignore_errors=True)
    home = base / "home"
    (home / "config/pusu").mkdir(parents=True)
    (home / "config/pusu/settings.ini").write_text(SETTINGS)
    subprocess.run([installer, "--install", "--cue", iso, "--destination", base / "root",
                    "--applications-dir", home / "data/applications"],
                   env=environment(home), check=True, timeout=1800)


def clone(base, case):
    shutil.rmtree(case, ignore_errors=True)
    subprocess.run(["cp", "-a", "--reflink=auto", base, case], check=True)
    # The installation-location record and the menu entry name the base path.
    for file in [case / "home/config/pusu/install-root", *case.glob("home/data/applications/*.desktop")]:
        if file.exists():
            file.write_text(file.read_text().replace(str(base), str(case)))
    return case


def version(root):
    result = subprocess.run([root / "bin/pusu-game", "--version"], capture_output=True, text=True)
    return result.stdout.strip() if result.returncode == 0 else f"(no --version, rc {result.returncode})"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def window_shot(log, pattern, out, process, timeout=240):
    """Wait for `pattern` in the log, then capture the game window from Xwayland."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if re.search(pattern, log.read_text(errors="replace")):
            break
        if process.poll() is not None:
            raise RuntimeError(f"game ended (rc {process.returncode}) before: {pattern}")
        time.sleep(1)
    else:
        raise RuntimeError(f"timed out waiting for: {pattern}")
    time.sleep(10)
    ids = subprocess.run(["xdotool", "search", "--name", "Pusu"], capture_output=True, text=True).stdout.split()
    if not ids:
        raise RuntimeError("no game window to capture")
    subprocess.run(["import", "-window", ids[-1], out], check=True)


def start_game(case, script, server):
    root = case / "root"
    env = environment(case / "home")
    if server:
        env["PUSU_UPDATE_TEST_SERVER"] = server.base
    log = case / "game.log"
    (case / "script.txt").write_text(script)
    gpu_log("start", case.name)
    process = subprocess.Popen([root / "bin/pusu-game", "--data", root / "data", "--settings",
                                case / "home/config/pusu/settings.ini", "--live-script", case / "script.txt"],
                               env=env, stdout=log.open("w"), stderr=subprocess.STDOUT)
    return process, log


def stop(process, case):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(30)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    gpu_log("end", case.name)


DOWNLOAD = ("90 menu gs_surum\n100 press gs_surum_denetle\n101 await update\n130 press gs_surum_indir\n"
            "131 await update\n150 shot page\n")


def gpu(args):
    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    install(args.old_bin / "pusu-installer", args.iso, work / "base-new")
    install(args.legacy_bin / "pusu-installer", args.iso, work / "base-legacy")
    new_version = subprocess.run([args.new_bin / "pusu-game", "--version"], capture_output=True, text=True,
                                 check=True).stdout.split()[-1]
    tag = f"v{new_version}-linux"
    release = work / "release" / ASSET
    release.parent.mkdir(exist_ok=True)
    files = {"bin/pusu-game": args.new_bin / "pusu-game", "bin/pusu-installer": args.new_bin / "pusu-installer",
             "lib": args.new_bin.parent / "lib", "share": args.new_bin.parent / "share"}
    make_release(release, files)
    report, failures = {}, []

    def check(name, condition, detail=""):
        report.setdefault(name, []).append([bool(condition), detail])
        print(f"{'ok  ' if condition else 'FAIL'} {name}: {detail}", flush=True)
        if not condition:
            failures.append(name)

    # 1. Successful update from the main menu, restarting into the new version.
    case = clone(work / "base-new", work / "update")
    root = case / "root"
    old = version(root)
    server = Server(release, tag)
    before = leftovers()
    process, log = start_game(case, DOWNLOAD + "170 press gs_surum_kur\n", server)
    try:
        window_shot(log, r"started after an update to", case / "main-menu.png", process)
    finally:
        stop(process, case)
        server.close()
    entry = (case / "home/data/applications/pusu-native.desktop").read_text()
    check("update", version(root) == f"pusu-game {new_version}", f"{old} -> {version(root)}")
    check("update", "installing " + tag in log.read_text(), "old game handed over to the installer")
    check("update", (case / "page.png").exists(), "YENİ SÜRÜM page captured after download")
    check("update", f'{root}/bin/pusu-game"' in entry and "pusu-launcher" not in entry, "menu entry starts the game")
    check("update", leftovers() == before, "download workspace removed")

    # 2. Bad checksum: the page says so; nothing is installed.
    case = clone(work / "base-new", work / "bad-checksum")
    root = case / "root"
    game = digest(root / "bin/pusu-game")
    server = Server(release, tag, "badsum")
    before = leftovers()
    process, log = start_game(case, DOWNLOAD + "160 quit\n", server)
    try:
        process.wait(300)
    finally:
        stop(process, case)
        server.close()
    check("bad checksum", "SHA256" in log.read_text() and (case / "page.png").exists(), "failure shown on YENİ SÜRÜM")
    check("bad checksum", digest(root / "bin/pusu-game") == game and leftovers() == before, "old version kept, no download left")

    # 3. Install fails (another process holds the installation): the old game restarts with the reason.
    case = clone(work / "base-new", work / "in-use")
    root = case / "root"
    game = digest(root / "bin/pusu-game")
    server = Server(release, tag)
    before = leftovers()
    holder = os.open(case, os.O_RDONLY | os.O_DIRECTORY)
    fcntl.flock(holder, fcntl.LOCK_SH)
    process, log = start_game(case, DOWNLOAD + "170 press gs_surum_kur\n", server)
    try:
        window_shot(log, r"update failed:", case / "main-menu.png", process)
    finally:
        stop(process, case)
        server.close()
        os.close(holder)
    check("in use", digest(root / "bin/pusu-game") == game and version(root) == old, "old version kept and restarted")
    check("in use", leftovers() == before, "download workspace removed")

    # 4. A 0.2.1 installation, updated once by running the new installer (the manual step for 0.2.1 users).
    case = clone(work / "base-legacy", work / "legacy")
    root = case / "root"
    legacy_entry = (case / "home/data/applications/pusu-native.desktop").read_text()
    check("legacy", "bin/pusu-launcher" in legacy_entry, f"0.2.1 entry starts the launcher ({version(root)})")
    env = environment(case / "home")
    log = case / "game.log"
    gpu_log("start", case.name)
    process = subprocess.Popen([args.new_bin / "pusu-installer"], env=env, stdout=log.open("w"), stderr=subprocess.STDOUT)
    try:
        window_shot(log, r"started after an update to", case / "main-menu.png", process, timeout=600)
    finally:
        stop(process, case)
    entry = (case / "home/data/applications/pusu-native.desktop").read_text()
    check("legacy", version(root) == f"pusu-game {new_version}", f"installed game now {version(root)}")
    check("legacy", f'{root}/bin/pusu-game"' in entry and not (root / "bin/pusu-launcher").exists(),
          "menu entry starts the game; launcher removed")
    (work / "report.json").write_text(json.dumps(report, indent=1, ensure_ascii=False) + "\n")
    if failures:
        sys.exit("Update flow failures: " + ", ".join(sorted(set(failures))))


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="mode", required=True)
    h = sub.add_parser("headless")
    h.add_argument("driver", type=Path)
    g = sub.add_parser("gpu")
    for name in ("--old-bin", "--new-bin", "--legacy-bin", "--iso", "--work"):
        g.add_argument(name, type=Path, required=True)
    args = parser.parse_args()
    if args.mode == "headless":
        headless(args.driver)
    else:
        gpu(args)


if __name__ == "__main__":
    main()
