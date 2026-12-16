"""Summarize native gameplay presents captured with PUSU_GPU_CSV=path."""
import argparse
import csv
import math


TIMES = ('frame_ms', 'gpu_main_ms', 'as_ms', 'setup_ms', 'guide_ms', 'world_ms', 'post_ms')


def summarize(path, replay, skip):
    times = {name: [] for name in TIMES}
    frames = generated = 0
    peak = None
    with open(path, newline='', encoding='utf-8') as source:
        reader = csv.DictReader(source)
        fields = reader.fieldnames or []
        required = {*TIMES, 'native', 'generated', 'replay', 'vram_mib', 'internal_width',
                    'internal_height', 'output_width', 'output_height'}
        if not required.issubset(fields):
            raise ValueError('expected a PUSU_GPU_CSV header')
        for key in fields:
            if key.startswith('cpu_') and key.endswith('_ms'):
                times[key] = []
        metadata = required | {'submission', 'generation'} | times.keys()
        features = {key: set() for key in fields if key not in metadata}
        resolutions = set()
        for row in reader:
            if None in row or None in row.values():
                raise ValueError(f'malformed row {reader.line_num}')
            if replay and row['replay'] != '1':
                continue
            if skip:
                skip -= 1
                continue
            frames += 1
            generated += int(row['generated'])
            resolutions.add('{internal_width}x{internal_height} -> {output_width}x{output_height}'.format_map(row))
            for key, values in features.items():
                values.add(row[key])
            for key, samples in times.items():
                if key in ('frame_ms', 'cpu_loop_ms') and not row[key]:  # No interval across loading or a scene change.
                    continue
                value = float(row[key])
                if not math.isfinite(value) or value < 0 or (key == 'frame_ms' and value == 0):
                    raise ValueError(f'invalid {key} on row {reader.line_num}')
                samples.append(value)
            if row['vram_mib']:
                peak = max(peak or 0, float(row['vram_mib']))
    if not frames:
        raise ValueError('no matching native frames')

    print(f'Native frames: {frames}; generated midpoints (excluded from FPS): {generated}')
    print('Internal -> output:', ', '.join(sorted(resolutions)))
    print('Features:', ' '.join(f"{k}={'/'.join(sorted(v))}" for k, v in features.items()))
    print('Peak device-local usage:', 'unavailable' if peak is None else f'{peak:.1f} MiB')
    for samples in times.values():
        samples.sort()
    intervals = times['frame_ms']
    if intervals:
        # FPS is throughput. The 1% low uses the mean time of the slowest 1% (rounded up).
        tail = intervals[-math.ceil(len(intervals) / 100):]
        print(f'Native FPS: {1000 * len(intervals) / sum(intervals):.2f} average, '
              f'{1000 * len(tail) / sum(tail):.2f} 1% low')
    else:
        print('Native FPS: unavailable (no consecutive native presents)')
    print(f'{"Timing (ms)":<14}{"count":>8}{"mean":>11}{"p50":>11}{"p95":>11}{"p99":>11}{"max":>11}')
    for key, samples in times.items():
        n = len(samples)
        if n:
            # Nearest-rank percentiles also work for short smoke captures.
            ranks = (samples[math.ceil(p * n / 100) - 1] for p in (50, 95, 99, 100))
            print(f'{key:<14}{n:8d}{sum(samples) / n:11.3f}' + ''.join(f'{v:11.3f}' for v in ranks))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('csv')
    parser.add_argument('--replay', action='store_true', help='use only the replay GPU timing window')
    parser.add_argument('--skip', type=int, default=0, help='discard N matching warm-up frames')
    args = parser.parse_args()
    if args.skip < 0:
        parser.error('--skip must not be negative')
    try:
        summarize(args.csv, args.replay, args.skip)
    except (OSError, ValueError, csv.Error) as exc:
        parser.error(str(exc))
