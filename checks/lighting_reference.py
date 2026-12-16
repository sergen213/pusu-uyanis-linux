"""Compare a native Vulkan Quality frame with progressive Reference lighting on one frozen game frame."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

import numpy as np
from PIL import Image

from ray_ao import build_probe


PROBE = r"""
        static unsigned reference_frames{};
        if (scene.level && ++reference_frames < 120) continue;
        if (scene.level && reference_frames == 120) {
            auto* vk = renderer.vulkan();
            if (!vk || !settings.ray_tracing || !renderer.hardware().hardware_ray_tracing)
                throw std::runtime_error("Reference capture requires Vulkan hardware ray queries");
            auto options = original_options;
            options.motion_blur = false;
            renderer.apply_original_options(options);
            auto cfg = settings;
            cfg.rt_debug = 20;
            renderer.apply_settings(cfg);
            std::cerr << "Reference gpu " << renderer.hardware().renderer << '\n'
                      << "Reference driver " << renderer.hardware().version << '\n'
                      << "Reference tick " << scene.tick_milliseconds << '\n'
                      << "Reference extent " << drawable_width << ' ' << drawable_height << '\n'
                      << "Reference camera";
            std::cerr.precision(9);
            for (float v : scene.camera.frame0) std::cerr << ' ' << v;
            std::cerr << '\n';

            // The final post pass stores log RGB in the readback target, after all scene blending.
            std::array<double, 256> linear{};
            for (unsigned i = 0; i < linear.size(); ++i) linear[i] = (std::exp2(8.0*i/255.0)-1.0)/16.0;
            const auto pixels = std::size_t(drawable_width)*drawable_height;
            std::vector<std::uint8_t> rgba(4*pixels);
            std::vector<double> sum(3*pixels);
            std::uint64_t saturated{};
            constexpr unsigned samples = @SAMPLES@u;
            // Frame zero is the comparison only. Never lend its radiance to the reference.
            for (unsigned n = 0; n <= samples; ++n) {
                if (n == 1) {
                    cfg.rt_quality = 5;
                    cfg.rt_samples = 1;
                    renderer.apply_settings(cfg);
                    std::fill(sum.begin(), sum.end(), 0.0);
                    saturated = 0;
                }
                pusu::service_loading_events();
                renderer.render(scene, {});
                int w{}, h{};
                vk->scene_size(w, h);
                if (!vk->frame_ready() || w != drawable_width || h != drawable_height)
                    throw std::runtime_error("Reference capture requires a complete native frame");
                vk->readback(rgba, std::size_t(w)*4);
                if (!renderer.present()) throw std::runtime_error("Reference presentation failed");
                for (std::size_t i = 0; i < pixels; ++i) {
                    for (unsigned c = 0; c < 3; ++c) {
                        const auto code = rgba[4*i+c];
                        sum[3*i+c] += linear[code];
                        saturated += code == 255;
                    }
                }
                if (n && (n & (n-1)) && n != samples) continue;
                auto path = std::filesystem::path(std::getenv("TMPDIR"))/(std::to_string(n)+".sum");
                auto* file = std::fopen(path.c_str(), "wb");
                if (!file) throw std::runtime_error("Cannot open reference checkpoint");
                const auto written = std::fwrite(sum.data(), sizeof(double), sum.size(), file);
                if (std::fclose(file) || written != sum.size()) throw std::runtime_error("Short reference write");
                std::cerr << "Reference saturated_" << n << ' ' << saturated << '\n';
            }
            break;
        }
"""


def preview(rgb, path):
    # Same fixed display transform on both images, never applied inside the sum.
    c = rgb / (1 + rgb)
    srgb = np.where(c <= 0.0031308, 12.92 * c, 1.055 * c ** (1 / 2.4) - 0.055)
    Image.fromarray(np.rint(255 * srgb).astype(np.uint8)).save(path)


def compare(scratch, out, samples, chapter):
    log = out / 'game.log'
    state = dict(line[10:].split(' ', 1) for line in log.read_text(errors='replace').splitlines()
                 if line.startswith('Reference '))
    if f'saturated_{samples}' not in state:
        raise RuntimeError(f'Incomplete reference capture: {log}')
    width, height = map(int, state['extent'].split())

    def checkpoint(n):
        return np.fromfile(scratch / f'{n}.sum', dtype=np.float64).reshape(height, width, 3)

    convergence = []
    first = total = checkpoint(1)
    n = 2
    while n <= samples:
        # Compare disjoint, equal-length batches, not a prefix against itself.
        doubled = checkpoint(n)
        delta = (doubled - 2 * total) / (n // 2)
        convergence.append({'samples': n, 'split_rmse': float(np.sqrt(np.mean(delta ** 2)))})
        total = doubled
        n *= 2
    if n // 2 != samples:
        total = checkpoint(samples)
    reference = total / samples
    if not reference.any():
        raise RuntimeError(f'Black reference frame: {log}')
    if samples > 1 and np.allclose(reference, first, rtol=0, atol=1e-12):
        raise RuntimeError('No reference variation: check sample phase and ray-query transport')
    realtime = checkpoint(0)
    error = realtime - reference
    for name, rgb in [('realtime', realtime), ('reference', reference)]:
        np.save(out / f'{name}.npy', rgb.astype(np.float32))
        preview(rgb, out / f'{name}.png')
    preview(np.abs(error), out / 'absolute-error.png')
    return {'gpu': state['gpu'], 'driver': state['driver'], 'chapter': chapter,
            'tick_ms': int(state['tick']), 'camera_frame0': list(map(float, state['camera'].split())),
            'native_size': [width, height], 'reference_samples': samples,
            'realtime_saturated_fraction': int(state['saturated_0']) / realtime.size,
            'reference_saturated_fraction': int(state[f'saturated_{samples}']) / (samples * reference.size),
            'linear_rgb_rmse': float(np.sqrt(np.mean(error ** 2))),
            'linear_rgb_mae': float(np.mean(np.abs(error))),
            'realtime_minus_reference_rgb_mean': error.mean(axis=(0, 1)).tolist(),
            'convergence': convergence}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--data', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--samples', type=int, default=64)
    parser.add_argument('--chapter', default='2')
    args = parser.parse_args()
    if not 1 <= args.samples < 2**32 - 1:
        parser.error('--samples must be positive and leave room for the comparison frame in uint32')
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True)
    settings = out / 'settings.ini'
    settings.write_text('lighting_preset=quality\nwidth=640\nheight=480\nvsync=0\nmsaa=0\ngamepad=0\n'
                        'render_scale=100\nfsr_upscale=0\nfsr_frame_generation=0\ntemporal_upscale=0\n'
                        'ray_ao_filter=0\nray_gi_filter=0\nhdr_tonemapping=1\nauto_exposure=0\n'
                        'bloom=0\ngamma=1\nexposure_ev=0\nvirtual_light_enabled=0\n')
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        scratch = Path(tmp)
        source = PROBE.replace('@SAMPLES@', str(args.samples))
        binary = build_probe(args.build.resolve(), scratch, source, fixed_step=True)
        env = dict(os.environ, TMPDIR=tmp, XDG_DATA_HOME=tmp, XDG_CONFIG_HOME=tmp,
                   XDG_CACHE_HOME=tmp, SDL_AUDIODRIVER='dummy')
        with (out / 'game.log').open('w') as log:
            subprocess.run([binary, '--data', args.data.resolve(), '--chapter', args.chapter,
                            '--settings', settings], env=env, stdout=log, stderr=subprocess.STDOUT,
                           check=True, timeout=300 + 30 * args.samples)
        report = json.dumps(compare(scratch, out, args.samples, args.chapter), indent=2)
    (out / 'report.json').write_text(report + '\n')
    print(report)
