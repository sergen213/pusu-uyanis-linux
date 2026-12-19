"""Video memory per resource with FSR upscaling and frame generation (Vulkan).

  fsr_vram.py run PUSU_GAME DATA OUT [--case NAME ...] [--settings owner.ini]
  fsr_vram.py report TRACE [--binary PUSU_GAME]

run: one private KWin per case at the case resolution, each case ALONE on the GPU (it waits until no other
pusu-game runs and marks the case invalid if one starts meanwhile). The game runs with checks/vram_trace.c
preloaded; the steady-state live set (last second that still presented frames) goes to OUT/CASE/report.json
and the per-case table to OUT/summary.txt.
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
GPU_LOG = Path("/mnt/1st4TB/Projects/openunderworld-work/pusu-gpu-runs.log")
HEAVY = "/mnt/1st4TB/Projects/openunderworld-work/heavy.sh"
FSR = {"off": {"fsr_upscale": "0", "fsr_frame_generation": "0", "render_scale": "100"},
       "up": {"fsr_upscale": "1", "fsr_frame_generation": "0", "fsr_quality": "performance"},
       "fg": {"fsr_upscale": "1", "fsr_frame_generation": "1", "fsr_quality": "performance"}}
SIZES = {"1080": (1920, 1080), "2160": (3840, 2160)}


def cases():
    for size in SIZES:
        for fsr in FSR:
            for rt in ("rt0", "rt1"):
                for vsync in ("vs0", "vs1"):
                    yield f"{size}-{fsr}-{rt}-{vsync}"


def case_settings(base, name):
    size, fsr, rt, vsync = name.split("-")[:4]
    w, h = SIZES[size]
    s = dict(base)
    s.update(width=str(w), height=str(h), fullscreen="1", display_index="-1", vsync=vsync[-1],
             ray_tracing=rt[-1], gamepad="0", **FSR[fsr])
    return s, w, h


def gpu_log(state, what, w, h, preset):
    with GPU_LOG.open("a") as log:
        log.write(f"{time.strftime('%Y-%m-%dT%H:%M:%S%z')} FgVram {state} timing {what} {w}x{h} {preset}\n")
        log.flush()
        os.fsync(log.fileno())
    if state == "start":
        subprocess.run(["sync"])


def games():
    found = {}
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            if Path(f"/proc/{pid}/comm").read_text().strip() != "pusu-game":
                continue
            found[int(pid)] = Path(f"/proc/{pid}/environ").read_bytes()
        except OSError:
            pass
    return found


def resources_ok():
    meminfo = Path("/proc/meminfo").read_text()
    available = int(re.search(r"MemAvailable:\s+(\d+)", meminfo).group(1)) * 1024
    vram = sum(int(p.read_text()) for p in Path("/sys/class/drm").glob("card*/device/mem_info_vram_used"))
    return available > 4 << 30 and vram < 20 << 30, available, vram


def other_kwins():
    found = subprocess.run(["pgrep", "-f", "kwin_wayland --virtual"], capture_output=True, text=True).stdout.split()
    return [p for p in found if int(p) != os.getpid()]


def wait_alone(quiet=30):
    """Another agent's series leaves seconds between its runs: wait for `quiet` seconds without any."""
    since = time.time()
    while True:
        ok, available, vram = resources_ok()
        busy = games() or other_kwins()
        if not ok or busy:
            since = time.time()
            print(f"waiting: games {list(games())} kwins {other_kwins()}, available {available >> 20} MiB, "
                  f"vram {vram >> 20} MiB", flush=True)
        elif time.time() - since >= quiet:
            return
        time.sleep(3)


def run_case(game, data, out, base, name, script_lines, shim, index):
    if "-" in name and name.split("-")[0] in SIZES:
        settings, w, h = case_settings(base, name)
    else:
        settings, w, h = base, int(base["width"]), int(base["height"])
    directory = out / name
    directory.mkdir(parents=True)
    (directory / "settings.ini").write_text("".join(f"{k}={v}\n" for k, v in settings.items()))
    (directory / "script.txt").write_text("\n".join(script_lines) + "\n")
    trace = directory / "trace.txt"
    socket = f"pusu-fgvram-{index}"
    kw_w, kw_h = (w, h) if settings.get("fullscreen") == "1" else (max(w + 200, 2560), max(h + 200, 1440))
    command = [HEAVY, "-m", "5G", "env", f"KWIN_SOCKET={socket}", f"KWIN_HOME={directory}/home",
               f"TMPDIR={directory}", "timeout", "-k", "10", "180", str(HERE / "private_kwin.sh"),
               str(kw_w), str(kw_h), "1", "env", f"LD_PRELOAD={shim}", f"PUSU_VRAM_TRACE={trace}", str(game), "--data", str(data), "--chapter", "2", "--settings", str(directory / "settings.ini"),
               "--live-script", str(directory / "script.txt")]
    wait_alone()
    contaminated = []
    done = threading.Event()

    def watch():
        while not done.wait(1):
            for pid, environ in games().items():
                if str(trace).encode() not in environ and pid not in contaminated:
                    contaminated.append(pid)
    watcher = threading.Thread(target=watch)
    watcher.start()
    preset = f"rt{settings.get('ray_tracing')} fsr{settings.get('fsr_upscale')} fg{settings.get('fsr_frame_generation')} " \
             f"vsync{settings.get('vsync')}"
    gpu_log("start", name, w, h, preset)
    try:
        with (directory / "game.log").open("w") as log:
            rc = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT).returncode
    finally:
        gpu_log("end", name, w, h, preset)
        done.set()
        watcher.join()
    leftovers = subprocess.run(["pgrep", "-f", f"kwin_wayland --virtual --socket {socket} "],
                               capture_output=True, text=True).stdout.split()
    result = report(trace, game)
    result.update(case=name, rc=rc, contaminated=contaminated, leftover_kwin=leftovers,
                  live_memory=re.findall(r"Live memory (\S+): (.*)", (directory / "game.log").read_text(errors="replace")))
    (directory / "report.json").write_text(json.dumps(result, indent=1) + "\n")
    return result


# ---------------------------------------------------------------- trace analysis
FORMATS = {37: "RGBA8", 44: "BGRA8", 50: "RGBA8_SRGB", 64: "A2B10G10R10", 76: "R16F", 77: "RG16F", 83: "RG16_UINT",
           97: "RGBA16F", 98: "R32_UINT", 100: "R32F", 103: "RG32F", 107: "RGBA32_UINT", 109: "RGBA32F",
           122: "B10G11R11F", 124: "D16", 126: "D32F", 129: "D24S8", 130: "D32FS8", 9: "R8", 16: "RG8",
           13: "R8_UINT", 74: "R16_UINT", 81: "R16_SFLOAT?", 70: "R16_UNORM", 99: "R32_SINT", 75: "R16_SINT",
           101: "RG32_UINT", 104: "RGB32_UINT", 110: "R64_UINT"}


def symbolize(binary, offsets):
    if not offsets or not binary:
        return {}
    text = subprocess.run(["addr2line", "-f", "-C", "-e", str(binary)] + [hex(o) for o in offsets],
                          capture_output=True, text=True).stdout.splitlines()
    return {o: text[2 * i] for i, o in enumerate(offsets)}


HELPERS = ("create_image", "create_buffer", "make_target", "upload_", "(anonymous namespace)::make_target",
           "pusu::VulkanRenderer::State::create_image", "pusu::VulkanRenderer::State::create_buffer")


def purpose(chain, names):
    """First caller in pusu-game that is not an allocation helper, with the one above it."""
    own = [names.get(o, "?") for module, o in chain if module == "pusu-game"]
    own = [re.sub(r"\(.*", "", n).replace("pusu::VulkanRenderer::State::", "") for n in own]
    useful = [n for n in own if not any(h.split("::")[-1] in n for h in HELPERS) and n != "?"]
    if any(m.startswith("libvulkan") for m, _ in chain) and not own:
        return "driver"
    return "<".join(useful[:2]) if useful else "<".join(own[:2]) or "?"


def report(trace, binary=None):
    types, allocs, names, pools, swapchains, marks = {}, {}, {}, {}, [], []
    lines = Path(trace).read_text(errors="replace").splitlines() if Path(trace).exists() else []
    events = []
    for line in lines:
        kind, _, rest = line.partition(" ")
        fields = dict(re.findall(r"(\w+)=(\S+)", rest))
        if kind == "TYPE":
            types[int(rest.split()[0])] = fields
        elif kind in ("ALLOC", "FREE", "BIND", "POOL", "POOLFREE", "POOLUSE", "MARK", "SWAPCHAIN"):
            events.append((float(rest.split()[0]), kind, fields))
        elif kind == "NAME":
            names[fields["object"]] = rest.split("name=", 1)[1]
    # steady state: last mark that still saw new presents
    mark_events = [(t, f) for t, k, f in events if k == "MARK"]
    steady = None
    for (t0, a), (t1, b) in zip(mark_events, mark_events[1:]):
        if int(b["presents"]) > int(a["presents"]) and int(b["vram_kib"]) > 0:
            steady = (t1, b)
    if steady is None:
        return {"error": "no presenting marks"}
    cutoff = steady[0]
    peak = max(int(f["vram_kib"]) for _, f in mark_events)
    for t, kind, f in events:
        if t > cutoff:
            break
        if kind == "ALLOC":
            chain = [(m, int(o, 16)) for m, o in re.findall(r"([^,+]+)\+(0x[0-9a-f]+)", f["callers"])]
            allocs[f["mem"]] = {"size": int(f["size"]), "type": int(f["type"]), "chain": chain, "binds": [], "t": t}
        elif kind == "FREE":
            allocs.pop(f["mem"], None)
        elif kind == "BIND" and f["mem"] in allocs:
            allocs[f["mem"]]["binds"].append(f)
        elif kind == "POOL":
            pools[f["pool"]] = f
        elif kind == "POOLFREE":
            pools.pop(f["pool"], None)
        elif kind == "POOLUSE" and f["pool"] in pools:
            pools[f["pool"]]["used"] = f
        elif kind == "SWAPCHAIN":
            swapchains.append(f)
    offsets = sorted({o for a in allocs.values() for m, o in a["chain"] if m == "pusu-game"} |
                     {int(o, 16) for p in pools.values() for m, o in re.findall(r"([^,+]+)\+(0x[0-9a-f]+)", p["callers"])
                      if m == "pusu-game"})
    sym = symbolize(binary, offsets)
    groups = collections.defaultdict(lambda: {"count": 0, "bytes": 0})
    device_local = 0
    for a in allocs.values():
        flags = int(types.get(a["type"], {}).get("flags", "0"), 16)
        local = bool(flags & 1)
        device_local += a["size"] if local else 0
        what = []
        for b in a["binds"][:3]:
            handle = b.get("image") or b.get("buffer")
            label = names.get(handle, "")
            if "image" in b:
                fmt = int(b["format"])
                what.append(f"{label or 'image'} {b['extent'].rsplit('x', 1)[0]} {FORMATS.get(fmt, fmt)}"
                            f"{' mips' + b['mips'] if b['mips'] != '1' else ''}{' x' + b['layers'] if b['layers'] != '1' else ''}"
                            f"{' s' + b['samples'] if b['samples'] != '1' else ''}")
            else:
                what.append(f"{label or 'buffer'} usage={b['usage']}")
        if len(a["binds"]) > 3:
            what.append(f"+{len(a['binds']) - 3} more")
        ffx = any(m == "pusu-game" and "ffx" in sym.get(o, "").lower() or "Ffx" in sym.get(o, "") or
                  "Fsr3" in sym.get(o, "") for m, o in a["chain"])
        key = (("FFX " if ffx else "") + purpose(a["chain"], sym), "; ".join(what) or "unbound",
               f"type{a['type']}({types.get(a['type'], {}).get('flags', '?')})", a["size"])
        g = groups[key]
        g["count"] += 1
        g["bytes"] += a["size"]
    pool_rows = []
    for p in pools.values():
        chain = [(m, int(o, 16)) for m, o in re.findall(r"([^,+]+)\+(0x[0-9a-f]+)", p["callers"])]
        used = p.get("used", {})
        pool_rows.append({"purpose": purpose(chain, sym), "vram_kib": int(p["vram_delta_kib"]), "max_sets": int(p["max_sets"]),
                          "sizes": p["sizes"], "used_sets": int(used.get("sets", 0)), "used": used.get("used", "")})
    rows = sorted(({"purpose": k[0], "resource": k[1], "memory": k[2], "each_mib": k[3] / 2**20, **v,
                    "mib": v["bytes"] / 2**20} for k, v in groups.items()), key=lambda r: -r["bytes"])
    pool_kib = sum(p["vram_kib"] for p in pool_rows)
    return {"steady_vram_mib": int(steady[1]["vram_kib"]) / 1024, "steady_gtt_mib": int(steady[1]["gtt_kib"]) / 1024,
            "peak_vram_mib": peak / 1024, "allocated_device_local_mib": device_local / 2**20,
            "allocated_all_mib": sum(a["size"] for a in allocs.values()) / 2**20,
            "descriptor_pools_mib": pool_kib / 1024, "pools": sorted(pool_rows, key=lambda p: -p["vram_kib"]),
            "swapchains": swapchains[-1:], "rows": rows,
            "marks": [(round(t, 1), int(f["presents"]), int(f["vram_kib"]) // 1024) for t, f in mark_events]}


def table(result, limit=25):
    out = [f"{result.get('case', '')}: steady VRAM {result['steady_vram_mib']:.0f} MiB (peak {result['peak_vram_mib']:.0f}), "
           f"GTT {result['steady_gtt_mib']:.0f}; vkAllocateMemory live {result['allocated_all_mib']:.0f} MiB "
           f"(device-local {result['allocated_device_local_mib']:.0f}); descriptor pools {result['descriptor_pools_mib']:.0f} MiB"]
    for p in result["pools"]:
        if p["vram_kib"] >= 1024:
            out.append(f"   pool {p['vram_kib'] / 1024:8.1f} MiB  max_sets={p['max_sets']} sizes={p['sizes']}  {p['purpose']}\n"
                       f"        handed out: {p['used_sets']} sets, descriptors {p['used'] or '-'}")
    for r in result["rows"][:limit]:
        out.append(f"  {r['mib']:8.1f} MiB  {r['count']:4d} x {r['each_mib']:7.2f}  {r['memory']:12s} {r['purpose'][:60]:60s} {r['resource'][:110]}")
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="mode", required=True)
    r = sub.add_parser("run")
    r.add_argument("game", type=Path)
    r.add_argument("data", type=Path)
    r.add_argument("out", type=Path)
    r.add_argument("--case", nargs="*")
    r.add_argument("--settings", type=Path, default=HERE.parent / ".work/owner-settings.ini")
    r.add_argument("--script", type=Path, help="live script for custom cases (NAME is then free-form)")
    r.add_argument("--frames", type=int, default=900)
    r.add_argument("--set", nargs="*", default=[], help="KEY=VALUE overrides of the base settings")
    p = sub.add_parser("report")
    p.add_argument("trace", type=Path)
    p.add_argument("--binary", type=Path)
    p.add_argument("--rows", type=int, default=40)
    args = parser.parse_args()
    if args.mode == "report":
        print(table(report(args.trace, args.binary), args.rows))
        return
    base = dict(line.split("=", 1) for line in args.settings.read_text().splitlines() if "=" in line)
    base.update(item.split("=", 1) for item in args.set)
    args.out.mkdir(parents=True, exist_ok=True)
    # LD_PRELOAD splits at spaces: the shim needs a path without them.
    shim = Path.home() / ".cache/pusu-fgvram/vram_trace.so"
    shim.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["cc", "-shared", "-fPIC", "-O2", str(HERE / "vram_trace.c"), "-o", str(shim), "-ldl", "-lpthread"],
                   check=True)
    names = args.case or list(cases())
    script = args.script.read_text().splitlines() if args.script else \
        [f"{args.frames // 2} memory half", f"{args.frames} memory end", f"{args.frames + 5} quit"]
    with (args.out / "summary.txt").open("a") as summary:
        for i, name in enumerate(names):
            result = run_case(args.game.resolve(), args.data.resolve(), args.out.resolve(), base, name, script,
                              shim.resolve(), i % 6)
            text = table(result) if "rows" in result else f"{name}: {result}"
            text += f"\n  rc={result['rc']} contaminated={result['contaminated']} leftover_kwin={result['leftover_kwin']}"
            print(text, flush=True)
            summary.write(text + "\n\n")
            summary.flush()


if __name__ == "__main__":
    main()
