"""Request quit during the first Baba Evi cubemap. Run on an isolated display."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time


def cancel(binary, assets, renderer):
    with tempfile.TemporaryDirectory(prefix="pusu-cancel-") as profile:
        root = Path(profile)
        settings = root / "settings.ini"
        report = root / "report.json"
        cache = root / "report.json.data/pusu/cache"
        settings.write_text("width=1024\nheight=768\nmsaa=0\nvsync=0\nray_tracing=0\n")
        env = dict(os.environ, HOME=profile, XDG_CACHE_HOME=str(root / "cache"),
                   SDL_AUDIODRIVER="dummy")
        args = [binary, "--renderer", renderer, "--settings", settings,
                "--data", assets, "--self-test", report]
        with subprocess.Popen(args, env=env) as game:
            try:
                deadline = time.monotonic() + 120
                while True:
                    if game.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError("No in-progress reflection capture observed")
                    stage = next(cache.glob("**/*.pending/surlar_1"), None)
                    if stage:
                        break
                    time.sleep(.01)
                # Hold the inode across rollback so extra writes remain observable.
                with stage.open("rb") as payload:
                    while not (before := os.fstat(payload.fileno()).st_size):
                        if game.poll() is not None or time.monotonic() >= deadline:
                            raise RuntimeError("No reflection face was written")
                        time.sleep(.0005)
                    game.terminate()
                    status = game.wait(timeout=30)
                    after = os.fstat(payload.fileno()).st_size
            finally:
                if game.poll() is None:
                    game.kill()
        result = json.loads(report.read_bytes())
        # A cancelled self-test must report failure even when teardown was clean.
        face = 64 * 64 * 3
        clean = not any(cache.rglob("*.pending")) and not any(
            p.is_file() for p in cache.rglob("surlar_1"))
        print(json.dumps(dict(renderer=renderer, before=before, after=after,
                              cache_clean=clean, exit_code=status, error=result["failure"])))
        if (status != 1 or result["passed"] is not False or
                result["failure"] != "Quit during loading" or result["renderer"] != renderer):
            raise RuntimeError("Expected an explicitly cancelled replay")
        if not clean or not (0 < before <= after < 6*face and after-before <= face):
            raise RuntimeError("Missed first cube, continued capture or incomplete rollback")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("assets", type=Path)
    parser.add_argument("renderer", choices=("opengl", "vulkan"))
    args = parser.parse_args()
    cancel(args.binary.resolve(), args.assets.resolve(), args.renderer)
