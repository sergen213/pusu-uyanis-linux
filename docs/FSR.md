# AMD FSR 3.1.6 on Vulkan

In AYARLAR › GELİŞMİŞ choose **Çizici: Vulkan**, set **Kenar yumuşatma** to **Kapalı**, turn off **Zamansal ölçekleme** and turn on **FSR ölçekleme** (all apply at once). Choose **FSR kalitesi**. Start with **Kalite** for upscaling or **Yerel (AA)** for full-resolution anti-aliasing. Enable **FSR kare üretimi** separately for one intermediate image between eligible world frames. Both options default off. A GPU can support upscaling alone.

```ini
renderer=vulkan
msaa=0
fsr_quality=quality
temporal_upscale=0
fsr_upscale=1
fsr_frame_generation=1
```

| FSR quality | settings.ini value | World at 3840 × 2160 output |
|---|---|---|
| Native AA | `native` | 3840 × 2160 |
| Quality | `quality` | 2560 × 1440 |
| Balanced | `balanced` | 2258 × 1270 |
| Performance | `performance` | 1920 × 1080 |
| Ultra Performance | `ultra_performance` | 1280 × 720 |
| Custom | `custom` | 50–100% per dimension |

The first five modes use AMD’s SDK resolution calculation at the current drawable size. The table shows calculated sizes. Custom is the default for existing settings files and preserves `render_scale`. Choosing another mode disables that percentage field while FSR is active. Switching back to Custom or turning off FSR restores the manual scale. HUD and menu resolution stay unchanged.

## Build

Use the [normal Linux dependencies](../README.md) plus Linux DXC with SPIR-V support. Use a new build directory or set the option explicitly on an existing one.

```sh
cmake -S . -B build-fsr -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DPUSU_FSR3=ON -DPUSU_DXC="$(command -v dxc)" -DBUILD_TESTING=ON
cmake --build build-fsr
ctest --test-dir build-fsr --output-on-failure
build-fsr/bin/pusu-game --data "$ASSET_ROOT"
```

CMake detects DXC on first configuration. Set `-DPUSU_FSR3=OFF` for the build without AMD effects. No runtime shader compiler is required. The settings pages offer only what the running renderer supports; a saved profile the GPU cannot run starts with FSR off and a note on the main menu.

The [AMD source](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX) provides the upscaler, optical flow and frame interpolation. See [SDK provenance](FSR_SDK.md), the [license](../third_party/fidelityfx/LICENSE.txt) and [file hashes](../third_party/fidelityfx/SOURCE.txt). Pusu handles pacing and HUD-free interpolation with its own render targets and swapchain.

## Frame pipeline

1. Rasterize the jittered world at the selected scale. [Depth, motion and reactive inputs](FSR_INPUTS.md) use the last submitted world pose. A generated presentation never advances that history.
2. Reconstruct a full drawable-size FP16 image. Bloom and tone mapping produce an SDR image. With generation enabled, keep the HUD out of optical flow and interpolation, including on the SDR path where the HUD normally participates in gamma and bloom.
3. Draw the current UI at display resolution on each image. Present the intermediate first and acquire a separate swapchain image for the real frame. A pacing thread waits until the GPU has finished the pair and presents the real frame half a smoothed native interval later, in every present mode; the main thread renders the next frame meanwhile and waits only before its next presentation. With VSync alone the two images would land on consecutive refreshes whenever the game renders below half the refresh rate. The swapchain and the queues need external synchronization: every acquire, submit, present and device idle wait takes one lock, and while a paced present is pending the main thread's acquire polls instead of blocking, so it never holds that present back. Swapchain recreation waits until the pacing thread is idle.
4. Only the native loop advances the game. Loading, menus, first frames, camera cuts and invalid history suppress interpolation. The self-test reports `fsr_dispatches`, `vulkan_native_presentations` and `generated_presentations` separately. These count submitted work and successful presentation requests. The compositor can drop frames. GPU timestamps exclude the second swapchain copy.

## Reproduction

Use new output paths in an X11 or Wayland session with the Vulkan validation layer installed. The probe uses Ninja, Python and Pillow. It builds a temporary driver without modifying the game executable.

```sh
python3 -B checks/fsr.py build-fsr "$ASSET_ROOT" /tmp/pusu-fsr-pan
python3 -B checks/fsr.py build-fsr "$ASSET_ROOT" /tmp/pusu-fsr-sdr --sdr --vsync
python3 -B checks/fsr.py build-fsr "$ASSET_ROOT" /tmp/pusu-fsr-uhd --uhd
python3 -B checks/fsr.py build-fsr "$ASSET_ROOT" /tmp/pusu-fsr-uhd-sdr --uhd --sdr --vsync
python3 -B checks/render_matrix.py build-fsr/bin/pusu-game "$ASSET_ROOT" /tmp/pusu-fsr-up --modes vulkan --fsr --fsr-quality quality
python3 -B checks/render_matrix.py build-fsr/bin/pusu-game "$ASSET_ROOT" /tmp/pusu-fsr-rt --modes rt-gi-filter --render-scale 67 --fsr --frame-generation
```

The retail Harabe probe replays the same pan twice, rendering an actual halfway camera on the second pass. The probe verifies the drawable and internal scene sizes after Vulkan applies the settings. It compares mean absolute RGB errors against that reference on an RX 7900 XTX with RADV. The generated frame must beat both neighboring frames and a 50/50 byte-space blend of their RGB values. The UI comparison uses only fully covered pixels of an opaque progress bar sample.

| Output | Internal | Path | Previous | Generated | Current | Blend | Opaque UI difference |
|---|---|---|---:|---:|---:|---:|---:|
| 1024×768 | 686×515 | HDR, unsynchronized | 3.928 | 0.743 | 3.976 | 2.768 | 0 |
| 1024×768 | 686×515 | SDR, VSync | 4.203 | 0.842 | 4.279 | 2.923 | 0 |
| 3840×2160 | 2573×1447 | HDR, unsynchronized | 5.007 | 0.386 | 5.027 | 3.927 | 0 |
| 3840×2160 | 2573×1447 | SDR, VSync | 5.353 | 0.440 | 5.371 | 4.184 | 0 |

All four runs checked first-frame, camera-cut and loading resets with no reported Vulkan validation errors. The first two 4K HDR runs matched byte for byte. A third differed by one blue-channel value at one pixel in the generated frame. Its neighboring rendered frames matched exactly. HDR refers to the internal lighting pipeline. The 4K tests used a headless compositor. Physical display cadence, input latency, fast disocclusions throughout the campaign and non-AMD GPU behavior remain unverified.

### Ray-traced interpolation

Add `--rt` to either UHD probe command above to enable ray tracing, AO, contact shadows, area lights and filtered two-bounce diffuse lighting. The test reads the packed AO and GI data from the rendered midpoint. It requires valid surface IDs, finite nonzero depth, accumulated history and nonzero indirect lighting. Negative depth identifies animated materials excluded from temporal color reuse.

At 3840×2160 the generated frame scored 0.426 against a blend error of 3.969 in HDR and 0.511 against 4.212 in SDR with VSync. Both had zero opaque overlay error. In both probes, 3,477,458 of 3,557,203 receiver pixels retained history. This verifies the combined path in one Harabe pan. It does not establish each lighting effect's individual contribution.

### Camera roll regression

The pan probe also flips the camera upside down at a fixed position and viewing direction, holds it there for one frame, then returns it upright. It checks the rendered orientations and requires zero generated presentations across each cut and one during the hold. The shared Vulkan continuity check now compares the camera's up and forward directions using the same 30-degree limit, including for temporal lighting history.

### History reset diagnostics

The self-test counts one reason per reset, in renderer decision order. `fsr_starts` counts first use, invalid history and scene generation changes. `fsr_discontinuities` counts rejected camera or simulation continuity. `fsr_timeouts` counts wall-clock intervals over 500 ms when history was otherwise reusable. A cut during a long frame counts as a discontinuity. The pan probe keeps its camera and simulation fixed across a 550 ms delay and requires interpolation to stop for that frame and resume on the next frame. Run it without competing GPU workloads. Its log records shot numbers, render-start intervals and actual reset decisions.

`fsr_color_resets` counts frames where only optical flow and frame interpolation restart. Gamma, bloom and active HDR exposure change the image after upscaling. When these settings change, the renderer presents the native image once and keeps the upscaler's depth, motion and color history. A simultaneous camera cut or new scene takes precedence and counts only once.

Changes to ray lighting affect the world before upscaling. They invalidate the lighting and reconstruction histories together. With FSR active, this appears as a new `fsr_starts` event. The pan test changes brightness and checks the result with native readback. The `--rt` variant also toggles reflections. Both require interpolation to resume on the following unchanged view. A volume adjustment on the recovery frame must leave generation active.

The ray-query check also turns off temporal AO and then changes the saved diffuse filter setting. The latter has no effect without an AO guide. It must preserve the current frame history and generation cadence.

### Cold ray-query startup

Before starting FSR history, Vulkan collects distinct ray material pipelines for the prepared scene and its receiver targets. This includes geometry outside the initial camera view. Harabe exposed another variant on the next frame when the collection used only the first view. Up to four compiler tasks share the device pipeline cache. New materials still compile on demand.

Run the pan probe above with `--rt` and a fresh output directory. The first FSR shot after target recreation must compile ray pipelines during preparation and create none during drawing. The deliberate 550 ms pause must still cause a timeout. This check covers pipeline placement. A slow GPU or validation layer can still exceed the 500 ms history limit.
