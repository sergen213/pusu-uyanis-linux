#!/usr/bin/env python3
"""Gameplay flicker check: with the frame-rate cap ("Kare sınırı") the picture reaches the display at a
steady rate.

With adaptive sync (KWin enables VRR for fullscreen windows) the panel shows each image until the next
one, and a frame rate swinging across its floor (48 Hz on common panels) flickers in brightness - the
Mahzen Kayit_3 lamp at the owner's 4K settings ran at ~47 fps. A steady cap fixes it (the driver's own
frame multiplication handles a steady rate below the floor). This plays in a private virtual KWin set to
a 160 Hz mode with ray-tracing settings heavy enough to render near 48 fps uncapped, sets
frame_rate_cap (default 40), stands still for --seconds and requires the intervals between
presentations to average the cap's period (within 2 %), with a standard deviation of at most --sd ms
(display times step in whole refreshes, 6.25 ms at 160 Hz) and at most one longer than the period +
--late ms (a single hitch is not a flicker). Measured by the compositor's own presentation times
(wp_presentation feedback in the game's Wayland protocol log), as loading_flicker.py does: the game's
present-wait waiter ("shown" in PUSU_LOADING_LOG) wakes up to ~12 ms late under load and reported
off-grid intervals the display never had. Without that log: "shown", else presentation calls, else
PUSU_FRAME_LOG.
--cap 0 measures the uncapped game (the control: it fails).

Usage: play_flicker.py GAME DATA [--save FILE.psv | --chapter N] [--cap 40] [--set KEY=VALUE]
Needs a GPU and kwin_wayland; ctest runs it only with PUSU_GPU_CHECKS=1.
"""
import argparse
import csv
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SHOWN = re.compile(r'\s*([\d.]+) shown\b')
PRESENTED = re.compile(r'wp_presentation_feedback#\d+\.presented\((\d+), (\d+), (\d+),')
ORIGIN = re.compile(r'\s*[\d.]+ trace origin monotonic=([\d.]+) s')
REAL = re.compile(r'\s*([\d.]+) present (direct|paced|hold)\b.*result=(0|1000001003)\b')
# The owner's ray-traced settings (scene at 67 %), heavier (Quality, 10 samples, no FSR) so 1080p renders
# near 48-55 fps uncapped.
HEAVY = {'renderer': 'vulkan', 'fullscreen': '1', 'vsync': '1', 'msaa': '0', 'anisotropy': '16', 'gamma': '1', 'bloom': '1',
         'ray_tracing': '1', 'ray_shadows': '1', 'ray_reflections': '1', 'ray_ao': '1', 'ray_gi': '1', 'ray_gi_filter': '1',
         'ray_contacts': '1', 'ray_area_lights': '1', 'ray_ao_filter': '1', 'ray_caster_shadows': '1', 'ray_dynamic_lights': '1',
         'lighting_bounce': '1', 'rt_quality': '3', 'rt_samples': '10', 'hdr_tonemapping': '1', 'virtual_light_enabled': '1',
         'render_scale': '67', 'fsr_upscale': '0', 'fsr_frame_generation': '0', 'temporal_upscale': '0', 'enhanced_ui': '0'}


def run(args, root):
    settings = dict(HEAVY, width=str(args.width), height=str(args.height))
    if args.cap: settings['frame_rate_cap'] = str(args.cap)
    for item in args.set:
        key, _, value = item.partition('=')
        settings[key] = value
    (root / 'settings.ini').write_text(''.join(f'{k}={v}\n' for k, v in settings.items()))
    kwin_home = root / 'kwin'
    (kwin_home / 'data' / 'pusu' / 'save').mkdir(parents=True)
    script = root / 'script.txt'
    if args.save:
        shutil.copy2(args.save, kwin_home / 'data' / 'pusu' / 'save' / args.save.name)
        script.write_text('60 press oyuna_devam\n')
    else:
        script.write_text('')
    trace, frames, wayland = root / 'trace.log', root / 'frames.csv', root / 'wayland.log'
    log = os.environ.get('PUSU_GPU_RUN_LOG')
    sock = f'pusu-play-flicker-{os.getpid()}'
    if log:
        with open(log, 'a') as f: f.write(f'{time.strftime("%Y-%m-%dT%H:%M:%S%z")} play_flicker start cap {args.cap} socket {sock}\n'); f.flush(); os.fsync(f.fileno())
    # No input for --seconds once the player is controllable, then quit (PUSU_CAMERA_DRIVE turn phase).
    env = dict(os.environ, KWIN_SOCKET=sock, KWIN_HOME=str(kwin_home), TMPDIR=str(root), PUSU_LOADING_LOG=str(trace),
               PUSU_FRAME_LOG=str(frames), PUSU_SCRIPT_STEP='0', PUSU_CAMERA_DRIVE=f'yaw=0 turn={args.seconds + 2} walk=0 settle=150',
               PUSU_WAYLAND_LOG=str(wayland))
    # Switch the virtual output to the custom mode; KWin may still be settling, so retry until it is current.
    mode = (f'K() {{ env -u DBUS_SESSION_BUS_ADDRESS KSCREEN_BACKEND_INPROCESS=1 KSCREEN_BACKEND=KWayland timeout 20 kscreen-doctor "$@" '
            f'2>/dev/null; }}; for i in 1 2 3 4 5; do K output.Virtual-0.addCustomMode.{args.width}.{args.height}.{args.hz * 1000}.full >/dev/null; '
            f'K output.Virtual-0.mode.{args.width}x{args.height}@{args.hz} >/dev/null; sleep 1; '
            f'modes=$(K -o | sed "s/\\x1b\\[[0-9;]*m//g" | grep -o "Modes:.*"); '
            f'echo "$modes" | grep -q "{args.width}x{args.height}@{args.hz - 1}[.0-9]*\\*\\|{args.width}x{args.height}@{args.hz}[.0-9]*\\*" && break; done; '
            f'echo "virtual output: $modes"; exec "$@"')
    # The game's Wayland protocol log carries the compositor's presentation times (its stderr goes there too).
    command = ['env', 'WAYLAND_DEBUG=client', 'sh', '-c', 'exec "$0" "$@" 2>"$PUSU_WAYLAND_LOG"',
               str(args.game), '--data', str(args.data), '--settings', str(root / 'settings.ini'), '--live-script', str(script)]
    if not args.save: command += ['--chapter', args.chapter]
    kwin = Path(__file__).resolve().parent / 'private_kwin.sh'
    proc = subprocess.Popen(['bash', str(kwin), str(args.width), str(args.height), '1', 'bash', '-c', mode, 'mode'] + command,
                            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
    try: output = proc.communicate(timeout=170)[0]
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, 9); output = proc.communicate()[0]
    finally:
        try: os.killpg(proc.pid, 9)
        except ProcessLookupError: pass
        if log:
            with open(log, 'a') as f: f.write(f'{time.strftime("%Y-%m-%dT%H:%M:%S%z")} play_flicker end socket {sock}\n'); f.flush(); os.fsync(f.fileno())
    return output, trace, frames, wayland

def presents(trace, frames, wayland, seconds):
    """Presentation times (ms) over the last `seconds` of the still phase, and their source."""
    times, source = [], ''
    if trace.exists():
        lines = trace.read_text(errors='replace').splitlines()
        origin = next((float(m.group(1)) for m in map(ORIGIN.match, lines) if m), None)
        if origin is not None and wayland.exists():
            times = [(((int(m.group(1)) << 32) + int(m.group(2)) + int(m.group(3)) / 1e9) - origin) * 1000
                     for m in PRESENTED.finditer(wayland.read_text(errors='replace'))]
            source = 'compositor presentation times'
        if not times: times, source = [float(m.group(1)) for m in map(SHOWN.match, lines) if m], 'display times'
        if not times: times, source = [float(m.group(1)) for m in map(REAL.match, lines) if m], 'present calls'
    if not times and frames.exists():  # older builds: one row per presented image
        rows = [r for r in csv.DictReader(frames.open()) if r['phase'] == '1']
        times, source = sorted(float(r['t_ms']) for r in rows), 'frame log'
    if not times: return [], source
    end = times[-1]
    return [t for t in times if t >= end - seconds * 1000], source


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=Path)
    parser.add_argument('data', type=Path)
    parser.add_argument('--save', type=Path, help='a checkpoint to load (copied), e.g. the Mahzen Kayit_3 save surlar_4_2.psv')
    parser.add_argument('--chapter', default='4', help='without --save: start this chapter (4 = Mahzen)')
    parser.add_argument('--cap', type=int, default=40, help='frame_rate_cap to test; 0 = uncapped (control)')
    parser.add_argument('--width', type=int, default=1920)
    parser.add_argument('--height', type=int, default=1080)
    parser.add_argument('--hz', type=int, default=160, help='virtual display refresh')
    parser.add_argument('--seconds', type=float, default=6)
    parser.add_argument('--sd', type=float, default=3.0, help='largest standard deviation of the intervals (ms)')
    parser.add_argument('--late', type=float, default=8.0, help='largest excess of one interval over the period (ms)')
    parser.add_argument('--set', action='append', default=[], metavar='KEY=VALUE')
    parser.add_argument('--keep', type=Path, help='copy trace.log, frames.csv and wayland.log here')
    args = parser.parse_args()
    args.game, args.data = args.game.resolve(), args.data.resolve()
    with tempfile.TemporaryDirectory(prefix='pusu-play-flicker-') as tmp:
        output, trace, frames, wayland = run(args, Path(tmp))
        times, source = presents(trace, frames, wayland, args.seconds)
        if args.keep:
            args.keep.mkdir(parents=True, exist_ok=True)
            for f in (trace, frames, wayland):
                if f.exists(): shutil.copy2(f, args.keep / f.name)
    if len(times) < 10:
        print(output[-4000:])
        sys.exit('no gameplay presentations recorded')
    mode_line = next((line for line in output.splitlines() if line.startswith('virtual output:')), 'virtual output: unknown')
    print(mode_line[:300])
    if not re.search(rf'{args.width}x{args.height}@({args.hz - 1}\.\d+|{args.hz}(\.\d+)?)\*', mode_line):
        sys.exit(f'the virtual display did not switch to {args.hz} Hz')
    gaps = [b - a for a, b in zip(times, times[1:])]
    mean, sd = statistics.mean(gaps), statistics.pstdev(gaps)
    period = 1000 / args.cap if args.cap else 1000 / 48
    worst = max(abs(g - period) for g in gaps)
    late = [round(g, 1) for g in gaps if g > period + args.late]
    ok = abs(mean - period) <= 0.02 * period and sd <= args.sd and len(late) <= 1
    print(f'cap {args.cap or "off"} ({source}): {len(times)} presentations in {args.seconds:.0f} s, interval mean {mean:.2f} ms '
          f'(target {period:.2f}), sd {sd:.2f} ms, max deviation {worst:.2f} ms, longest {max(gaps):.1f} ms, '
          f'{len(late)} late: {late[:10]} -> {"PASS" if ok else "FAIL"}')
    sys.exit(0 if ok else 1)
