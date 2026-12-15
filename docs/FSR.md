# AMD FSR 3.1.6 on Vulkan

Choose **Vulkan** in the launcher, set **MSAA** to **0**, disable **Temporal upscaling** and enable **FSR upscaling**. Try **67%** for reduced rendering cost or **100%** for Native AA. Enable **FSR frame generation** separately for one intermediate image between eligible world frames. Both options default off. A GPU can support upscaling alone.

```ini
renderer=vulkan
msaa=0
render_scale=67
temporal_upscale=0
fsr_upscale=1
fsr_frame_generation=1
```

## Build

Use the [normal Linux dependencies](../README.md) plus Linux DXC with SPIR-V support. Use a new build directory or set the option explicitly on an existing one.

```sh
cmake -S . -B build-fsr -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DPUSU_FSR3=ON -DPUSU_DXC="$(command -v dxc)" -DBUILD_TESTING=ON
cmake --build build-fsr
ctest --test-dir build-fsr --output-on-failure
build-fsr/bin/pusu-launcher --data "$ASSET_ROOT"
```

CMake detects DXC on first configuration. Set `-DPUSU_FSR3=OFF` for the build without AMD effects. No runtime shader compiler is required. The launcher queries both capabilities from the game. Invalid profiles produce an error and can be corrected in the launcher.

The [AMD source](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX) provides the upscaler, optical flow and frame interpolation. See [SDK provenance](FSR_SDK.md), the [license](../third_party/fidelityfx/LICENSE.txt) and [file hashes](../third_party/fidelityfx/SOURCE.txt). The sibling ports with FSR used 3.1.4. Pusu uses 3.1.6 sources and adapts the IKV approach to pacing and HUD-free interpolation to Pusu's own render targets and swapchain.

## Frame pipeline

1. Rasterize the jittered world at the selected scale. [Depth, motion and reactive inputs](FSR_INPUTS.md) use the last submitted world pose. A generated presentation never advances that history.
2. Reconstruct a full drawable-size FP16 image. Bloom and tone mapping produce an SDR image. With generation enabled, keep the HUD out of optical flow and interpolation, including on the SDR path where the HUD normally participates in gamma and bloom.
3. Draw the current UI at display resolution on each image. Present the intermediate first and acquire a separate swapchain image for the real frame. FIFO uses compositor pacing. In other modes the renderer waits for GPU readiness and spaces the pair using a smoothed half-interval.
4. Only the native loop advances the game. Loading, menus, first frames, camera cuts and invalid history suppress interpolation. The self-test reports `fsr_dispatches`, `vulkan_native_presentations` and `generated_presentations` separately. These count submitted work and successful presentation requests. The compositor can drop frames. GPU timestamps exclude the second swapchain copy.

## Reproduction

Use new output paths in an X11 or Wayland session with the Vulkan validation layer installed. The probe uses Ninja, Python and Pillow. It builds a temporary driver without modifying the game executable.

```sh
python3 -B checks/fsr.py build-fsr "$ASSET_ROOT" /tmp/pusu-fsr-pan
python3 -B checks/fsr.py build-fsr "$ASSET_ROOT" /tmp/pusu-fsr-sdr --sdr --vsync
python3 -B checks/render_matrix.py build-fsr/bin/pusu-game "$ASSET_ROOT" /tmp/pusu-fsr-up --modes vulkan --render-scale 67 --fsr
python3 -B checks/render_matrix.py build-fsr/bin/pusu-game "$ASSET_ROOT" /tmp/pusu-fsr-rt --modes rt-gi-filter --render-scale 67 --fsr --frame-generation
```

The retail Harabe probe replays the same pan twice, rendering an actual halfway camera on the second pass. Mean absolute RGB errors against that reference at 1024×768 output, 686×515 input on RX 7900 XTX RADV are below. The UI check uses an opaque sample from the progress bar so translucent edges cannot leak background differences into the comparison.

| Internal path | Previous | Generated | Current | Opaque UI difference |
|---|---:|---:|---:|---:|
| HDR, unsynchronized | 3.928 | 0.743 | 3.976 | 0 |
| SDR, VSync | 4.203 | 0.842 | 4.279 | 0 |

Both runs also checked first-frame, cut and loading resets, with no reported Vulkan validation errors. These are controlled pan results. Physical display cadence, input latency, fast disocclusions throughout the campaign, 4K scaling and non-AMD GPU behavior remain unverified.
