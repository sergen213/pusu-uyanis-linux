"""Delay the final loading presentation in a private chapter 14 game build."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from ray_ao import build_probe


STALL = r"""
        if (progress == 1.f) {
            SDL_Delay(8000);
            std::cerr << "loading stall injected\n";
        }
"""

PROBE = r"""
        if (scene.level && game.level_name()=="bitis_demosu_helikopter") {
            static const auto start=scene.tick_milliseconds;
            const auto age=scene.tick_milliseconds-start;
            // Helicopter rise is scheduled at +1 s, screen reveal at +3.5 s.
            if (age>=3500)
                throw std::runtime_error("Helicopter audio missed reveal at "+std::to_string(age)+" ms");
            for (const auto& sound:media.snapshot().sounds) {
                if (sound.path=="sound/demo/fatihin_yakalanisi.ogg" && sound.seconds>0) {
                    if (age<1000) throw std::runtime_error("Helicopter audio preceded rise");
                    std::cerr << "advancing helicopter audio at " << age << " ms\n";
                    closing=true;
                }
            }
        }
"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("--renderer", choices=("opengl", "vulkan"), default="opengl")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        game = build_probe(args.build.resolve(), root, PROBE, loading_probe=STALL)
        settings = root / "settings.ini"
        settings.write_text("width=1024\nheight=768\nray_tracing=0\nmsaa=0\n")
        run = subprocess.run([game, "--data", args.data.resolve(), "--settings", settings,
                              "--renderer", args.renderer, "--chapter", "14"],
                             env=dict(os.environ, TMPDIR=tmp, SDL_AUDIODRIVER="dummy"),
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=90)
        print(run.stdout, end="")
        run.check_returncode()
        if "loading stall injected" not in run.stdout or "advancing helicopter audio at" not in run.stdout:
            raise RuntimeError("Incomplete loading replay")
