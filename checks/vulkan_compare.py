"""Compare two ABI-compatible Ninja builds from this checkout on the same Vulkan device."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops
from ray_ao import build_probe


# Fixed elapsed input only in the private driver. No seed, camera or visibility overrides.
CAPTURE = r"""
        static unsigned frames{};
        if (scene.level && (++frames==15 || frames==60 || frames==120 || frames==180)) {
            renderer.render(scene,interface.draw_data());
            if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("No frame to compare");
            std::cerr<<"Comparison tick "<<scene.tick_milliseconds<<'\n';
            screenshot(window,renderer.vulkan());
            if (!renderer.present()) throw std::runtime_error("Comparison present failed");
            if (frames==180) break;
            continue;
        }
"""


def capture(binary, data, chapter, run, rays):
    run.mkdir()
    settings = run / "settings.ini"
    settings.write_text("renderer=vulkan\nwidth=1024\nheight=768\nvsync=0\nmsaa=0\n"
                        f"ray_tracing={int(rays)}\nray_ao={int(rays)}\n")
    env = dict(os.environ, TMPDIR=str(run), XDG_DATA_HOME=str(run), XDG_CACHE_HOME=str(run),
               XDG_CONFIG_HOME=str(run), SDL_AUDIODRIVER="dummy", VK_LOADER_DEBUG="layer",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = run / "game.log"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--settings", settings, "--chapter", chapter],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=300, check=True)
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(e in text for e in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    paths = sorted(run.glob("pusu-chapter-*/pusu/screenshots/pusu-*.png"))
    ticks = [int(line.split()[-1]) for line in text.splitlines() if line.startswith("Comparison tick ")]
    if len(paths) != 4 or len(ticks) != 4 or ticks != sorted(set(ticks)):
        raise RuntimeError(f"Incomplete or stationary replay in {run}")
    return ticks, paths


def compare(args):
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    results = []
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binaries = []
        for index, build in enumerate((args.before, args.after)):
            scratch = Path(tmp) / str(index)
            scratch.mkdir()
            binaries.append(build_probe(build.resolve(), scratch, CAPTURE, fixed_step=True))
        for chapter in ("1", "2"):
            (ticks, old), (other, new) = [
                capture(binary, args.data.resolve(), chapter, out / f"{chapter}-{i}", args.rt)
                for i, binary in enumerate(binaries)]
            if ticks != other:
                raise RuntimeError(f"Chapter {chapter} timing mismatch {ticks} vs {other}")
            for tick, first, second in zip(ticks, old, new):
                with Image.open(first) as a, Image.open(second) as b:
                    if a.size != (1024, 768) or a.size != b.size:
                        raise RuntimeError(f"Unexpected dimensions at {first} or {second}")
                    bbox = ImageChops.difference(a.convert("RGB"), b.convert("RGB")).getbbox()
                results.append(dict(chapter=chapter, tick=tick, ray_tracing=args.rt,
                                    before=str(first), after=str(second), bbox=bbox))
            (out / "report.json").write_text(json.dumps(results, indent=2) + "\n")
    if any(row["bbox"] for row in results):
        raise RuntimeError(f"Vulkan pixels differ. See {out / 'report.json'}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rt", action="store_true", help="Enable ray queries and ambient occlusion in both builds")
    for name in ("before", "after", "data", "output"):
        parser.add_argument(name, type=Path)
    compare(parser.parse_args())
