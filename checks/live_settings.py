#!/usr/bin/env python3
"""Live settings against a fresh start (docs/IN_GAME_SETTINGS.md, "Checks").

For each case the game starts chapter 2 with the base settings, changes the case's
settings at frame 150 through the in-game live path (pusu-game --live-script), and
at frame 240 saves its state and captures a frame. A second, fresh start with the
changed settings from the beginning does the same. Game state must be identical
(save files byte for byte) and the frames must match within the noise of two fresh
starts with the same settings, or the change from one frame to the next of a fresh start
(ray-traced and temporal effects resample every frame), whichever is larger. Both runs
restart temporal filters at frame 150 (a live change does that itself), so accumulated
history has the same length. The simulation advances a fixed 1/30 s per frame.

Needs a display (run it inside a private kwin_wayland --virtual) and a GPU.
usage: live_settings.py PUSU_GAME DATA OUT [--group opengl|vulkan|rays] [--case NAME]
"""
import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

CHANGE, CAPTURE = 150, 240
SIZE = {"width": "640", "height": "360", "fullscreen": "0", "vsync": "0", "gamepad": "0"}
GROUPS = {
    "opengl": {"renderer": "opengl", "msaa": "0", "anisotropy": "1", **SIZE},
    "vulkan": {"renderer": "vulkan", "msaa": "0", "anisotropy": "1", "ray_tracing": "0", "hdr_tonemapping": "1",
               "bloom": "1", "water_quality": "1", "render_scale": "100", "temporal_upscale": "0", **SIZE},
    "rays": {"renderer": "vulkan", "msaa": "0", "anisotropy": "8", "ray_tracing": "1", "rt_quality": "2",
             "rt_samples": "2", "ray_shadows": "1", "ray_reflections": "1", "ray_ao": "1", "ray_ao_filter": "1",
             "ray_gi": "1", "ray_gi_filter": "1", "ray_contacts": "1", "ray_area_lights": "1",
             "ray_caster_shadows": "1", "ray_dynamic_lights": "1", "hdr_tonemapping": "1", "bloom": "1",
             "render_scale": "100", "temporal_upscale": "0", **SIZE},
}
# (name, group, base overrides, live change)
CASES = [
    ("gl_msaa", "opengl", {}, {"msaa": "4"}),
    ("gl_anisotropy", "opengl", {}, {"anisotropy": "8"}),
    ("gl_gamma", "opengl", {}, {"gamma": "1.4"}),
    ("gl_bloom", "opengl", {}, {"bloom": "0"}),
    ("gl_vsync", "opengl", {}, {"vsync": "1"}),
    ("gl_window_size", "opengl", {}, {"width": "800", "height": "450"}),
    ("gl_fullscreen", "opengl", {}, {"fullscreen": "1"}),
    ("gl_fov", "opengl", {}, {"reference_fov": "110"}),
    ("gl_enhanced_ui", "opengl", {}, {"enhanced_ui": "1"}),
    ("gl_to_vulkan", "opengl", {}, {"renderer": "vulkan"}),
    ("gl_volumes", "opengl", {}, {"master_volume": "0.3", "sfx_volume": "0.2", "music_volume": "0.1"}),
    ("gl_gamepad", "opengl", {}, {"gamepad": "1"}),
    ("gl_buffer_use", "opengl", {}, {"buffer_use": "1"}),
    ("gl_ragdolls", "opengl", {}, {"ragdolls": "0"}),
    ("gl_dialogue", "opengl", {}, {"restore_opening_dialogue": "1"}),
    ("gl_mouse", "opengl", {}, {"mouse_sensitivity": "30"}),
    ("vk_msaa", "vulkan", {}, {"msaa": "4"}),
    ("vk_anisotropy", "vulkan", {}, {"anisotropy": "16"}),
    ("vk_gamma", "vulkan", {}, {"gamma": "1.4"}),
    ("vk_bloom", "vulkan", {}, {"bloom": "0"}),
    ("vk_hdr", "vulkan", {}, {"hdr_tonemapping": "0"}),
    ("vk_exposure", "vulkan", {}, {"exposure_ev": "1.5"}),
    ("vk_water", "vulkan", {}, {"water_quality": "0"}),
    ("vk_render_scale", "vulkan", {}, {"render_scale": "70"}),
    ("vk_temporal", "vulkan", {"render_scale": "70"}, {"temporal_upscale": "1"}),
    ("vk_fsr", "vulkan", {}, {"fsr_upscale": "1", "fsr_quality": "quality"}),
    ("vk_fsr_frames", "vulkan", {"fsr_upscale": "1", "fsr_quality": "quality"}, {"fsr_frame_generation": "1"}),
    ("vk_sun", "vulkan", {}, {"virtual_light_enabled": "1", "virtual_light_azimuth": "45",
                              "virtual_light_elevation": "40", "virtual_light_strength": "2"}),
    ("vk_vsync", "vulkan", {}, {"vsync": "1"}),
    ("vk_window_size", "vulkan", {}, {"width": "800", "height": "450"}),
    ("vk_fullscreen", "vulkan", {}, {"fullscreen": "1"}),
    ("vk_fov", "vulkan", {}, {"reference_fov": "110"}),
    ("vk_enhanced_ui", "vulkan", {}, {"enhanced_ui": "1"}),
    ("vk_to_opengl", "vulkan", {}, {"renderer": "opengl"}),
    ("vk_rays_on", "vulkan", {}, {"ray_tracing": "1"}),
    ("rt_quality", "rays", {}, {"rt_quality": "3", "rt_samples": "4", "rt_volume": "1", "ray_gi_second_bounce": "1"}),
    ("rt_bounce", "rays", {}, {"lighting_bounce": "1.5"}),
    ("rt_shadows", "rays", {}, {"ray_shadows": "0"}),
    ("rt_reflections", "rays", {}, {"ray_reflections": "0"}),
    ("rt_ao", "rays", {"ray_gi_filter": "0"}, {"ray_ao": "0"}),
    ("rt_ao_filter", "rays", {"ray_gi_filter": "0"}, {"ray_ao_filter": "0"}),
    ("rt_gi", "rays", {}, {"ray_gi": "0"}),
    ("rt_gi_filter", "rays", {}, {"ray_gi_filter": "0"}),
    ("rt_contacts", "rays", {}, {"ray_contacts": "0"}),
    ("rt_area_lights", "rays", {}, {"ray_area_lights": "0"}),
    ("rt_caster_shadows", "rays", {}, {"ray_caster_shadows": "0"}),
    ("rt_dynamic_lights", "rays", {}, {"ray_dynamic_lights": "0"}),
    ("rt_off", "rays", {}, {"ray_tracing": "0"}),
]
GPU_LOG = Path("/mnt/1st4TB/Projects/openunderworld-work/pusu-gpu-runs.log")


def gpu_log(state, what, settings):
    line = (f"{time.strftime('%Y-%m-%dT%H:%M:%S%z')} InGameSettings {state} {what} "
            f"{settings.get('width')}x{settings.get('height')} {settings.get('renderer')}"
            f"{' rt' if settings.get('ray_tracing') == '1' else ''}\n")
    with GPU_LOG.open("a") as log:
        log.write(line)
        log.flush()
        os.fsync(log.fileno())


def run(game, data, directory, settings, changes):
    directory.mkdir(parents=True)
    (directory / "settings.ini").write_text("".join(f"{k}={v}\n" for k, v in settings.items()))
    # Both runs restart temporal filters at the change, as the change itself does in the
    # live run: accumulated history then has the same length in both.
    script = [f"{CHANGE} set {k} {v}" for k, v in changes.items()] + [f"{CHANGE} reset"]
    script += [f"{CAPTURE} save state", f"{CAPTURE} shot frame", f"{CAPTURE + 1} shot next", f"{CAPTURE + 3} quit"]
    (directory / "script.txt").write_text("\n".join(script) + "\n")
    env = dict(os.environ, TMPDIR=str(directory), SDL_AUDIODRIVER="dummy")
    command = [str(game), "--data", str(data), "--chapter", "2", "--settings", str(directory / "settings.ini"),
               "--live-script", str(directory / "script.txt")]
    gpu_log("start", f"{directory.parent.name}/{directory.name}", settings)
    try:
        with (directory / "game.log").open("w") as log:
            result = subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=600)
    finally:
        gpu_log("end", f"{directory.parent.name}/{directory.name}", settings)
    if result.returncode != 0 or not (directory / "frame.png").exists() or not (directory / "state.sav").exists():
        raise RuntimeError(f"{directory}: game failed (rc {result.returncode}), see game.log")


def state_difference(a, b):
    """Bytes that differ between two saves, except the content hash (bytes 12-43) and
    the playback position of each sound, which follows the real-time audio device.
    Returns (unexplained, all) byte counts."""
    x, y = a.read_bytes(), b.read_bytes()
    if len(x) != len(y):
        return max(len(x), len(y)), max(len(x), len(y))
    allowed = np.zeros(len(x), bool)
    allowed[12:44] = True
    # Sound record (src/game_save.cpp write_media): text path, then f32 volume, three
    # flags, u32 owner, 3 x f32 position, i32 category, f32 min distance, f64 seconds.
    for found in re.finditer(rb"sound/[\x20-\x7e]{1,200}?\.(?:ogg|wav)", x):
        start = found.start()
        length = int.from_bytes(x[start - 4:start], "little")
        end = start + length
        if length < 4 or x[start:end] != y[start:end]:
            continue
        allowed[end + 31:end + 39] = True
    different = np.frombuffer(x, np.uint8) != np.frombuffer(y, np.uint8)
    return int((different & ~allowed).sum()), int(different.sum())


def difference(a, b):
    x = np.asarray(Image.open(a).convert("RGB"), dtype=np.int16)
    y = np.asarray(Image.open(b).convert("RGB"), dtype=np.int16)
    if x.shape != y.shape:
        return {"mean": float("inf"), "p99": 255, "shape": [list(x.shape), list(y.shape)]}
    d = np.abs(x - y).max(axis=2)
    return {"mean": float(d.mean()), "p99": float(np.percentile(d, 99)), "over16": float((d > 16).mean())}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("game", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--group", action="append")
    parser.add_argument("--case", action="append")
    args = parser.parse_args()
    if not os.environ.get("WAYLAND_DISPLAY") and not os.environ.get("DISPLAY"):
        sys.exit("Run inside a private display (kwin_wayland --virtual).")
    args.out.mkdir(parents=True, exist_ok=False)
    cases = [c for c in CASES if (not args.group or c[1] in args.group) and (not args.case or c[0] in args.case)]
    noise = {}
    for group in sorted({c[1] for c in cases}):
        for i in (1, 2):
            run(args.game, args.data, args.out / f"noise-{group}" / f"fresh{i}", GROUPS[group], {})
        noise[group] = difference(args.out / f"noise-{group}/fresh1/frame.png", args.out / f"noise-{group}/fresh2/frame.png")
        noise[group]["next_frame"] = difference(args.out / f"noise-{group}/fresh1/frame.png",
                                                args.out / f"noise-{group}/fresh1/next.png")["mean"]
        unexplained, _ = state_difference(args.out / f"noise-{group}/fresh1/state.sav", args.out / f"noise-{group}/fresh2/state.sav")
        noise[group]["state_identical"] = unexplained == 0
        print(f"noise {group}: {noise[group]}", flush=True)
    report, failed = {"noise": noise, "cases": {}}, []
    for name, group, base_overrides, changes in cases:
        base = {**GROUPS[group], **base_overrides}
        run(args.game, args.data, args.out / name / "live", base, changes)
        run(args.game, args.data, args.out / name / "fresh", {**base, **changes}, {})
        frame = difference(args.out / name / "live/frame.png", args.out / name / "fresh/frame.png")
        unexplained, _ = state_difference(args.out / name / "live/state.sav", args.out / name / "fresh/state.sav")
        state = unexplained == 0
        # "Within noise": no worse than twice the difference between two fresh starts or
        # between two frames of the fresh start (a floor of 0.05 grey levels on average).
        next_frame = difference(args.out / name / "fresh/frame.png", args.out / name / "fresh/next.png")["mean"]
        limit = max(0.05, 2 * noise[group]["mean"], 2 * next_frame)
        if {**base, **changes}.get("fsr_frame_generation") == "1":
            # Which frame (rendered or generated) the capture reads depends on presentation
            # timing: measure this case's own noise with a second fresh start.
            run(args.game, args.data, args.out / name / "fresh2", {**base, **changes}, {})
            limit = max(limit, 2 * difference(args.out / name / "fresh/frame.png", args.out / name / "fresh2/frame.png")["mean"])
        ok = state and frame["mean"] <= limit
        # How much the setting changes the picture; below the limit it has no visible effect here.
        effect = (difference(args.out / name / "fresh/frame.png", args.out / f"noise-{group}/fresh1/frame.png")
                  if not base_overrides else None)
        report["cases"][name] = {"state_identical": state, "frame": frame, "limit": limit, "effect": effect, "ok": ok}
        shown = f"{effect['mean']:.3f}" if effect else "n/a"
        print(f"{'ok  ' if ok else 'FAIL'} {name}: state {'same' if state else 'DIFFERENT'}, "
              f"live vs fresh {frame['mean']:.3f} (limit {limit:.3f}, p99 {frame['p99']}), setting's own effect {shown}",
              flush=True)
        if not ok:
            failed.append(name)
    (args.out / "report.json").write_text(json.dumps(report, indent=1) + "\n")
    if failed:
        sys.exit("Live settings differ from a fresh start: " + ", ".join(failed))


if __name__ == "__main__":
    main()
