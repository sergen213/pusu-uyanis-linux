"""Opt-in Vulkan pipeline cache test on an isolated display with imported retail data."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import time


def launch(binary, data, output, name, rays):
    """Leave through SDL's loading cancellation path once actual cube pipelines have run."""
    run = output / name
    run.mkdir()
    settings = run / "settings.ini"
    settings.write_text("renderer=vulkan\nwidth=1024\nheight=768\nmsaa=0\nvsync=0\n"
                        f"ray_tracing={int(rays)}\n")
    report = run / "report.json"
    captures = run / "report.json.data/pusu/cache"
    log = run / "game.log"
    env = dict(os.environ, HOME=str(run), XDG_CACHE_HOME=str(output / "cache"),
               XDG_CONFIG_HOME=str(run), XDG_DATA_HOME=str(run), SDL_AUDIODRIVER="dummy",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1",
               VK_LOADER_DEBUG="layer", PUSU_VULKAN_CACHE_LOG="1")
    with log.open("w") as stream, subprocess.Popen(
            [binary, "--data", data, "--settings", settings, "--self-test", report],
            env=env, stdout=stream, stderr=subprocess.STDOUT) as game:
        try:
            deadline = time.monotonic() + 120
            while not any(p.stat().st_size for p in captures.glob("**/*.pending/surlar_1")):
                if game.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError(f"No in-progress Baba Evi reflection capture in {run}")
                time.sleep(0.002)
            game.terminate()
            status = game.wait(timeout=30)
        finally:
            if game.poll() is None:
                game.kill()
    state = json.loads(report.read_bytes())
    if status != 1 or state["passed"] or state["failure"] != "Quit during loading":
        raise RuntimeError(f"Unexpected cancellation in {report}")
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    events = re.findall(r"^Vulkan pipeline cache (\S+) (\d+)$", text, re.MULTILINE)
    if len(events) != 2:
        raise RuntimeError(f"Unexpected cache events {events} in {log}")
    return [(action, int(size)) for action, size in events]


def check(binary, data, output, rays):
    results = []
    original = None
    cache = None
    for name in ("cold", "warm", "incompatible", "damaged", "truncated"):
        if name == "incompatible":
            # Wrong UUID with a valid digest distinguishes identity checks from file damage.
            other = bytearray(original)
            other[16] ^= 1
            cache.write_bytes(other + hashlib.sha256(other).digest())
        elif name == "damaged":
            cache.write_bytes(original + bytes(32))
        elif name == "truncated":
            cache.write_bytes(original[:15])
        startup, shutdown = launch(binary, data, output, name, rays)
        expected = ("seeded", len(original)) if name == "warm" else ("empty", 0)
        if startup != expected:
            raise RuntimeError(f"{name} expected {expected}, got {startup}")
        cache, = (output / "cache/pusu").glob("pipelines-v1-*")
        raw = cache.read_bytes()
        blob, digest = raw[:-32], raw[-32:]
        if len(blob) <= 32 or struct.unpack_from("<II", blob) != (32, 1):
            raise RuntimeError(f"No Vulkan 1.0 header and driver payload in {cache}")
        if hashlib.sha256(blob).digest() != digest:
            raise RuntimeError(f"Invalid cache checksum after {name}")
        if original is None:
            original = blob
        if blob[:32] != original[:32]:
            raise RuntimeError(f"Cache device identity changed after {name}")
        if shutdown != ("saved", len(blob)) and not (name == "warm" and shutdown == ("unchanged", len(blob))):
            raise RuntimeError(f"Unexpected cache output after {name}: {shutdown}")
        results.append(dict(case=name, startup=startup, shutdown=shutdown, sha256=digest.hex()))
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path, help="New private evidence directory")
    parser.add_argument("--rt", action="store_true")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    report = check(args.game.resolve(), args.data.resolve(), out, args.rt)
    (out / "cache.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report))
