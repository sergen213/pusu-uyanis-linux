"""Opt-in same-pose captures of every ray-traced lighting switch. Requires a private display, Ninja build and retail data.

Walks from the chapter start, optionally turns and fires, freezes the scene and renders it once per switch, so each
effect's own contribution is the difference between two images of an identical pose. Writes PNGs and report.json.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops, ImageStat
from ray_ao import build_probe

DRIVER = r"""
        {
            static SelfTest walk;
            static int updates{}, frame{}, flash_wait{};
            static const auto number = [](const char* name, int fallback) {
                const char* text = std::getenv(name);
                return text ? std::atoi(text) : fallback;
            };
            static const int walk_frames = number("PUSU_RTV_WALK", 45);
            static const int turn = number("PUSU_RTV_TURN", 0);
            static const int pitch = number("PUSU_RTV_PITCH", 0);
            static const int idle = number("PUSU_RTV_IDLE", 0);
            static const bool fire = number("PUSU_RTV_FIRE", 0) != 0;
            static const int settle = number("PUSU_RTV_SETTLE", 12);
            // The last N frames of the walk/turn are saved as move01.png... for stability checks.
            static const int save_moving = number("PUSU_RTV_SAVE_MOVING", 0);
            if (++updates > 4000) throw std::runtime_error("No gameplay for the ray tracing capture");
            auto* vk = renderer.vulkan();
            if (!vk || !renderer.hardware().hardware_ray_tracing) throw std::runtime_error("Vulkan ray tracing is required");
            if (!test) {
                if (!game.controlled_player() || !scene.level || !scene.gameplay_frame || scene.tick_milliseconds < 3200) continue;
                test = &walk;
                walk.walking = walk_frames > 0;
                walk.moving = SelfTest::Clock::now();
                continue;
            }
            if (!scene.level || !game.controlled_player()) throw std::runtime_error("Lost gameplay during the capture walk");
            ++frame;
            static std::uint32_t settled_ms{};
            bool frozen = false, hide_objects = false;
            auto draw = [&](const auto& cfg, const std::string& name) {
                renderer.apply_settings(cfg);
                // A frozen tick repeats the stored lighting exactly. Time passing at a
                // frozen pose, like a player standing still, lets it accumulate.
                auto view = scene;
                if (frozen) view.tick_milliseconds += settled_ms += 33;
                if (hide_objects) view.objects = {};
                renderer.render(view, interface.draw_data());
                if (!vk->frame_ready()) throw std::runtime_error("Missing capture frame");
                if (!name.empty()) {
                    auto path = screenshot(window, vk);
                    std::filesystem::rename(path, std::filesystem::temp_directory_path() / (name + ".png"));
                }
                if (!renderer.present()) throw std::runtime_error("Capture presentation failed");
            };
            auto mouse = [](int dx, int dy) {
                SDL_Event event{};
                event.type = SDL_MOUSEMOTION;
                event.motion.xrel = dx;
                event.motion.yrel = dy;
                SelfTest::push(event);
            };
            const bool flash = std::any_of(scene.particles.begin(), scene.particles.end(), [](const auto& p) {
                return p.material.find("particle_light") != std::string_view::npos;
            });
            bool ready = frame > walk_frames + idle;
            if (frame <= walk_frames && (turn || pitch) && frame <= 20) mouse(turn / 20, pitch / 20);
            // PUSU_RTV_FACE: while idling, turn toward the nearest other character (an enemy for a firefight).
            static const bool face = number("PUSU_RTV_FACE", 0) != 0;
            static float face_sign = 1, face_error = 1000;
            if (face && !ready && frame > walk_frames && game.controlled_player()) {
                const auto& me = game.controlled_player()->position;
                const auto& eye = scene.camera.position;
                pusu::Vec3 best{};
                float best_d = 1500;
                for (const auto& object : scene.objects) {
                    if (object.bones.empty()) continue;
                    const pusu::Vec3 at{object.transform[12], object.transform[13], object.transform[14]};
                    const float dx = at.x - me.x, dy = at.y - me.y, d = std::sqrt(dx * dx + dy * dy);
                    if (d > 60 && d < best_d && std::abs(at.z - me.z) < 120) { best_d = d; best = at; }
                }
                if (best_d < 1500) {
                    const float fx = me.x - eye.x, fy = me.y - eye.y, tx = best.x - eye.x, ty = best.y - eye.y;
                    const float error = std::atan2(fx * ty - fy * tx, fx * tx + fy * ty) * 57.29578f;
                    if (std::abs(error) > std::abs(face_error) + 0.5f) face_sign = -face_sign;
                    face_error = error;
                    if (std::abs(error) > 2) mouse(int(std::clamp(error * 3 * face_sign, -60.f, 60.f)), 0);
                    if (frame == walk_frames + idle) std::cerr << "Rtv facing_error " << error << " distance " << best_d << '\n';
                }
            }
            if (frame == walk_frames + 1) walk.walking = false;
            if (ready && fire && !flash) {
                if (++flash_wait > 240) throw std::runtime_error("The weapon never produced its light sprite");
                walk.hold_fire = flash_wait % 8 < 4;
                ready = false;
            }
            if (!ready) {
                const int last = frame - (walk_frames - save_moving);
                draw(settings, last >= 1 && last <= save_moving ? "move" + std::string(last < 10 ? "0" : "") + std::to_string(last) : "");
                interface.console_presented(scene.tick_milliseconds);
                renderer.after_present(scene, interface.draw_data());
                continue;
            }
            const auto lights = vk->level_lighting();
            const auto& eye = scene.camera.position;
            const auto& body = game.controlled_player()->position;
            std::cerr << "Rtv level " << game.level_name() << "\nRtv tick " << scene.tick_milliseconds
                      << "\nRtv camera " << eye.x << ' ' << eye.y << ' ' << eye.z
                      << "\nRtv player " << body.x << ' ' << body.y << ' ' << body.z
                      << "\nRtv level_lamps " << lights.level_lamps << "\nRtv object_lamps " << lights.object_lamps
                      << "\nRtv listed_lamps " << lights.listed_lamps << "\nRtv effect_lights " << lights.effect_lights
                      << "\nRtv sun " << lights.sun << "\nRtv flat_floor " << lights.flat_floor
                      << "\nRtv floor " << lights.floor << "\nRtv particles " << scene.particles.size()
                      << "\nRtv objects " << scene.objects.size() << '\n';
            for (unsigned k = 0; k < lights.lamps.size() && k < lights.listed_lamps; ++k) {
                const auto& l = lights.lamps[k];
                std::cerr << "Rtv lamp" << k << ' ' << l[0] << ' ' << l[1] << ' ' << l[2] << " radius " << l[3]
                          << " intensity " << l[4] << " range " << l[5] << " clearance " << l[6] << '\n';
            }
            // Skinned characters other than the player, with their offset from the player.
            for (const auto& object : scene.objects) {
                if (object.bones.empty()) continue;
                const pusu::Vec3 at{object.transform[12], object.transform[13], object.transform[14]};
                const pusu::Vec3 d = at - body;
                if (d.x * d.x + d.y * d.y > 48.f * 48.f)
                    std::cerr << "Rtv actor " << d.x << ' ' << d.y << ' ' << d.z << '\n';
            }
            // PUSU_RTV_MATERIALS: list each level shader containing this text with its passes
            // (blend, depth write, alpha test, source, coordinates, image) and its material label.
            if (const char* want = std::getenv("PUSU_RTV_MATERIALS")) {
                for (const auto& shader : scene.level->shaders) {
                    if (shader.name.find(want) == std::string::npos) continue;
                    const auto& m = materials.resolve(shader.name, false);
                    std::cerr << "Rtm " << shader.name << " tag " << m.physical_material_name;
                    for (const auto& p : m.passes)
                        std::cerr << " | blend " << p.blend << ' ' << int(p.blend_source) << ' ' << int(p.blend_destination)
                                  << " dw " << p.depth_write << " at " << p.alpha_test.has_value() << " src " << int(p.source_mode)
                                  << " tc " << int(p.tc_gen) << " tex " << p.texture.image;
                    std::cerr << '\n';
                }
            }
            // No simulation, camera or input changes below: one frozen scene per switch.
            auto capture = [&](const std::string& name, auto change) {
                auto cfg = settings;
                change(cfg);
                for (int k = 0; k < settle; ++k) draw(cfg, k + 1 == settle ? name : "");
            };
            frozen = true;
            capture("full", [](auto&) {});
            capture("repeat", [](auto&) {});
            capture("shadows_off", [](auto& c) { c.ray_caster_shadows = false; });
            capture("lamps_off", [](auto& c) { c.ray_area_lights = false; });
            capture("effects_off", [](auto& c) { c.ray_dynamic_lights = false; });
            capture("ao_off", [](auto& c) { c.ray_ao = false; });
            capture("gi_off", [](auto& c) { c.ray_gi = false; });
            capture("reflections_off", [](auto& c) { c.ray_reflections = false; });
            capture("legacy", [](auto& c) { c.rt_quality = 0; });
            // The device capability is immutable at run time: switch every ray consumer off instead.
            auto no_rays = [](auto& c) {
                c.rt_quality = 0;
                c.virtual_light_enabled = false;
                c.ray_area_lights = c.ray_reflections = c.ray_shadows = c.ray_contacts = false;
                c.ray_ao = c.ray_gi = c.ray_gi_second_bounce = false;
                c.ray_caster_shadows = c.ray_dynamic_lights = false;
            };
            capture("raster", no_rays);
            capture("original", [&](auto& c) {
                no_rays(c);
                c.hdr_tonemapping = c.bloom = false;
            });
            // PUSU_RTV_RESPONSE: every character, prop and door vanishes, then returns, at the frozen
            // pose: goneNN/backNN show how many frames bounce and shadows take to follow a change.
            if (std::getenv("PUSU_RTV_RESPONSE")) {
                for (int k = 0; k < 2 * settle; ++k) draw(settings, k + 1 == 2 * settle ? "before" : "");
                for (int pass = 0; pass < 2; ++pass) {
                    hide_objects = pass == 0;
                    for (int k = 1; k <= 2 * settle; ++k)
                        draw(settings, (pass ? "back" : "gone") + std::string(k < 10 ? "0" : "") + std::to_string(k));
                }
                hide_objects = false;
            }
            // PUSU_RTV_DEBUG: comma-separated rt_debug views, or 1 for the default set.
            std::string views = std::getenv("PUSU_RTV_DEBUG") ? std::getenv("PUSU_RTV_DEBUG") : "";
            if (views == "1") views = "7,8,9,10,11,14";
            for (std::size_t at = 0; at < views.size();) {
                const auto end = std::min(views.find(',', at), views.size());
                const int mode = std::atoi(views.substr(at, end - at).c_str());
                at = end + 1;
                capture("debug" + std::to_string(mode), [mode](auto& c) { c.rt_debug = mode; });
            }
            break;
        }
"""

VARIANTS = ["shadows_off", "lamps_off", "effects_off", "ao_off", "gi_off", "reflections_off", "legacy", "raster", "original"]


def compare(a, b):
    difference = ImageChops.difference(a, b).convert("RGB")
    stat = ImageStat.Stat(difference)
    grey = difference.convert("L")
    changed = sum(grey.histogram()[3:])
    return {"mean_abs_rgb": sum(stat.mean) / 3, "pixels_over_2": changed,
            "share_over_2": changed / (a.width * a.height), "peak": max(high for _, high in difference.getextrema())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--data", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True, help="New evidence directory")
    parser.add_argument("--chapter", type=int, default=2)
    parser.add_argument("--preset", default="balanced", choices=["performance", "balanced", "quality", "ultra"])
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument("--walk", type=int, default=45, help="Frames walked forward at 30 Hz before the freeze")
    parser.add_argument("--idle", type=int, default=0, help="Frames stood still after the walk")
    parser.add_argument("--turn", type=int, default=0, help="Total horizontal mouse counts during the first 20 frames")
    parser.add_argument("--pitch", type=int, default=0, help="Total vertical mouse counts during the first 20 frames")
    parser.add_argument("--fire", action="store_true", help="Shoot and freeze on a frame that shows the muzzle light sprite")
    parser.add_argument("--debug-views", nargs="?", const="1", default="",
                        help="rt_debug views to capture: comma-separated numbers; bare flag = 7,8,9,10,11,14")
    parser.add_argument("--validate", action="store_true", help="Run under the Khronos validation layer")
    parser.add_argument("--materials", default="", help="Print level shaders whose name contains this text")
    parser.add_argument("--save-moving", type=int, default=0, help="Save the last N walking frames as moveNN.png")
    parser.add_argument("--response", action="store_true", help="Remove all objects at the frozen pose, then restore them")
    parser.add_argument("--face", action="store_true", help="During --idle frames, turn toward the nearest other character")
    parser.add_argument("--set", action="append", default=[], metavar="KEY=VALUE", help="Extra settings lines")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True)
    settings = out / "settings.ini"
    settings.write_text(f"lighting_preset={args.preset}\nwidth={args.width}\nheight={args.height}\nvsync=0\ngamepad=0\n"
                        "auto_exposure=0\nvirtual_light_enabled=0\n" + "".join(line + "\n" for line in args.set))
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out), XDG_CACHE_HOME=str(out),
               SDL_AUDIODRIVER="dummy", PUSU_RTV_WALK=str(args.walk), PUSU_RTV_TURN=str(args.turn),
               PUSU_RTV_PITCH=str(args.pitch), PUSU_RTV_IDLE=str(args.idle), PUSU_RTV_FIRE=str(int(args.fire)))
    if args.debug_views:
        env["PUSU_RTV_DEBUG"] = args.debug_views
    if args.materials:
        env["PUSU_RTV_MATERIALS"] = args.materials
    env["PUSU_RTV_SAVE_MOVING"] = str(args.save_moving)
    if args.response:
        env["PUSU_RTV_RESPONSE"] = "1"
    if args.face:
        env["PUSU_RTV_FACE"] = "1"
    for key in ("VK_LOADER_DEBUG", "VK_INSTANCE_LAYERS", "VK_LAYER_VALIDATE_SYNC", "VK_LOADER_LAYERS_ENABLE", "PUSU_GPU_CSV"):
        env.pop(key, None)
    if args.validate:
        env.update(VK_LOADER_DEBUG="layer", VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = out / "game.log"
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binary = build_probe(args.build.resolve(), Path(tmp), DRIVER, fixed_step=True)
        with log.open("w") as stream:
            subprocess.run([binary, "--data", args.data.resolve(), "--chapter", str(args.chapter), "--settings", settings],
                           env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=600)
    text = log.read_text(errors="replace")
    state = dict(line[4:].split(" ", 1) for line in text.splitlines() if line.startswith("Rtv "))
    if "level" not in state:
        raise RuntimeError(f"The capture never reached its frozen pose; see {log}")
    full = Image.open(out / "full.png").convert("RGB")
    report = {"size": [args.width, args.height], "preset": args.preset, "chapter": args.chapter, "pose": state,
              "repeat": compare(full, Image.open(out / "repeat.png").convert("RGB")),
              "contribution": {name: compare(full, Image.open(out / f"{name}.png").convert("RGB")) for name in VARIANTS}}
    if args.validate:
        errors = [line for line in text.splitlines() if "Validation Error" in line or "VUID-" in line]
        if "VK_LAYER_KHRONOS_validation" not in text:
            raise RuntimeError("The validation layer did not load")
        report["validation_errors"] = len(errors)
        report["validation_first"] = errors[:3]
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
