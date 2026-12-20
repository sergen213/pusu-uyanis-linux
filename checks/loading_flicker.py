#!/usr/bin/env python3
"""Loading-screen flicker check: the loading picture must reach the display at a steady rate.

A synchronous load used to present its picture only at progress steps and then block for seconds.
On an adaptive-sync display (KWin enables VRR for fullscreen windows) the refresh then falls far below
the panel's range and the still picture flickers in brightness. This starts a chapter in a private
virtual KWin, records every loading presentation (PUSU_LOADING_LOG: "present loading" for each
progress step, "present hold" for each re-presentation of the held picture), and counts flicker
frames: gaps between consecutive presentations of the loading picture longer than --limit
milliseconds, from the first loading presentation to the last one before the first game frame.
Vulkan is measured by the compositor's own presentation times (wp_presentation feedback, from the
game's Wayland protocol log), OpenGL by its presentation calls.

Usage: loading_flicker.py GAME DATA [--renderer vulkan|opengl] [--chapter 1] [--limit MS] [--trace FILE]
The default limit is 1/48 s, the lower end of common adaptive-sync ranges.
Needs a GPU and kwin_wayland; ctest runs it only with PUSU_GPU_CHECKS=1.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MARKER = re.compile(r'\s*([\d.]+) present loading\b')     # each progress step, logged before it is drawn
SHOWN = re.compile(r'\s*([\d.]+) shown id=\d+')            # display time (VK_KHR_present_wait), when traced
CALL = re.compile(r'\s*([\d.]+) present (direct|paced|hold|gl)\b')  # each image handed to the display


PRESENTED = re.compile(r'wp_presentation_feedback#\d+\.presented\((\d+), (\d+), (\d+),')
ORIGIN = re.compile(r'\s*[\d.]+ trace origin monotonic=([\d.]+) s')


def presented_times(trace, wayland):
    """Compositor presentation times (ms on the trace clock) from a WAYLAND_DEBUG=client log, or []."""
    origin = next((float(m.group(1)) for m in map(ORIGIN.match, trace.splitlines()) if m), None)
    if origin is None: return []
    times = [(((int(m.group(1)) << 32) + int(m.group(2)) + int(m.group(3)) / 1e9) - origin) * 1000
             for m in PRESENTED.finditer(wayland)]
    # The window's first image is its mapping (--chapter loads before any menu frame): not a refresh.
    return times[1:]


def loading_presents(trace, wayland=''):
    """Times of presentations while the first load's picture is up, or None if the load did not finish.
    Measured by the compositor's presentation times when logged, else by display times when traced,
    else by every presentation call, else (older builds) by the progress steps."""
    lines = trace.splitlines()
    shown = presented_times(trace, wayland)
    if shown:
        start = next((float(m.group(1)) for m in map(MARKER.match, lines) if m), None)
        ended, end = False, None
        for line in lines:
            if re.match(r'\s*[\d.]+ load_level end', line): ended = True
            elif ended and re.match(r'\s*[\d.]+ frame ', line): end = float(line.split()[0]); break
        if start is None or end is None: return None
        # From the first loading picture's display to the last display queued before the first game frame.
        first = next((t for t in shown if t >= start), None)
        return [t for t in shown if first is not None and first <= t <= end]
    REAL = SHOWN if any(SHOWN.match(line) for line in lines) else CALL
    real = any(REAL.match(line) for line in lines)
    times, started, ended = [], False, False
    for line in lines:
        marker = MARKER.match(line)
        started = started or bool(marker)
        if not started: continue
        m = REAL.match(line) if real else marker
        if m: times.append(float(m.group(1)))
        if re.match(r'\s*[\d.]+ load_level end', line): ended = True
        elif ended and re.match(r'\s*[\d.]+ frame ', line):
            # The frame line follows the first game frame's own present call (its display comes later).
            return times[:-1] if real and REAL is CALL else times
    return None


def run(game, data, renderer, chapter, root):
    settings = root / 'settings.ini'
    settings.write_text(f'renderer={renderer}\nwidth=1280\nheight=720\nfullscreen=1\nvsync=1\nray_tracing=0\nmsaa=0\n')
    trace = root / 'trace.log'
    log = os.environ.get('PUSU_GPU_RUN_LOG')
    sock = os.environ.get('LOADING_FLICKER_SOCKET') or f'pusu-loading-flicker-{os.getpid()}'
    if log:
        with open(log, 'a') as f: f.write(f'{time.strftime("%Y-%m-%dT%H:%M:%S%z")} loading_flicker start {renderer} chapter {chapter} socket {sock}\n'); f.flush(); os.fsync(f.fileno())
    wayland = root / 'wayland.log'
    env = dict(os.environ, KWIN_SOCKET=sock, KWIN_HOME=str(root / 'kwin'), TMPDIR=str(root), PUSU_LOADING_LOG=str(trace),
               PUSU_WAYLAND_LOG=str(wayland))
    kwin = Path(__file__).resolve().parent / 'private_kwin.sh'
    # Vulkan: the game's Wayland protocol log carries the compositor's presentation times (its stderr
    # goes there too; a pipe would fill and stall it).
    wrap = ['env', 'WAYLAND_DEBUG=client', 'sh', '-c', 'exec "$0" "$@" 2>"$PUSU_WAYLAND_LOG"'] if renderer == 'vulkan' else []
    proc = subprocess.Popen(['bash', str(kwin), '1280', '720', '1', *wrap, str(game), '--data', str(data), '--settings', str(settings),
                             '--chapter', chapter], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                            start_new_session=True)
    result = None
    try:
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline and proc.poll() is None:
            if trace.exists():
                result = loading_presents(trace.read_text(errors='replace'))
                if result is not None: break
            time.sleep(0.5)
    finally:
        try: os.killpg(proc.pid, 15)
        except ProcessLookupError: pass
        try: output = proc.communicate(timeout=30)[0]
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, 9); output = proc.communicate()[0]
        if log:
            with open(log, 'a') as f: f.write(f'{time.strftime("%Y-%m-%dT%H:%M:%S%z")} loading_flicker end {renderer} chapter {chapter}\n'); f.flush(); os.fsync(f.fileno())
    if result is not None and wayland.exists():
        result = loading_presents(trace.read_text(errors='replace'), wayland.read_text(errors='replace'))
    if result is None:
        print(output[-4000:])
        if wayland.exists(): print(wayland.read_text(errors='replace')[-4000:])
        raise SystemExit('the chapter load did not finish')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=Path)
    parser.add_argument('data', type=Path)
    parser.add_argument('--renderer', choices=('vulkan', 'opengl'), default='vulkan')
    parser.add_argument('--chapter', default='1')
    parser.add_argument('--limit', type=float, default=1000 / 48)
    parser.add_argument('--trace', type=Path, help='keep the loading trace here')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='pusu-loading-flicker-') as tmp:
        times = run(args.game.resolve(), args.data.resolve(), args.renderer, args.chapter, Path(tmp))
        if args.trace:
            args.trace.write_bytes((Path(tmp) / 'trace.log').read_bytes())
            if (Path(tmp) / 'wayland.log').exists(): args.trace.with_suffix('.wayland').write_bytes((Path(tmp) / 'wayland.log').read_bytes())
    gaps = [b - a for a, b in zip(times, times[1:])]
    flicker = [round(g) for g in gaps if g > args.limit]
    print(f'{args.renderer} chapter {args.chapter}: {len(times)} loading presentations over {times[-1] - times[0]:.0f} ms, '
          f'longest gap {max(gaps, default=0):.1f} ms, {len(flicker)} flicker frames (gaps > {args.limit:.1f} ms): {flicker}')
    if len(times) < 2: sys.exit('no loading presentations recorded')
    sys.exit(1 if flicker else 0)
