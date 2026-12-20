"""Opt-in repeated-shot frame-time probe. Requires a private display, Ninja build and retail data.

Starts a chapter, waits for gameplay, then taps the fire key on a fixed wall-clock rhythm while logging every main-loop
pass: its length and stage breakdown (PUSU_STALL_LOG), whether a shot was fired, muzzle light sprites, and per-pass
counts of Vulkan host waits, allocations, pipeline creations, submissions and acceleration-structure builds (main
thread only). Writes frames.csv, game.log, gpu.csv (Vulkan) and report.json with per-shot spikes.

Build the probe once with --make-probe, then run cases with --probe and --sample for stack profiles.
--check is the regression test (ctest shot_hitch): repeated shots must not make the Vulkan renderer upload synchronously.
"""
import argparse
import csv
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import struct
import sys
import time
import collections
import subprocess
import tempfile

from ray_ao import build_probe

WRAPS = ("vkWaitForFences", "vkDeviceWaitIdle", "vkQueueWaitIdle", "vkQueueSubmit", "vkAllocateMemory",
         "vkCreateGraphicsPipelines", "vkCreateComputePipelines", "vkGetDeviceProcAddr")

PREFIX = r"""
#include <vulkan/vulkan.h>
#include <atomic>
#include <chrono>
#include <string_view>
#include <thread>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <execinfo.h>
#include <unistd.h>
namespace shot_probe {
std::thread::id main_thread;
// Wall-clock stack sampler of the main thread (perf is unavailable to unprivileged users here).
struct Sample { std::uint32_t frame, depth; void* pc[40]; };
constexpr unsigned ring_size = 1u << 15;
Sample ring[ring_size];
std::atomic<unsigned> written{};
unsigned dumped{};
std::atomic<std::uint32_t> sample_frame{};
FILE* sample_file{};
void on_sample(int) {
    const int saved = errno;
    auto& s = ring[written.load(std::memory_order_relaxed) % ring_size];
    s.frame = sample_frame.load(std::memory_order_relaxed);
    s.depth = unsigned(backtrace(s.pc, 40));
    written.fetch_add(1, std::memory_order_release);
    errno = saved;
}
void start_sampler(const char* directory, int hz) {
    if (hz <= 0) return;
    void* warm[4];
    backtrace(warm, 4); // Loads the unwinder outside the signal handler.
    sample_file = std::fopen((std::string(directory) + "/samples.bin").c_str(), "wb");
    std::FILE* maps = std::fopen("/proc/self/maps", "r");
    std::FILE* copy = std::fopen((std::string(directory) + "/maps.txt").c_str(), "w");
    for (int c; (c = std::fgetc(maps)) != EOF;) std::fputc(c, copy);
    std::fclose(maps); std::fclose(copy);
    struct sigaction action{};
    action.sa_handler = on_sample;
    action.sa_flags = SA_RESTART;
    sigaction(SIGRTMIN + 3, &action, nullptr);
    sigevent event{};
    event.sigev_notify = SIGEV_THREAD_ID;
    event.sigev_signo = SIGRTMIN + 3;
    event._sigev_un._tid = gettid();
    timer_t timer;
    timer_create(CLOCK_MONOTONIC, &event, &timer);
    itimerspec period{};
    period.it_interval.tv_nsec = period.it_value.tv_nsec = 1000000000L / hz;
    timer_settime(timer, 0, &period, nullptr);
}
void dump_samples(std::uint32_t next_frame) {
    if (sample_file) {
        const unsigned end = written.load(std::memory_order_acquire);
        for (; dumped != end; ++dumped) {
            const auto& s = ring[dumped % ring_size];
            std::fwrite(&s.frame, 4, 1, sample_file);
            std::fwrite(&s.depth, 4, 1, sample_file);
            std::fwrite(s.pc, sizeof(void*), s.depth, sample_file);
        }
        std::fflush(sample_file);
    }
    sample_frame.store(next_frame, std::memory_order_relaxed);
}
struct Counts { double wait_ms{}, idle_ms{}, pipeline_ms{}, alloc_ms{}; unsigned waits{}, idles{}, pipelines{}, allocs{}, submits{}, blas{}, tlas{}, as_created{}; };
Counts counts;
bool mine() { return std::this_thread::get_id() == main_thread; }
double since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}
PFN_vkCmdBuildAccelerationStructuresKHR real_build;
PFN_vkCreateAccelerationStructureKHR real_create;
void build(VkCommandBuffer cmd, uint32_t n, const VkAccelerationStructureBuildGeometryInfoKHR* info,
           const VkAccelerationStructureBuildRangeInfoKHR* const* ranges) {
    if (mine())
        for (unsigned i = 0; i < n; ++i)
            ++(info[i].type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR ? counts.tlas : counts.blas);
    real_build(cmd, n, info, ranges);
}
VkResult create(VkDevice d, const VkAccelerationStructureCreateInfoKHR* i, const VkAllocationCallbacks* a,
                VkAccelerationStructureKHR* s) {
    if (mine()) ++counts.as_created;
    return real_create(d, i, a, s);
}
}
extern "C" {
VkResult __real_vkWaitForFences(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t);
VkResult __wrap_vkWaitForFences(VkDevice d, uint32_t n, const VkFence* f, VkBool32 all, uint64_t timeout) {
    const auto t = std::chrono::steady_clock::now();
    const auto r = __real_vkWaitForFences(d, n, f, all, timeout);
    if (shot_probe::mine() && timeout) { shot_probe::counts.wait_ms += shot_probe::since(t); ++shot_probe::counts.waits; }
    return r;
}
VkResult __real_vkDeviceWaitIdle(VkDevice);
VkResult __wrap_vkDeviceWaitIdle(VkDevice d) {
    const auto t = std::chrono::steady_clock::now();
    const auto r = __real_vkDeviceWaitIdle(d);
    if (shot_probe::mine()) { shot_probe::counts.idle_ms += shot_probe::since(t); ++shot_probe::counts.idles; }
    return r;
}
VkResult __real_vkQueueWaitIdle(VkQueue);
VkResult __wrap_vkQueueWaitIdle(VkQueue q) {
    const auto t = std::chrono::steady_clock::now();
    const auto r = __real_vkQueueWaitIdle(q);
    if (shot_probe::mine()) { shot_probe::counts.idle_ms += shot_probe::since(t); ++shot_probe::counts.idles; }
    return r;
}
VkResult __real_vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence);
VkResult __wrap_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) {
    if (shot_probe::mine()) ++shot_probe::counts.submits;
    return __real_vkQueueSubmit(q, n, s, f);
}
VkResult __real_vkAllocateMemory(VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory*);
VkResult __wrap_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* a, VkDeviceMemory* m) {
    const auto t = std::chrono::steady_clock::now();
    const auto r = __real_vkAllocateMemory(d, i, a, m);
    if (shot_probe::mine()) { shot_probe::counts.alloc_ms += shot_probe::since(t); ++shot_probe::counts.allocs; }
    return r;
}
VkResult __real_vkCreateGraphicsPipelines(VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline*);
VkResult __wrap_vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo* i, const VkAllocationCallbacks* a, VkPipeline* p) {
    const auto t = std::chrono::steady_clock::now();
    const auto r = __real_vkCreateGraphicsPipelines(d, c, n, i, a, p);
    if (shot_probe::mine()) { shot_probe::counts.pipeline_ms += shot_probe::since(t); shot_probe::counts.pipelines += n; }
    return r;
}
VkResult __real_vkCreateComputePipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline*);
VkResult __wrap_vkCreateComputePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* i, const VkAllocationCallbacks* a, VkPipeline* p) {
    const auto t = std::chrono::steady_clock::now();
    const auto r = __real_vkCreateComputePipelines(d, c, n, i, a, p);
    if (shot_probe::mine()) { shot_probe::counts.pipeline_ms += shot_probe::since(t); shot_probe::counts.pipelines += n; }
    return r;
}
PFN_vkVoidFunction __real_vkGetDeviceProcAddr(VkDevice, const char*);
PFN_vkVoidFunction __wrap_vkGetDeviceProcAddr(VkDevice device, const char* name) {
    auto fn = __real_vkGetDeviceProcAddr(device, name);
    if (!fn) return fn;
    const std::string_view n(name);
    if (n == "vkCmdBuildAccelerationStructuresKHR") {
        shot_probe::real_build = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(fn);
        return reinterpret_cast<PFN_vkVoidFunction>(shot_probe::build);
    }
    if (n == "vkCreateAccelerationStructureKHR") {
        shot_probe::real_create = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(fn);
        return reinterpret_cast<PFN_vkVoidFunction>(shot_probe::create);
    }
    return fn;
}
}
"""

DRIVER = r"""
        {
            using PC = std::chrono::steady_clock;
            static const auto number = [](const char* name, int fallback) {
                const char* text = std::getenv(name);
                return text && *text ? std::atoi(text) : fallback;
            };
            static const int want = number("PUSU_SH_SHOTS", 24), hold_ms = number("PUSU_SH_HOLD", 90);
            static const int gap_ms = number("PUSU_SH_GAP", 700), idle_ms = number("PUSU_SH_IDLE", 2500);
            static const std::string select = std::getenv("PUSU_SH_SELECT") ? std::getenv("PUSU_SH_SELECT") : "";
            static int phase{}, presses{}, frame{}, previous_magazine{-1}, settled{};
            static PC::time_point phase_start{}, cycle{};
            // PUSU_SH_LOAD: load this save once the chapter plays, then measure in the loaded game.
            static const char* save = std::getenv("PUSU_SH_LOAD");
            static bool save_loaded = !save || !*save;
            const auto now = PC::now();
            const auto* player = game.controlled_player();
            if (phase == 0 && !save_loaded && player && scene.level && scene.gameplay_frame && scene.tick_milliseconds >= 3200) {
                game.load(save);
                save_loaded = true;
                settled = -1;
                std::cerr << "SH loading save " << save << '\n';
                continue; // The load replaced the storage this frame's scene borrows: do not draw it.
            }
            // Count consecutive playable frames after the load request (the load itself is queued).
            if (save && *save && save_loaded && phase == 0)
                settled = player && scene.level && scene.gameplay_frame && !game.load_pending() ? std::max(settled, 0) + 1 : -1;
            if (phase == 0 && save_loaded && settled >= 0 && (save && *save ? settled >= 90 : true) &&
                player && scene.level && scene.gameplay_frame && scene.tick_milliseconds >= 3200) {
                phase = 1;
                phase_start = now;
                shot_probe::main_thread = std::this_thread::get_id();
                shot_probe::counts = {};
                shot_probe::start_sampler(std::getenv("TMPDIR"), number("PUSU_SH_SAMPLE_HZ", 0));
                std::cerr << "SH start level " << game.level_name() << '\n';
            }
            if (phase > 0) {
                const double in_phase = std::chrono::duration<double, std::milli>(now - phase_start).count();
                bool fire = false;
                // Phase 1: stand still; optionally hold a weapon-select action for the first 250 ms.
                if (phase == 1) {
                    if (!select.empty()) { if (in_phase < 250) held_actions.insert(select); else held_actions.erase(select); }
                    if (in_phase >= idle_ms) { phase = 2; cycle = now; ++presses; }
                }
                if (phase == 2) {
                    double in_cycle = std::chrono::duration<double, std::milli>(now - cycle).count();
                    if (in_cycle >= gap_ms) {
                        if (presses >= want) { phase = 3; phase_start = now; }
                        else { cycle = now; in_cycle = 0; ++presses; }
                    }
                    fire = phase == 2 && in_cycle < hold_ms;
                }
                if (phase == 3 && in_phase >= 1500) closing = true;
                if (fire) held_actions.insert("fire"); else held_actions.erase("fire");
                int magazine = -1, weapon = -1;
                if (player) {
                    weapon = int(player->weapon);
                    magazine = player->weapons.at(static_cast<std::size_t>(player->weapon)).magazine;
                }
                if (magazine == 0) held_actions.insert("reload"); else held_actions.erase("reload");
                const bool shot = previous_magazine >= 0 && magazine >= 0 && magazine < previous_magazine;
                previous_magazine = magazine;
                unsigned flash{}, lights{};
                for (const auto& p : scene.particles) {
                    if (p.material.find("particle_light") != std::string_view::npos) ++flash;
                    if (p.material.find("light") != std::string_view::npos) ++lights;
                }
                // The Vulkan renderer forgets a mesh the frame it leaves scene.objects and admits it
                // again (new device buffers) when it returns: list every mesh that (re)appears.
                static std::unordered_map<const void*, std::uint64_t> seen;
                std::unordered_map<const void*, std::uint64_t> current;
                for (const auto& object : scene.objects) {
                    if (!object.mesh) continue;
                    current[object.mesh] = object.geometry_generation;
                    const auto found = seen.find(object.mesh);
                    if (found == seen.end() || found->second != object.geometry_generation)
                        std::fprintf(stderr, "SHM %d %s %p verts=%zu gen=%llu visible=%d id=%llu material=%.*s\n", frame,
                                     found == seen.end() ? "new" : "changed", static_cast<const void*>(object.mesh),
                                     object.mesh->positions.size(), (unsigned long long)object.geometry_generation,
                                     int(object.visible), (unsigned long long)object.lighting_id,
                                     int(object.material.size()), object.material.data());
                }
                seen.swap(current);
                const auto& c = shot_probe::counts;
                // Ray-traced effect lights (muzzle flashes, explosions) of the last drawn frame.
                const unsigned effects = renderer.vulkan() ? renderer.vulkan()->level_lighting().effect_lights : 0u;
                std::fprintf(stderr, "SH %d %d %d %d %d %d %u %u %zu %zu %.2f %u %.2f %u %.2f %u %.2f %u %u %u %u %u %u\n",
                             frame++, phase, int(fire), int(shot), magazine, weapon, flash, lights,
                             scene.particles.size(), scene.objects.size(), c.wait_ms, c.waits, c.idle_ms, c.idles,
                             c.pipeline_ms, c.pipelines, c.alloc_ms, c.allocs, c.submits, c.blas, c.tlas, c.as_created,
                             effects);
                shot_probe::counts = {};
                shot_probe::dump_samples(std::uint32_t(frame));
            }
        }
"""

# Fire is a mouse binding, which held keyboard actions cannot reach: let the held "fire" action press it.
FIRE_EDIT = ('input.fire = down("fire")', 'input.fire = held_actions.count("fire") || down("fire")')

SH_FIELDS = ["frame", "phase", "fire", "shot", "magazine", "weapon", "flash", "lights", "particles", "objects",
             "wait_ms", "waits", "idle_ms", "idles", "pipeline_ms", "pipelines", "alloc_ms", "allocs", "submits",
             "blas", "tlas", "as_created", "effects"]


def parse(text):
    """Pair each SH line (written just before render) with the Stall line of the same loop pass."""
    rows, current = [], None
    for line in text.splitlines():
        if line.startswith("SH ") and line[3:4].isdigit():
            values = line.split()[1:]
            current = {k: (float(v) if "." in v else int(v)) for k, v in zip(SH_FIELDS, values)}
            rows.append(current)
        elif line.startswith("Stall ") and current is not None and "loop_ms" not in current:
            match = re.match(r"Stall ([\d.]+) ms:(.*)", line)
            current["loop_ms"] = float(match.group(1))
            for part in match.group(2).split():
                name, value = part.split("=")
                current["t_" + name] = float(value)
    return [r for r in rows if "loop_ms" in r]


def summarize(rows):
    play = [r for r in rows if r["phase"] in (1, 2, 3)]
    idle = [r["loop_ms"] for r in play if r["phase"] == 1][20:]
    base = statistics.median(idle or [r["loop_ms"] for r in play])
    limit = max(2 * base, base + 8)
    shots = [i for i, r in enumerate(play) if r["shot"]]
    per_shot = []
    for n, i in enumerate(shots):
        window = play[max(0, i - 1):i + 8]
        worst = max(window, key=lambda r: r["loop_ms"])
        per_shot.append({"shot": n + 1, "frame": play[i]["frame"], "worst_ms": worst["loop_ms"],
                         "worst_frame": worst["frame"], "excess_ms": worst["loop_ms"] - base,
                         "parts": {k: v for k, v in worst.items() if k.startswith("t_") or k in ("wait_ms", "idle_ms", "pipeline_ms", "alloc_ms", "pipelines",
                                   "allocs", "blas", "tlas", "as_created", "waits", "idles", "submits", "flash")}})
    shooting = [r for r in play if r["phase"] == 2]
    hitches = [r for r in shooting if r["loop_ms"] > limit]
    return {"baseline_median_ms": base, "hitch_limit_ms": limit, "shots": len(shots),
            "idle_worst_ms": max(idle) if idle else None,
            "shooting_worst_ms": max((r["loop_ms"] for r in shooting), default=None),
            "shooting_hitches": len(hitches),
            "first_shot": per_shot[0] if per_shot else None,
            "later_shots_worst_ms": max((s["worst_ms"] for s in per_shot[1:]), default=None),
            "later_shots_median_excess_ms": statistics.median([s["excess_ms"] for s in per_shot[1:]]) if len(per_shot) > 1 else None,
            "weapons": sorted({r["weapon"] for r in play}),
            "per_shot": per_shot}


def symbolize(out, pcs):
    maps, bases = [], {}
    for line in (out / "maps.txt").read_text().splitlines():
        parts = line.split()
        if len(parts) < 6:
            continue
        start, end = (int(x, 16) for x in parts[0].split("-"))
        if int(parts[2], 16) == 0:
            bases.setdefault(parts[5], start)  # ELF link address 0 is loaded here
        if "x" in parts[1]:
            maps.append((start, end, parts[5]))
    by_module, names = {}, {}
    for pc in pcs:
        for start, end, path in maps:
            if start <= pc < end and path in bases:
                # Return addresses point after the call: look up the call instruction.
                by_module.setdefault(path, []).append((pc, pc - 1 - bases[path]))
                break
        else:
            names[pc] = hex(pc)
    for path, entries in by_module.items():
        # The probe may be rebuilt after a run: symbolize the copy kept with the evidence.
        binary = out / "probe" if Path(path).name == "probe" and (out / "probe").exists() else path
        result = subprocess.run(["addr2line", "-f", "-C", "-e", binary] + [hex(o) for _, o in entries],
                                capture_output=True, text=True).stdout.splitlines()
        for (pc, _), name in zip(entries, result[0::2]):
            names[pc] = name if name != "??" else f"{Path(path).name}+?"
    return names


def profile(out, rows, limit):
    """Inclusive function share of main-thread samples in hitch passes versus ordinary shooting passes."""
    data = (out / "samples.bin").read_bytes()
    samples, i = [], 0
    while i + 8 <= len(data):
        frame, depth = struct.unpack_from("<II", data, i)
        i += 8
        samples.append((frame, struct.unpack_from(f"<{depth}Q", data, i)))
        i += 8 * depth
    shooting = [r for r in rows if r["phase"] == 2]
    hitch = {r["frame"] for r in shooting if r["loop_ms"] > limit}
    ordinary = {r["frame"] for r in shooting if r["loop_ms"] <= limit}
    # Samples labelled f cover pass f's update; f+1 covers pass f's render and present.
    hitch_labels = hitch | {f + 1 for f in hitch}
    ordinary_labels = {f for f in ordinary if f - 1 not in hitch and f not in hitch}
    names = symbolize(out, {pc for _, stack in samples for pc in stack})
    def tally(labels):
        chosen = [stack for frame, stack in samples if frame in labels]
        counts = collections.Counter()
        for stack in chosen:
            counts.update({names.get(pc, hex(pc)) for pc in stack[1:]})  # [0] is the signal handler
        return len(chosen), counts
    n_hitch, hitch_counts = tally(hitch_labels)
    n_ordinary, ordinary_counts = tally(ordinary_labels)
    top = [{"function": name, "hitch_share": count / max(n_hitch, 1),
            "ordinary_share": ordinary_counts[name] / max(n_ordinary, 1)}
           for name, count in hitch_counts.most_common(80)]
    (out / "profile.json").write_text(json.dumps({"hitch_samples": n_hitch, "ordinary_samples": n_ordinary,
                                                  "top": top}, indent=1) + "\n")
    return {"hitch_samples": n_hitch, "ordinary_samples": n_ordinary, "top": top[:25]}


# Regression check: the owner's Vulkan ray-traced setup (Balanced, FSR Quality) with the muzzle/explosion light on,
# chapter 2 magnum.
CHECK_SETTINGS = {"renderer": "vulkan", "fullscreen": "0", "vsync": "0", "gamepad": "0", "msaa": "0", "anisotropy": "16",
                  "render_scale": "67", "bloom": "1", "ray_tracing": "1", "ray_shadows": "1", "ray_reflections": "1",
                  "ray_ao": "1", "ray_gi": "1", "ray_gi_filter": "1", "ray_contacts": "1", "ray_area_lights": "1",
                  "ray_ao_filter": "1", "ray_caster_shadows": "1", "ray_dynamic_lights": "1", "lighting_bounce": "1",
                  "rt_quality": "2", "rt_samples": "2", "fsr_quality": "quality", "fsr_upscale": "1",
                  "fsr_frame_generation": "0", "hdr_tonemapping": "1", "auto_exposure": "0", "virtual_light_enabled": "1",
                  "virtual_light_elevation": "30", "enhanced_ui": "1", "ragdolls": "1", "water_quality": "1"}


def check(args):
    """Fail when shots that throw debris keep making the renderer upload synchronously (a GPU drain each time).

    Counts main-thread queue submissions beyond the frame's own over the second half of the shots, when every
    debris model has been seen before; requires that debris did reappear and that the muzzle light was traced.
    """
    width, height = 1920, 1080
    with tempfile.TemporaryDirectory(prefix="pusu-shot-hitch-") as tmp:
        root = Path(tmp)
        (root / "probe").mkdir()
        probe = build_probe(args.build.resolve(), root / "probe", DRIVER, prefix=PREFIX, wraps=WRAPS, edits=[FIRE_EDIT])
        settings = root / "settings.ini"
        settings.write_text("".join(f"{k}={v}\n" for k, v in dict(CHECK_SETTINGS, width=width, height=height).items()))
        sock = f"pusu-shot-hitch-{os.getpid()}"
        env = dict(os.environ, KWIN_SOCKET=sock, KWIN_HOME=str(root / "kwin"), TMPDIR=str(root), PUSU_STALL_LOG="0.0001",
                   PUSU_SH_SHOTS="30", PUSU_SH_HOLD="90", PUSU_SH_GAP="700", PUSU_SH_SELECT="", PUSU_SH_LOAD="",
                   PUSU_SH_SAMPLE_HZ="0")
        for key in ("PUSU_GPU_CSV", "VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE"):
            env.pop(key, None)
        kwin = Path(__file__).resolve().parent / "private_kwin.sh"
        log = os.environ.get("PUSU_GPU_RUN_LOG")
        def note(text):
            if log:
                with open(log, "a") as f:
                    f.write(f"{time.strftime('%Y-%m-%dT%H:%M:%S%z')} shot_hitch {text} socket {sock} {width}x{height}\n")
                    f.flush(); os.fsync(f.fileno())
        note("start")
        proc = subprocess.Popen(["bash", str(kwin), str(width), str(height), "1", str(probe), "--data", str(args.data.resolve()),
                                 "--chapter", "2", "--settings", str(settings)], env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, errors="replace", start_new_session=True)
        try:
            output = proc.communicate(timeout=170)[0]
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, 9)
            output = proc.communicate()[0]
        finally:
            try:
                os.killpg(proc.pid, 9)
            except ProcessLookupError:
                pass
            note("end")
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
            (args.out / "game.log").write_text(output)
    rows = [r for r in parse(output) if r["phase"] in (2, 3)]
    shots = [r["frame"] for r in rows if r["shot"]]
    if len(shots) < 16:
        print(f"shot_hitch: only {len(shots)} shots were fired; the scenario did not play", file=sys.stderr)
        return 1
    half = shots[len(shots) // 2]
    returns = {int(line.split()[1]) for line in output.splitlines()
               if line.startswith("SHM ") and " new " in line and " gen=0 " in line and int(line.split()[1]) >= half}
    late = [r for r in rows if r["frame"] >= half]
    per_frame = statistics.median(r["submits"] for r in rows)
    uploads = sum(max(0, r["submits"] - per_frame) for r in late)
    by_frame = {r["frame"]: r for r in rows}
    # Level fires are effect lights too: the shot must add one over the frames just before it.
    def effects(f):
        return by_frame.get(f, {}).get("effects", 0)
    lit = sum(max(effects(f + k) for k in range(5)) > min(effects(f - k) for k in range(1, 4)) for f in shots)
    print(f"shot_hitch: {len(shots)} shots, {lit} with a traced muzzle light; second half: debris reappeared in "
          f"{len(returns)} frames, {uploads:g} synchronous uploads (limit 1)")
    if lit < 0.8 * len(shots):
        print("shot_hitch: the muzzle light was not traced on most shots", file=sys.stderr)
        return 1
    if len(returns) < 3:
        print("shot_hitch: too few debris reappearances to judge", file=sys.stderr)
        return 1
    return 0 if uploads <= 1 else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--data", type=Path)
    parser.add_argument("--out", type=Path, help="New evidence directory")
    parser.add_argument("--make-probe", type=Path, help="Only build the probe executable at this new directory")
    parser.add_argument("--check", action="store_true", help="Regression check in its own private KWin (exit 1 on hitches)")
    parser.add_argument("--probe", type=Path, help="Probe executable built by --make-probe")
    parser.add_argument("--chapter", default="2")
    parser.add_argument("--base-settings", type=Path, default=Path.home() / ".config/pusu/settings.ini",
                        help="Owner settings copied (read-only) before the overrides")
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--shots", type=int, default=24)
    parser.add_argument("--hold", type=int, default=90, help="Fire key hold per tap, ms")
    parser.add_argument("--gap", type=int, default=700, help="Tap period, ms")
    parser.add_argument("--load", type=Path, help="Save file loaded after the chapter starts (use a copy)")
    parser.add_argument("--select", default="", help="Action held for 250 ms before shooting (weapon_1, weapon_2, next_weapon)")
    parser.add_argument("--set", action="append", default=[], metavar="KEY=VALUE", help="Settings overrides")
    parser.add_argument("--sample", type=int, default=0, metavar="HZ", help="Sample main-thread stacks at HZ")
    args = parser.parse_args()
    if args.check:
        sys.exit(check(args))
    if args.make_probe:
        args.make_probe.mkdir(parents=True)
        binary = build_probe(args.build.resolve(), args.make_probe.resolve(), DRIVER, prefix=PREFIX, wraps=WRAPS,
                             edits=[FIRE_EDIT])
        print(binary)
        return
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True)
    lines = {}
    for line in args.base_settings.read_text().splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            lines[key] = value
    overrides = dict(fullscreen="0", width=str(args.width), height=str(args.height), display_index="-1")
    for item in args.set:
        key, value = item.split("=", 1)
        overrides[key] = value
    lines.update(overrides)
    settings = out / "settings.ini"
    settings.write_text("".join(f"{k}={v}\n" for k, v in lines.items()))
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out), XDG_CACHE_HOME=str(out),
               SDL_AUDIODRIVER="dummy", PUSU_STALL_LOG="0.0001", PUSU_SH_SHOTS=str(args.shots),
               PUSU_SH_HOLD=str(args.hold), PUSU_SH_GAP=str(args.gap), PUSU_SH_SELECT=args.select,
               PUSU_GPU_CSV=str(out / "gpu.csv"),
               PUSU_SH_SAMPLE_HZ=str(args.sample), PUSU_SH_LOAD=str(args.load.resolve()) if args.load else "")
    command = [str(args.probe.resolve()), "--data", str(args.data.resolve()), "--chapter", args.chapter,
               "--settings", str(settings)]
    if args.sample:
        shutil.copy2(args.probe, out / "probe")
    log = out / "game.log"
    with log.open("w") as stream:
        subprocess.run(command, env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=170)
    rows = parse(log.read_text(errors="replace"))
    if not rows:
        raise RuntimeError(f"No gameplay frames logged; see {log}")
    keys = sorted({k for r in rows for k in r}, key=lambda k: (k not in SH_FIELDS, SH_FIELDS.index(k) if k in SH_FIELDS else 0, k))
    with (out / "frames.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, keys)
        writer.writeheader()
        writer.writerows(rows)
    report = {"settings": overrides, "chapter": args.chapter, **summarize(rows)}
    if args.sample:
        report["profile"] = profile(out, rows, report["hitch_limit_ms"])
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({k: v for k, v in report.items() if k != "per_shot"}, indent=2))


if __name__ == "__main__":
    main()
