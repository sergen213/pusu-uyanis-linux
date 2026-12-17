"""Opt-in chapter 2 Vulkan lighting replay. Requires a private display, Ninja build, retail data and Pillow."""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops
from ray_ao import build_probe


# Use the game's existing forward binding and fixed-step update. Skip drawing the
# lead-in; end before the normal self-test's checkpoint, screenshots or timeout.
DRIVER = r"""
        {
            static SelfTest walk;
            static int updates{}, frame{};
            static const bool bench = std::getenv("PUSU_GPU_CSV") != nullptr;
            if (++updates > 180) throw std::runtime_error("No chapter 2 walk");
            if (!test) {
                // Start after the chapter handoff, at the existing Harabe walk bookmark.
                if (!game.controlled_player() || scene.tick_milliseconds < 3200) continue;
                if (!renderer.vulkan() || (settings.ray_tracing && !renderer.hardware().hardware_ray_tracing) ||
                    (!bench && !settings.ray_tracing) || settings.vsync || !settings.hdr_tonemapping ||
                    (!bench && (settings.auto_exposure || settings.rt_quality != 3)))
                    throw std::runtime_error("Unexpected lighting replay backend or settings");
                test = &walk;
                walk.walking = true;
                walk.moving = SelfTest::Clock::now();
                walk.before = game.controlled_player()->position;
                walk.camera_before = scene.camera.position;
                if (!bench) SelfTest::press_key(SDL_SCANCODE_F5);
                std::cerr << "Lighting gpu " << renderer.hardware().renderer << '\n';
                continue;
            }
            if (!scene.level || !scene.gameplay_frame || !game.controlled_player() || game.level_name() != "surlar_2")
                throw std::runtime_error("Lost chapter 2 gameplay");
            ++frame;
            auto* vk = renderer.vulkan();
            if (!bench && frame == 1) {
                if (!lighting || lighting->ray_gi || !settings.ray_gi)
                    throw std::runtime_error("Live GI switch did not isolate the profile");
                SelfTest::press_key(SDL_SCANCODE_F12);
            }
            if (!bench && frame == 2 && lighting)
                throw std::runtime_error("Live lighting settings were not restored");
            vk->set_gpu_timing(bench && frame > 8);
            auto draw = [&](const auto& view, const auto& cfg, const std::string& name) {
                if (!bench && frame != 1) renderer.apply_settings(cfg);
                renderer.render(view, interface.draw_data());
                if (!vk->frame_ready()) throw std::runtime_error("Missing lighting replay frame");
                if (!name.empty()) {
                    auto path = screenshot(window, vk);
                    std::filesystem::rename(path, std::filesystem::temp_directory_path() / (name + ".png"));
                }
                if (!renderer.present()) throw std::runtime_error("Lighting replay presentation failed");
            };
            // Keep the same profile across the last moving frame, the first
            // repeated pose and resumed motion. Never reset history at the stop.
            if (!bench && frame >= 7 && frame <= 10) {
                auto filtered = settings;
                filtered.ray_ao_filter = filtered.ray_gi_filter = true;
                for (int k = 0; k < (frame == 8 ? 14 : 1); ++k)
                    draw(scene, filtered, "stop" + std::to_string(frame) + "_" + std::to_string(k));
                interface.console_presented(scene.tick_milliseconds);
                renderer.after_present(scene, interface.draw_data());
                continue;
            }
            if (bench || frame < 12) {
                draw(scene, settings, !bench && (frame == 1 || frame == 6) ? "walk" + std::to_string(frame) : "");
                interface.console_presented(scene.tick_milliseconds);
                renderer.after_present(scene, interface.draw_data());
                if (!bench || frame < 40) continue;
            }
            auto moved = [](auto a, auto b) { return a.x != b.x || a.y != b.y || a.z != b.z; };
            if (!moved(walk.before, game.controlled_player()->position) || !moved(walk.camera_before, scene.camera.position))
                throw std::runtime_error("The chapter 2 walk did not move both player and camera");
            int w{}, h{};
            vk->scene_size(w, h);
            if (drawable_width != settings.width || drawable_height != settings.height ||
                (!bench && (w != drawable_width || h != drawable_height)))
                throw std::runtime_error("Unexpected lighting replay dimensions");
            std::cerr << "Lighting internal " << w << ' ' << h << '\n';
            const auto& pos = scene.camera.position;
            std::cerr << "Lighting tick " << scene.tick_milliseconds << "\nLighting frames " << frame
                      << "\nLighting camera " << std::hexfloat << pos.x << ' ' << pos.y << ' ' << pos.z << std::defaultfloat << '\n';
            if (bench) break;

            unsigned skies{}, emitter_quads{};
            for (const auto& surface : scene.level->surfaces) {
                const auto& m = materials.resolve(scene.level->shaders.at(surface.shader).name, false);
                if (m.sky != pusu::MaterialSky::none) ++skies;
                else if (m.surface_light > 0 && surface.lightmap >= 0 && surface.vertex_count == 4 &&
                         surface.index_count == 6 && !m.passes.empty() && m.deforms.empty()) ++emitter_quads;
            }
            std::cerr << "Lighting sky_surfaces " << skies << "\nLighting emitter_candidates " << emitter_quads << '\n';
            // No simulation, camera, input, exposure or UI updates inside this block.
            auto capture = [&](const std::string& name, auto change) {
                auto cfg = settings;
                change(cfg);
                draw(scene, cfg, name);
            };
            draw(scene, settings, "physical");
            draw(scene, settings, "repeat");
            capture("legacy", [](auto& c) { c.rt_quality = 0; });
            capture("original", [](auto& c) {
                c.rt_quality = 0;
                // The device capability is immutable. Disable every ray consumer.
                c.hdr_tonemapping = c.virtual_light_enabled = false;
                c.ray_area_lights = c.ray_reflections = c.ray_shadows = c.ray_contacts = false;
                c.ray_ao = c.ray_gi = c.ray_gi_second_bounce = false;
            });
            capture("sun_off", [](auto& c) { c.virtual_light_enabled = false; });
            capture("sun_moved", [](auto& c) { c.virtual_light_azimuth = 90; });
            capture("shadow_off", [](auto& c) { c.ray_shadows = false; });
            capture("ao_off", [](auto& c) { c.ray_ao = false; });
            capture("gi_off", [](auto& c) { c.ray_gi = false; });
            capture("second_bounce_off", [](auto& c) { c.ray_gi_second_bounce = false; });
            capture("reflection_off", [](auto& c) { c.ray_reflections = false; });
            capture("sky_off", [](auto& c) { c.sky_strength = 0; });
            capture("area_off", [](auto& c) { c.ray_area_lights = false; });
            for (int i = 1; i <= 19; ++i) {
                auto cfg = settings;
                cfg.rt_debug = i;
                if (i >= 16 && i <= 18) {
                    cfg.ray_ao_filter = cfg.ray_gi_filter = true;
                    draw(scene, cfg, "cold" + std::to_string(i));
                    for (int k = 0; k < 4; ++k) draw(scene, cfg, "");
                }
                draw(scene, cfg, "debug" + std::to_string(i));
                if (i == 16 || i == 18) {
                    auto cut = scene;
                    cut.camera.position.x += 64;
                    cut.camera.frame0[12] += 64;
                    cut.camera.view = pusu::inverse_rigid(cut.camera.frame0);
                    draw(cut, cfg, "");
                    draw(scene, cfg, "reset" + std::to_string(i));
                }
            }
            auto filtered = settings;
            filtered.ray_ao_filter = filtered.ray_gi_filter = true;
            for (int i = 0; i < 20; ++i)
                draw(scene, filtered, i < 12 ? "" : "settled" + std::to_string(i));
            for (int tier : {1, 2}) {
                filtered.rt_quality = tier;
                filtered.rt_samples = tier;
                filtered.ray_gi_second_bounce = false;
                for (int i = 0; i < 8; ++i)
                    draw(scene, filtered, i < 5 ? "" : "tier" + std::to_string(tier) + "_" + std::to_string(i));
            }
            auto adapted = settings;
            adapted.auto_exposure = true;
            draw(scene, adapted, "adapted");
            draw(scene, adapted, "adapted_repeat");
            adapted.rt_debug = 21;
            draw(scene, adapted, "debug_exposure");
            draw(scene, settings, "restored");
            break;
        }
"""

DEBUG = ("base", "normal", "roughness", "metal", "depth", "motion", "direct", "gi", "specular",
         "visibility", "ao", "emission", "sky", "ray_count", "candidates", "confidence", "variance",
         "disocclusion", "luminance")


def measure(base, path):
    with Image.open(path) as image:
        if image.size != base.size:
            raise RuntimeError(f"Mismatched capture size in {path}")
        delta = ImageChops.difference(base, image.convert("RGB"))
    red, green, blue = delta.split()
    pixels = ImageChops.lighter(red, ImageChops.lighter(green, blue)).histogram()
    return {"changed_pixels": sum(pixels[1:]), "pixels_over_2": sum(pixels[3:]),
            "max_delta": max(hi for _, hi in delta.getextrema()),
            "mean_abs_rgb": sum((i % 256) * n for i, n in enumerate(delta.histogram())) / (3 * sum(pixels))}


def check_images(out, state, size):
    with Image.open(out / "physical.png") as image:
        if image.size != size:
            raise RuntimeError(f"Wrong native size {image.size}, expected {size}")
        base = image.convert("RGB")
    names = ("walk1", "walk6", "repeat", "restored", "original", "adapted", "legacy", "sun_off", "sun_moved", "shadow_off",
             "ao_off", "gi_off", "second_bounce_off", "reflection_off", "sky_off", "area_off")
    changes = {name: measure(base, out / f"{name}.png") for name in names}
    debug = {"exposure": measure(base, out / "debug_exposure.png")["changed_pixels"]}
    for i, name in enumerate(DEBUG, 1):
        path = out / f"debug_{name}.png"
        (out / f"debug{i}.png").rename(path)
        debug[name] = measure(base, path)["changed_pixels"]
    failures, unavailable = [], {}
    for name, result in changes.items():
        changed = result["changed_pixels"] > 0
        if name in ("repeat", "restored"):
            if changed:
                failures.append(f"{name}: frozen pixels changed")
        elif not changed:
            if name == "area_off" and not int(state["emitter_candidates"]):
                unavailable[name] = "No static lightmapped emitter quads; use checks/ray_areas.py for the window scene"
            elif name == "sky_off" and not int(state["sky_surfaces"]):
                unavailable[name] = "No authored sky geometry"
            else:
                failures.append(f"{name}: no visible contribution")
    failures.extend(f"debug_{name}: identical to final image" for name, n in debug.items() if not n)
    history = {}
    for i in (16, 17, 18):
        channel = DEBUG[i-1]
        with Image.open(out / f"cold{i}.png") as cold:
            delta = measure(cold.convert("RGB"), out / f"debug_{channel}.png")
            history[channel] = delta
            if i == 17:
                # Local variance describes the current footprint, not age.
                if cold.convert("RGB").getbbox() is None:
                    failures.append("No local visibility variance on the street")
            elif not delta["changed_pixels"]:
                failures.append(f"{channel}: no response to history")
            if i != 17 and measure(cold.convert("RGB"), out / f"reset{i}.png")["changed_pixels"]:
                failures.append(f"{channel}: stale history after camera cut")
    with Image.open(out / "adapted.png") as adapted:
        if measure(adapted.convert("RGB"), out / "adapted_repeat.png")["changed_pixels"]:
            failures.append("Exposure drift at constant simulation time")
    with Image.open(out / "stop8_0.png") as arrival:
        base = arrival.convert("RGB")
        transition = [measure(base, out / f"stop8_{i}.png") for i in range(1, 14)]
        history["stop"] = transition
        if any(p["changed_pixels"] for p in transition):
            failures.append("Lighting popped as the camera stopped")
        if any(not measure(base, out / f"stop{i}_0.png")["changed_pixels"] for i in (7, 9)):
            failures.append("No visible motion across the stop")
    settled = []
    for i in range(12, 19):
        with Image.open(out / f"settled{i}.png") as frame:
            settled.append(measure(frame.convert("RGB"), out / f"settled{i+1}.png"))
    history["settled_pairs"] = settled
    if any(pair["changed_pixels"] for pair in settled):
        failures.append("Filtered lighting flickered at a frozen pose")
    for tier in (1, 2):
        with Image.open(out / f"tier{tier}_5.png") as frame:
            base = frame.convert("RGB")
            pairs = [measure(base, out / f"tier{tier}_{i}.png") for i in (6, 7)]
        history[f"tier{tier}"] = pairs
        if any(pair["changed_pixels"] for pair in pairs):
            failures.append(f"Filtered lighting flickered at tier {tier}")
    return {"vs_physical": changes, "debug_changed_pixels": debug, "history": history,
            "unavailable": unavailable, "failures": failures}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--data", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True, help="New evidence directory")
    parser.add_argument("--width", type=int, default=640)
    parser.add_argument("--height", type=int, default=480)
    parser.add_argument("--bench", action="store_true", help="32 moving frames after 8 warm-up frames; no screenshots or validation")
    parser.add_argument("--preset", choices=["performance", "balanced", "quality", "ultra", "reference"])
    parser.add_argument("--adapt", action="store_true")
    parser.add_argument("--fsr", choices=["balanced", "performance", "ultra_performance"])
    parser.add_argument("--sun", action="store_true")
    parser.add_argument("--rt-off", action="store_true", help="Benchmark the same scaling and post settings without ray tracing")
    parser.add_argument("--max-height", type=int, default=0)
    parser.add_argument("--set", action="append", default=[], metavar="KEY=VALUE", help="Extra benchmark settings lines")
    args = parser.parse_args()
    if (args.preset or args.adapt) and not args.bench:
        parser.error("Preset and exposure benchmarks require --bench")
    if (args.adapt or args.fsr or args.sun or args.max_height or args.rt_off) and not args.preset:
        parser.error("Benchmark controls require a preset")
    if args.max_height and (args.fsr or args.preset in ("reference", "ultra")):
        parser.error("Height cap requires a scaled non-FSR preset")
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True)
    settings = out / "settings.ini"
    settings.write_text(f"renderer=vulkan\nwidth={args.width}\nheight={args.height}\nvsync=0\nmsaa=0\ngamepad=0\n"
                        "render_scale=100\nbloom=0\nhdr_tonemapping=1\nexposure_ev=0\nauto_exposure=0\n"
                        "ray_tracing=1\nrt_quality=3\nrt_samples=4\nray_ao_filter=0\nray_gi_filter=0\n"
                        "virtual_light_enabled=1\nray_shadows=1\nray_ao=1\nray_gi=1\nray_gi_second_bounce=1\n"
                        "ray_reflections=1\nsky_strength=1\nray_area_lights=1\n")
    if args.preset:
        settings.write_text(f"lighting_preset={args.preset}\nwidth={args.width}\nheight={args.height}\n"
                            f"vsync=0\ngamepad=0\nauto_exposure={int(args.adapt)}\n"
                            f"virtual_light_enabled={int(args.sun)}\nrt_max_height={args.max_height}\n")
        if args.rt_off:
            with settings.open("a") as stream:
                stream.write("ray_tracing=0\n")
        if args.fsr:
            with settings.open("a") as stream:
                stream.write(f"temporal_upscale=0\nfsr_upscale=1\nfsr_quality={args.fsr}\n")
        if args.set:
            with settings.open("a") as stream:
                stream.write("".join(line + "\n" for line in args.set))
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out),
               XDG_CACHE_HOME=str(out), SDL_AUDIODRIVER="dummy")
    csv_path = out / "gpu.csv"
    if args.bench:
        for key in ("VK_LOADER_DEBUG", "VK_INSTANCE_LAYERS", "VK_LAYER_VALIDATE_SYNC", "VK_LOADER_LAYERS_ENABLE"):
            env.pop(key, None)
        env["PUSU_GPU_CSV"] = str(csv_path)
    else:
        env.pop("PUSU_GPU_CSV", None)
        env["PUSU_LIGHTING_KEYS"] = "1"
        env.update(VK_LOADER_DEBUG="layer", VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = out / "game.log"
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binary = build_probe(args.build.resolve(), Path(tmp), DRIVER, fixed_step=True)
        with log.open("w") as stream:
            subprocess.run([binary, "--data", args.data.resolve(), "--chapter", "2", "--settings", settings],
                           env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=180)
    text = log.read_text(errors="replace")
    state = dict(line[9:].split(" ", 1) for line in text.splitlines() if line.startswith("Lighting "))
    if int(state.get("frames", 0)) != (40 if args.bench else 12):
        raise RuntimeError(f"Incomplete lighting walk; see {log}")
    report = {"size": [args.width, args.height], "walk": state}
    if args.bench:
        if args.max_height and int(state["internal"].split()[1]) > args.max_height:
            raise RuntimeError("World exceeded requested height cap")
        with csv_path.open(newline="") as stream:
            measured = 0
            for row in csv.DictReader(stream):
                if row["replay"] != "1":
                    continue
                if row["rt"] != ("0" if args.rt_off else "1"):
                    raise RuntimeError("Replay did not use the requested ray tracing mode")
                # All measured frames follow a warm-up present. The host stages
                # must partition that interval, within six-decimal CSV rounding.
                stages = [float(value) for key, value in row.items() if key.startswith("cpu_")]
                if not all(ms >= 0 for ms in stages) or not abs(sum(stages) - float(row["frame_ms"])) <= 0.00001:
                    raise RuntimeError(f"Host timings do not cover native frame {row['native']}")
                measured += 1
        if measured != 32 or "Screenshot: " in text or "VK_LAYER_KHRONOS_validation" in text:
            raise RuntimeError(f"Expected 32 timed frames without readback or validation; see {log} and {csv_path}")
        report.update(gpu_csv=str(csv_path), measured_frames=measured)
    else:
        if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text or
                any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
            raise RuntimeError(f"Vulkan sync validation missing or failed in {log}")
        report.update(check_images(out, state, (args.width, args.height)))
    result = json.dumps(report, indent=2)
    (out / "report.json").write_text(result + "\n")
    print(result)
    if report.get("failures"):
        raise SystemExit("; ".join(report["failures"]))


if __name__ == "__main__":
    main()
