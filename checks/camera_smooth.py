"""Camera smoothness from PUSU_FRAME_LOG rows written under PUSU_CAMERA_DRIVE (see src/game_main.cpp).

For every run directory holding frames.csv: the turn phase (constant mouse rate) and the walk phase (forward held).
A smooth turn advances the drawn yaw by the same angle per unit of time on every presented image, so the
per-image yaw rate (step / interval) should be constant. Reported per phase:
  interval   presentation interval statistics (ms)
  rate_cv    coefficient of variation of step/interval (0 is perfectly smooth)
  still      share of images whose drawn yaw (or position) did not move at all
  step_max_over_mean  largest step relative to the mean step
  judder_deg (turn) / judder_units (walk)  RMS and max distance of the drawn value from the straight line through
             time (what the eye tracks); 1 world unit ~ 1 cm.
--fifo HZ also replays the queue times through a FIFO display at HZ (each image waits for its own refresh after
the previous one) and reports the same numbers on the modelled display times.
Usage: camera_smooth.py OUT.json RUN_DIR... [--fifo 60 144 240] [--plot DIR]
"""
import argparse
import csv
import json
import math
from pathlib import Path


def rows(path):
    with open(path, newline="") as f:
        out = []
        for r in csv.DictReader(f):
            out.append({k: (v if k == "kind" else float(v)) for k, v in r.items()})
    out.sort(key=lambda r: r["t_ms"])
    return out


def stats(values):
    n = len(values)
    if not n:
        return {}
    mean = sum(values) / n
    sd = math.sqrt(sum((v - mean) ** 2 for v in values) / n)
    ordered = sorted(values)
    return {"n": n, "mean": round(mean, 4), "sd": round(sd, 4), "cv": round(sd / mean, 4) if mean else None,
            "min": round(ordered[0], 4), "p01": round(ordered[n // 100], 4), "p99": round(ordered[min(n - 1, n * 99 // 100)], 4),
            "max": round(ordered[-1], 4)}


def line_residual(ts, values):
    n = len(ts)
    mt, mv = sum(ts) / n, sum(values) / n
    cov = sum((t - mt) * (v - mv) for t, v in zip(ts, values))
    var = sum((t - mt) ** 2 for t in ts)
    slope = cov / var if var else 0
    res = [v - (mv + slope * (t - mt)) for t, v in zip(ts, values)]
    return slope, math.sqrt(sum(r * r for r in res) / n), max(abs(r) for r in res)


def unwrap(yaws):
    out, offset = [yaws[0]], 0.0
    for a, b in zip(yaws, yaws[1:]):
        d = b - a
        offset -= 360 * round(d / 360)
        out.append(b + offset)
    return out


def fifo(times, hz):
    period = 1000.0 / hz
    shown, last = [], -1e18
    for t in times:
        slot = math.ceil(t / period) * period
        last = max(slot, last + period)
        shown.append(last)
    return shown


def analyse(rs, times, key):
    """key: 'yaw' (unwrapped degrees) or 'pos' (drawn player xy distance along the path)."""
    if key == "yaw":
        values = unwrap([r["yaw_deg"] for r in rs])
    else:
        values, total = [0.0], 0.0
        for a, b in zip(rs, rs[1:]):
            total += math.hypot(b["player_x"] - a["player_x"], b["player_y"] - a["player_y"])
            values.append(total)
    # Skip the first image of the phase: it may carry the transition.
    ts, vs = times[1:], values[1:]
    if len(ts) < 10:
        return None
    steps = [abs(b - a) for a, b in zip(vs, vs[1:])]
    intervals = [b - a for a, b in zip(ts, ts[1:])]
    rates = [s / i * 1000 for s, i in zip(steps, intervals) if i > 0]
    mean_step = sum(steps) / len(steps)
    slope, rms, worst = line_residual(ts, vs)
    # Without frame-time hitches: drop images after an interval over three times the median, and the next one
    # (input that arrived during the stall shows on it).
    median = sorted(intervals)[len(intervals) // 2]
    hitch = [i > 3 * median for i in intervals]
    steady = [s / i * 1000 for k, (s, i) in enumerate(zip(steps, intervals))
              if i > 0 and not hitch[k] and not (k and hitch[k - 1])]
    return {"interval_ms": stats(intervals), "rate_per_s": stats(rates),
            "rate_cv": stats(rates).get("cv"),
            "hitches": sum(hitch), "rate_cv_steady": stats(steady).get("cv"),
            "still": round(sum(1 for s in steps if s < 1e-6) / len(steps), 4),
            "step_max_over_mean": round(max(steps) / mean_step, 3) if mean_step else None,
            "line_rate_per_s": round(slope * 1000, 3),
            "judder_rms": round(rms, 4), "judder_max": round(worst, 4),
            "series": {"t": ts, "v": vs}}


def run(directory, fifo_rates):
    rs = rows(directory / "frames.csv")
    result = {"run": directory.name, "images": len(rs),
              "generated": sum(1 for r in rs if r["kind"] == "generated")}
    natives = [r for r in rs if r["kind"] == "native" and r["phase"] > 0]
    if natives:
        ticks = [r["ticks"] for r in natives]
        result["native_ticks_per_frame"] = {str(k): ticks.count(k) for k in sorted(set(ticks))}
    for phase, name, key in ((1, "turn", "yaw"), (2, "walk", "pos")):
        sel = [r for r in rs if r["phase"] == phase]
        if key == "pos":
            # Keep the stretch from the first movement until the player stops (a wall) for 5 images.
            moved = [math.hypot(b["player_x"] - a["player_x"], b["player_y"] - a["player_y"]) > 1e-6
                     for a, b in zip(sel, sel[1:])]
            start = next((i for i, m in enumerate(moved) if m), len(moved))
            end, run_still = len(sel), 0
            for i in range(start, len(moved)):
                run_still = 0 if moved[i] else run_still + 1
                if run_still == 5:
                    end = i - 3
                    break
            sel = sel[start:end]
            # The first ~110 ms accelerate; judge the steady walk.
            sel = [r for r in sel if r["t_ms"] >= sel[0]["t_ms"] + 300] if sel else sel
            result["walk_ms"] = round(sel[-1]["t_ms"] - sel[0]["t_ms"]) if len(sel) > 1 else 0
        if len(sel) < 12:
            continue
        times = [r["t_ms"] for r in sel]
        entry = {"queued": analyse(sel, times, key)}
        if key == "yaw":
            # Content: each native image's yaw step against the game time it advanced (its own loop interval).
            # Zero when every frame shows the turn for exactly the time it covers; independent of present timing.
            nat = [r for r in sel if r["kind"] == "native"]
            yaws = unwrap([r["yaw_deg"] for r in nat])
            rates = [abs(b - a) / r["elapsed_ms"] * 1000 for a, b, r in zip(yaws, yaws[1:], nat[1:]) if r["elapsed_ms"] > 0]
            entry["content_rate_cv"] = stats(rates).get("cv")
        for hz in fifo_rates:
            entry[f"fifo{hz}"] = analyse(sel, fifo(times, hz), key)
        result[name] = entry
    return result


def plot(results, directory, stairs):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    directory.mkdir(parents=True, exist_ok=True)
    # Drawn yaw against time over 250 ms of the turn, with the constant-rate line the mouse asked for.
    chosen = [r for name in stairs for r in results if r["run"] == name and r.get("turn")]
    if chosen:
        fig, axes = plt.subplots(1, len(chosen), figsize=(3.4 * len(chosen), 3.2), squeeze=False, sharey=True)
        for ax, r in zip(axes[0], chosen):
            s = r["turn"]["queued"]["series"]
            t0, v0 = s["t"][40], s["v"][40]
            pts = [(t - t0, v - v0) for t, v in zip(s["t"], s["v"]) if 0 <= t - t0 <= 250]
            rate = r["turn"]["queued"]["line_rate_per_s"] / 1000
            ax.plot([0, 250], [0, rate * 250], color="0.6", lw=1, label="smooth")
            ax.step([p[0] for p in pts], [p[1] for p in pts], where="post", lw=1.2, label="drawn")
            ax.plot([p[0] for p in pts], [p[1] for p in pts], ".", ms=3)
            ax.set_title(f"{r['run']}\n{len(pts)} images in 250 ms", fontsize=8)
            ax.set_xlabel("ms")
        axes[0][0].set_ylabel("yaw change (deg)")
        axes[0][0].legend(fontsize=7)
        fig.tight_layout()
        fig.savefig(directory / "turn-staircase.png", dpi=90)
        plt.close(fig)
    for phase, unit in (("turn", "deg/s"), ("walk", "units/s")):
        runs = [r for r in results if phase in r and r[phase]["queued"]]
        if not runs:
            continue
        fig, axes = plt.subplots(len(runs), 1, figsize=(12, 2.2 * len(runs)), squeeze=False)
        for ax, r in zip(axes[:, 0], runs):
            s = r[phase]["queued"]["series"]
            t0 = s["t"][0]
            t = [(x - t0) for x in s["t"]][:400]
            v = s["v"][:400]
            rate = [(b - a) / (tb - ta) * 1000 if tb > ta else 0 for a, b, ta, tb in zip(v, v[1:], t, t[1:])]
            ax.step(t[1:], rate, where="pre", lw=.8)
            ax.set_ylabel(unit)
            ax.set_title(f"{r['run']}  {phase}: rate cv {r[phase]['queued']['rate_cv']}  "
                         f"still {r[phase]['queued']['still']}  judder rms {r[phase]['queued']['judder_rms']}", fontsize=8)
        axes[-1, 0].set_xlabel("ms since phase start (first 400 images)")
        fig.tight_layout()
        fig.savefig(directory / f"{phase}-rate.png", dpi=90)
        plt.close(fig)
    # Summary bars.
    fig, ax = plt.subplots(figsize=(12, 4))
    names = [r["run"] for r in results]
    for i, phase in enumerate(("turn", "walk")):
        cv = [(r.get(phase) or {}).get("queued", {}) or {} for r in results]
        ax.bar([x + i * .4 for x in range(len(names))], [c.get("rate_cv") or 0 for c in cv], width=.4, label=f"{phase} rate cv")
    ax.set_xticks([x + .2 for x in range(len(names))], names, rotation=60, ha="right", fontsize=7)
    ax.legend()
    fig.tight_layout()
    fig.savefig(directory / "summary-cv.png", dpi=90)
    plt.close(fig)


def compare_plots(before, after, directory):
    """Before/after per run name: yaw rate per presented image and the summary of turn variation."""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    directory.mkdir(parents=True, exist_ok=True)
    pairs = [(b, a) for b in before for a in after if a["run"] == b["run"] and b.get("turn") and a.get("turn")]
    cols = 3
    rows = (len(pairs) + cols - 1) // cols
    fig, axes = plt.subplots(rows, cols, figsize=(15, 2.3 * rows), squeeze=False)
    for ax, (b, a) in zip(axes.flat, pairs):
        for r, color, label in ((b, "tab:red", "before"), (a, "tab:blue", "after")):
            s = r["turn"]["queued"]["series"]
            t0 = s["t"][20]
            pts = [(t - t0, v) for t, v in zip(s["t"], s["v"]) if 0 <= t - t0 <= 400]
            rate = [abs(q[1] - p[1]) / (q[0] - p[0]) * 1000 for p, q in zip(pts, pts[1:]) if q[0] > p[0]]
            ax.step([q[0] for q in pts[1:len(rate) + 1]], rate, where="pre", lw=.8, color=color,
                    label=f"{label}: cv {r['turn']['queued']['rate_cv_steady']}")
        ax.axhline(96.7, color="0.5", lw=.6)
        ax.set_ylim(0, 400)
        ax.set_title(b["run"], fontsize=8)
        ax.legend(fontsize=6, loc="upper right")
    for ax in list(axes.flat)[len(pairs):]:
        ax.axis("off")
    fig.suptitle("Drawn yaw rate per presented image (deg/s) during a constant 97 deg/s mouse turn, 400 ms", fontsize=10)
    fig.tight_layout()
    fig.savefig(directory / "before-after-rate.png", dpi=80)
    plt.close(fig)
    fig, ax = plt.subplots(figsize=(14, 4.5))
    names = [b["run"] for b, _ in pairs]
    x = range(len(names))
    ax.bar([i - .2 for i in x], [b["turn"]["queued"]["rate_cv_steady"] for b, _ in pairs], .4, color="tab:red", label="before")
    ax.bar([i + .2 for i in x], [a["turn"]["queued"]["rate_cv_steady"] for _, a in pairs], .4, color="tab:blue", label="after")
    ax.set_xticks(list(x), names, rotation=60, ha="right", fontsize=7)
    ax.set_ylabel("yaw-rate variation (CV, 0 = smooth)")
    ax.legend()
    fig.tight_layout()
    fig.savefig(directory / "before-after-cv.png", dpi=90)
    plt.close(fig)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("output", type=Path)
    parser.add_argument("runs", type=Path, nargs="+")
    parser.add_argument("--fifo", type=int, nargs="*", default=[])
    parser.add_argument("--plot", type=Path)
    parser.add_argument("--stairs", nargs="*", default=[], help="runs for the 250 ms drawn-yaw plot")
    parser.add_argument("--against", type=Path, help="directory holding the same run names before a change")
    args = parser.parse_args()
    results = [run(d, args.fifo) for d in args.runs if (d / "frames.csv").exists()]
    if args.plot:
        plot(results, args.plot, args.stairs)
        if args.against:
            before = [run(args.against / d.name, args.fifo) for d in args.runs if (args.against / d.name / "frames.csv").exists()]
            compare_plots(before, results, args.plot)
    for r in results:
        for phase in ("turn", "walk"):
            for entry in (r.get(phase) or {}).values():
                if isinstance(entry, dict):
                    entry.pop("series", None)
    args.output.write_text(json.dumps(results, indent=1) + "\n")
    for r in results:
        line = [r["run"], f"gen={r['generated']}"]
        for phase in ("turn", "walk"):
            for mode, e in (r.get(phase) or {}).items():
                if isinstance(e, dict):
                    line.append(f"{phase}/{mode}: int {e['interval_ms']['mean']:.2f}ms cv {e['interval_ms']['cv']} "
                                f"rate_cv {e['rate_cv']} still {e['still']} max/mean {e['step_max_over_mean']} "
                                f"judder {e['judder_rms']}/{e['judder_max']}")
        print(" | ".join(line))
