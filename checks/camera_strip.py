"""Opt-in camera turn evidence for one build: a frame strip and video of every presented image, or loop timing.

The probe is the build's own game_main.cpp with three hooks (the same source works for 0.2.1 and later), linked
against the build's objects. Once the player has been controllable for --settle frames it feeds whole mouse counts
at --counts per second (a constant turn).
strip:  the game clock advances a fixed 1/--rate s per loop, so content does not depend on how fast this machine
        renders. With frame generation each loop presents the interpolated midpoint and then the native image, so
        at --rate 120 the images are the 240 Hz sequence. After --warm loops, --frames loops are read back
        (midpoint, native) and written as PNG; strip.png, strip.mp4 (240 fps) and strip-slow.mp4 (30 fps) are built
        and the horizontal image motion between consecutive images is measured by phase correlation.
time:   real clock; --frames loops of the turn are logged (loop interval, drawn yaw) to compare frame time.
Run inside a private display (see .work/gpu.sh in an agent worktree).
"""
import argparse
import json
import math
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

STATE = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
struct StripConfig { int mode = -1; double dt = 0, counts = 0; int settle = 60, warm = 120, frames = 48; };
static const StripConfig& strip_config() {
    static const StripConfig config = [] {
        StripConfig c;
        if (const char* spec = std::getenv("PUSU_STRIP")) {
            std::istringstream in(spec);
            in.imbue(std::locale::classic());
            in >> c.mode >> c.dt >> c.counts >> c.settle >> c.warm >> c.frames;
            if (!in) throw std::runtime_error("PUSU_STRIP needs: mode dt counts settle warm frames");
        }
        return c;
    }();
    return config;
}
static int strip_controlled = 0, strip_turn = -1;
static double strip_carry = 0;
static std::FILE* strip_log = nullptr;
"""
# Prefix only: the right-hand side differs between versions (the live-settings script adds a fixed step).
TIMER_OLD = "const double elapsed = "
TIMER_NEW = "const double elapsed = strip_config().mode == 1 ? strip_config().dt : "
INPUT = r"""
            if (strip_config().mode >= 0) {
                strip_controlled = game.controlled_player() ? strip_controlled + 1 : 0;
                if (strip_turn < 0 && strip_controlled > strip_config().settle) strip_turn = 0;
                if (strip_turn >= 0) {
                    // A real mouse reports whole counts; PUSU_STRIP_EXACT feeds the exact fraction instead.
                    strip_carry += strip_config().counts * elapsed;
                    const double whole = std::getenv("PUSU_STRIP_EXACT") ? strip_carry : std::floor(strip_carry);
                    strip_carry -= whole;
                    input.mouse_x += float(whole);
                }
            }
"""
CAPTURE = r"""
        if (strip_turn >= 0) {
            const auto& config = strip_config();
            const int k = strip_turn++;
            if (!strip_log) {
                strip_log = std::fopen(std::getenv("PUSU_STRIP_LOG"), "w");
                if (!strip_log) throw std::runtime_error("PUSU_STRIP_LOG");
                std::fputs("loop,elapsed_ms,tick_ms,yaw_deg,generated\n", strip_log);
            }
            const auto& f = scene.camera.frame0;
            const double yaw = std::atan2(-double(f[9]), -double(f[8])) * 180 / M_PI;
            int generated = -1;
            if (config.mode == 1 && k >= config.warm && k < config.warm + config.frames) {
                auto* vk = renderer.vulkan();
                if (!vk) throw std::runtime_error("strip needs Vulkan");
                int width{}, height{};
                window.drawable_size(width, height);
                const auto pitch = std::size_t(width) * 4;
                std::vector<std::uint8_t> pixels(pitch * height);
                const std::string dir = std::getenv("PUSU_STRIP_DIR");
                auto save = [&](const std::string& name) {
                    auto* out = std::fopen((dir + "/" + name + ".rgba").c_str(), "wb");
                    if (!out || std::fwrite(pixels.data(), 1, pixels.size(), out) != pixels.size() || std::fclose(out))
                        throw std::runtime_error("strip write");
                };
                const auto index = std::to_string(k - config.warm);
                generated = 1;
                try { vk->readback_generated(pixels, pitch); save(index + "-0g"); }
                catch (const std::runtime_error&) { generated = 0; }
                vk->readback(pixels, pitch);
                save(index + "-1n");
                std::fprintf(strip_log, "#size %d %d\n", width, height);
            }
            std::fprintf(strip_log, "%d,%.4f,%u,%.6f,%d\n", k, elapsed * 1000, scene.tick_milliseconds, yaw, generated);
            if (k + 1 >= config.warm + config.frames) { std::fclose(strip_log); strip_log = nullptr; closing = true; }
        }
"""
ANCHOR = "        renderer.render(scene, interface.draw_data());"
HOOK = "if(test && test->harabe)test->harabe_input(interface,replay,buttons);"


def build(build_dir, scratch):
    home = next(line.split("=", 1)[1] for line in (build_dir / "CMakeCache.txt").read_text().splitlines()
                if line.startswith("CMAKE_HOME_DIRECTORY:"))
    main = Path(home) / "src/game_main.cpp"
    source = main.read_text()
    for anchor in (ANCHOR, HOOK, TIMER_OLD):
        if source.count(anchor) != 1:
            raise RuntimeError(f"Review game_main.cpp before scripting the camera strip: {anchor}")
    source = (source.replace(HOOK, HOOK + INPUT).replace(TIMER_OLD, TIMER_NEW).replace(ANCHOR, ANCHOR + CAPTURE))
    driver = scratch / "strip.cpp"
    driver.write_text(STATE + source)
    commands = subprocess.check_output(["ninja", "-t", "commands", "pusu-game"], cwd=build_dir, text=True)
    rows = [shlex.split(line) for line in commands.splitlines()]
    compile_args, = [row for row in rows if "-c" in row and str(main) in row]
    obj = compile_args[compile_args.index("-o") + 1]
    subprocess.run(compile_args[:compile_args.index("-MD")] + ["-c", driver, "-o", scratch / "strip.o"],
                   cwd=build_dir, check=True)
    link, = [row for row in rows if obj in row and "bin/pusu-game" in row]
    binary = scratch / "bin/probe"
    binary.parent.mkdir(exist_ok=True)
    if not (scratch / "lib").exists():
        (scratch / "lib").symlink_to(build_dir / "lib", target_is_directory=True)
    link = [arg.replace(r"\$ORIGIN", "$ORIGIN") for arg in link[2:-2] if not arg.startswith("-Wl,--dependency-file=")]
    link[link.index(obj)] = scratch / "strip.o"
    link[link.index("bin/pusu-game")] = binary
    subprocess.run(link, cwd=build_dir, check=True)
    return binary


def run(binary, data, out, args):
    out.mkdir(parents=True, exist_ok=True)
    frames = out / "frames"
    frames.mkdir(exist_ok=True)
    lines = [line for line in args.settings_base.read_text().splitlines() if line.split("=")[0] not in args.set_keys]
    lines += args.set
    settings = out / "settings.ini"
    settings.write_text("\n".join(lines) + "\n")
    mode = 1 if args.mode == "strip" else 0
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out), XDG_CACHE_HOME=str(out),
               HOME=str(out), SDL_AUDIODRIVER="dummy", PUSU_STRIP_LOG=str(out / "strip.csv"),
               PUSU_STRIP_DIR=str(frames),
               PUSU_STRIP=f"{mode} {1 / args.rate} {args.counts} {args.settle} {args.warm} {args.frames}")
    if args.gpu_csv:
        env["PUSU_GPU_CSV"] = str(out / "gpu.csv")
    if args.exact:
        env["PUSU_STRIP_EXACT"] = "1"
    with (out / "game.log").open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", args.chapter, "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=900)


def assemble(out):
    """PNG frames in presentation order, image motion, strip.png and videos."""
    import numpy as np
    from PIL import Image, ImageDraw
    size = next(line.split()[1:] for line in (out / "strip.csv").read_text().splitlines() if line.startswith("#size"))
    width, height = int(size[0]), int(size[1])
    raws = sorted((out / "frames").glob("*.rgba"), key=lambda p: (int(p.stem.split("-")[0]), p.stem.split("-")[1]))
    images, kinds = [], []
    for index, raw in enumerate(raws):
        image = Image.frombytes("RGBA", (width, height), raw.read_bytes()).convert("RGB")
        image.save(out / "frames" / f"{index:03d}.png")
        kinds.append("generated" if raw.stem.endswith("g") else "native")
        raw.unlink()
        images.append(image)
    # Horizontal motion between consecutive presented images: phase correlation on the upper world band.
    band = (0, height // 8, width, height * 5 // 8)

    def gray(image):
        a = np.asarray(image.crop(band).convert("L"), dtype=np.float64)
        a -= a.mean()
        return a * np.hanning(a.shape[0])[:, None] * np.hanning(a.shape[1])[None, :]

    shifts = []
    previous = gray(images[0])
    for image in images[1:]:
        current = gray(image)
        cross = np.fft.fft2(previous) * np.conj(np.fft.fft2(current))
        cross /= np.abs(cross) + 1e-9
        corr = np.fft.ifft2(cross).real
        y, x = np.unravel_index(np.argmax(corr), corr.shape)
        # Sub-pixel peak (parabolic) along x.
        left, mid, right = corr[y, (x - 1) % corr.shape[1]], corr[y, x], corr[y, (x + 1) % corr.shape[1]]
        dx = x + 0.5 * (left - right) / (left - 2 * mid + right + 1e-12)
        if dx > corr.shape[1] / 2:
            dx -= corr.shape[1]
        shifts.append(float(dx))
        previous = current
    mean = sum(shifts) / len(shifts)
    sd = math.sqrt(sum((s - mean) ** 2 for s in shifts) / len(shifts))
    report = {"images": len(images), "kinds": "".join(k[0] for k in kinds), "shift_px": [round(s, 2) for s in shifts],
              "shift_mean_px": round(mean, 3), "shift_cv": round(sd / abs(mean), 3) if mean else None,
              "still_images": sum(1 for s in shifts if abs(s) < 0.25)}
    # Strip: a horizontal band of the first 24 images, top to bottom, labelled n (native) or g (generated).
    rows = images[:24]
    crop = (0, height * 2 // 8, width, height * 3 // 8)
    strip = Image.new("RGB", (width, (crop[3] - crop[1]) * len(rows)))
    draw = ImageDraw.Draw(strip)
    for i, image in enumerate(rows):
        strip.paste(image.crop(crop), (0, i * (crop[3] - crop[1])))
        draw.text((6, i * (crop[3] - crop[1]) + 4), f"{i:02d} {kinds[i][0]}", fill=(255, 255, 0))
    strip.save(out / "strip.png")
    for name, rate in (("strip.mp4", 240), ("strip-slow.mp4", 30)):
        subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-framerate", str(rate), "-i",
                        str(out / "frames" / "%03d.png"), "-pix_fmt", "yuv420p", str(out / name)],
                       check=False)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("mode", choices=("strip", "time"))
    parser.add_argument("--settings-base", type=Path, required=True, help="settings.ini to start from")
    parser.add_argument("--set", nargs="*", default=[], help="key=value overrides")
    parser.add_argument("--chapter", default="2")
    parser.add_argument("--rate", type=float, default=120, help="strip: native loops per game second")
    parser.add_argument("--counts", type=float, default=300, help="mouse counts per second")
    parser.add_argument("--settle", type=int, default=60)
    parser.add_argument("--warm", type=int, default=120, help="loops of turning before the capture")
    parser.add_argument("--frames", type=int, default=48, help="loops captured (strip) or timed (time)")
    parser.add_argument("--gpu-csv", action="store_true")
    parser.add_argument("--exact", action="store_true", help="fractional mouse counts instead of whole ones")
    parser.add_argument("--probe", type=Path, help="directory holding bin/probe; built there when missing")
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    args.set_keys = {kv.split("=")[0] for kv in args.set}
    scratch = args.probe.resolve() if args.probe else Path(tempfile.mkdtemp(prefix="strip-"))
    binary = scratch / "bin/probe"
    if not binary.exists():
        scratch.mkdir(parents=True, exist_ok=True)
        binary = build(args.build.resolve(), scratch)
    if args.build_only:
        print(binary)
        raise SystemExit(0)
    out = args.output.resolve()
    if args.mode == "time":
        args.warm = 0
    run(binary, args.data.resolve(), out, args)
    report = assemble(out) if args.mode == "strip" else {}
    lines = [line.split(",") for line in (out / "strip.csv").read_text().splitlines()[1:] if not line.startswith("#")]
    elapsed = sorted(float(row[1]) for row in lines[10:])
    if elapsed:
        report["loop_ms"] = {"median": round(elapsed[len(elapsed) // 2], 3), "p95": round(elapsed[len(elapsed) * 95 // 100], 3),
                             "mean": round(sum(elapsed) / len(elapsed), 3)}
    (out / "report.json").write_text(json.dumps(report, indent=1) + "\n")
    print(json.dumps({k: v for k, v in report.items() if k != "shift_px"}))
