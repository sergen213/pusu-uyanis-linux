"""Opt-in cutscene camera survey. Requires a display, a Ninja build and retail data.

Compiles an isolated test driver (the shipped game is untouched) that runs one
chapter on a fixed 1/30 s clock, optionally triggers authored cutscene
functions, and logs the camera every frame while a cinematic or authored camera
is active. Frames whose eye is inside solid BSP, outside every visible cluster,
or whose view rays mostly hit back faces or nothing are flagged and captured.
"""
import argparse
import os
from pathlib import Path
import shlex
import subprocess

RENDER = "        renderer.render(scene, interface.draw_data());\n"
UPDATE = "        game.update(simulation_step, input);\n"
# Prefix only: the right-hand side differs between versions (the live-settings script adds a fixed step).
TIMER = "const double elapsed = "
CLASS = "class Game {\n"

HEADER = r"""
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <memory>
#include <sstream>
namespace pusu {
struct CutsceneProbe {
    struct Step { std::uint32_t tick; std::string kind, name; std::uint32_t value; };
    std::vector<Step> plan;
    std::vector<std::uint32_t> shots;
    std::size_t next{}, next_shot{};
    std::uint32_t end{}, frame{}, captured{}, last_capture{}, bad_run{};
    std::unique_ptr<CollisionWorld> world;
    const Level* level{};
    std::ofstream log;
    CutsceneProbe() {
        log.open(std::getenv("PUSU_PROBE_LOG"));
        end = std::uint32_t(std::atoll(std::getenv("PUSU_PROBE_END_MS")));
        std::istringstream ticks(std::getenv("PUSU_PROBE_SHOTS") ? std::getenv("PUSU_PROBE_SHOTS") : "");
        for (std::string tick; std::getline(ticks, tick, ',');) if (!tick.empty()) shots.push_back(std::uint32_t(std::atoll(tick.c_str())));
        std::istringstream steps(std::getenv("PUSU_PROBE_PLAN") ? std::getenv("PUSU_PROBE_PLAN") : "");
        for (std::string item; std::getline(steps, item, ';');) {
            if (item.empty()) continue;
            std::istringstream fields(item);
            Step step; std::string tick, value;
            std::getline(fields, tick, ':'); std::getline(fields, step.kind, ':');
            std::getline(fields, step.name, ':'); std::getline(fields, value, ':');
            step.tick = std::uint32_t(std::atoll(tick.c_str())); step.value = std::uint32_t(std::atoll(value.c_str()));
            plan.push_back(step);
        }
    }
    // Chapter clocks start at the level's first tick; plan ticks are relative to it.
    std::uint32_t origin{};
    bool act(Game& game) {
        if (!game.level_) return false;
        if (!origin) origin = game.game_tick_ ? game.game_tick_ : 1;
        const auto now = game.game_tick_ - origin;
        while (next < plan.size() && plan[next].tick <= now) {
            const auto& step = plan[next++];
            log << "ACT " << now << ' ' << step.kind << ' ' << step.name << '\n';
            if (step.kind == "svar") game.host_svar_word(step.name, step.value, 0);
            else if (step.kind == "call") game.runtime_.invoke(step.name);
            else if (step.kind == "load") game.queue_level(step.name, true, false);
        }
        return now >= end;
    }
    std::uint32_t elapsed(const Game& game) const { return game.game_tick_ - origin; }
    // Returns true when this frame should be captured.
    bool measure(Game& game, const RenderScene& scene) {
        ++frame;
        if (!scene.level) return false;
        if (level != scene.level) { level = scene.level; world = std::make_unique<CollisionWorld>(*level); }
        const bool cine = game.cinematic_ || game.selected_camera_;
        // Explicit capture times give before/after pairs at the same tick.
        bool requested = false;
        while (next_shot < shots.size() && game.game_tick_ - origin >= shots[next_shot]) { ++next_shot; requested = true; }
        if (!cine && !requested && frame % 30) return false;
        const auto& c = scene.camera;
        const Vec3 eye = c.position;
        const Vec3 right{c.frame0[0], c.frame0[1], c.frame0[2]};
        const Vec3 up{c.frame0[4], c.frame0[5], c.frame0[6]};
        const Vec3 forward{-c.frame0[8], -c.frame0[9], -c.frame0[10]};
        const float fov = c.reference_fov_degrees > 0 ? c.reference_fov_degrees : game.settings_.reference_fov;
        const float ty = std::tan(fov * 3.14159265f / 360.f) * .75f, tx = ty * 16.f / 9.f;
        const auto leaf = world->leaf_at(eye);
        const int cluster = level->leaves.at(std::size_t(leaf)).cluster;
        const bool solid = (world->point_contents(eye) & 1) != 0;
        int rays{}, back{}, empty{}, close{};
        float nearest = 1e9f;
        for (int y = 0; y < 9; ++y) for (int x = 0; x < 16; ++x) {
            const float sx = (2.f * (x + .5f) / 16 - 1) * tx, sy = (2.f * (y + .5f) / 9 - 1) * ty;
            Vec3 d = forward + right * sx + up * sy;
            d = d * (1.f / std::sqrt(dot(d, d)));
            const auto hit = world->trace_ray(eye, d, 30000, {});
            ++rays;
            if (!hit.hit) { ++empty; continue; }
            const float distance = hit.fraction * 30000;
            nearest = std::min(nearest, distance);
            if (dot(d, hit.normal) > 0) ++back;
            if (distance < 2 * c.near_plane) ++close;
        }
        // An unplaced main camera keeps its creation frame: the world origin.
        const bool origin_frame = eye.x == 0 && eye.y == 0 && eye.z == 0;
        const bool bad = origin_frame || solid || cluster < 0 || back * 3 > rays || empty * 2 > rays || close * 4 > rays;
        bad_run = bad ? bad_run + 1 : 0;
        const auto now = game.game_tick_ - origin;
        std::string camera = game.selected_camera_ ? game.entity(game.selected_camera_).name : "player";
        log << "CAM " << now << " cine=" << int(game.cinematic_) << " cam=" << camera
            << " eye=" << eye.x << ',' << eye.y << ',' << eye.z << " fwd=" << forward.x << ',' << forward.y << ',' << forward.z
            << " fov=" << fov << " near=" << c.near_plane << " leaf=" << leaf << " cluster=" << cluster
            << " solid=" << int(solid) << " back=" << back << " empty=" << empty << " close=" << close
            << " nearest=" << nearest << (bad ? " BAD" : "") << '\n';
        if (requested) return true;
        if (!cine || captured >= 80) return false;
        // Every 2 s of cinematic, plus the first frame of each flagged run.
        const bool shoot = bad_run == 1 || !last_capture || now - last_capture >= 2000;
        if (shoot) { last_capture = now; ++captured; }
        return shoot;
    }
};
}
"""

PRE = r"""
        auto& probe = probe_ref();
        const bool probe_shot = probe.measure(game, scene);
"""
POST = r"""
        if (probe_shot && (!renderer.vulkan() || renderer.vulkan()->frame_ready()))
            probe.log << "SHOT " << probe.elapsed(game) << ' ' << screenshot(window, renderer.vulkan()).string() << std::endl;
"""
ACT = r"""
        if (probe_ref().act(game)) { probe_ref().log << "END" << std::endl; break; }
"""


def build_probe(build, scratch):
    root = Path(__file__).resolve().parents[1]
    main = root / "src/game_main.cpp"
    source = main.read_text()
    for anchor in (RENDER, UPDATE, TIMER):
        if source.count(anchor) != 1:
            raise RuntimeError(f"Review the game loop before probing cutscenes: {anchor.strip()}")
    header = (root / "src/game.hpp").read_text()
    if header.count(CLASS) != 1:
        raise RuntimeError("Review the Game class before probing cutscenes")
    # A same-layout copy that befriends the probe; quoted includes resolve here first.
    (scratch / "game.hpp").write_text(header.replace(CLASS, CLASS + "    friend struct CutsceneProbe;\n"))
    source = source.replace(TIMER, "const double elapsed = 1.0/30; [[maybe_unused]] const double wall_elapsed = ")
    source = source.replace(RENDER, PRE + RENDER + POST)
    source = source.replace(UPDATE, UPDATE + ACT)
    marker = "std::filesystem::path screenshot("
    source = source.replace(marker, "pusu::CutsceneProbe& probe_ref() { static pusu::CutsceneProbe p; return p; }\n" + marker, 1)
    first_include = source.index('#include "')
    source = source[:first_include] + '#include "game.hpp"\n#include "scene_math.hpp"\n' + HEADER + source[first_include:]
    driver = scratch / "probe.cpp"
    driver.write_text(source)
    commands = subprocess.check_output(["ninja", "-t", "commands", "pusu-game"], cwd=build, text=True)
    rows = [shlex.split(line) for line in commands.splitlines()]
    compile_args, = [row for row in rows if "-c" in row and str(main) in row]
    obj = compile_args[compile_args.index("-o") + 1]
    probe_obj = scratch / "probe.o"
    subprocess.run(compile_args[:compile_args.index("-MD")] + ["-I", str(root / "src"), "-c", driver, "-o", probe_obj],
                   cwd=build, check=True)
    link, = [row for row in rows if obj in row and "bin/pusu-game" in row]
    if link[:2] != [":", "&&"] or link[-2:] != ["&&", ":"]:
        raise RuntimeError("Unsupported Ninja link command")
    binary = scratch / "bin/probe"
    binary.parent.mkdir(exist_ok=True)
    if not (scratch / "lib").exists():
        (scratch / "lib").symlink_to(build / "lib", target_is_directory=True)
    link = [arg.replace(r"\$ORIGIN", "$ORIGIN") for arg in link[2:-2]
            if not arg.startswith("-Wl,--dependency-file=")]
    link[link.index(obj)] = probe_obj
    link[link.index("bin/pusu-game")] = binary
    subprocess.run(link, cwd=build, check=True)
    return binary


# Chapter, end time (ms after level start) and authored triggers per survey.
SURVEYS = {
    "surlar_1": ("1", 150000, "95000:svar:butun_adamlar_oldu:1;95100:call:aylin_tel_on_use"),
    "surlar_2": ("2", 60000, "8000:call:mistik_1_on_enter;30000:svar:olu_adam_sayisi:4;30100:call:bot_surlar_2_6_on_dead"),
    "surlar_3": ("3", 30000, ""),
    "surlar_4": ("4", 40000, "8000:call:level_end_on_enter"),
}
# Every other campaign start and every white-room level: the authored opening only.
for number, level in enumerate(("laboratuar", "haydarpasa_limani", "magara_1", "magara_2", "askeri_us_1",
                                "askeri_us_2", "askeri_us_3", "askeri_us_4", "askeri_us_5",
                                "bitis_demosu_helikopter"), 5):
    SURVEYS[level] = (str(number), 40000, "")
for level in ("beyaz_oda", "beyaz_oda_2013", "beyaz_oda_askeri_us_1", "beyaz_oda_haydarpasa",
              "beyaz_oda_laboratuar", "beyaz_oda_magara_2", "beyaz_oda_surlar_3", "beyaz_odaya_gecis",
              "beyaz_odaya_gecis_2013", "beyaz_odaya_gecis_askeri_us_1", "beyaz_odaya_gecis_haydarpasa",
              "beyaz_odaya_gecis_laboratuar", "beyaz_odaya_gecis_magara_2", "beyaz_odaya_gecis_surlar_3",
              "karadeniz", "bitis_demosu_2013"):
    SURVEYS[level] = ("1", 45000, f"100:load:{level}")


def run(binary, data, out, chapter, end, plan, renderer, shots=""):
    out.mkdir(parents=True)
    settings = out / "settings.ini"
    settings.write_text(f"renderer={renderer}\nwidth=1280\nheight=720\nfullscreen=0\nvsync=0\nmsaa=0\n")
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out),
               XDG_CACHE_HOME=str(out), SDL_AUDIODRIVER="dummy", PUSU_PROBE_LOG=str(out / "probe.log"),
               PUSU_PROBE_END_MS=str(end), PUSU_PROBE_PLAN=plan, PUSU_PROBE_SHOTS=shots)
    with (out / "game.log").open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", chapter, "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=900)
    return out / "probe.log"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--renderer", default="vulkan", choices=("vulkan", "opengl"))
    parser.add_argument("--level", action="append", choices=sorted(SURVEYS),
                        help="default: the four Surlar chapters")
    parser.add_argument("--plan", help="override the trigger plan: tick:call:fn;tick:svar:name:value")
    parser.add_argument("--end", type=int)
    parser.add_argument("--shots", default="", help="extra capture times in ms, comma separated")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    scratch = args.output / "probe-build"
    scratch.mkdir(exist_ok=True)
    binary = build_probe(args.build.resolve(), scratch.resolve())
    for level in args.level or ["surlar_1", "surlar_2", "surlar_3", "surlar_4"]:
        chapter, end, plan = SURVEYS[level]
        log = run(binary, args.data.resolve(), (args.output / f"{level}-{args.renderer}").resolve(), chapter,
                  args.end or end, plan if args.plan is None else args.plan, args.renderer, args.shots)
        bad = [line for line in log.read_text().splitlines() if line.endswith(" BAD")]
        print(f"{level}: {len(bad)} flagged frames; log {log}")


if __name__ == "__main__":
    main()
