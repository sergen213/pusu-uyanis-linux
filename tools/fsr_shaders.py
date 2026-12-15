"""Build the Vulkan FSR 3.1.6 permutations used by Pusu, directly from AMD HLSL."""
from pathlib import Path
import json
import struct
import subprocess
import sys
import tempfile

SDK = Path(__file__).resolve().parents[1] / 'third_party/fidelityfx'
UP = SDK / 'upscalers/fsr3'
FG = SDK / 'framegeneration/fsr3'
# Order follows each SDK component's public pass enum.
UP_PASSES = 'prepare_inputs luma_pyramid shading_change_pyramid shading_change prepare_reactivity luma_instability accumulate accumulate rcas debug_view autogen_reactive'.split()
FI_PASSES = 'reconstruct_and_dilate setup reconstruct_previous_depth game_motion_vector_field optical_flow_vector_field disocclusion_mask - compute_inpainting_pyramid inpainting compute_game_vector_field_inpainting_pyramid debug_view'.split()
OF_PASSES = 'prepare_luma_pass compute_luminance_pyramid_pass generate_scd_histogram_pass compute_scd_divergence_pass compute_optical_flow_advanced_pass_v5 filter_optical_flow_pass_v5 scale_optical_flow_advanced_pass_v5'.split()


def reflect(words):
    names, slots, sets, storage = {}, {}, {}, {}
    i = 5
    while i < len(words):
        size, op = divmod(words[i], 65536)
        if size == 0 or i + size > len(words):
            raise ValueError('Malformed SPIR-V instruction')
        args = words[i+1:i+size]
        if op == 5:  # OpName
            names[args[0]] = struct.pack(f'<{size-2}I', *args[1:]).split(b'\0', 1)[0].decode()
        elif op == 71 and args[1] in (33, 34):  # Binding and DescriptorSet
            (slots if args[1] == 33 else sets)[args[0]] = args[2]
        elif op == 59:  # OpVariable
            storage[args[1]] = args[2]
        i += size
    if len(set(slots.values())) != len(slots) or any(sets[k] for k in slots):
        raise ValueError('Expected non-overlapping bindings in set 0')
    groups = [[] for _ in range(6)]
    for k, slot in sorted(slots.items(), key=lambda pair: pair[1]):
        # SDK descriptors are scalar. Samplers are immutable in the Vulkan backend.
        group = 5 if slot >= 320 else 0 if slot >= 200 else 1 + int(slot >= 100) + 2 * int(storage[k] == 12)
        groups[group].append((names[k], slot))
    return groups


def emit(out, key, data):
    words = struct.unpack(f'<{len(data)//4}I', data)
    print(f'static const uint32_t {key}[]={{', file=out)
    for offset in range(0, len(words), 16):
        print(','.join(map(str, words[offset:offset+16])) + ',', file=out)
    print('};', file=out)
    groups = reflect(words)
    fields = [f'reinterpret_cast<const uint8_t*>({key})', f'sizeof({key})', '"CS"']
    fields += [str(len(g)) for g in groups] + ['0']
    for i, group in enumerate(groups):
        if not group:
            fields.extend(['nullptr']*4)
            continue
        for suffix, typename, values in zip('nrco', ('const char*', 'const uint32_t', 'const uint32_t', 'const uint32_t'),
                                           ([n for n, _ in group], [r for _, r in group], [1]*len(group), [0]*len(group))):
            field = f'{key}_{i}{suffix}'
            print(f'static {typename} {field}[]={{' + ','.join(map(json.dumps, values)) + '};', file=out)
            fields.append(field)
    print(f'static const FfxShaderBlob {key}_blob={{' + ','.join(fields) + '};', file=out)


def generate(dxc, out, temporary):
    flags = [dxc, '-spirv', '-fspv-target-env=vulkan1.2', '-fspv-use-unknown-image-format', '-fvk-use-dx-layout',
             '-T', 'cs_6_2', '-E', 'CS', '-HV', '2018', '-Wno-for-redefinition',
             '-fvk-s-shift', '320', '0', '-fvk-u-shift', '100', '0', '-fvk-b-shift', '200', '0',
             '-DFFX_GPU=1', '-DFFX_HLSL=1', '-DFFX_HALF=0', '-DFFX_SPD_NO_WAVE_OPERATIONS=1',
             '-DFFX_FRAMEINTERPOLATION_OPTION_LOW_RES_MOTION_VECTORS=1',
             '-DFFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS=1',
             '-I', SDK/'api/internal/gpu', '-Fo', temporary]
    compiled = {}
    for name, directory, passes, hdr in [('fsr3upscaler', UP, UP_PASSES, 0), ('fsr3upscaler', UP, UP_PASSES, 1),
                                         ('frameinterpolation', FG, FI_PASSES, 0), ('opticalflow', FG, OF_PASSES, 0)]:
        blobs = []
        for index, stage in enumerate(passes):
            suffix = stage if name == 'opticalflow' else 'pass' if stage == '-' else stage + '_pass'
            source = directory/'internal/shaders'/f'ffx_{name}_{suffix}.hlsl'
            subprocess.run([*flags, '-I', directory/'include/gpu', f'-DFFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT={hdr}',
                            f'-DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING={int(directory == UP and index == 7)}',
                            source], check=True)
            data = temporary.read_bytes()
            if data not in compiled:
                key = f'shader{len(compiled)}'
                emit(out, key, data)
                compiled[data] = key + '_blob'
            blobs.append(compiled[data])
        print(f'static const FfxShaderBlob {name}{hdr}[]={{' + ','.join(blobs) + '};', file=out)


if __name__ == '__main__':
    target = Path(sys.argv[2])
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        staging = Path(tmp) / 'generated.hpp'
        with staging.open('w') as file:
            generate(sys.argv[1], file, Path(tmp)/'shader.spv')
        staging.replace(target)
